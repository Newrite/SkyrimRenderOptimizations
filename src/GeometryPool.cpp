#include "GeometryPool.h"

#include <utility>

namespace SkinPalettes
{
	namespace
	{
		constexpr D3D11_BUFFER_DESC bufferDesc{
			GeometryRing::capacity, D3D11_USAGE_DYNAMIC,
			D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0
		};
		constexpr D3D11_QUERY_DESC queryDesc{ D3D11_QUERY_EVENT, 0 };

		bool BelongsTo(ID3D11DeviceChild& resource, ID3D11Device* device)
		{
			Microsoft::WRL::ComPtr<ID3D11Device> owner;
			resource.GetDevice(&owner);
			return owner.Get() == device;
		}
	}

	HRESULT GeometryPool::BeginDraw(ID3D11DeviceContext* context)
	{
		if (context_.Get() != context) {
			slots_ = {};
			spares_ = {};
			count_ = 0;
			cursor_ = 0;
			grow_ = false;
			device_.Reset();
			context_ = context;
			status_ = S_FALSE;

			if (context) {
				if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
					status_ = E_INVALIDARG;
					return status_;
				}
				context->GetDevice(&device_);
				status_ = S_OK;
			}
		}

		// No allocation under the shape lock, or on machines whose native
		// pages keep up. Grow by at most one page per Draw after a stall.
		if (status_ == S_OK && std::exchange(grow_, false)) {
			status_ = AddSpare();
		}
		return status_;
	}

	HRESULT GeometryPool::AddSpare()
	{
		Spare spare;
		const auto buffer = device_->CreateBuffer(&bufferDesc, nullptr, &spare.buffer);
		if (FAILED(buffer)) {
			return buffer;
		}
		const auto query = device_->CreateQuery(&queryDesc, &spare.query);
		if (FAILED(query)) {
			return query;
		}
		spares_[count_++] = std::move(spare);
		return S_OK;
	}

	HRESULT GeometryPool::Probe(ID3D11DeviceContext& context, ID3D11Query& query, BOOL& done)
	{
		return context.GetData(&query, &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH);
	}

	bool GeometryPool::SameSlots(GeometryRing ring) const
	{
		for (UINT i = 0; i < GeometryRing::slots; ++i) {
			if (slots_[i].buffer != ring.buffers[i] || slots_[i].query != ring.queries[i] ||
				ring.ready[i] > 1) {
				return false;
			}
		}
		return true;
	}

	bool GeometryPool::AcceptSlots(GeometryRing ring)
	{
		if (slots_.front().buffer) {
			return SameSlots(ring);
		}

		// Validate the initial resources once. Only our own exchanges may
		// replace a pair while the context remains active.
		for (UINT i = 0; i < GeometryRing::slots; ++i) {
			slots_[i] = { ring.buffers[i], ring.queries[i] };
		}
		for (UINT i = 0; i < GeometryRing::slots; ++i) {
			auto [buffer, query] = slots_[i];
			if (!buffer || !query || !BelongsTo(*buffer, device_.Get()) || !BelongsTo(*query, device_.Get())) {
				return false;
			}
			for (UINT j = 0; j < i; ++j) {
				if (slots_[j].buffer == buffer || slots_[j].query == query) {
					return false;
				}
			}

			D3D11_BUFFER_DESC desc{};
			D3D11_QUERY_DESC event{};
			buffer->GetDesc(&desc);
			query->GetDesc(&event);
			if (desc.ByteWidth != bufferDesc.ByteWidth || desc.Usage != bufferDesc.Usage ||
				desc.BindFlags != bufferDesc.BindFlags || desc.CPUAccessFlags != bufferDesc.CPUAccessFlags ||
				desc.MiscFlags != 0 || desc.StructureByteStride != 0 ||
				event.Query != D3D11_QUERY_EVENT || event.MiscFlags != 0) {
				return false;
			}
		}
		return SameSlots(ring);
	}

	GeometryPool::Rotation GeometryPool::AfterEnd(GeometryRing ring, ID3D11Asynchronous* ended, PollEvent& poll)
	{
		if (status_ != S_OK) {
			return Rotation::Native;
		}
		const auto generation = ring.generation;
		const auto current = ring.current;
		const auto used = ring.used;
		const auto unchanged = [&] {
			return ring.generation == generation && ring.context == context_.Get() &&
				ring.current == current && ring.used == used && ring.ready[current] == 0;
		};
		if (current >= GeometryRing::slots || used > GeometryRing::capacity ||
			ring.queries[current] != ended || !AcceptSlots(ring) || !unchanged()) {
			status_ = E_INVALIDARG;
			return Rotation::Incompatible;
		}

		const auto next = (current + 1) % GeometryRing::slots;
		if (ring.ready[next]) {
			return Rotation::Native;
		}

		BOOL completed = FALSE;
		const auto result = poll(*context_.Get(), *ring.queries[next], completed);
		if (FAILED(result)) {
			status_ = result;
			return Rotation::QueryFailed;
		}
		if (result == S_OK && completed == TRUE) {
			return Rotation::Native;
		}

		for (std::size_t i = 0; i < count_; ++i) {
			const auto index = (cursor_ + i) % count_;
			auto& spare = spares_[index];
			if (spare.pending) {
				BOOL done = FALSE;
				const auto hr = poll(*context_.Get(), *spare.query.Get(), done);
				if (FAILED(hr)) {
					status_ = hr;
					return Rotation::QueryFailed;
				}
				if (hr != S_OK || done != TRUE) {
					continue;
				}
			}

			// GetData can pass through another plugin. Commit only if the
			// renderer has not re-entered or replaced anything during polling.
			if (!unchanged() || !SameSlots(ring) || ring.ready[next]) {
				status_ = E_INVALIDARG;
				return Rotation::Incompatible;
			}

			// Only replace the next slot, never the active one. Its pending
			// event travels with the buffer. Skyrim still advances its cursor,
			// maps, unmaps and binds as usual.
			auto* buffer = spare.buffer.Detach();
			auto* query = spare.query.Detach();
			spare.buffer.Attach(std::exchange(ring.buffers[next], buffer));
			spare.query.Attach(std::exchange(ring.queries[next], query));
			spare.pending = true;
			slots_[next] = { buffer, query };
			cursor_ = (index + 1) % count_;
			ring.ready[next] = 1;
			return Rotation::Exchanged;
		}
		grow_ = count_ < spares_.size();
		return Rotation::Exhausted;
	}
}
