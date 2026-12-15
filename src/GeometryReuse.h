#pragma once

#include "GeometryPool.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace SkinPalettes
{
	bool EqualVerticesAVX2(const std::byte* a, const std::byte* b, std::size_t count);

	// A slice is immutable until the native WRITE_NO_OVERWRITE allocator
	// rotates. Mirror the current page on the CPU, never read mapped VRAM.
	class GeometryReuse
	{
	public:
		using Bytes = std::span<const std::byte>;

		// Invalidate at every draw boundary and every native ring End, including
		// rotations from unrelated renderer paths. Only this call can occur
		// outside the immediate render thread.
		void Invalidate()
		{
			epoch_.fetch_add(1, std::memory_order_relaxed);
		}

		// Called under the shape lock, immediately after a successful native
		// copy. The native cursor already includes this allocation.
		void Record(GeometryRing ring, Bytes source)
		{
			if (!Usable(ring, source)) {
				return;
			}

			const auto size = static_cast<UINT>(source.size());
			const auto offset = ring.used - size;
			std::memcpy(page_.data() + offset, source.data(), size);

			auto& bucket = buckets_[Index(size)];
			auto& entry = bucket.entries[bucket.next];
			entry = { epoch_.load(std::memory_order_relaxed), Identity(ring), offset, size };
			bucket.next = (bucket.next + 1) % bucket.entries.size();
		}

		// The size selects candidates only. Address equality is insufficient
		// because face morphs can mutate an existing allocation in place.
		[[nodiscard]] std::optional<UINT> Find(GeometryRing ring, Bytes source) const
		{
			if (!Usable(ring, source)) {
				return std::nullopt;
			}

			const auto size = static_cast<UINT>(source.size());
			const auto epoch = epoch_.load(std::memory_order_relaxed);
			for (const auto& entry : buckets_[Index(size)].entries) {
				if (entry.epoch == epoch && entry.buffer == Identity(ring) && entry.size == size &&
					entry.offset <= ring.used - size &&
					Equal(source, page_.data() + entry.offset)) {
					return entry.offset;
				}
			}
			return std::nullopt;
		}

	private:
		bool Equal(Bytes source, const std::byte* stored) const
		{
			if (avx2_) {
				return EqualVerticesAVX2(source.data(), stored, source.size());
			}
			return std::memcmp(source.data(), stored, source.size()) == 0;
		}

		struct Entry
		{
			std::uint64_t epoch{};
			std::uintptr_t buffer{};
			UINT offset{}, size{};
		};

		struct Bucket
		{
			std::array<Entry, 4> entries{};
			std::size_t next{};
		};

		static bool Usable(GeometryRing ring, Bytes source)
		{
			return ring.current < GeometryRing::slots && ring.buffers[ring.current] &&
				ring.ready[ring.current] == 1 && ring.used <= GeometryRing::capacity &&
				!source.empty() && source.size() <= ring.used;
		}

		static std::uintptr_t Identity(GeometryRing ring)
		{
			return reinterpret_cast<std::uintptr_t>(ring.buffers[ring.current]);
		}

		static constexpr std::size_t bucketCount = 64;
		static std::size_t Index(UINT size)
		{
			return ((size >> 4) ^ (size >> 10)) % bucketCount;
		}

		const bool avx2_ = IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE) != FALSE;
		std::atomic<std::uint64_t> epoch_{ 1 };
		std::array<Bucket, bucketCount> buckets_{};
		std::array<std::byte, GeometryRing::capacity> page_;
	};
}
