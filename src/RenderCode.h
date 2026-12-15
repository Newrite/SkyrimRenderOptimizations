#pragma once

#include <cstddef>
#include <cstdint>

namespace SkinPalettes
{
	// Hash only the fixed instruction ranges of the version-checked executable.
	inline bool MatchesRenderCode(std::uintptr_t address, std::size_t length, std::uint64_t expected)
	{
		const auto* code = reinterpret_cast<const std::uint8_t*>(address);
		std::uint64_t hash = 14695981039346656037ull;
		for (std::size_t i = 0; i < length; ++i) {
			hash = (hash ^ code[i]) * 1099511628211ull;
		}
		return hash == expected;
	}

	// Skyrim SE 1.5.97 render group loop. Other mods may redirect
	// RenderPassImmediately. Its relative target is the only mutable field
	// and is outside the two MOV instructions replaced by the trampoline.
	inline bool MatchesPassLoop(std::uintptr_t start)
	{
		return MatchesRenderCode(start, 15, 0xf1439127fd74e4c8ull) &&
			MatchesRenderCode(start + 19, 9, 0x49180616058b7b20ull);
	}
}
