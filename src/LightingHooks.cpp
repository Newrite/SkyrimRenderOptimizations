#include "LightingHooks.h"
#include "RenderCode.h"

#include <SKSE/Trampoline.h>
#include <algorithm>

namespace SkinPalettes
{
	namespace
	{
		bool SupportsMaterial(std::uintptr_t base)
		{
			// Shader fixes in this setup replace one calculation with an
			// indirect jump and move a 32-byte colour update out of this body.
			// Accept only the observed instruction forms or the stock bytes.
			const auto* code = reinterpret_cast<const unsigned char*>(base);
			const auto* colour = code + 0x12F2733;
			const bool moved = std::all_of(colour, colour + 32, [](unsigned char b) { return b == 0x90; });
			const bool alternate = code[0x12F2500] == 0xFF && code[0x12F2501] == 0x25;
			return MatchesRenderCode(base + 0x12F2020, 0x4E0, 0xc3737d8530c0979aull) &&
				(alternate || MatchesRenderCode(base + 0x12F2500, 6, 0x27abf97c8d75b0feull)) &&
				MatchesRenderCode(base + 0x12F2506, 0x22D, 0xe3da29ba18458c06ull) &&
				(moved || MatchesRenderCode(base + 0x12F2733, 32, 0x505f709a0ea44410ull)) &&
				MatchesRenderCode(base + 0x12F2753, 0x3F8, 0x5daca36c4ed3e586ull);
		}

		bool SupportsLightingGeometry(std::uintptr_t base)
		{
			// Keep the direct call at 0x12F30D3 intact, including Faster Lighting's
			// destination. Two inline shader calculations can be redirected
			// by engine fixes. Check all surrounding bytes and the entire
			// Map/Unmap/binding protocol independent of these three targets.
			const auto* code = reinterpret_cast<const unsigned char*>(base);
			const bool alternate = code[0x12F3127] == 0xFF && code[0x12F3128] == 0x25;
			return MatchesRenderCode(base + 0x12F2BB0, 0x524, 0x882808b81a019cefull) &&
				MatchesRenderCode(base + 0x12F30D8, 0x4F, 0x516da49ec17b35b8ull) &&
				(alternate || MatchesRenderCode(base + 0x12F3127, 6, 0x86e689873d5cd6a5ull)) &&
				MatchesRenderCode(base + 0x12F312D, 0x630, 0x957fd86a0b5ff2b5ull) &&
				(code[0x12F375D] == 0xE9 || MatchesRenderCode(base + 0x12F375D, 5, 0x2bd47d7d3341dd38ull)) &&
				MatchesRenderCode(base + 0x12F3762, 0xB4, 0x999ce00f5525672full);
		}
	}

	LightingHooks::Path LightingHooks::Supported(std::uintptr_t base)
	{
		if (!SupportsMaterial(base)) {
			return Path::Native;
		}
		if (!SupportsLightingGeometry(base)) {
			return Path::Material;
		}
		// Include the padding consumed by the vertex-only tail jump.
		if (!MatchesRenderCode(base + 0x130E890, 0x3C7, 0x9a9d1db351f1772eull) ||
			!MatchesRenderCode(base + 0x130EC70, 0xCE6, 0xb538736757aac57cull)) {
			return Path::Geometry;
		}
		return Path::Utility;
	}

	void LightingHooks::BeginDraw(ID3D11DeviceContext* context, Path requested, LightingUpload upload)
	{
		stats_ = {};
		if (blocked_) {
			context = nullptr;
		}
		auto* material = requested == Path::Native ? nullptr : context;
		auto* geometry = requested >= Path::Geometry ? context : nullptr;
		auto* utility = requested >= Path::Utility ? context : nullptr;
		materialVS_.BeginDraw(material, upload);
		materialPS_.BeginDraw(material, upload);
		geometryVS_.BeginDraw(geometry, upload);
		geometryPS_.BeginDraw(geometry, upload);
		utilityMaterialVS_.BeginDraw(utility, upload);
		utilityGeometryPS_.BeginDraw(utility, upload);
	}

	LightingStats LightingHooks::FinishDraw()
	{
		if (FAILED(stats_.uploadError) || stats_.writes != stats_.binds) {
			blocked_ = true;
		}
		return stats_;
	}

	template <auto Stream>
	HRESULT STDMETHODCALLTYPE LightingHooks::MapConstant(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub,
		D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* output)
	{
		if (auto* active = Current()) {
			auto& buffer = active->*Stream;
			return buffer.Map(context, resource, sub, type, flags, output, active->stats_);
		}
		return context->Map(resource, sub, type, flags, output);
	}

