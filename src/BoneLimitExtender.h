#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <d3d11.h>

namespace SkinPalettes
{
	inline constexpr std::uintptr_t paletteSetter = 0x131F630;
	inline constexpr std::size_t paletteSetterBytes = 0x17B;
	inline constexpr std::uint64_t paletteSetterStockHash = 0x17ee202aa4c5e8ddull;

	// Validate the full setter, allowing only the two known rel32 operands to
	// point at a previously verified implementation of the buffer allocator.
	bool MatchesBoneLimitSetter(std::span<const std::uint8_t, paletteSetterBytes> code);
	bool SupportsBoneLimitExtender(std::uintptr_t gameBase);

	inline bool AllowsBoneLimitBuffer(const D3D11_BUFFER_DESC& desc, UINT stockBytes)
	{
		return desc.ByteWidth >= stockBytes && desc.ByteWidth <= D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16u &&
			desc.ByteWidth % 16 == 0 && desc.Usage == D3D11_USAGE_DYNAMIC &&
			desc.BindFlags == D3D11_BIND_CONSTANT_BUFFER && desc.CPUAccessFlags == D3D11_CPU_ACCESS_WRITE &&
			desc.MiscFlags == 0 && desc.StructureByteStride == 0;
	}
}
