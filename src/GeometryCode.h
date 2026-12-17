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
	// SCO 1.0.1 replaces the upload caller but retains the native allocator.
	// Only recognize the observed instruction layout, trampoline and handler.
	struct GeometrySignature
	{
		std::uint64_t handler;

		[[nodiscard]] bool Matches(std::uintptr_t start, std::uintptr_t module) const
		{
			const auto* code = reinterpret_cast<const unsigned char*>(start);
			constexpr unsigned char prefix[]{ 0x48, 0x85, 0xC0, 0x74, 0x50, 0x49, 0x8B,
				0xCD, 0x48, 0x8D, 0x54, 0x24, 0x54, 0xE8 };
			if (!module || std::memcmp(code, prefix, sizeof(prefix)) != 0 ||
				code[18] != 0xEB || code[19] != 0x41 ||
				!std::all_of(code + 20, code + 0x55, [](auto b) { return b == 0x90; })) {
				return false;
			}

			std::int32_t displacement{};
			std::memcpy(&displacement, code + sizeof(prefix), sizeof(displacement));
			const auto stub = reinterpret_cast<const void*>(start + 18 + displacement);
			constexpr unsigned char indirect[]{ 0xFF, 0x25, 0, 0, 0, 0 };
			std::array<unsigned char, sizeof(indirect) + sizeof(std::uintptr_t)> jump{};
			if (!ReadProcessMemory(GetCurrentProcess(), stub, jump.data(), jump.size(), nullptr) ||
				std::memcmp(jump.data(), indirect, sizeof(indirect)) != 0) {
				return false;
			}

			std::uintptr_t target{};
			std::memcpy(&target, jump.data() + sizeof(indirect), sizeof(target));
			std::array<unsigned char, 64> body{};
			const bool targetMatches = target == module + 0xC320;
			const bool read = targetMatches && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(target),
				body.data(), body.size(), nullptr) != FALSE;
			const auto hash = read ? HashRenderCode(reinterpret_cast<std::uintptr_t>(body.data()), body.size()) : 0;
#ifdef SRO_INSTALL_DIAGNOSTICS
			ReportRedirectCheck("geometryUploadSCO", start + sizeof(prefix) - 1, target,
				body.size(), handler, hash, read, targetMatches);
#endif
			return read && hash == handler;
		}
	};
}
