#include "GeometryPool.h"
#include "GeometryReuse.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace
{
	using Microsoft::WRL::ComPtr;
	using SkinPalettes::GeometryPool;
	using SkinPalettes::GeometryRing;
	using Rotation = GeometryPool::Rotation;

	struct NativeRing
	{
		NativeRing() = default;
		NativeRing(const NativeRing&) = delete;
		NativeRing& operator=(const NativeRing&) = delete;

		~NativeRing()
		{
			for (auto* buffer : buffers) {
				if (buffer) {
					buffer->Release();
				}
			}
			for (auto* query : queries) {
				if (query) {
					query->Release();
				}
			}
		}

		bool Create(ID3D11Device& device)
		{
			const D3D11_BUFFER_DESC desc{ 4194304, D3D11_USAGE_DYNAMIC,
				D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
			const D3D11_QUERY_DESC event{ D3D11_QUERY_EVENT, 0 };
			for (UINT i = 0; i < GeometryRing::slots; ++i) {
				if (FAILED(device.CreateBuffer(&desc, nullptr, &buffers[i])) ||
					FAILED(device.CreateQuery(&event, &queries[i]))) {
					return false;
				}
			}
			return true;
		}

		GeometryRing View() { return { buffers, queries, ready, current, GeometryRing::capacity }; }

		std::array<ID3D11Buffer*, 3> buffers{};
		std::array<ID3D11Query*, 3> queries{};
		std::array<std::uint8_t, 3> ready{ 1, 1, 1 };
		UINT current{};
	};

	// Exercise Skyrim's unmodified sequence after a wrap. Reading back the
	// bytes waits for all earlier End calls without a timer or a polling loop.
	bool Advance(ID3D11DeviceContext& context, NativeRing& ring, ID3D11Buffer& staging, UINT value)
	{
		context.End(ring.queries[ring.current]);
		ring.ready[ring.current] = 0;
		ring.current = (ring.current + 1) % GeometryRing::slots;
		auto* buffer = ring.buffers[ring.current];
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (ring.ready[ring.current] != 1 ||
			FAILED(context.Map(buffer, 0, D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped))) {
			return false;
		}
		std::memcpy(mapped.pData, &value, sizeof(value));
		context.Unmap(buffer, 0);

		UINT stride = sizeof(value);
		UINT offset = 0;
		context.IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
		ComPtr<ID3D11Buffer> bound;
		context.IAGetVertexBuffers(0, 1, &bound, &stride, &offset);
		if (bound.Get() != buffer || offset != 0 || stride != sizeof(value)) {
			return false;
		}

		const D3D11_BOX range{ 0, 0, 0, sizeof(value), 1, 1 };
		context.CopySubresourceRegion(&staging, 0, 0, 0, 0, bound.Get(), 0, &range);
		if (FAILED(context.Map(&staging, 0, D3D11_MAP_READ, 0, &mapped))) {
			return false;
		}
		const auto matches = std::memcmp(mapped.pData, &value, sizeof(value)) == 0;
		context.Unmap(&staging, 0);
		return matches;
	}

	bool CheckVertexComparison()
	{
		if (!IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE)) {
			return true;
		}

		std::array<std::byte, 1024> source{}, copy{};
		for (std::size_t i = 0; i < source.size(); ++i) {
			source[i] = static_cast<std::byte>(i & 255);
		}
		for (std::size_t size = 1; size <= 385; ++size) {
			const auto* left = source.data() + size % 32;
			auto* right = copy.data() + (size * 7) % 32;
			std::memcpy(right, left, size);
			std::memset(right + size, 0xEB, 32);
			if (!SkinPalettes::EqualVerticesAVX2(left, right, size)) {
				return false;
			}
			for (std::size_t i = 0; i < size; ++i) {
				right[i] ^= std::byte{ 1 };
				if (SkinPalettes::EqualVerticesAVX2(left, right, size)) {
					return false;
				}
				right[i] = left[i];
			}
		}
		return true;
	}

	bool CheckReuse(ID3D11DeviceContext& context, NativeRing& ring, ID3D11Buffer& staging)
	{
		static SkinPalettes::GeometryReuse cache;
		auto view = ring.View();
		std::array<unsigned char, 4> shape{ 1, 2, 3, 4 };
		const auto twin = shape;
		const auto bytes = std::as_bytes(std::span{ shape });
		const auto other = std::as_bytes(std::span{ twin });
		constexpr UINT start = 48;
		view.used = start + sizeof(shape);
		cache.Invalidate();
		if (cache.Find(view, bytes)) {
			return false;
		}

		auto* buffer = view.buffers[view.current];
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(context.Map(buffer, 0, D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped))) {
			return false;
		}
		std::memcpy(static_cast<std::byte*>(mapped.pData) + start, bytes.data(), bytes.size());
		cache.Record(view, bytes);
		context.Unmap(buffer, 0);

		for (auto& vertex : shape) {
			++vertex;
			if (cache.Find(view, bytes)) {
				return false;
			}
			--vertex;
		}
		view.used += 128;
		const auto offset = cache.Find(view, other);
		if (offset != start || cache.Find(view, bytes.first(3)) || cache.Find(view, {})) {
			return false;
		}
		const D3D11_BOX range{ *offset, 0, 0, *offset + static_cast<UINT>(other.size()), 1, 1 };
		context.CopySubresourceRegion(&staging, 0, 0, 0, 0, buffer, 0, &range);
		if (FAILED(context.Map(&staging, 0, D3D11_MAP_READ, 0, &mapped))) {
			return false;
		}
		const auto matches = std::memcmp(mapped.pData, other.data(), other.size()) == 0;
		context.Unmap(&staging, 0);

		auto invalid = view;
		invalid.current = (invalid.current + 1) % GeometryRing::slots;
		if (!matches || cache.Find(invalid, other)) {
			return false;
		}
		invalid = view;
		invalid.used = start + 3;
		if (cache.Find(invalid, other)) {
			return false;
		}
		invalid.current = GeometryRing::slots;
		cache.Record(invalid, bytes);
		if (cache.Find(invalid, other)) {
			return false;
		}
		cache.Invalidate();
		return !cache.Find(view, other);
	}

	bool CheckFallbacks(ID3D11Device& device, ID3D11DeviceContext& context, NativeRing& ring)
	{
		const auto buffers = ring.buffers;
		const auto queries = ring.queries;
		const auto ready = ring.ready;
		GeometryPool pool;
		ComPtr<ID3D11DeviceContext> deferred;
		if (FAILED(device.CreateDeferredContext(0, &deferred)) ||
			pool.BeginDraw(deferred.Get()) != E_INVALIDARG ||
			pool.BeforeAllocate(ring.View(), 4) != Rotation::Native ||
			pool.BeginDraw(&context) != S_OK) {
			return false;
		}

		auto view = ring.View();
		view.used -= 4;
		if (pool.BeforeAllocate(view, 4) != Rotation::Native ||
			pool.BeforeAllocate(view, 0) != Rotation::Native ||
			pool.BeforeAllocate(view, GeometryRing::capacity + 1) != Rotation::Native) {
			return false;
		}

		view.current = GeometryRing::slots;
		if (pool.BeforeAllocate(view, 5) != Rotation::Incompatible ||
			pool.BeforeAllocate(ring.View(), 4) != Rotation::Native ||
			pool.BeginDraw(&context) != E_INVALIDARG || pool.BeginDraw(nullptr) != S_FALSE ||
			pool.BeginDraw(&context) != S_OK) {
			return false;
		}

		auto aliased = ring.queries;
		aliased[0] = aliased[1];
		view = ring.View();
		view.queries = aliased;
		if (pool.BeforeAllocate(view, 4) != Rotation::Incompatible ||
			pool.BeginDraw(nullptr) != S_FALSE || pool.BeginDraw(&context) != S_OK) {
			return false;
		}

		ComPtr<ID3D11Buffer> wrong;
		const D3D11_BUFFER_DESC desc{ 64, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
		if (FAILED(device.CreateBuffer(&desc, nullptr, &wrong))) {
			return false;
		}
		auto incompatible = ring.buffers;
		incompatible[0] = wrong.Get();
		view = ring.View();
		view.buffers = incompatible;
		return pool.BeforeAllocate(view, 4) == Rotation::Incompatible &&
			ring.buffers == buffers && ring.queries == queries && ring.ready == ready;
	}
}

