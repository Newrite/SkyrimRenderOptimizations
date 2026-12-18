#include "BoneLimitExtender.h"
#include "BoneLimitRingGate.h"
#include "PaletteCache.h"

#include <Windows.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <thread>

namespace
{
	using namespace SkinPalettes;

	bool ExerciseRingGuard()
	{
		static_assert(!PaletteCache::FitsNativeBoneCount(0) && PaletteCache::FitsNativeBoneCount(80) &&
			!PaletteCache::FitsNativeBoneCount(81));
		std::array<std::uintptr_t, 4> storage{};
		std::array<ID3D11Buffer*, 4> slots{};
		for (std::size_t i = 0; i < slots.size(); ++i) {
			slots[i] = reinterpret_cast<ID3D11Buffer*>(&storage[i]);
		}
		const BoneLimitRingGate unowned;
		if (unowned.Allowed()) {
			return false;
		}
		BoneLimitRingGate gate;
		const DWORD renderThread = GetCurrentThreadId();
		// SKSE may install the hooks on a different thread from Main::Draw.
		std::thread loader([&] { gate.SetOwner(renderThread); });
		loader.join();
		UINT next = 2;
		ID3D11Buffer* scratch{};
		if (gate.Owner() != renderThread || gate.ObserveThread(renderThread) || !gate.TryCommit(next, slots, scratch) ||
			next != 0 || scratch != slots[3]) {
			return false;
		}
		slots[1] = nullptr;
		if (gate.TryCommit(next, slots, scratch) || next != 0 || scratch != slots[3]) {
			return false;
		}
		slots[1] = reinterpret_cast<ID3D11Buffer*>(&storage[1]);
		next = 4;
		if (gate.TryCommit(next, slots, scratch) || next != 4 || scratch != slots[3]) {
			return false;
		}
		next = 0;
		bool stoppedOnce{};
		std::thread foreign([&] {
			stoppedOnce = gate.ObserveThread(GetCurrentThreadId()) && !gate.ObserveThread(GetCurrentThreadId());
		});
		foreign.join();
		return stoppedOnce && !gate.Allowed() && !gate.TryCommit(next, slots, scratch) &&
			next == 0 && scratch == slots[3];
	}

	bool ExerciseSetterGuard(const wchar_t* path)
	{
		const auto file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
			OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file == INVALID_HANDLE_VALUE) {
			return false;
		}
		const auto mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr);
		CloseHandle(file);
		if (!mapping) {
			return false;
		}
		const auto mapped = reinterpret_cast<std::uintptr_t>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
		CloseHandle(mapping);
		if (!mapped) {
			return false;
		}
		std::array<std::uint8_t, paletteSetterBytes> bytes{};
		const bool read = ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(mapped + paletteSetter),
			bytes.data(), bytes.size(), nullptr) != FALSE;
		const bool lifecycle = MatchesBoneRingLifecycle(mapped);
		UnmapViewOfFile(reinterpret_cast<const void*>(mapped));
		if (!read || !lifecycle || !MatchesBoneLimitSetter(bytes)) {
			return false;
		}

		// The separate target verifier rejects arbitrary rel32 values.
		// Normalization itself must leave all bytes except those operands intact.
		constexpr std::uint32_t rel32 = 0x12345678;
		std::memcpy(bytes.data() + 0xA9, &rel32, sizeof(rel32));
		std::memcpy(bytes.data() + 0x112, &rel32, sizeof(rel32));
		if (!MatchesBoneLimitSetter(bytes)) {
			return false;
		}
		bytes[0xAC + 1] ^= 0x1;
		return !MatchesBoneLimitSetter(bytes);
	}

	bool TimeRingGate()
	{
		using Clock = std::chrono::steady_clock;
		constexpr unsigned samples = 1'000'000;
		std::array<std::uintptr_t, 4> storage{};
		std::array<ID3D11Buffer*, 4> slots{};
		for (std::size_t i = 0; i < slots.size(); ++i) {
			slots[i] = reinterpret_cast<ID3D11Buffer*>(&storage[i]);
		}
		for (int trial = 0; trial < 5; ++trial) {
			BoneLimitRingGate gate(GetCurrentThreadId());
			UINT next{};
			ID3D11Buffer* scratch{};
			const auto start = Clock::now();
			for (unsigned i = 0; i < samples; ++i) {
				if (!gate.TryCommit(next, slots, scratch)) {
					return false;
				}
			}
			const auto elapsed = std::chrono::duration<double, std::nano>(Clock::now() - start);
			if (next != 0 || scratch != slots[3]) {
				return false;
			}
			std::printf("Uncontended ring commit %.2f ns/call\n", elapsed.count() / samples);
		}
		return true;
	}
}

int wmain(int argc, wchar_t** argv)
{
	if (argc == 2 && std::wstring_view(argv[1]) == L"--time-ring") {
		return TimeRingGate() ? 0 : 1;
	}
	if (!ExerciseRingGuard()) {
		std::fputs("Bone Limit Extender ring guard failed\n", stderr);
		return 1;
	}
	if (argc == 2 && argv[1][0] && !ExerciseSetterGuard(argv[1])) {
		std::fputs("Bone Limit Extender setter guard failed\n", stderr);
		return 1;
	}
	if (argc != 2 || !argv[1][0]) {
		std::puts("Stock Skyrim 1.5.97 fixture not supplied. Checked only the ring gate and palette size boundary.");
	}
	return 0;
}
