#include "BoneLimitExtender.h"
#include "PaletteCache.h"

#include <Windows.h>
#include <array>
#include <cstdio>
#include <cstring>

namespace
{
	using namespace SkinPalettes;

	bool ExerciseBufferGuard()
	{
		constexpr auto stock = PaletteCache::nativeBufferBytes;
		D3D11_BUFFER_DESC desc{ stock, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
		if (!AllowsBoneLimitBuffer(desc, stock)) {
			return false;
		}
		desc.ByteWidth = 64 * 1024;
		if (!AllowsBoneLimitBuffer(desc, stock)) {
			return false;
		}
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		if (AllowsBoneLimitBuffer(desc, stock)) {
			return false;
		}
		desc.MiscFlags = 0;
		desc.ByteWidth = stock - 16;
		if (AllowsBoneLimitBuffer(desc, stock)) {
			return false;
		}
		desc.ByteWidth = stock + 1;
		return !AllowsBoneLimitBuffer(desc, stock);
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
		UnmapViewOfFile(reinterpret_cast<const void*>(mapped));
		if (!read || !MatchesBoneLimitSetter(bytes)) {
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
}

int wmain(int argc, wchar_t** argv)
{
	if (!ExerciseBufferGuard()) {
		std::fputs("Bone Limit Extender buffer guard failed\n", stderr);
		return 1;
	}
	if (argc == 2 && argv[1][0] && !ExerciseSetterGuard(argv[1])) {
		std::fputs("Bone Limit Extender setter guard failed\n", stderr);
		return 1;
	}
	if (argc != 2 || !argv[1][0]) {
		std::puts("Stock Skyrim 1.5.97 fixture not supplied. Checked only buffer descriptors.");
	}
	return 0;
}
