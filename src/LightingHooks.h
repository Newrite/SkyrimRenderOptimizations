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

		LightingBuffer<48> materialVS_;
		LightingBuffer<240> materialPS_;
		LightingBuffer<16> utilityMaterialVS_;
		LightingStats stats_;
		bool blocked_{};
	};
}
