#include "RenderCode.h"
#include "ShaderSlots.h"

#include <array>
#include <cstdint>

namespace
{
	bool VerifyPassLoop()
	{
		std::array<std::uint8_t, 28> code{
			0x41, 0x8B, 0x55, 0, 0x45, 0x8B, 0xCC,
			0x44, 0x0F, 0xB6, 0xC7, 0x48, 0x8B, 0xCB,
			0xE8, 0x6D, 1, 0, 0,
			0x48, 0x8B, 0x5B, 0x30, 0x48, 0x85, 0xDB, 0x75, 0xE4
		};
		const auto start = reinterpret_cast<std::uintptr_t>(code.data());
		if (!SkinPalettes::MatchesPassLoop(start)) {
			return false;
		}
		for (std::size_t i = 0; i < code.size(); ++i) {
			code[i] ^= 0x80;
			const bool isCallOffset = i >= 15 && i < 19;
			if (SkinPalettes::MatchesPassLoop(start) != isCallOffset) {
				return false;
			}
			code[i] ^= 0x80;
		}
		return true;
	}

	struct Shader
	{
		std::uint32_t id;
	};

	struct Entry
	{
		Shader* shader{};
		std::uintptr_t next{};
	};

	struct ShaderTable
	{
		mutable std::uint32_t searches{};
		std::byte prefix[8]{};
		std::uint32_t capacity{};
		std::byte fields[24]{};
		const Entry* entries{};

		Shader* const* find(Shader* key) const
		{
			++searches;
			for (std::uint32_t i = 0; i < capacity; ++i) {
				if (entries[i].next && entries[i].shader->id == key->id) {
					return &entries[i].shader;
				}
			}
			return end();
		}

		Shader* const* end() const { return nullptr; }
	};
}

bool ExerciseShaderSlots()
{
	if (!VerifyPassLoop()) {
		return false;
	}

	Shader original{ 0x10001 }, replacement{ original.id }, other{ 1 };
	std::array<Entry, 4> entries{};
	entries[1] = { &other, 1 };
	entries[3] = { &original, 1 };
	ShaderTable table{};
	SkinPalettes::ShaderSlots<Shader> cache;
#ifdef SRO_DIAGNOSTICS
	unsigned hits{};
	const auto find = [&](std::uint32_t id) { return cache.Find(table, id, hits); };
#else
	const auto find = [&](std::uint32_t id) { return cache.Find(table, id); };
#endif

	if (find(original.id)) {
		return false;
	}
	table.entries = entries.data();
	table.capacity = 4;
	if (find(original.id) != &original || table.searches != 1 || find(original.id) != &original || table.searches != 1) {
		return false;
	}

	entries[3].shader = &replacement;
	if (find(original.id) != &replacement || table.searches != 1) {
		return false;
	}
#ifdef SRO_DIAGNOSTICS
	if (hits != 2) {
		return false;
	}
#endif

	// Removed entries can retain stale bytes, even an invalid address.
	entries[3] = { reinterpret_cast<Shader*>(1), 0 };
	if (find(original.id) || find(other.id) != &other) {
		return false;
	}

	std::array<Entry, 2> smaller{ Entry{ &replacement, 1 }, Entry{ &other, 1 } };
	table.entries = smaller.data();
	table.capacity = 2;
	if (find(original.id) != &replacement) {
		return false;
	}
	smaller[0] = { &other, 1 };
	smaller[1] = { &original, 1 };
	return find(original.id) == &original && find(other.id) == &other && !find(0);
}
