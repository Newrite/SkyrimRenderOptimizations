#include "LightingHooks.h"
#include "MaterialCode.h"
#include "RenderCode.h"

#include <SKSE/Trampoline.h>

namespace SkinPalettes
{
	namespace
	{
		bool SupportsMaterial(std::uintptr_t base)
		{
			constexpr MaterialSignature signature{
				.calculation = 0x27abf97c8d75b0feull,
				.colour = 0x505f709a0ea44410ull,
				.redirect = 0xb97cdaba712f99e3ull
			};

#ifdef SRO_INSTALL_DIAGNOSTICS
			// Inspect all native intervals even if the relocation fails.
			const bool surroundingCode = CheckRenderRanges("lightingMaterial", base, {
				{ 0x12F2020, 0x4E0, 0xc3737d8530c0979aull },
				{ 0x12F2506, 0x22D, 0xe3da29ba18458c06ull },
				{ 0x12F2753, 0x3F8, 0x5daca36c4ed3e586ull }
			});
			const bool signatureMatched = signature.Matches(base);
			ReportCodeSite("lightingMaterialRelocation", base + 0x12F2500, 6, signatureMatched);
			return surroundingCode && signatureMatched;
#else
			return MatchesRenderCode(base + 0x12F2020, 0x4E0, 0xc3737d8530c0979aull) &&
				signature.Matches(base) &&
				MatchesRenderCode(base + 0x12F2506, 0x22D, 0xe3da29ba18458c06ull) &&
				MatchesRenderCode(base + 0x12F2753, 0x3F8, 0x5daca36c4ed3e586ull);
#endif
		}
	}

	MaterialPaths LightingHooks::Supported(std::uintptr_t base)
	{
		// Include the padding consumed by the vertex-only tail jump.
		return {
			.lighting = SupportsMaterial(base),
			.utility = CheckRenderRanges("utilityMaterial", base, { { 0x130E890, 0x3C7, 0x9a9d1db351f1772eull } })
		};
	}

	void LightingHooks::BeginDraw(ID3D11DeviceContext* context, MaterialPaths requested, LightingUpload upload)
	{
		auto* material = requested.lighting ? context : nullptr;
		auto* utility = requested.utility ? context : nullptr;
		materialVS_.BeginDraw(material, upload);
		materialPS_.BeginDraw(material, upload);
		utilityMaterialVS_.BeginDraw(utility, upload);
	}

	LightingStats LightingHooks::FinishDraw()
	{
		LightingStats total;
		materialVS_.FinishDraw(total);
		materialPS_.FinishDraw(total);
		utilityMaterialVS_.FinishDraw(total);
		return total;
	}

	template <auto Stream>
	HRESULT STDMETHODCALLTYPE LightingHooks::MapConstant(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub,
		D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* output)
	{
		if (auto* active = Current()) {
			auto& stream = active->*Stream;
			return stream.buffer.Map(context, resource, sub, type, flags, output, stream.stats);
		}
		return context->Map(resource, sub, type, flags, output);
	}

	template <auto Stream>
	void STDMETHODCALLTYPE LightingHooks::UnmapConstant(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub)
	{
		if (auto* active = Current()) {
			auto& stream = active->*Stream;
			stream.buffer.Unmap(context, resource, sub, stream.stats);
		} else {
			context->Unmap(resource, sub);
		}
	}

	template <auto Stream>
	ID3D11Buffer* LightingHooks::TakeConstant(ID3D11DeviceContext* context, ID3D11Buffer* original)
	{
		if (auto* active = Current()) {
			auto& stream = active->*Stream;
			return stream.buffer.Take(context, original, stream.stats);
		}
		return original;
	}

	template <auto Stream>
	void STDMETHODCALLTYPE LightingHooks::BindVertex(ID3D11DeviceContext* context, UINT slot, UINT count, ID3D11Buffer* const* buffers)
	{
		if (slot != materialSlot || count != 1 || !buffers) {
			TakeConstant<Stream>(context, nullptr);
			return context->VSSetConstantBuffers(slot, count, buffers);
		}
		auto* selected = TakeConstant<Stream>(context, *buffers);
		context->VSSetConstantBuffers(materialSlot, 1, &selected);
	}

	template <auto Stream>
	void STDMETHODCALLTYPE LightingHooks::BindPixel(ID3D11DeviceContext* context, UINT slot, UINT count, ID3D11Buffer* const* buffers)
	{
		if (slot != materialSlot || count != 1 || !buffers) {
			TakeConstant<Stream>(context, nullptr);
			return context->PSSetConstantBuffers(slot, count, buffers);
		}
		auto* selected = TakeConstant<Stream>(context, *buffers);
		context->PSSetConstantBuffers(materialSlot, 1, &selected);
	}

	// In the verified shader bodies the six-byte Map and Unmap sequences
	// include the vtable load. Each final bind uses exactly one buffer.
	void LightingHooks::Install(SKSE::Trampoline& trampoline, std::uintptr_t base, MaterialPaths supported)
	{
		if (supported.lighting) {
			constexpr auto vs = &LightingHooks::materialVS_;
			constexpr auto ps = &LightingHooks::materialPS_;
			trampoline.write_call<6>(base + 0x12F2081, MapConstant<vs>);
			trampoline.write_call<6>(base + 0x12F20BF, MapConstant<ps>);
			trampoline.write_call<6>(base + 0x12F2AD4, UnmapConstant<vs>);
			trampoline.write_call<6>(base + 0x12F2AED, UnmapConstant<ps>);
			trampoline.write_call<6>(base + 0x12F2B06, BindVertex<vs>);
			// Tail jump following the epilogue, retaining its REX.W prefix.
			trampoline.write_branch<6>(base + 0x12F2B45, BindPixel<ps>);
		}

		if (!supported.utility) {
			return;
		}

		// BSUtilityShader has separate exits with and without a PS.
		// The second vertex bind is a tail jump with two bytes of INT3 padding.
		constexpr auto utilityVS = &LightingHooks::utilityMaterialVS_;
		trampoline.write_call<6>(base + 0x130E8EB, MapConstant<utilityVS>);
		trampoline.write_call<6>(base + 0x130EBC7, UnmapConstant<utilityVS>);
		trampoline.write_call<6>(base + 0x130EC2F, UnmapConstant<utilityVS>);
		trampoline.write_call<6>(base + 0x130EBF7, BindVertex<utilityVS>);
		trampoline.write_branch<6>(base + 0x130EC51, BindVertex<utilityVS>);
	}
}
