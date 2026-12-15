#include "PaletteCache.h"
#include "CrowdAffinity.h"
#ifdef SRO_CROWD_JOBS
#	include "JobAffinity.h"
#	include <latch>
#	include <thread>
#endif
#include "PaletteMath.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>

namespace
{
	using Microsoft::WRL::ComPtr;
	using SkinPalettes::Mode;
	using SkinPalettes::PaletteCache;
	using Result = PaletteCache::Result;
	namespace Pose = SkinPalettes::Pose;

	static_assert(SkinPalettes::StartupMode(Mode::Native) == Mode::Native);
	static_assert(SkinPalettes::StartupMode(Mode::Simd) == Mode::Simd);
	static_assert(SkinPalettes::StartupMode(Mode::Pool) == Mode::Simd);
	static_assert(SkinPalettes::StartupMode(Mode::Utility) == Mode::Simd);
	static_assert(SkinPalettes::StartupMode(Mode::Constants) == Mode::Constants);
	static_assert(SkinPalettes::StartupMode(Mode::Update) == Mode::Update);
	static_assert(SkinPalettes::StartupMode(Mode::Jobs) == Mode::Jobs);

	struct Transform
	{
		struct { float entry[3][3]; } rotate;
		struct { float x, y, z; } translate;
		float scale;
	};

	std::array<float, 12> Reference(const Transform& world, const Transform& bind)
	{
		const auto& a = world.rotate.entry;
		const auto& b = bind.rotate.entry;
		const float position[]{ world.translate.x, world.translate.y, world.translate.z };
		const float scale = world.scale * bind.scale;
		std::array<float, 12> output;
		for (int i = 0; i < 3; ++i) {
			for (int j = 0; j < 3; ++j) {
				const float product = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
				output[4 * i + j] = product * scale;
			}
			const float offset = a[i][0] * bind.translate.x + a[i][1] * bind.translate.y + a[i][2] * bind.translate.z;
			output[4 * i + 3] = position[i] + offset * world.scale;
		}
		return output;
	}

	bool ExercisePose()
	{
		const Transform world{ { { { 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } } }, { 10, 20, 30 }, 0.5f };
		const Transform bind{ { { { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } } }, { 1, 2, -3 }, 4 };
		const std::array<float, 12> expected{ 0, 0, 2, 9, 2, 0, 0, 20.5f, 0, 2, 0, 28.5f };
		static_assert(sizeof(expected) == Pose::bytesPerBone);
		std::array<float, 24> previous{}, current;
		current.fill(-17);
		const auto initial = current;
		const Transform* transforms[]{ &world, nullptr };
		struct Bone { Transform skinToBone; };
		struct Data { Bone boneData[2]; } data{ { { bind }, { bind } } };
		struct Skin
		{
			const Transform** boneWorldTransforms;
			const Data* skinData;
			std::uint32_t numMatrices, frameID;
			void* boneMatrices;
			void* prevBoneMatrices;
		} skin{ transforms, &data, 2, 5, current.data(), previous.data() };

		Pose::Update(skin, 6);
		if (skin.frameID != 6 || previous != initial ||
			!std::equal(expected.begin(), expected.end(), current.begin()) ||
			!std::equal(initial.begin() + 12, initial.end(), current.begin() + 12)) {
			return false;
		}
		const auto first = current;
		transforms[1] = &world;
		Pose::Update(skin, 6);
		if (current != first || previous != initial) {
			return false;
		}
		Pose::Update(skin, 7);
		if (previous != first || !std::equal(expected.begin(), expected.end(), current.begin() + 12)) {
			return false;
		}

		std::mt19937 rng(597);
		std::uniform_real_distribution<float> random(-2.0f, 2.0f);
		const auto sample = [&] {
			Transform t{};
			for (auto& row : t.rotate.entry) {
				for (auto& value : row) {
					value = random(rng);
				}
			}
			t.translate = { random(rng), random(rng), random(rng) };
			t.scale = random(rng);
			return t;
		};
		for (int i = 0; i < 16384; ++i) {
			const auto a = sample();
			const auto b = sample();
			const auto reference = Reference(a, b);
			std::array<std::byte, Pose::bytesPerBone + 2> bytes{};
			Pose::WriteBone(bytes.data() + 1, a, b);
			if (bytes.front() != std::byte{} || bytes.back() != std::byte{} ||
				std::memcmp(bytes.data() + 1, reference.data(), sizeof(reference)) != 0) {
				return false;
			}
		}
		return true;
	}

