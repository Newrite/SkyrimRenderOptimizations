#include "RenderPlan.h"

#include <cstdio>
#include <initializer_list>

namespace
{
	using namespace SkinPalettes;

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
		return !PlanHooks(oneChanged, ShaderOwner::Local).Any();
	}
}

int main()
{
	if (!CheckCoexistence()) {
		std::fputs("Shared hooks or independent renderer paths selected incorrectly\n", stderr);
		return 1;
	}
	std::puts("Independent render paths and both shader listener orders passed");
}
