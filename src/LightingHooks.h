#pragma once

#include "LightingBuffer.h"
#include "RenderPlan.h"

#include <cstdint>

namespace SKSE
{
	class Trampoline;
}

namespace SkinPalettes
{
	// A single render-thread owner. The draw hook provides Current() only
	// while this renderer owns the immediate context of the outer draw.
	class LightingHooks
	{
	public:
		static MaterialPaths Supported(std::uintptr_t base);
		static void Install(SKSE::Trampoline& trampoline, std::uintptr_t base, MaterialPaths supported);

		void BeginDraw(ID3D11DeviceContext* context, MaterialPaths requested, LightingUpload upload);
		LightingStats FinishDraw();

	private:
		// Substituting geometry buffers (slot 2) in either shader changes
		// grass and terrain lighting with ENB. Only intercept materials.
		static constexpr UINT materialSlot = 1;

		static LightingHooks* Current();

		template <auto Stream>
		static HRESULT STDMETHODCALLTYPE MapConstant(ID3D11DeviceContext* context, ID3D11Resource* resource,
			UINT sub, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* output);

		template <auto Stream>
		static void STDMETHODCALLTYPE UnmapConstant(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub);

		template <auto Stream>
		static ID3D11Buffer* TakeConstant(ID3D11DeviceContext* context, ID3D11Buffer* original);

		template <auto Stream>
		static void STDMETHODCALLTYPE BindVertex(ID3D11DeviceContext* context, UINT, UINT, ID3D11Buffer* const* buffers);

		template <auto Stream>
		static void STDMETHODCALLTYPE BindPixel(ID3D11DeviceContext* context, UINT, UINT, ID3D11Buffer* const* buffers);

		// Each writer owns its failures. A changed material in one shader
		// must not suppress an independent, verified stream in another.
		template <UINT Bytes>
		struct StreamState
		{
			LightingBuffer<Bytes> buffer;
			LightingStats stats;
			bool blocked{};

			void BeginDraw(ID3D11DeviceContext* context, LightingUpload upload)
			{
				stats = {};
				buffer.BeginDraw(blocked ? nullptr : context, upload);
			}

			void FinishDraw(LightingStats& total)
			{
				buffer.FinishDraw(stats);
				if (FAILED(stats.uploadError) || stats.writes != stats.binds) {
					blocked = true;
					if (SUCCEEDED(total.uploadError) || FAILED(stats.recoveryError)) {
						total.uploadError = stats.uploadError;
						total.recoveryError = stats.recoveryError;
					}
				}
				total.writes += stats.writes;
				total.binds += stats.binds;
#ifdef SRO_DIAGNOSTICS
				total.reused += stats.reused;
				total.mismatchedLayout += stats.mismatchedLayout;
#endif
			}
		};

		StreamState<48> materialVS_;
		StreamState<240> materialPS_;
		StreamState<16> utilityMaterialVS_;
	};
}
