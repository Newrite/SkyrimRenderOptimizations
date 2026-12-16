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
		explicit NativeRing(ID3D11DeviceContext& immediate) : context(&immediate) {}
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
			const D3D11_BUFFER_DESC desc{ GeometryRing::capacity, D3D11_USAGE_DYNAMIC,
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

		GeometryRing View() { return { buffers, queries, ready, current, used, context, generation }; }

		std::array<ID3D11Buffer*, 3> buffers{};
		std::array<ID3D11Query*, 3> queries{};
		std::array<std::uint8_t, 3> ready{ 1, 1, 1 };
		UINT current{};
		UINT used{ GeometryRing::capacity };
		ID3D11DeviceContext* context{};
		std::uint64_t generation{};
	};

	// Exercise Skyrim's unmodified sequence after a wrap. Reading back the
	// bytes waits for all earlier End calls without a timer or a polling loop.
	bool Advance(ID3D11DeviceContext& context, NativeRing& ring, ID3D11Buffer& staging, UINT value)
	{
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
		ring.used = start + sizeof(shape);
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
		ring.used += 128;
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

		ring.current = 1;
		if (cache.Find(view, other)) {
			return false;
		}
		ring.current = 0;
		ring.used = start + 3;
		if (cache.Find(view, other)) {
			return false;
		}
		ring.current = GeometryRing::slots;
		cache.Record(view, bytes);
		if (cache.Find(view, other)) {
			return false;
		}
		ring.current = 0;
		ring.used = GeometryRing::capacity;
		cache.Invalidate();
		return !cache.Find(view, other);
	}

	// Keep every query pending to reproduce a saturated driver independently
	// of how quickly WARP actually consumes the commands.
	HRESULT Pending(ID3D11DeviceContext&, ID3D11Query&, BOOL& done)
	{
		done = FALSE;
		return S_FALSE;
	}

	HRESULT Lost(ID3D11DeviceContext&, ID3D11Query&, BOOL&)
	{
		return DXGI_ERROR_DEVICE_REMOVED;
	}

	void Retire(ID3D11DeviceContext& context, NativeRing& ring)
	{
		ring.ready[ring.current] = 0;
		context.End(ring.queries[ring.current]);
	}

	bool CheckFallbacks(ID3D11Device& device, ID3D11DeviceContext& context)
	{
		NativeRing ring(context);
		if (!ring.Create(device)) {
			return false;
		}

		Retire(context, ring);
		const auto buffers = ring.buffers;
		const auto queries = ring.queries;
		const auto ready = ring.ready;
		auto* ended = queries[ring.current];

		GeometryPool pool;
		ComPtr<ID3D11DeviceContext> deferred;
		if (FAILED(device.CreateDeferredContext(0, &deferred)) ||
			pool.BeginDraw(deferred.Get()) != E_INVALIDARG ||
			pool.AfterEnd(ring.View(), ended) != Rotation::Native ||
			pool.BeginDraw(&context) != S_OK ||
			pool.AfterEnd(ring.View(), ended) != Rotation::Native) {
			return false;
		}

		const auto reject = [&](GeometryRing view, ID3D11Query* event) {
			return pool.AfterEnd(view, event) == Rotation::Incompatible &&
				pool.AfterEnd(ring.View(), ended) == Rotation::Native &&
				pool.BeginDraw(&context) == E_INVALIDARG &&
				pool.BeginDraw(nullptr) == S_FALSE && pool.BeginDraw(&context) == S_OK;
		};

		auto view = ring.View();
		ring.current = GeometryRing::slots;
		if (!reject(view, ended)) {
			return false;
		}

		ring.current = 0;
		++ring.used;
		if (!reject(view, ended)) {
			return false;
		}
		ring.used = GeometryRing::capacity;
		if (!reject(view, queries[1])) {
			return false;
		}

		auto aliased = ring.queries;
		aliased[0] = aliased[1];
		view.queries = aliased;
		if (!reject(view, aliased[0])) {
			return false;
		}

		ComPtr<ID3D11Buffer> wrong;
		const D3D11_BUFFER_DESC desc{ 64, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
		if (FAILED(device.CreateBuffer(&desc, nullptr, &wrong))) {
			return false;
		}
		auto incompatible = ring.buffers;
		incompatible[0] = wrong.Get();
		view.queries = ring.queries;
		view.buffers = incompatible;
		if (!reject(view, ended) || ring.ready != ready) {
			return false;
		}

		ring.ready[1] = 0;
		return pool.AfterEnd(ring.View(), ended, Lost) == Rotation::QueryFailed &&
			pool.BeginDraw(&context) == DXGI_ERROR_DEVICE_REMOVED &&
			ring.ready[1] == 0 && ring.buffers == buffers && ring.queries == queries;
	}

	NativeRing* nestedRing = nullptr;

	HRESULT NestedEnd(ID3D11DeviceContext& context, ID3D11Query& query, BOOL& done)
	{
		++nestedRing->generation;
		return Pending(context, query, done);
	}

	HRESULT LoseSpare(ID3D11DeviceContext& context, ID3D11Query& query, BOOL& done)
	{
		if (&query == nestedRing->queries[1]) {
			return Pending(context, query, done);
		}
		return Lost(context, query, done);
	}

	bool CheckInterference(ID3D11Device& device, ID3D11DeviceContext& context)
	{
		NativeRing ring(context);
		GeometryPool pool;
		if (!ring.Create(device) || pool.BeginDraw(&context) != S_OK) {
			return false;
		}

		Retire(context, ring);
		ring.ready[1] = 0;
		const auto buffers = ring.buffers;
		const auto queries = ring.queries;
		if (pool.AfterEnd(ring.View(), queries[0], Pending) != Rotation::Exhausted ||
			pool.BeginDraw(&context) != S_OK) {
			return false;
		}

		nestedRing = &ring;
		const auto result = pool.AfterEnd(ring.View(), queries[0], NestedEnd);
		nestedRing = nullptr;
		if (result != Rotation::Incompatible || ring.buffers != buffers || ring.queries != queries ||
			ring.ready[1] || !ring.generation) {
			return false;
		}

		pool.BeginDraw(nullptr);
		if (pool.BeginDraw(&context) != S_OK ||
			pool.AfterEnd(ring.View(), queries[0], Pending) != Rotation::Exhausted ||
			pool.BeginDraw(&context) != S_OK) {
			return false;
		}
		ComPtr<ID3D11Query> another;
		const D3D11_QUERY_DESC spec{ D3D11_QUERY_EVENT, 0 };
		if (FAILED(device.CreateQuery(&spec, &another))) {
			return false;
		}
		auto replacements = ring.queries;
		replacements[1] = another.Get();
		auto changed = ring.View();
		changed.queries = replacements;
		if (pool.AfterEnd(changed, queries[0], Pending) != Rotation::Incompatible ||
			replacements[1] != another.Get() || ring.ready[1] || ring.buffers != buffers) {
			return false;
		}

		// A failure while polling a displaced page must not publish that page.
		pool.BeginDraw(nullptr);
		if (pool.BeginDraw(&context) != S_OK ||
			pool.AfterEnd(ring.View(), queries[0], Pending) != Rotation::Exhausted ||
			pool.BeginDraw(&context) != S_OK || pool.Pages() != 1 ||
			pool.AfterEnd(ring.View(), queries[0], Pending) != Rotation::Exchanged) {
			return false;
		}
		ring.ready[1] = 0;
		const auto replacement = ring.buffers;
		const auto events = ring.queries;
		nestedRing = &ring;
		const auto lost = pool.AfterEnd(ring.View(), queries[0], LoseSpare);
		nestedRing = nullptr;
		return lost == Rotation::QueryFailed && pool.Status() == DXGI_ERROR_DEVICE_REMOVED &&
			!ring.ready[1] && ring.buffers == replacement && ring.queries == events;
	}

	ID3D11Query* delayed = nullptr;

	HRESULT DelayNextOnly(ID3D11DeviceContext& context, ID3D11Query& query, BOOL& done)
	{
		if (&query == delayed) {
			return Pending(context, query, done);
		}
		return context.GetData(&query, &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH);
	}

	bool CheckRotation(ID3D11Device& device, ID3D11DeviceContext& context, ID3D11Buffer& staging)
	{
		NativeRing ring(context);
		GeometryPool pool;
		if (!ring.Create(device) || pool.BeginDraw(&context) != S_OK ||
			!CheckReuse(context, ring, staging)) {
			return false;
		}

		const auto native = ring.buffers;
		const auto events = ring.queries;
		for (UINT i = 0; i < 14; ++i) {
			const auto current = ring.current;
			auto* ended = ring.queries[current];
			auto* buffer = ring.buffers[current];
			const auto next = (current + 1) % GeometryRing::slots;
			Retire(context, ring);

			const auto rotation = pool.AfterEnd(ring.View(), ended, Pending);
			if (ring.buffers[current] != buffer || ring.queries[current] != ended ||
				ring.ready[current] || ring.current != current) {
				return false;
			}
			if (i < 2) {
				if (rotation != Rotation::Native || !ring.ready[next]) {
					return false;
				}
			} else if (i % 2 == 0 || i == 13) {
				// Exhaustion leaves the native slot intact until the next Draw.
				if (rotation != Rotation::Exhausted || ring.ready[next]) {
					return false;
				}
				if (i == 2 && (native != ring.buffers || events != ring.queries)) {
					return false;
				}
				BOOL done = FALSE;
				if (context.GetData(ring.queries[next], &done, sizeof(done), 0) != S_OK || !done) {
					return false;
				}
				ring.ready[next] = 1;
			} else if (rotation != Rotation::Exchanged || !ring.ready[next]) {
				return false;
			}

			if (!Advance(context, ring, staging, 0xEB000000 + i) ||
				(i % 2 == 0 && pool.BeginDraw(&context) != S_OK)) {
				return false;
			}
		}

		// Once the driver catches up, leave the completed destination alone.
		Retire(context, ring);
		const auto next = (ring.current + 1) % GeometryRing::slots;
		auto* target = ring.buffers[next];
		if (pool.AfterEnd(ring.View(), ring.queries[ring.current]) != Rotation::Native ||
			ring.ready[next] || ring.buffers[next] != target) {
			return false;
		}
		ring.ready[next] = 1;
		if (!Advance(context, ring, staging, 0x10000000)) {
			return false;
		}

		// Delay only the destination. WARP must confirm every displaced
		// page before it can return, still paired with its own event.
		bool returned = false;
		for (UINT i = 0; i < 10; ++i) {
			const auto destination = (ring.current + 1) % GeometryRing::slots;
			Retire(context, ring);
			delayed = ring.queries[destination];
			const auto rotation = pool.AfterEnd(ring.View(), ring.queries[ring.current], DelayNextOnly);
			delayed = nullptr;
			if (pool.Pages() != 5 || rotation != Rotation::Exchanged || !Advance(context, ring, staging, 0xCA000000 + i)) {
				return false;
			}

			for (UINT j = 0; j < GeometryRing::slots; ++j) {
				if (native[j] == ring.buffers[destination]) {
					if (events[j] != ring.queries[destination]) {
						return false;
					}
					returned = true;
				}
			}
		}

		Retire(context, ring);
		if (!returned || pool.BeginDraw(nullptr) != S_FALSE || pool.Pages() ||
			pool.AfterEnd(ring.View(), ring.queries[ring.current], Pending) != Rotation::Native) {
			return false;
		}
		ring.ready[(ring.current + 1) % GeometryRing::slots] = 1;
		return Advance(context, ring, staging, 0xF00D);
	}
}

bool ExerciseGeometryPool(ID3D11Device& device, ID3D11DeviceContext& context)
{
	ComPtr<ID3D11Buffer> staging;
	const D3D11_BUFFER_DESC desc{ sizeof(UINT), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
	return CheckVertexComparison() && SUCCEEDED(device.CreateBuffer(&desc, nullptr, &staging)) &&
		CheckRotation(device, context, *staging.Get()) && CheckFallbacks(device, context) &&
		CheckInterference(device, context);
}
