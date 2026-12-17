#pragma once

#include <cstddef>

namespace SkinPalettes
{
	inline constexpr std::size_t continuationBytes = 64;
	inline constexpr std::size_t geometryBytes = 96;
	inline constexpr std::size_t passBytes = 64;
	// Maximum with diagnostics enabled, including material hooks in
	// BSLightingShader (6 sites) and BSUtilityShader (5 sites).
	inline constexpr std::size_t lightingSites = 6 + 5;
	inline constexpr std::size_t trampolineBytes =
		7 * 14 + (5 + lightingSites) * 8 + continuationBytes + geometryBytes + passBytes;

	void Install(bool npcRenderProbe);
}