bool ExerciseGeometryPool(ID3D11Device& device, ID3D11DeviceContext& context)
{
	NativeRing ring;
	GeometryPool pool;
	ComPtr<ID3D11Buffer> staging;
	const D3D11_BUFFER_DESC desc{ sizeof(UINT), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
	if (!CheckVertexComparison() || !ring.Create(device) || FAILED(device.CreateBuffer(&desc, nullptr, &staging)) ||
		pool.BeginDraw(&context) != S_OK || !CheckReuse(context, ring, *staging.Get())) {
		return false;
	}

	// Two unused native slots first, then five extras. On the eighth wrap
	// we must get the first retired native buffer and its own query back.
	std::array<ID3D11Buffer*, 8> buffers{};
	std::array<ID3D11Query*, 8> queries{};
	for (UINT i = 0; i < 32; ++i) {
		const auto current = ring.current;
		const auto index = i % buffers.size();
		if (i < buffers.size()) {
			if (std::find(buffers.begin(), buffers.end(), ring.buffers[current]) != buffers.end() ||
				std::find(queries.begin(), queries.end(), ring.queries[current]) != queries.end()) {
				return false;
			}
			buffers[index] = ring.buffers[current];
			queries[index] = ring.queries[current];
		}

		const auto expected = i < 2 ? Rotation::Native : Rotation::Exchanged;
		if (pool.BeginDraw(&context) != S_OK || pool.BeforeAllocate(ring.View(), 4) != expected ||
			buffers[index] != ring.buffers[current] || queries[index] != ring.queries[current] ||
			!Advance(context, ring, *staging.Get(), 0xEB000000 + i)) {
			return false;
		}
	}

	const auto next = (ring.current + 1) % GeometryRing::slots;
	BOOL done = FALSE;
	if (pool.BeginDraw(nullptr) != S_FALSE || pool.BeforeAllocate(ring.View(), 4) != Rotation::Native ||
		context.GetData(ring.queries[next], &done, sizeof(done), 0) != S_OK || !done) {
		return false;
	}
	ring.ready[next] = 1;
	return Advance(context, ring, *staging.Get(), 0xABCD1234) && CheckFallbacks(device, context, ring);
}
