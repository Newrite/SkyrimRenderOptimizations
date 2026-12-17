#include "PaletteCache.h"

#include <emmintrin.h>
#include <xmmintrin.h>

#include <cstring>
#include <utility>

namespace SkinPalettes
{
	bool PaletteCache::Configure(ID3D11DeviceContext* context)
	{
		for (auto& page : pages_) {
			page.buffer.Reset();
			page.generation = 0;
		}
		context_.Reset();
		device_.Reset();
		source_ = context;
		if (!context || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
			return false;
		}

		context->GetDevice(device_.GetAddressOf());
		D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
		if (!device_ || FAILED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options))) ||
			!options.ConstantBufferOffsetting || !options.MapNoOverwriteOnDynamicConstantBuffer) {
			return false;
		}
		return SUCCEEDED(source_.As(&context_));
	}

	bool PaletteCache::BeginDraw(ID3D11DeviceContext* context, Mode mode)
	{
		pending_ = {};
		if (mode != mode_ || context != source_.Get()) {
			entries_.fill({});
			mode_ = mode;
		}
		if (context != source_.Get() && !Configure(context)) {
			return false;
		}
		if (mode == Mode::Native || !context_) {
			return false;
		}

		++draw_;
		page_ = mode == Mode::Reuse ? (page_ + 1) % pageCount : 0;
		offset_ = 0;
		return true;
	}

	bool PaletteCache::Matches(const Range& range, Bytes bytes) const
	{
		const auto& page = pages_[range.page];
		if (page.generation != range.generation) {
			return false;
		}

		// Stage only accepts complete 3x4 matrices. Compare bits, including
		// signed zero, with one branch per bone and no reads past the span.
		static_assert(bytesPerBone == 3 * sizeof(__m128i));
		const auto* saved = page.snapshot.data() + range.offset;
		for (std::size_t i = 0; i < bytes.size(); i += bytesPerBone) {
			auto diff = _mm_setzero_si128();
			for (std::size_t row = i; row < i + bytesPerBone; row += sizeof(__m128i)) {
				__m128i a, b;
				std::memcpy(&a, saved + row, sizeof(a));
				std::memcpy(&b, bytes.data() + row, sizeof(b));
				diff = _mm_or_si128(diff, _mm_xor_si128(a, b));
			}
			if (_mm_movemask_epi8(_mm_cmpeq_epi8(diff, _mm_setzero_si128())) != 0xffff) {
				return false;
			}
		}
		return true;
	}

	void PaletteCache::BindRanges(const Entry& entry, UINT stride)
	{
		// The native setter uses VS slot 9 for previous and 10 for current.
		ID3D11Buffer* buffers[]{ pages_[entry.previous.page].buffer.Get(), pages_[entry.current.page].buffer.Get() };
		const UINT first[]{ entry.previous.offset / 16, entry.current.offset / 16 };
		const UINT count[]{ stride / 16, stride / 16 };
		context_->VSSetConstantBuffers1(9, 2, buffers, first, count);
	}

	PaletteCache::Entry& PaletteCache::Lookup(std::uintptr_t skin)
	{
		return entries_[((skin >> 4) ^ (skin >> 17)) % entries_.size()];
	}

	void PaletteCache::PrefetchEntry(std::uintptr_t skin)
	{
		const auto& entry = Lookup(skin);
		_mm_prefetch(reinterpret_cast<const char*>(&entry), _MM_HINT_T0);
		_mm_prefetch(reinterpret_cast<const char*>(&entry.previous.offset), _MM_HINT_T0);
	}

	void PaletteCache::Stage(std::uintptr_t skin, Bytes current, Bytes previous)
	{
		pending_ = {};
		if (mode_ == Mode::Native || !context_ || !skin || current.empty() || current.size() > nativeBufferBytes ||
			current.size() % bytesPerBone != 0 || current.size() != previous.size()) {
			return;
		}

		const auto size = static_cast<UINT>(current.size());
		const UINT stride = (size + alignment - 1) & ~(alignment - 1);
		const auto& entry = Lookup(skin);
		const bool sameDraw = entry.lastDraw == draw_;
		bool reusePrevious = false;
		if (entry.skin == skin && entry.size == size && (sameDraw || mode_ == Mode::Reuse)) {
			if (Matches(entry.current, current) && Matches(entry.previous, previous)) {
				pending_ = { sameDraw ? Result::DrawHit : Result::CrossDrawHit, entry, stride };
				return;
			}
			// Even a moving skin often has previous[N] == current[N-1].
			reusePrevious = mode_ == Mode::Reuse && !sameDraw && Matches(entry.current, previous);
		}

		if (offset_ + (reusePrevious ? stride : 2 * stride) > pageBytes) {
			page_ = (page_ + 1) % pageCount;
			offset_ = 0;
		}
		auto& page = pages_[page_];
		if (!offset_) {
			if (page.generation == draw_) {
				return;  // never discard twice in one draw
			}
			// A new snapshot invalidates old comparisons even if Map fails.
			page.generation = 0;
			if (entry.current.page == page_) {
				reusePrevious = false;
			}
		}

		auto* snapshot = page.snapshot.data() + offset_;
		const auto copy = [stride](std::byte* dst, Bytes bytes) {
			std::memcpy(dst, bytes.data(), bytes.size());
			std::memset(dst + bytes.size(), 0, stride - bytes.size());
		};
		copy(snapshot, current);
		if (!reusePrevious) {
			copy(snapshot + stride, previous);
		}

		const Range now{ draw_, page_, offset_ };
		const Range before = reusePrevious ? entry.current : Range{ draw_, page_, offset_ + stride };
		const auto result = reusePrevious ? Result::ReusedPrevious : Result::Uploaded;
		pending_ = { result, { skin, draw_, size, now, before }, stride };
	}

	bool PaletteCache::Upload(UINT written)
	{
		auto& page = pages_[page_];
		if (!page.buffer) {
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = pageBytes;
			desc.Usage = D3D11_USAGE_DYNAMIC;
			desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			if (FAILED(device_->CreateBuffer(&desc, nullptr, page.buffer.GetAddressOf()))) {
				return false;
			}
		}

		D3D11_MAPPED_SUBRESOURCE mapped{};
		const auto access = offset_ ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD;
		if (FAILED(context_->Map(page.buffer.Get(), 0, access, 0, &mapped))) {
			return false;
		}

		std::memcpy(static_cast<std::byte*>(mapped.pData) + offset_, page.snapshot.data() + offset_, written);
		context_->Unmap(page.buffer.Get(), 0);

		page.generation = draw_;
		offset_ += written;
		return true;
	}

	template <bool CommitRequired>
	PaletteCache::Result PaletteCache::BindStagedImpl(bool (*commit)(), bool* commitRejected)
	{
		const auto submission = std::exchange(pending_, {});
		if (submission.result == Result::Fallback) {
			return Result::Fallback;
		}
		if (submission.result == Result::Uploaded || submission.result == Result::ReusedPrevious) {
			const UINT ranges = submission.result == Result::Uploaded ? 2 : 1;
			if (!Upload(ranges * submission.stride)) {
				return Result::Fallback;
			}
		}

		if constexpr (CommitRequired) {
			if (!commit()) {
				// The private upload may already have completed. Reject it
				// before publishing the entry or changing either VS binding.
				*commitRejected = true;
				return Result::Fallback;
			}
		}

		auto& entry = Lookup(submission.entry.skin);
		entry = submission.entry;
		entry.lastDraw = draw_;
		BindRanges(entry, submission.stride);
		return submission.result;
	}

	PaletteCache::Result PaletteCache::BindStaged()
	{
		return BindStagedImpl<false>(nullptr, nullptr);
	}

	PaletteCache::Result PaletteCache::BindStagedAfter(bool (*commit)(), bool& commitRejected)
	{
		commitRejected = false;
		return BindStagedImpl<true>(commit, &commitRejected);
	}
}