	struct Binding
	{
		ComPtr<ID3D11Buffer> buffer;
		UINT first{}, count{};
	};

	Binding ReadBinding(ID3D11DeviceContext1& context, UINT slot)
	{
		Binding binding;
		context.VSGetConstantBuffers1(slot, 1, binding.buffer.GetAddressOf(), &binding.first, &binding.count);
		return binding;
	}

	bool MatchesGpuBytes(ID3D11Device& device, ID3D11DeviceContext1& context, UINT slot,
		std::span<const std::byte> expected)
	{
		const auto binding = ReadBinding(context, slot);
		if (!binding.buffer || binding.first % 16 != 0 ||
			binding.count != ((expected.size() + 255) / 256) * 16) {
			return false;
		}

		D3D11_BUFFER_DESC desc;
		binding.buffer->GetDesc(&desc);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Buffer> staging;
		if (FAILED(device.CreateBuffer(&desc, nullptr, &staging))) {
			return false;
		}

		context.CopyResource(staging.Get(), binding.buffer.Get());
		D3D11_MAPPED_SUBRESOURCE mapped;
		if (FAILED(context.Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
			return false;
		}
		const auto* start = static_cast<const std::byte*>(mapped.pData) + 16 * binding.first;
		const bool match = std::memcmp(start, expected.data(), expected.size()) == 0 &&
			std::all_of(start + expected.size(), start + 16 * binding.count,
				[](auto byte) { return byte == std::byte{ 0 }; });
		context.Unmap(staging.Get(), 0);
		return match;
	}

	bool Exercise(ID3D11Device& device, ID3D11DeviceContext1& context)
	{
		static PaletteCache cache;
		const auto bind = [](std::uintptr_t key, PaletteCache::Bytes now, PaletteCache::Bytes before) {
			cache.Stage(key, now, before);
			return cache.BindStaged();
		};
		std::array<std::byte, 288> current, previous;
		current.fill(std::byte{ 0x39 });
		previous.fill(std::byte{ 0x87 });
		const auto readback = [&] {
			return MatchesGpuBytes(device, context, 10, current) && MatchesGpuBytes(device, context, 9, previous);
		};
		constexpr std::uintptr_t skin = 0x10;
		if (!cache.BeginDraw(&context, Mode::Verify)) {
			return false;
		}
		std::array<std::byte, PaletteCache::nativeBufferBytes + 1> unaligned{};
		auto largest = std::span(unaligned).subspan(1);
		if (bind(skin, largest, largest) != Result::Uploaded || bind(skin, largest, largest) != Result::DrawHit) {
			return false;
		}
		for (std::size_t i = largest.size() - PaletteCache::bytesPerBone; i < largest.size(); ++i) {
			largest[i] ^= std::byte{ 0x80 };
			if (bind(skin, largest, largest) != Result::Uploaded || bind(skin, largest, largest) != Result::DrawHit) {
				return false;
			}
		}
		if (!MatchesGpuBytes(device, context, 10, largest)) {
			return false;
		}
		if (cache.BindStaged() != Result::Fallback || !cache.BeginDraw(&context, Mode::Simd)) {
			return false;
		}
		auto transient = current;
		cache.Stage(skin, transient, previous);
		transient.back() = std::byte{ 0 };
		if (cache.BindStaged() != Result::Uploaded || !readback() || cache.BindStaged() != Result::Fallback ||
			bind(skin, current, previous) != Result::DrawHit || !cache.BeginDraw(&context, Mode::Simd) ||
			bind(skin, current, previous) != Result::Uploaded) {
			return false;
		}
		cache.Stage(skin, current, previous);
		if (cache.BeginDraw(&context, Mode::Native) || cache.BindStaged() != Result::Fallback) {
			return false;
		}
		if (bind(skin, current, previous) != Result::Fallback ||
			!cache.BeginDraw(&context, Mode::Draw) ||
			bind(skin, current, previous) != Result::Uploaded || !readback()) {
			return false;
		}

		const auto original = ReadBinding(context, 9);
		if (bind(0x20, previous, current) != Result::Uploaded ||
			bind(skin, current, previous) != Result::DrawHit || !readback()) {
			return false;
		}
		const auto hit = ReadBinding(context, 9);
		if (original.buffer != hit.buffer || original.first != hit.first) {
			return false;
		}

		previous.back() = std::byte{ 0x11 };
		if (bind(skin, current, previous) != Result::Uploaded || !readback()) {
			return false;
		}
		current.back() = std::byte{ 0x22 };
		if (bind(skin, current, previous) != Result::Uploaded || !readback() ||
			!cache.BeginDraw(&context, Mode::Draw) || bind(skin, current, previous) != Result::Uploaded) {
			return false;
		}

		if (!cache.BeginDraw(&context, Mode::Reuse) || bind(skin, current, previous) != Result::Uploaded ||
			!cache.BeginDraw(&context, Mode::Reuse) || bind(skin, current, previous) != Result::CrossDrawHit ||
			bind(skin, current, previous) != Result::DrawHit || !readback()) {
			return false;
		}

		const auto last = ReadBinding(context, 10);
		previous = current;
		current.front() = std::byte{ 0x59 };
		if (!cache.BeginDraw(&context, Mode::Reuse) ||
			bind(skin, current, previous) != Result::ReusedPrevious || !readback()) {
			return false;
		}
		const auto reused = ReadBinding(context, 9);
		if (last.buffer != reused.buffer || last.first != reused.first) {
			return false;
		}

		// Exhaust this draw, including both pages from prior draws. A discarded
		// slot 9 must invalidate the pair even when slot 10 is still live.
		std::array<std::byte, PaletteCache::nativeBufferBytes> full{};
		bool exhausted = false;
		for (std::uintptr_t i = 3; i < 8192; ++i) {
			if (bind(i << 4, full, full) == Result::Fallback) {
				exhausted = true;
				break;
			}
		}
		if (!exhausted || bind(skin, current, previous) != Result::Fallback ||
			bind(0x30, full, full) != Result::DrawHit ||
			!MatchesGpuBytes(device, context, 9, full) || !cache.BeginDraw(&context, Mode::Reuse) ||
			bind(skin, current, previous) != Result::Uploaded || !readback()) {
			return false;
		}

		// Advance to the same page. A new upload must not reuse the range it discards.
		for (int draw = 0; draw < 64; ++draw) {
			if (!cache.BeginDraw(&context, Mode::Reuse)) {
				return false;
			}
		}
		previous = current;
		current.front() = std::byte{ 0x72 };
		if (bind(skin, current, previous) != Result::Uploaded || !readback()) {
			return false;
		}

		std::array<std::byte, PaletteCache::nativeBufferBytes + PaletteCache::bytesPerBone> oversized{};
		ComPtr<ID3D11DeviceContext> deferred;
		if (FAILED(device.CreateDeferredContext(0, &deferred))) {
			return false;
		}
		return bind(skin, {}, {}) == Result::Fallback &&
			bind(skin, largest.first(47), largest.first(47)) == Result::Fallback &&
			bind(skin, current, full) == Result::Fallback &&
			bind(skin, oversized, oversized) == Result::Fallback &&
			!cache.BeginDraw(&context, Mode::Native) && bind(skin, current, previous) == Result::Fallback &&
			!cache.BeginDraw(deferred.Get(), Mode::Reuse) && bind(skin, current, previous) == Result::Fallback &&
			!cache.BeginDraw(nullptr, Mode::Reuse) && bind(skin, current, previous) == Result::Fallback &&
			cache.BeginDraw(&context, Mode::Reuse) && bind(skin, current, previous) == Result::Uploaded && readback();
	}
}

bool ExerciseGeometryPool(ID3D11Device& device, ID3D11DeviceContext& context);
bool ExerciseShaderSlots();
bool ExerciseLightingBuffers(ID3D11Device& device, ID3D11DeviceContext& context);

namespace
{
#ifdef SRO_CROWD_JOBS
	bool ExerciseWorkers()
	{
		using SkinPalettes::JobAffinity;
		using enum JobAffinity::Status;
		std::latch done{ 1 };
		std::array<std::jthread, JobAffinity::processors.size()> threads;
		struct SignalBeforeJoin
		{
			~SignalBeforeJoin() { event.count_down(); }
			std::latch& event;
		} signal{ done };

		JobAffinity::Workers jobs{};
		for (std::size_t i = 0; i < threads.size(); ++i) {
			threads[i] = std::jthread([&done] { done.wait(); });
			auto handle = threads[i].native_handle();
			jobs[i] = { handle, GetThreadId(handle) };
		}

		using namespace SkinPalettes::CpuSet;
		const auto free = [&] {
			return std::all_of(jobs.begin(), jobs.end(), [](const auto& job) {
				return SkinPalettes::CpuSet::Unrestricted(job.thread, 8);
			});
		};
		if (!Api().Available() || !free()) {
			return false;
		}
		JobAffinity group;
		if (group.Select(jobs) != Preferred) {
			return false;
		}
		for (std::size_t i = 0; i < jobs.size(); ++i) {
			ULONG set{};
			unsigned core{};
			if (!FindSet(JobAffinity::processors[i], set, core) || !Owns(jobs[i].thread, set)) {
				return false;
			}
		}
		if (group.Release() != JobAffinity::Status::Unrestricted || !free()) {
			return false;
		}

		auto duplicate = jobs;
		duplicate.back() = duplicate.front();
		JobAffinity rollback;
		if (rollback.Select(duplicate) != Unavailable || !free()) {
			return false;
		}
		ULONG external{};
		unsigned core{};
		auto first = jobs.front().thread;
		return group.Select(jobs) == Preferred && FindSet(8, external, core) &&
			Api().selectThread(first, &external, 1) && group.Release() == Unavailable &&
			Owns(first, external) && Api().selectThread(first, nullptr, 0) && free();
	}
#endif

