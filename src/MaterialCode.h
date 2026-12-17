#pragma once

#include "RenderCode.h"
#ifdef SRO_INSTALL_DIAGNOSTICS
#	include "InstallDiagnostics.h"
#endif

#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstring>

namespace SkinPalettes
{
	struct MaterialSignature
	{
		std::uint64_t calculation;
		std::uint64_t colour;
		std::uint64_t redirect;

		[[nodiscard]] bool Matches(std::uintptr_t base) const
		{
			const auto* update = reinterpret_cast<const unsigned char*>(base + 0x12F2733);
			const bool moved = std::all_of(update, update + 32, [](unsigned char b) { return b == 0x90; });
			// Only the stock pair and the complete relocation have been
			// verified. A mixture of the two is an unknown shader body.
			if (moved) {
				return MatchesRedirect(base);
			}
			return CheckRenderRanges("lightingMaterialStock", base, {
				{ 0x12F2500, 6, calculation }, { 0x12F2733, 32, colour }
			});
		}

	private:
		// The observed material fix redirects one calculation. Check its
		// complete instruction sequence and all three relocated operands.
		// Both pointers are external to Skyrim's checked code range.
		bool MatchesRedirect(std::uintptr_t base) const
		{
			const auto jump = base + 0x12F2500;
			const auto* bytes = reinterpret_cast<const unsigned char*>(jump);
			if (bytes[0] != 0xFF || bytes[1] != 0x25) {
				return false;
			}

			std::int32_t displacement{};
			std::memcpy(&displacement, bytes + 2, sizeof(displacement));
			const auto targetSlot = reinterpret_cast<const void*>(jump + 6 + displacement);
			const void* target{};
			if (!ReadProcessMemory(GetCurrentProcess(), targetSlot, &target, sizeof(target), nullptr)) {
				return false;
			}

			constexpr std::size_t instructions = 52;
			const std::array expected{ base + 0x185E0F0, base + 0x12F2508, base + 0x12F25D6 };
			std::array<std::byte, instructions + sizeof(expected)> fix{};
			const bool read = ReadProcessMemory(GetCurrentProcess(), target, fix.data(), fix.size(), nullptr) != FALSE;
			const auto hash = read ? HashRenderCode(reinterpret_cast<std::uintptr_t>(fix.data()), instructions) : 0;
			const bool operands = read && std::memcmp(fix.data() + instructions, expected.data(), sizeof(expected)) == 0;
#ifdef SRO_INSTALL_DIAGNOSTICS
			ReportRedirectCheck("lightingMaterialRelocation", jump, reinterpret_cast<std::uintptr_t>(target),
				instructions, redirect, hash, read, operands);
#endif
			return read && hash == redirect && operands;
		}
	};
}
