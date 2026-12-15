#include "GeometryReuse.h"

#include <immintrin.h>

namespace SkinPalettes
{
	// Compiled separately so the fallback and feature check remain valid on
	// pre-AVX2 hardware even under link-time code generation. Only equality
	// matters here, so one test can cover all four lanes of 32 bytes.
	__declspec(noinline) bool EqualVerticesAVX2(const std::byte* a, const std::byte* b, std::size_t count)
	{
		const auto difference = [](const std::byte* left, const std::byte* right) {
			return _mm256_xor_si256(
				_mm256_loadu_si256(reinterpret_cast<const __m256i*>(left)),
				_mm256_loadu_si256(reinterpret_cast<const __m256i*>(right)));
		};

		constexpr std::size_t block = 128;
		while (count >= block) {
			const auto low = _mm256_or_si256(difference(a, b), difference(a + 32, b + 32));
			const auto high = _mm256_or_si256(difference(a + 64, b + 64), difference(a + 96, b + 96));
			const auto changed = _mm256_or_si256(low, high);
			if (!_mm256_testz_si256(changed, changed)) {
				return false;
			}
			a += block;
			b += block;
			count -= block;
		}

		return !count || std::memcmp(a, b, count) == 0;
	}
}
