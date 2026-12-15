#pragma once

#include "LightingBuffer.h"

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
		enum class Path { Native, Material, Geometry, Utility };

		static Path Supported(std::uintptr_t base);
		static void Install(SKSE::Trampoline& trampoline, std::uintptr_t base, Path supported);

		void BeginDraw(ID3D11DeviceContext* context, Path requested, LightingUpload upload);
		LightingStats FinishDraw();

	private:
		static LightingHooks* Current();

		template <auto Stream>
		static HRESULT STDMETHODCALLTYPE MapConstant(ID3D11DeviceContext* context, ID3D11Resource* resource,
			UINT sub, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* output);

		template <auto Stream>
		static void STDMETHODCALLTYPE UnmapConstant(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub);

		template <auto Stream>
		static ID3D11Buffer* TakeConstant(ID3D11DeviceContext* context, ID3D11Buffer* original);

		template <auto Stream, UINT Slot>
		static void STDMETHODCALLTYPE BindVertex(ID3D11DeviceContext* context, UINT, UINT, ID3D11Buffer* const* buffers);

		template <auto Stream, UINT Slot>
		static void STDMETHODCALLTYPE BindPixel(ID3D11DeviceContext* context, UINT, UINT, ID3D11Buffer* const* buffers);

		LightingBuffer<48> materialVS_;
		LightingBuffer<240> materialPS_;
		LightingBuffer<240> geometryVS_;
		LightingBuffer<480> geometryPS_;
		LightingBuffer<16> utilityMaterialVS_;
		LightingBuffer<400> utilityGeometryPS_;
		LightingStats stats_;
		bool blocked_{};
	};
}
