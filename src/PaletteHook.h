#pragma once

#include <cstddef>

namespace SkinPalettes
{
	inline constexpr std::size_t continuationBytes = 64;
	inline constexpr std::size_t geometryBytes = 96;
	inline constexpr std::size_t passBytes = 64;
	inline constexpr std::size_t trampolineBytes = 7 * 14 + 25 * 8 + continuationBytes + geometryBytes + passBytes;

	void Install();
}
