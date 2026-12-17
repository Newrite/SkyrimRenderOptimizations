#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace SkinPalettes
{
	inline constexpr std::uintptr_t paletteSetter = 0x131F630;
	inline constexpr std::size_t paletteSetterBytes = 0x17B;
	inline constexpr std::uint64_t paletteSetterStockHash = 0x17ee202aa4c5e8ddull;

	// Validate the full setter, allowing only the two known rel32 operands to
	// point at a previously verified implementation of the buffer allocator.
	bool MatchesBoneLimitSetter(std::span<const std::uint8_t, paletteSetterBytes> code);
	bool MatchesBoneRingLifecycle(std::uintptr_t gameBase);
	bool SupportsBoneLimitExtender(std::uintptr_t gameBase);

}
