#pragma once

#include <xmmintrin.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace SkinPalettes::Pose
{
	inline constexpr std::size_t bytesPerBone = 12 * sizeof(float);

	// Each row evaluates three rotation columns and the translation together.
	// Keep translation in lane 0 for the final scalar add (rotation may contain -0).
	// Match SE 1.5.97 NiTransform::operator* including its two rounding steps.
#pragma float_control(precise, on, push)
#pragma fp_contract(off)
	inline __m128 BindRow(const float (&rotation)[3], float translation)
	{
		return _mm_setr_ps(translation, rotation[0], rotation[1], rotation[2]);
	}

	inline void WriteRow(std::byte* output, const float (&rotation)[3], float translation,
		__m128 x, __m128 y, __m128 z, __m128 scales)
	{
		const auto px = _mm_mul_ps(_mm_set1_ps(rotation[0]), x);
		const auto py = _mm_mul_ps(_mm_set1_ps(rotation[1]), y);
		const auto pz = _mm_mul_ps(_mm_set1_ps(rotation[2]), z);
		const auto dot = _mm_add_ps(_mm_add_ps(px, py), pz);
		const auto row = _mm_add_ss(_mm_mul_ps(dot, scales), _mm_set_ss(translation));
		const auto packed = _mm_shuffle_ps(row, row, _MM_SHUFFLE(0, 3, 2, 1));
		std::memcpy(output, &packed, sizeof(packed));
	}

	template <class Transform>
	inline void WriteBone(std::byte* output, const Transform& world, const Transform& bind)
	{
		const auto x = BindRow(bind.rotate.entry[0], bind.translate.x);
		const auto y = BindRow(bind.rotate.entry[1], bind.translate.y);
		const auto z = BindRow(bind.rotate.entry[2], bind.translate.z);
		const auto scale = _mm_set1_ps(bind.scale * world.scale);
		const auto scales = _mm_move_ss(scale, _mm_set_ss(world.scale));

		WriteRow(output, world.rotate.entry[0], world.translate.x, x, y, z, scales);
		WriteRow(output + 16, world.rotate.entry[1], world.translate.y, x, y, z, scales);
		WriteRow(output + 32, world.rotate.entry[2], world.translate.z, x, y, z, scales);
	}
#pragma float_control(pop)

	// Called with the skin lock held and both buffers already sized. As in the
	// native loop, a missing world transform leaves that bone's bytes alone.
	template <class Skin>
	inline void Calculate(const Skin& skin, std::byte* output)
	{
		const auto* transforms = skin.boneWorldTransforms;
		const auto* bones = skin.skinData->boneData;
		const auto count = skin.numMatrices;
		for (std::uint32_t i = 0; i < count; ++i) {
			if (const auto* world = transforms[i]) {
				WriteBone(output + i * bytesPerBone, *world, bones[i].skinToBone);
			}
		}
	}

	template <class Skin>
	inline void Update(Skin& skin, std::uint32_t frame)
	{
		if (skin.frameID == frame) {
			return;
		}

		std::memcpy(skin.prevBoneMatrices, skin.boneMatrices, skin.numMatrices * bytesPerBone);
		Calculate(skin, static_cast<std::byte*>(skin.boneMatrices));
		skin.frameID = frame;
	}
}
