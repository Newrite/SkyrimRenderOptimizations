#include <SKSE/SKSE.h>
#include "BoneLimitExtender.h"
#include "RenderCode.h"
#include <Windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>
#include <vector>

namespace SkinPalettes
{
	namespace
	{
		constexpr std::array<std::size_t, 2> callOffsets{ 0xA8, 0x111 };
		constexpr std::uintptr_t allocator = 0xD6FFD0;
		constexpr std::uintptr_t extAllocator = 0x1D810;

		template <class T>
		bool Read(std::uintptr_t address, T& result)
		{
			return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
				&result, sizeof(result), nullptr) != FALSE;
		}

		bool MatchesInstalledBuild(HMODULE module)
		{
			// MO2 archive 1.0.0.3. The generic version resource still says
			// 1.0.0.0, so require the digest of the installed binary.
			constexpr std::array<std::uint8_t, 32> expected{
				0x2F, 0xCD, 0x54, 0x7F, 0xE9, 0x51, 0xFC, 0x92, 0x1B, 0xF1, 0x44, 0xEB, 0x20, 0x9A, 0x18, 0xBA,
				0x32, 0x19, 0x49, 0x1D, 0x4F, 0x30, 0xC7, 0x19, 0x5C, 0xB3, 0xA6, 0xE6, 0x29, 0x4C, 0x54, 0x95
			};
			std::array<wchar_t, 32768> path{};
			const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
			if (!length || length >= path.size()) {
				return false;
			}
			const auto file = CreateFileW(path.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
				nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file == INVALID_HANDLE_VALUE) {
				return false;
			}
			const auto closeFile = SKSE::stl::scope_exit([file] { CloseHandle(file); });
			LARGE_INTEGER size{};
			if (!GetFileSizeEx(file, &size) || size.QuadPart != 608256) {
				return false;
			}
			const auto mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
			if (!mapping) {
				return false;
			}
			const auto closeMapping = SKSE::stl::scope_exit([mapping] { CloseHandle(mapping); });
			const auto* view = static_cast<const std::uint8_t*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
			if (!view) {
				return false;
			}
			const auto unmap = SKSE::stl::scope_exit([view] { UnmapViewOfFile(view); });
			BCRYPT_ALG_HANDLE algorithm{};
			if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
				return false;
			}
			const auto closeAlgorithm = SKSE::stl::scope_exit([algorithm] { BCryptCloseAlgorithmProvider(algorithm, 0); });
			ULONG objectSize{};
			ULONG written{};
			if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<std::uint8_t*>(&objectSize),
				sizeof(objectSize), &written, 0) < 0 || written != sizeof(objectSize) || !objectSize) {
				return false;
			}
			std::vector<std::uint8_t> object(objectSize);
			BCRYPT_HASH_HANDLE state{};
			if (BCryptCreateHash(algorithm, &state, object.data(), objectSize, nullptr, 0, 0) < 0) {
				return false;
			}
			const auto destroyHash = SKSE::stl::scope_exit([state] { BCryptDestroyHash(state); });
			std::array<std::uint8_t, expected.size()> hash{};
			return BCryptHashData(state, const_cast<std::uint8_t*>(view), static_cast<ULONG>(size.QuadPart), 0) >= 0 &&
				BCryptFinishHash(state, hash.data(), static_cast<ULONG>(hash.size()), 0) >= 0 && hash == expected;
		}
	}

	bool MatchesBoneLimitSetter(std::span<const std::uint8_t, paletteSetterBytes> code)
	{
		std::array<std::uint8_t, paletteSetterBytes> normalized{};
		std::copy(code.begin(), code.end(), normalized.begin());
		for (const auto offset : callOffsets) {
			if (code[offset] != 0xE8) {
				return false;
			}
			const auto displacement = static_cast<std::int32_t>(static_cast<std::intptr_t>(allocator) -
				static_cast<std::intptr_t>(paletteSetter + offset + 5));
			std::memcpy(normalized.data() + offset + 1, &displacement, sizeof(displacement));
		}
		return MatchesRenderCode(reinterpret_cast<std::uintptr_t>(normalized.data()), normalized.size(), paletteSetterStockHash);
	}

	bool MatchesBoneRingLifecycle(std::uintptr_t gameBase)
	{
		return CheckRenderRanges("boneLimitRingLifecycle", gameBase, {
			{ 0xD720D0, 0x61, 0xe8505f11ac72bd34ull },
			{ 0xD726A0, 0x33, 0x4c4271fbc19e1436ull },
			{ 0xD72879, 5, 0x3f35e20febebb2a3ull },
			{ 0xD69229, 5, 0xf690ae17b4abab19ull }
		});
	}

	bool SupportsBoneLimitExtender(std::uintptr_t gameBase)
	{
		const auto module = GetModuleHandleW(L"skyrimbonelimitfix.dll");
		if (!module) {
			return false;
		}
		const auto moduleBase = reinterpret_cast<std::uintptr_t>(module);
		std::array<std::uint8_t, paletteSetterBytes> setter{};
		std::array<std::uint8_t, 510> handler{};
		const bool codeMatches = Read(gameBase + paletteSetter, setter) && MatchesBoneLimitSetter(setter) &&
			Read(moduleBase + extAllocator, handler) &&
			MatchesRenderCode(reinterpret_cast<std::uintptr_t>(handler.data()), handler.size(), 0xb74ea64f7a1f6044ull);
		if (!codeMatches || !MatchesInstalledBuild(module)) {
			SKSE::log::info("Bone Limit Extender palette path skipped, unverified executable or DLL");
			return false;
		}

		// The stock renderer creates four 3840-byte slots before Main::Draw
		// and releases them on shutdown. The recognized extender only grows
		// these buffers. Check the original lifetime sites as well as the
		// extender, so no compact upload relies on a raw COM descriptor read.
		if (!MatchesBoneRingLifecycle(gameBase)) {
			SKSE::log::info("Bone Limit Extender palette path skipped, unverified native ring lifecycle");
			return false;
		}

		for (const auto offset : callOffsets) {
			std::int32_t displacement{};
			std::memcpy(&displacement, setter.data() + offset + 1, sizeof(displacement));
			const auto stub = gameBase + paletteSetter + offset + 5 + displacement;
			std::array<std::uint8_t, 6 + sizeof(std::uintptr_t)> jump{};
			constexpr std::uint8_t opcode[]{ 0xFF, 0x25, 0, 0, 0, 0 };
			std::uintptr_t target{};
			if (!Read(stub, jump) || std::memcmp(jump.data(), opcode, sizeof(opcode))) {
				SKSE::log::info("Bone Limit Extender palette path skipped, unverified trampoline at setter +0x{:X}", offset);
				return false;
			}
			std::memcpy(&target, jump.data() + sizeof(opcode), sizeof(target));
			if (target != moduleBase + extAllocator) {
				SKSE::log::info("Bone Limit Extender palette path skipped, unverified target at setter +0x{:X}", offset);
				return false;
			}
		}

		// All relocated globals read by the allocator, including the slot
		// for its separate constant buffer and the device for resizes.
		constexpr std::array<std::pair<std::uintptr_t, std::uintptr_t>, 6> bindings{{
			{ 0x90DA8, 0x3027E90 }, { 0x90DB0, 0x3027A08 }, { 0x90DB8, 0x3027A00 },
			{ 0x90DC0, 0x302AC58 }, { 0x90DC8, 0x3027EA0 }, { 0x90DD0, 0x3025F08 }
		}};
		for (const auto& [slot, gameRva] : bindings) {
			std::uintptr_t live{};
			if (!Read(moduleBase + slot, live) || live != gameBase + gameRva) {
				SKSE::log::info("Bone Limit Extender palette path skipped, unverified allocator global at DLL RVA 0x{:X}", slot);
				return false;
			}
		}
		SKSE::log::info("Bone Limit Extender palette path verified for stock-sized palettes");
		return true;
	}
}
