#pragma once

#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace SkinPalettes
{
	enum class Mode { Native, Draw, Reuse, Verify, Simd, Pool, Mesh, Audit, Lookup, Material, Lighting, Utility, Hints, Hot, Constants, Crowd, Update, Jobs };

	// Only start the full path after verifying every hook in the chain.
	// Keep the established SIMD startup for partial mod compatibility.
	constexpr Mode StartupMode(Mode supported)
	{
		if (supported < Mode::Simd) {
			return Mode::Native;
		}
		if (supported == Mode::Jobs || supported == Mode::Update || supported == Mode::Constants) {
			return supported;
		}
		return Mode::Simd;
	}

	// Only the immediate render thread may use this cache. Skin addresses are
	// lookup hints, never retained objects. Every reused range is byte-checked.
	class PaletteCache
	{
	public:
		using Bytes = std::span<const std::byte>;
		enum class Result { Uploaded, ReusedPrevious, DrawHit, CrossDrawHit, Fallback };

		static constexpr UINT bytesPerBone = 3 * 16;
		static constexpr UINT nativeBufferBytes = 3840;

		bool BeginDraw(ID3D11DeviceContext* context, Mode mode);
		void PrefetchEntry(std::uintptr_t skin);

		// Stage consumes the borrowed bytes under the skin lock. BindStaged
		// consumes the single pending submission after the lock is released.
		void Stage(std::uintptr_t skin, Bytes current, Bytes previous);
		[[nodiscard]] Result BindStaged();

	private:
		static constexpr UINT pageBytes = D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16;
		static constexpr UINT alignment = 16 * 16;  // 16 shader constants per D3D11.1 range

		struct Page
		{
			Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
			std::array<std::byte, pageBytes> snapshot;
			std::uint64_t generation{};
		};

		struct Range
		{
			std::uint64_t generation{};
			UINT page{};
			UINT offset{};
		};

		struct Entry
		{
			std::uintptr_t skin{};
			std::uint64_t lastDraw{};
			UINT size{};
			Range current;
			Range previous;
		};

		struct Submission
		{
			Result result{ Result::Fallback };
			Entry entry;
			UINT stride{};
		};

		Entry& Lookup(std::uintptr_t skin);
		bool Configure(ID3D11DeviceContext* context);
		bool Matches(const Range& range, Bytes bytes) const;
		void BindRanges(const Entry& entry, UINT stride);
		bool Upload(UINT written);

		Microsoft::WRL::ComPtr<ID3D11DeviceContext> source_;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context_;
		Microsoft::WRL::ComPtr<ID3D11Device> device_;
		// The probe saw ~1 MiB per draw with 100 actors. Bound both storage
		// and lookup cost. Collisions and eviction only cause fresh uploads.
		static constexpr UINT pageCount = 64;
		std::array<Page, pageCount> pages_{};
		std::array<Entry, 8192> entries_{};
		Submission pending_;
		Mode mode_{ Mode::Native };
		std::uint64_t draw_{};
		UINT page_{ pageCount - 1 };
		UINT offset_{};
	};
}