	bool ExerciseCrowdLoad()
	{
		using SkinPalettes::CrowdLoad;
		using enum CrowdLoad::Demand;
		CrowdLoad load;

		// Isolated peaks and short bursts must not affect a light scene.
		for (unsigned burst = 0; burst < 2; ++burst) {
			for (unsigned i = 0; i < 7; ++i) {
				if (load.Observe(1800) != Normal) {
					return false;
				}
			}
			if (load.Observe(899) != Normal) {
				return false;
			}
		}

		for (unsigned i = 0; i < 7; ++i) {
			if (load.Observe(900) != Normal) {
				return false;
			}
		}
		if (load.Observe(900) != Heavy || load.Observe(750) != Heavy || load.Observe(749) != Normal) {
			return false;
		}
		for (unsigned i = 0; i < 8; ++i) {
			load.Observe(1700);
		}
		return load.Observe(820) == Heavy && load.Observe(0) == Normal && load.Observe(1700) == Normal;
	}
}

int main()
{
#ifdef SRO_CROWD_JOBS
	if (!ExerciseWorkers()) {
		std::puts("Job CPU set test failed or unsupported topology");
		return 1;
	}
	std::puts("Job CPU sets, rollback and external selection passed");
#endif
	if (!ExerciseCrowdLoad()) {
		std::fputs("Crowd load settling or release failed\n", stderr);
		return 1;
	}
	std::puts("Crowd thresholds, hysteresis and mode reset passed");

	if (!ExercisePose()) {
		std::fputs("Skin palette composition or motion history failed\n", stderr);
		return 1;
	}
	std::puts("Palette layout, missing bones, frame history and 16384 bitwise matrix comparisons passed");

	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> base;
	ComPtr<ID3D11DeviceContext1> context;
	const auto hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
		D3D11_SDK_VERSION, &device, nullptr, &base);
	if (FAILED(hr) || FAILED(base.As(&context)) || !Exercise(*device.Get(), *context.Get())) {
		std::fputs("D3D11 WARP palette test failed\n", stderr);
		return 1;
	}
	std::puts("Palette modes, VS ranges, readback, eviction, rollover and fallback passed on D3D11 WARP");
	if (!ExerciseGeometryPool(*device.Get(), *context.Get())) {
		std::fputs("Dynamic geometry pool test failed\n", stderr);
		return 1;
	}
	std::puts("Geometry reuse, changed vertices, rollover, event pairing and readback passed on D3D11 WARP");
	if (!ExerciseShaderSlots()) {
		std::fputs("Technique slot test failed\n", stderr);
		return 1;
	}
	std::puts("Shader replacement, removal, collision and resize passed");
	if (!ExerciseLightingBuffers(*device.Get(), *context.Get())) {
		std::fputs("Lighting constant readback or binding failed\n", stderr);
		return 1;
	}
	std::puts("Lighting data, changes, native buffer overwrite, rollover and fallback passed on D3D11 WARP");
	return 0;
}
