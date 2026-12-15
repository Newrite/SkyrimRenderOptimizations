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
		if (context_.Get() == context) {
			return status_;
		}

		spares_ = {};
		cursor_ = 0;
		device_.Reset();
		context_ = context;
		status_ = context ? CreateSpares() : S_FALSE;
		if (FAILED(status_)) {
			spares_ = {};
		}
		return status_;
	}

	HRESULT GeometryPool::CreateSpares()
	{
		if (context_->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
			return E_INVALIDARG;
		}

		context_->GetDevice(&device_);
		for (auto& spare : spares_) {
			const auto buffer = device_->CreateBuffer(&bufferDesc, nullptr, &spare.buffer);
			if (FAILED(buffer)) {
				return buffer;
			}
			const auto query = device_->CreateQuery(&queryDesc, &spare.query);
			if (FAILED(query)) {
				return query;
			}
		}
		return S_OK;
	}

	bool GeometryPool::Compatible(GeometryRing ring) const
	{
		for (UINT i = 0; i < GeometryRing::slots; ++i) {
			auto* buffer = ring.buffers[i];
			auto* query = ring.queries[i];
			if (!buffer || !query || ring.ready[i] > 1 ||
				!BelongsTo(*buffer, device_.Get()) || !BelongsTo(*query, device_.Get())) {
				return false;
			}
			for (UINT j = 0; j < i; ++j) {
				if (ring.buffers[j] == buffer || ring.queries[j] == query) {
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
		return true;
	}

	GeometryPool::Rotation GeometryPool::BeforeAllocate(GeometryRing ring, UINT bytes)
	{
		if (status_ != S_OK || !ring.Wraps(bytes)) {
			return Rotation::Native;
		}
		if (ring.current >= GeometryRing::slots || ring.ready[ring.current] != 1 || !Compatible(ring)) {
			status_ = E_INVALIDARG;
			return Rotation::Incompatible;
		}

		const auto next = (ring.current + 1) % GeometryRing::slots;
		if (ring.ready[next]) {
			return Rotation::Native;
		}

		for (std::size_t i = 0; i < spares_.size(); ++i) {
			const auto index = (cursor_ + i) % spares_.size();
			auto& spare = spares_[index];
			if (spare.pending) {
				BOOL done = FALSE;
				const auto hr = context_->GetData(spare.query.Get(), &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH);
				if (FAILED(hr)) {
					status_ = hr;
					return Rotation::QueryFailed;
				}
				if (hr != S_OK || done != TRUE) {
					continue;
				}
			}

			// Only replace the next slot, never the active one. Its pending
			// event travels with the buffer. Skyrim still ends the current
			// query, advances its cursor, maps, unmaps and binds as usual.
			auto* buffer = spare.buffer.Detach();
			auto* query = spare.query.Detach();
			spare.buffer.Attach(std::exchange(ring.buffers[next], buffer));
			spare.query.Attach(std::exchange(ring.queries[next], query));
			spare.pending = true;
			ring.ready[next] = 1;
			cursor_ = (index + 1) % spares_.size();
			return Rotation::Exchanged;
		}
		return Rotation::Exhausted;
	}
}
