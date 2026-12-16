#include "RenderPlan.h"
#include "MaterialCode.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace
{
	using namespace SkinPalettes;

	bool CheckMaterialCode()
	{
		// Signatures of synthetic 0,1,...,N byte sequences, not game code.
		constexpr MaterialSignature signature{
			.calculation = 0xa54ac5bf0ea60ddeull,
			.colour = 0xe6cb594c1a148ac5ull,
			.redirect = 0xf1d584d007391e41ull
		};
		std::array<unsigned char, 0x300> code{};
		std::array<unsigned char, 52 + 3 * sizeof(std::uintptr_t)> redirect{};
		constexpr auto fill = [](auto* out, unsigned count) {
			for (unsigned i = 0; i < count; ++i) {
				out[i] = static_cast<unsigned char>(i);
			}
		};

		const auto base = reinterpret_cast<std::uintptr_t>(code.data()) - 0x12F2500;
		auto* colour = code.data() + 0x233;
		fill(code.data(), 6);
		fill(colour, 32);
		if (!signature.Matches(base)) {
			return false;
		}
		std::memset(colour, 0x90, 32);
		if (signature.Matches(base)) {
			return false;
		}

		// FF25 with zero displacement reads the target right after the jump.
		std::memset(code.data(), 0, 6);
		code[0] = 0xFF;
		code[1] = 0x25;
		if (signature.Matches(base)) {
			return false;  // null target
		}
		const auto target = redirect.data();
		std::memcpy(code.data() + 6, &target, sizeof(target));
		fill(redirect.data(), 52);
		const std::array operands{ base + 0x185E0F0, base + 0x12F2508, base + 0x12F25D6 };
		std::memcpy(redirect.data() + 52, operands.data(), sizeof(operands));
		if (!signature.Matches(base)) {
			return false;
		}
		for (auto& byte : redirect) {
			byte ^= 0x80;
			if (signature.Matches(base)) {
				return false;
			}
			byte ^= 0x80;
		}

		colour[31] = 0;
		if (signature.Matches(base)) {
			return false;
		}
		fill(colour, 32);
		return !signature.Matches(base);
	}

	bool CheckCoexistence()
	{
		constexpr HookSites stock{
			.draw = true, .palette = true, .pose = true, .allocator = true,
			.mesh = true, .lookup = true, .materials = { true, true }, .passLoop = true
		};

		const auto full = PlanHooks(stock, ShaderOwner::Local);
		if (!full.palettes || !full.pose || !full.mesh || !full.lookup ||
			!full.materials.lighting || !full.materials.utility || !full.passLoop) {
			return false;
		}

		// SCO installs the mesh rewrite and transform multiply at load.
		// Its shader listener may run either side of ours at DataLoaded.
		auto shared = stock;
		shared.allocator = false;
		shared.pose = false;
		for (bool lookupIsStock : { true, false }) {
			shared.lookup = lookupIsStock;
			const auto plan = PlanHooks(shared, ShaderOwner::SkyrimCPUOptimizations);
			if (!plan.palettes || plan.pose || plan.mesh || plan.lookup ||
				!plan.materials.lighting || !plan.materials.utility || !plan.passLoop) {
				return false;
			}
		}

		auto oneChanged = stock;
		oneChanged.lookup = false;
		oneChanged.materials.lighting = false;
		const auto partial = PlanHooks(oneChanged, ShaderOwner::Local);
		if (!partial.mesh || partial.lookup || partial.materials.lighting ||
			!partial.materials.utility || !partial.passLoop) {
			return false;
		}

		oneChanged = stock;
		oneChanged.palette = false;
		const auto noPalette = PlanHooks(oneChanged, ShaderOwner::Local);
		if (noPalette.palettes || noPalette.pose || !noPalette.mesh || !noPalette.lookup) {
			return false;
		}

		oneChanged = stock;
		oneChanged.draw = false;
		if (PlanHooks(oneChanged, ShaderOwner::Local).Any()) {
			return false;
		}

		HookSites single{ .draw = true };
		if (PlanHooks(single, ShaderOwner::Local).Any()) {
			return false;
		}
		single.materials.lighting = true;
		const auto lighting = PlanHooks(single, ShaderOwner::Local);
		if (!lighting.Any() || !lighting.materials.lighting || lighting.materials.utility) {
			return false;
		}

		single.materials = {};
		single.allocator = true;
		const auto pool = PlanHooks(single, ShaderOwner::Local);
#ifdef SRO_DIAGNOSTICS
		return pool.Any() && pool.allocator && !pool.mesh;
#else
		return !pool.Any() && !pool.allocator && !pool.mesh;
#endif
	}
}

bool ExerciseShaderSlots();

int main()
{
	if (!ExerciseShaderSlots()) {
		std::fputs("Technique slot test failed\n", stderr);
		return 1;
	}
	std::puts("Shader replacement, removal, collision and resize passed");

	if (!CheckMaterialCode()) {
		std::fputs("Material signature or relocation policy failed\n", stderr);
		return 1;
	}
	if (!CheckCoexistence()) {
		std::fputs("Shared hooks or independent renderer paths selected incorrectly\n", stderr);
		return 1;
	}
	std::puts("Independent render paths and both shader listener orders passed");
}