	template <auto Stream>
	void STDMETHODCALLTYPE LightingHooks::UnmapConstant(ID3D11DeviceContext* context, ID3D11Resource* resource, UINT sub)
	{
		if (auto* active = Current()) {
			auto& buffer = active->*Stream;
			buffer.Unmap(context, resource, sub, active->stats_);
		} else {
			context->Unmap(resource, sub);
		}
	}

	template <auto Stream>
	ID3D11Buffer* LightingHooks::TakeConstant(ID3D11DeviceContext* context, ID3D11Buffer* original)
	{
		if (auto* active = Current()) {
			auto& buffer = active->*Stream;
			return buffer.Take(context, original, active->stats_);
		}
		return original;
	}

	template <auto Stream, UINT Slot>
	void STDMETHODCALLTYPE LightingHooks::BindVertex(ID3D11DeviceContext* context, UINT, UINT, ID3D11Buffer* const* buffers)
	{
		auto* selected = TakeConstant<Stream>(context, *buffers);
		context->VSSetConstantBuffers(Slot, 1, &selected);
	}

	template <auto Stream, UINT Slot>
	void STDMETHODCALLTYPE LightingHooks::BindPixel(ID3D11DeviceContext* context, UINT, UINT, ID3D11Buffer* const* buffers)
	{
		auto* selected = TakeConstant<Stream>(context, *buffers);
		context->PSSetConstantBuffers(Slot, 1, &selected);
	}

	// In the verified shader bodies the six-byte Map and Unmap sequences
	// include the vtable load. Each final bind uses exactly one buffer.
	void LightingHooks::Install(SKSE::Trampoline& trampoline, std::uintptr_t base, Path supported)
	{
		if (supported == Path::Native) {
			return;
		}

		constexpr auto vs = &LightingHooks::materialVS_;
		constexpr auto ps = &LightingHooks::materialPS_;
		trampoline.write_call<6>(base + 0x12F2081, MapConstant<vs>);
		trampoline.write_call<6>(base + 0x12F20BF, MapConstant<ps>);
		trampoline.write_call<6>(base + 0x12F2AD4, UnmapConstant<vs>);
		trampoline.write_call<6>(base + 0x12F2AED, UnmapConstant<ps>);
		trampoline.write_call<6>(base + 0x12F2B06, BindVertex<vs, 1>);
		// Tail jump following the epilogue, retaining its REX.W prefix.
		trampoline.write_branch<6>(base + 0x12F2B45, BindPixel<ps, 1>);
		if (supported < Path::Geometry) {
			return;
		}

		constexpr auto vsGeometry = &LightingHooks::geometryVS_;
		constexpr auto psGeometry = &LightingHooks::geometryPS_;
		trampoline.write_call<6>(base + 0x12F2C65, MapConstant<vsGeometry>);
		trampoline.write_call<6>(base + 0x12F2CA3, MapConstant<psGeometry>);
		trampoline.write_call<6>(base + 0x12F37B6, UnmapConstant<vsGeometry>);
		trampoline.write_call<6>(base + 0x12F37CE, UnmapConstant<psGeometry>);
		// The replaced LEA normally populates EDX with slot 2.
		trampoline.write_call<6>(base + 0x12F37E9, BindVertex<vsGeometry, 2>);
		trampoline.write_call<6>(base + 0x12F3802, BindPixel<psGeometry, 2>);
		if (supported < Path::Utility) {
			return;
		}

		// BSUtilityShader has separate exits with and without a PS.
		// The second vertex bind is a tail jump with two bytes of INT3 padding.
		constexpr auto utilityVS = &LightingHooks::utilityMaterialVS_;
		trampoline.write_call<6>(base + 0x130E8EB, MapConstant<utilityVS>);
		trampoline.write_call<6>(base + 0x130EBC7, UnmapConstant<utilityVS>);
		trampoline.write_call<6>(base + 0x130EC2F, UnmapConstant<utilityVS>);
		trampoline.write_call<6>(base + 0x130EBF7, BindVertex<utilityVS, 1>);
		trampoline.write_branch<6>(base + 0x130EC51, BindVertex<utilityVS, 1>);

		constexpr auto utilityPS = &LightingHooks::utilityGeometryPS_;
		trampoline.write_call<6>(base + 0x130ED23, MapConstant<utilityPS>);
		trampoline.write_call<6>(base + 0x130F8D0, UnmapConstant<utilityPS>);
		trampoline.write_call<6>(base + 0x130F905, BindPixel<utilityPS, 2>);
	}
}
