#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstring>

namespace SkinPalettes
{
	enum class LightingUpload { Discard, Update };

	struct LightingStats
	{
		unsigned writes{}, reused{}, mismatchedLayout{}, binds{};
		HRESULT uploadError{ S_OK };
		HRESULT recoveryError{ S_OK };
	};

	// One immediate-context stream per (shader stage, constant slot). Use
	// our own resource: a different shader can overwrite the game's buffer
	// between two calls to BSLightingShader, even within a single draw.
	template <UINT Bytes>
	class LightingBuffer
	{
	public:
		static_assert(Bytes > 0 && Bytes % 16 == 0 && Bytes <= D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16);

		void BeginDraw(ID3D11DeviceContext* context, LightingUpload upload = LightingUpload::Discard)
		{
			phase_ = Phase::Idle;
			source_.Reset();
			valid_ = false;
			if (context != owner_.Get() || upload != upload_) {
				buffer_.Reset();
				owner_ = context;
				upload_ = upload;
			}
		}

		HRESULT Map(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub, D3D11_MAP type,
			UINT flags, D3D11_MAPPED_SUBRESOURCE* output, LightingStats& stats)
		{
			if (phase_ == Phase::Ready) {
				RecoverPending(stats);
			}
			if (!resource || !output || sub || flags || type != D3D11_MAP_WRITE_DISCARD ||
				context != owner_.Get() || phase_ != Phase::Idle || FAILED(stats.uploadError)) {
				return context->Map(resource, sub, type, flags, output);
			}

			// A buffer's description is immutable. Retain the checked
			// resource for this draw so its address cannot be recycled.
			if (resource != source_.Get() && !Accept(*resource, stats)) {
				return context->Map(resource, sub, type, flags, output);
			}

			// A discard mapping has no defined previous contents. Initialize
			// padding too, so comparing the entire constant block is valid.
			auto* data = scratch_.data() + margin;
			std::memset(data, 0, Bytes);
			*output = { data, Bytes, Bytes };
			phase_ = Phase::Writing;
			return S_OK;
		}

		void Unmap(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub, LightingStats& stats)
		{
			if (context != owner_.Get() || phase_ != Phase::Writing || resource != source_.Get() || sub) {
				context->Unmap(resource, sub);
				return;
			}

			++stats.writes;
			const auto* data = scratch_.data() + margin;
			if (!valid_ || std::memcmp(data, previous_.data(), Bytes) != 0) {
				const auto hr = Publish(*context, data);
				if (FAILED(hr)) {
					// The engine already supplied the data. Publish it to
					// the original resource and leave subsequent maps native.
					stats.uploadError = hr;
					stats.recoveryError = WriteDiscard(*context, resource, data);
					phase_ = Phase::Idle;
					valid_ = false;
					return;
				}
				std::memcpy(previous_.data(), data, Bytes);
				valid_ = true;
			}
#ifdef SRO_DIAGNOSTICS
			else {
				++stats.reused;
			}
#endif
			phase_ = Phase::Ready;
		}

		// Consume exactly one verified bind. The caller still sets the
		// constant buffer on every invocation, even after a cache hit.
		ID3D11Buffer* Take(ID3D11DeviceContext* context, ID3D11Buffer* requested, LightingStats& stats)
		{
			if (phase_ != Phase::Ready) {
				return requested;
			}
			if (context != owner_.Get() || requested != source_.Get()) {
				RecoverPending(stats);
				return requested;
			}
			phase_ = Phase::Idle;
			++stats.binds;
			return buffer_.Get();
		}

		void FinishDraw(LightingStats& stats)
		{
			if (phase_ == Phase::Ready) {
				RecoverPending(stats);
			} else if (phase_ == Phase::Writing) {
				// No Unmap means that the scratch contents were never committed.
				stats.uploadError = E_UNEXPECTED;
				phase_ = Phase::Idle;
			}
		}

	private:
		void RecoverPending(LightingStats& stats)
		{
			// A missing or mismatched bind invalidates our assumption of a
			// single consumer. Restore the last write before going native.
			phase_ = Phase::Idle;
			valid_ = false;
			stats.uploadError = E_UNEXPECTED;
			stats.recoveryError = WriteDiscard(*owner_.Get(), source_.Get(), previous_.data());
		}

		bool Accept(ID3D11Resource& resource, LightingStats& stats)
		{
			D3D11_RESOURCE_DIMENSION kind{};
			resource.GetType(&kind);
			if (kind != D3D11_RESOURCE_DIMENSION_BUFFER) {
#ifdef SRO_DIAGNOSTICS
				++stats.mismatchedLayout;
#endif
				return false;
			}
			D3D11_BUFFER_DESC desc{};
			static_cast<ID3D11Buffer&>(resource).GetDesc(&desc);
			if (desc.ByteWidth != Bytes || desc.BindFlags != D3D11_BIND_CONSTANT_BUFFER ||
				desc.Usage != D3D11_USAGE_DYNAMIC || desc.CPUAccessFlags != D3D11_CPU_ACCESS_WRITE ||
				desc.MiscFlags || desc.StructureByteStride) {
#ifdef SRO_DIAGNOSTICS
				++stats.mismatchedLayout;
#endif
				return false;
			}
			if (!buffer_) {
				Microsoft::WRL::ComPtr<ID3D11Device> device;
				owner_->GetDevice(device.GetAddressOf());
				if (!device) {
					stats.uploadError = E_POINTER;
					return false;
				}
				if (upload_ == LightingUpload::Update) {
					desc.Usage = D3D11_USAGE_DEFAULT;
					desc.CPUAccessFlags = 0;
				}
				const auto hr = device->CreateBuffer(&desc, nullptr, buffer_.GetAddressOf());
				if (FAILED(hr)) {
					stats.uploadError = hr;
					return false;
				}
			}
			source_ = &resource;
			return true;
		}

		HRESULT Publish(ID3D11DeviceContext& context, const std::byte* data) const
		{
			if (upload_ == LightingUpload::Update) {
				// Full, validated constant block. UpdateSubresource takes a
				// snapshot before returning, so scratch can be reused at once.
				context.UpdateSubresource(buffer_.Get(), 0, nullptr, data, 0, 0);
				return S_OK;
			}
			return WriteDiscard(context, buffer_.Get(), data);
		}

		static HRESULT WriteDiscard(ID3D11DeviceContext& context, ID3D11Resource* resource, const std::byte* data)
		{
			D3D11_MAPPED_SUBRESOURCE mapped{};
			const auto hr = context.Map(resource, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
			if (SUCCEEDED(hr)) {
				std::memcpy(mapped.pData, data, Bytes);
				context.Unmap(resource, 0);
			}
			return hr;
		}

		enum class Phase { Idle, Writing, Ready };

		// Shader records use byte-sized indices in 32-bit words. Leave
		// space for either a negative sentinel or a vector at index 255.
		static constexpr UINT margin = (256 + 4) * sizeof(float);
		LightingUpload upload_{ LightingUpload::Discard };
		Phase phase_{ Phase::Idle };
		bool valid_{};
		Microsoft::WRL::ComPtr<ID3D11Resource> source_;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext> owner_;
		Microsoft::WRL::ComPtr<ID3D11Buffer> buffer_;
		alignas(16) std::array<std::byte, Bytes> previous_;
		alignas(16) std::array<std::byte, Bytes + margin * 2> scratch_;
	};
}
