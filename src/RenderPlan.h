#pragma once

namespace SkinPalettes
{
	struct MaterialPaths
	{
		bool lighting{};
		bool utility{};
	};

	// Results of preflight on the running executable, before any SRO writes.
	struct HookSites
	{
		bool draw{};
		bool palette{};
		bool pose{};
		bool allocator{};
		bool mesh{};
		bool lookup{};
		MaterialPaths materials;
		bool passLoop{};
	};

	enum class ShaderOwner { Local, SkyrimCPUOptimizations };

	struct RenderPlan
	{
		bool palettes{};
		bool pose{};
		bool allocator{};
		bool mesh{};
		bool lookup{};
		MaterialPaths materials;
		bool passLoop{};

		[[nodiscard]] constexpr bool Any() const
		{
			return palettes || allocator || mesh || lookup || materials.lighting || materials.utility || passLoop;
		}
	};

	// Main::Draw supplies the lifetime for every cache. The pose replacement
	// runs inside palette submission. Mesh reuse requires the original ring
	// allocator. The other sites have no dependency on either of those paths.
	[[nodiscard]] constexpr RenderPlan PlanHooks(const HookSites& sites, ShaderOwner shaderOwner)
	{
		if (!sites.draw) {
			return {};
		}

		return {
			.palettes = sites.palette,
			.pose = sites.palette && sites.pose,
#ifdef SRO_DIAGNOSTICS
			.allocator = sites.allocator,
#endif
			.mesh = sites.allocator && sites.mesh,
			// SCO scans all SetShader callers at DataLoaded. Reserve the calls
			// even if our listener runs first and they still contain stock bytes.
			.lookup = sites.lookup && shaderOwner == ShaderOwner::Local,
			.materials = sites.materials,
			.passLoop = sites.passLoop
		};
	}
}
