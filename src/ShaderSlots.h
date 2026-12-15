#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace SkinPalettes
{
	// A hint stores only the slot number. A reload may replace either the
	// table or the shader in that slot between calls, even at the same address.
	// Use the current table and validate occupancy and the full technique ID.
	template <class Shader>
	class ShaderSlots
	{
	public:
		template <class Set>
		Shader* Find(const Set& table, std::uint32_t id)
		{
			unsigned ignored = 0;
			return Find(table, id, ignored);
		}

		template <class Set>
		Shader* Find(const Set& table, std::uint32_t id, unsigned& hits)
		{
			// BSShaderTechniqueIDMap on SE 1.5.97 uses a BSTScatterTable of
			// (shader*, next*) pairs. A null next means the union is inactive.
			static_assert(sizeof(Set) == 0x30 && sizeof(void*) == 8);
			const auto* header = reinterpret_cast<const std::byte*>(std::addressof(table));
			const auto* slots = Read<const std::byte*>(header + 0x28);
			const auto capacity = Read<std::uint32_t>(header + 0x0C);
			if (!slots || !capacity) {
				return nullptr;
			}

			// Skyrim masks the low bits, but many lighting variants differ
			// only in high flag bits. Mix all bits for the hint instead.
			auto& index = indices_[(id * 0x9E3779B9u) >> 24];
			if (index < capacity) {
				const auto* entry = slots + index * stride;
				if (Read<std::uintptr_t>(entry + sizeof(void*))) {
					auto* shader = Read<Shader*>(entry);
					if (shader && shader->id == id) {
						++hits;
						return shader;
					}
				}
			}

			// Both CommonLib policies inspect only id. VertexShader ends
			// with a zero-length bytecode array and cannot be list-initialized.
			Shader key;
			key.id = id;
			const auto found = table.find(&key);
			if (found == table.end()) {
				return nullptr;
			}

			const auto address = reinterpret_cast<std::uintptr_t>(std::addressof(*found));
			const auto offset = address - reinterpret_cast<std::uintptr_t>(slots);
			if (offset % stride == 0 && offset / stride < capacity) {
				index = static_cast<std::uint32_t>(offset / stride);
			}
			return *found;
		}

	private:
		template <class T>
		static T Read(const std::byte* ptr)
		{
			T value;
			std::memcpy(&value, ptr, sizeof(value));
			return value;
		}

		static constexpr std::size_t stride = sizeof(void*) * 2;
		std::array<std::uint32_t, 256> indices_{};
	};
}
