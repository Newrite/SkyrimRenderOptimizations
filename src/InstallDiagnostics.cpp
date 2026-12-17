#include "InstallDiagnostics.h"
#include "RenderCode.h"

#include <SKSE/SKSE.h>
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

namespace SkinPalettes
{
	namespace
	{
		// SKSE calls DataLoaded before installation. Use a thread-local view so
		// diagnostic calls from another thread cannot see a view being unmapped.
		thread_local std::uintptr_t imageBase{};
		thread_local std::uintptr_t referenceBase{};
		constexpr const char* stage = "SRO preflight stage=DataLoaded";

		template <class T>
		bool Read(std::uintptr_t address, T& result)
		{
			return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
				&result, sizeof(result), nullptr) != FALSE;
		}

		std::string DescribeAddress(std::uintptr_t address)
		{
			std::array<wchar_t, 32768> path{};
			HMODULE owner{};
			if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(address), &owner)) {
				const auto length = GetModuleFileNameW(owner, path.data(), static_cast<DWORD>(path.size()));
				if (length && length < path.size()) {
					const auto name = std::wstring_view(path.data(), length);
					const auto file = name.substr(name.find_last_of(L"\\/") + 1);
					std::array<char, MAX_PATH * 4> utf8{};
					const auto size = WideCharToMultiByte(CP_UTF8, 0, file.data(), static_cast<int>(file.size()),
						utf8.data(), static_cast<int>(utf8.size()), nullptr, nullptr);
					if (size) {
						return fmt::format("{}+0x{:X}", std::string_view(utf8.data(), size),
							address - reinterpret_cast<std::uintptr_t>(owner));
					}
				}
			}
			return "unknown";
		}

		// Resolve only direct branches and the common RIP-relative jump/call
		// forms at a known instruction start. One extra jump may resolve an
		// anonymous SKSE stub to a DLL. The target module is not proof of who
		// installed the detour.
		std::uintptr_t BranchTarget(std::uintptr_t address, bool jumpOnly = false)
		{
			std::array<std::uint8_t, 6> bytes{};
			if (!Read(address, bytes)) {
				return 0;
			}
			if (bytes[0] == 0xE9 || (bytes[0] == 0xE8 && !jumpOnly)) {
				std::int32_t disp{};
				std::memcpy(&disp, bytes.data() + 1, sizeof(disp));
				return address + 5 + disp;
			}
			if (bytes[0] == 0xEB) {
				return address + 2 + static_cast<std::int8_t>(bytes[1]);
			}
			if (bytes[0] == 0xFF && (bytes[1] == 0x25 || (bytes[1] == 0x15 && !jumpOnly))) {
				std::int32_t disp{};
				std::memcpy(&disp, bytes.data() + 2, sizeof(disp));
				std::uintptr_t target{};
				return Read(address + 6 + disp, target) ? target : 0;
			}
			if (bytes[0] == 0x48 && bytes[1] == 0xB8) {
				std::array<std::uint8_t, 12> stub{};
				if (Read(address, stub) && stub[10] == 0xFF && stub[11] == 0xE0) {
					std::uintptr_t target{};
					std::memcpy(&target, stub.data() + 2, sizeof(target));
					return target;
				}
			}
			return 0;
		}

		void ReportBranch(const char* path, std::uintptr_t address)
		{
			if (const auto target = BranchTarget(address)) {
				const auto module = DescribeAddress(target);
				const auto stubTarget = module == "unknown" ? BranchTarget(target, true) : 0;
				SKSE::log::info("{} path={} branchRVA=0x{:X} target=0x{:X} module={} "
					"nextTarget=0x{:X} nextModule={}", stage, path, address - imageBase, target,
					module, stubTarget, DescribeAddress(stubTarget));
			}
		}

		std::string Hex(std::span<const std::uint8_t> bytes)
		{
			std::string result;
			for (const auto byte : bytes.first((std::min)(bytes.size(), std::size_t{ 16 }))) {
				fmt::format_to(std::back_inserter(result), "{:02X} ", byte);
			}
			return result;
		}

		void ReportDifference(const char* path, std::uintptr_t address, std::size_t length, bool referenceMatches)
		{
			// Only compare against disk when the caller's known stock hash
			// verifies the mapped range. An on-disk executable can differ too.
			const auto* observed = reinterpret_cast<const std::uint8_t*>(address);
			const auto* reference = reinterpret_cast<const std::uint8_t*>(referenceBase + address - imageBase);
			std::size_t first = 0;
			if (referenceMatches) {
				const auto diff = std::mismatch(observed, observed + length, reference);
				first = static_cast<std::size_t>(diff.first - observed);
			}
			if (first == length) {
				return;
			}
			SKSE::log::info("{} path={} {}=0x{:X} observedBytes=[{}] referenceBytes=[{}]",
				stage, path, referenceMatches ? "firstDiffRVA" : "sampleRVA", address - imageBase + first,
				Hex({ observed + first, length - first }),
				referenceMatches ? Hex({ reference + first, length - first }) : "unverified");
			// The range start and the explicit call sites below are known
			// boundaries. Avoid guessing an instruction start from a changed
			// operand byte somewhere in the middle of a function.
			ReportBranch(path, address);
			for (const auto rva : { 0x12F2AEDu, 0x131FC93u, 0x131FCA7u, 0x131F6ABu, 0x131F6D8u,
				0x131F741u, 0x1308A3Eu, 0xD6C956u, 0xD6C95Bu }) {
				const auto site = imageBase + rva;
				if (site > address && site - address < length &&
					(!referenceMatches || observed[site - address] != reference[site - address] ||
						std::memcmp(observed + site - address, reference + site - address,
							(std::min)(std::size_t{ 6 }, length - (site - address))) != 0)) {
					ReportBranch(path, site);
				}
			}
		}
	}

	InstallDiagnostics::InstallDiagnostics(std::uintptr_t base)
	{
		imageBase = base;
		std::array<wchar_t, 32768> path{};
		const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
		if (length && length < path.size()) {
			const auto file = CreateFileW(path.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
				nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (file != INVALID_HANDLE_VALUE) {
				const auto mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr);
				if (mapping) {
					reference_ = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
					CloseHandle(mapping);
				}
				CloseHandle(file);
			}
		}
		referenceBase = reinterpret_cast<std::uintptr_t>(reference_);
		SKSE::log::info("{} pid={} imageBase=0x{:X} referenceMapped={}", stage, GetCurrentProcessId(),
			imageBase, referenceBase != 0);
	}

	InstallDiagnostics::~InstallDiagnostics()
	{
		referenceBase = 0;
		imageBase = 0;
		if (reference_) {
			UnmapViewOfFile(reference_);
		}
	}

	void ReportCodeSite(const char* path, std::uintptr_t address, std::size_t length, bool match)
	{
		SKSE::log::info("{} path={} rva=0x{:X} length=0x{:X} match={}", stage, path, address - imageBase, length, match);
		if (!match) {
			ReportDifference(path, address, length, false);
		}
	}

	void ReportRedirectCheck(const char* path, std::uintptr_t branch, std::uintptr_t target, std::size_t length,
		std::uint64_t expectedHash, std::uint64_t actualHash, bool read, bool operandsMatch)
	{
		SKSE::log::info("{} path={} branchRVA=0x{:X} target=0x{:X} module={} length=0x{:X} "
			"expectedFNV=0x{:016X} observedFNV=0x{:016X} readable={} operandsMatch={}", stage, path,
			branch - imageBase, target, DescribeAddress(target), length, expectedHash, actualHash, read, operandsMatch);
	}

	void ReportSunSites(std::uintptr_t base)
	{
		// 1.5.97 stock code, taken from the same reference game image used
		// for the other SRO checks. This probe cannot change the render plan.
		CheckRenderRanges("sunOcclusion", base, {
			{ 0x12CD175, 13, 0x86a2f78cab9a2b52ull },
			{ 0x12CD182, 5, 0xfa0e50df44cb5999ull },
			{ 0xD701D0, 16, 0xe789dc850b4d822cull }
		});
	}

	bool CheckRenderRanges(const char* path, std::uintptr_t base, std::initializer_list<RenderCodeRange> ranges)
	{
		bool allMatch = true;
		for (const auto& range : ranges) {
			const auto address = base + range.rva;
			const auto actual = HashRenderCode(address, range.length);
			const bool match = actual == range.expected;
			allMatch &= match;
			if (imageBase) {
				SKSE::log::info("{} path={} rva=0x{:X} length=0x{:X} expectedFNV=0x{:016X} observedFNV=0x{:016X} match={}",
					stage, path, address - imageBase, range.length, range.expected, actual, match);
				if (!match) {
					const auto reference = referenceBase + address - imageBase;
					std::array<std::uint8_t, 0x4E0> read{};
					const bool verified = referenceBase && range.length <= read.size() &&
						ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(reference), read.data(),
							range.length, nullptr) &&
						HashRenderCode(reinterpret_cast<std::uintptr_t>(read.data()), range.length) == range.expected;
					ReportDifference(path, address, range.length, verified);
				}
			}
		}
		return allMatch;
	}
}
