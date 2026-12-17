#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace SkinPalettes
{
	// Hash only the fixed instruction ranges of the version-checked executable.
	inline std::uint64_t HashRenderCode(std::uintptr_t address, std::size_t length)
	{
		const auto* code = reinterpret_cast<const std::uint8_t*>(address);
		std::uint64_t hash = 14695981039346656037ull;
		for (std::size_t i = 0; i < length; ++i) {
			hash = (hash ^ code[i]) * 1099511628211ull;
		}
		return hash;
	}

	inline bool MatchesRenderCode(std::uintptr_t address, std::size_t length, std::uint64_t expected)
	{
		return HashRenderCode(address, length) == expected;
	}

	struct RenderCodeRange
	{
		std::uintptr_t rva;
		std::size_t length;
		std::uint64_t expected;
	};

#ifdef SRO_INSTALL_DIAGNOSTICS
	bool CheckRenderRanges(const char* path, std::uintptr_t base, std::initializer_list<RenderCodeRange> ranges);
#else
	inline bool CheckRenderRanges(const char*, std::uintptr_t base, std::initializer_list<RenderCodeRange> ranges)
	{
		for (const auto& range : ranges) {
			if (!MatchesRenderCode(base + range.rva, range.length, range.expected)) {
				return false;
			}
		}
		return true;
	}
#endif

	// Skyrim SE 1.5.97 render group loop. Other mods may redirect
	// RenderPassImmediately. Its relative target is the only mutable field
	// and is outside the two MOV instructions replaced by the trampoline.
	inline bool MatchesPassLoop(std::uintptr_t start)
	{
		return CheckRenderRanges("passHints", start, {
			{ 0, 15, 0xf1439127fd74e4c8ull }, { 19, 9, 0x49180616058b7b20ull }
		});
	}
}
