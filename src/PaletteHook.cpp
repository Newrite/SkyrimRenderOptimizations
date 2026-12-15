#include "PaletteHook.h"
#include "GeometryPool.h"
#include "GeometryReuse.h"
#include "LightingHooks.h"
#include "RenderCode.h"
#include "PaletteCache.h"
#include "PaletteMath.h"
#include "ShaderSlots.h"
#ifdef SRO_CROWD_CPU
#	include "CrowdAffinity.h"
#endif
#ifdef SRO_CROWD_JOBS
#	include "JobAffinity.h"
#	include <RE/B/BSThread.h>
#endif

#include <RE/B/BSGeometry.h>
#include <RE/B/BSRenderPass.h>
#include <RE/B/BSShader.h>
#include <RE/B/BSShaderProperty.h>
#include <RE/N/NiSkinData.h>
#include <RE/N/NiSkinInstance.h>
#include <SKSE/SKSE.h>
#include <xbyak/xbyak.h>
#include <xmmintrin.h>

#include <array>
#include <cstdio>
#include <format>
#include <cstring>
#include <memory>
#include <share.h>

namespace SkinPalettes
{
	namespace
	{
		// Skyrim SE 1.5.97 only. Install checks both call sites and the complete
		// setter and buffer helper before redirecting any of them.
		constexpr std::uintptr_t passLoop = 0x13082C0;
		constexpr std::uintptr_t drawCall = 0x5B182D;
		constexpr std::uintptr_t drawTarget = 0x5B1860;
		constexpr std::uintptr_t prepareCall = 0x131F6AB;
		constexpr std::uintptr_t prepareTarget = 0xD74F70;
		constexpr std::uintptr_t poseFrame = 0x302C8DC;
		constexpr std::uintptr_t contextSlot = 0x3027EA0;
		constexpr std::uintptr_t ringIndex = 0x3027A00;
		constexpr std::uintptr_t ringBuffers = 0x3027A08;
		constexpr std::uintptr_t ringScratch = 0x302AC58;
		constexpr std::uintptr_t allocateCall = 0x1308A48;
		constexpr std::uintptr_t allocateTarget = 0xD6C8A0;
		constexpr std::uintptr_t copyCall = 0x1308A6A;
		constexpr std::uintptr_t copyTarget = 0x130A030;
		constexpr std::uintptr_t shapeUpload = 0x1308A36;
		constexpr std::uintptr_t endCall = 0xD6C8F9;
		constexpr std::uintptr_t lockShape = 0xC723C0;
		constexpr std::uintptr_t unlockShape = 0xC72420;
		constexpr std::uintptr_t sleepCall = 0xD6C95B;
		constexpr std::uintptr_t sleepImport = 0x1509500;

		using Draw = std::intptr_t (*)(void*, std::uintptr_t, char);
		using Prepare = void (*)(RE::NiSkinInstance*, const RE::NiTransform*);
		using Allocate = void* (*)(void*, UINT, UINT*);
		using Copy = int (*)(void*, std::size_t, const void*, std::size_t);
		using Result = PaletteCache::Result;
		std::uintptr_t base{};
		Draw originalDraw{};
		Prepare originalPrepare{};
#ifdef SRO_DIAGNOSTICS
		Allocate originalAllocate{};
		decltype(&Sleep) originalSleep{};

		std::int64_t Tick()
		{
			LARGE_INTEGER qpc;
			QueryPerformanceCounter(&qpc);
			return qpc.QuadPart;
		}
#endif

		struct Counts
		{
			unsigned verified{}, mismatches{}, shaderMismatches{};
			LightingStats lighting;
#if defined(SRO_DIAGNOSTICS) || defined(SRO_CROWD_CPU)
			unsigned calls{};
#endif
#ifdef SRO_DIAGNOSTICS
			unsigned uploads{}, reusedPrevious{}, drawHits{}, crossDrawHits{}, fallbacks{};
			unsigned simdUpdates{}, simdBones{}, nativePrepares{}, sameFrame{};
			unsigned requests{}, wraps{}, rotations{}, exhausted{}, sleeps{};
			std::uint64_t bytes{};
			std::uint64_t reusedBytes{};
			unsigned reusedMeshes{};
			unsigned selections{}, vertexHits{}, pixelHits{};
			int crowdCPU{ -1 };
			int jobCount{};
			std::int64_t sleepTicks{};
			HRESULT poolStatus{ S_FALSE };
#endif
		};

		// Only the render thread consumes the events and owns the CSV.
		class RenderMode
		{
		public:
#ifdef SRO_DIAGNOSTICS
			~RenderMode()
			{
				for (auto event : events_) {
					if (event) {
						CloseHandle(event);
					}
				}
			}
#endif

			bool Start(Mode lastSupported)
			{
				mode_ = StartupMode(lastSupported);
#ifdef SRO_DIAGNOSTICS
				auto directory = SKSE::log::log_directory();
				if (!directory) {
					return false;
				}

				const auto pid = GetCurrentProcessId();
				eventCount_ = static_cast<DWORD>(lastSupported) + 1;
				for (std::size_t i = 0; i < eventCount_; ++i) {
					const auto name = std::format("Local\\SkyEngine-Palette-{}-{}", pid, names[i]);
					events_[i] = CreateEventA(nullptr, FALSE, FALSE, name.c_str());
					if (!events_[i] || GetLastError() == ERROR_ALREADY_EXISTS) {
						return false;
					}
				}

				const auto path = *directory / std::format("skyengine-palette-{}-{}.csv", pid, Tick());
				file_.reset(_wfsopen(path.c_str(), L"wb", _SH_DENYWR));
				if (!file_) {
					return false;
				}
				return std::fputs("draw,start_qpc,end_qpc,mode,available,calls,uploads,reused_previous,"
					"draw_hits,cross_draw_hits,fallbacks,simd_updates,simd_bones,verified,mismatches,"
					"native_prepares,same_frame,simd_blocked,geometry_available,dynamic_requests,dynamic_bytes,"
					"dynamic_wraps,pool_rotations,pool_exhausted,pool_status,buffer_sleeps,buffer_sleep_qpc,"
					"mesh_hits,mesh_reused_bytes,selections,vs_hits,ps_hits,shader_mismatches,"
					"lighting_writes,lighting_hits,lighting_binds,lighting_skips,lighting_error,lighting_recovery_error,crowd_cpu,preferred_jobs\n",
					file_.get()) >= 0;
#else
				return true;
#endif
			}

			const char* ModeName() const { return names[static_cast<std::size_t>(mode_)]; }

			Mode Begin()
			{
#ifdef SRO_DIAGNOSTICS
				const auto result = WaitForMultipleObjects(eventCount_, events_.data(), FALSE, 0);
				if (result < eventCount_) {
					mode_ = static_cast<Mode>(result);
				} else if (result != WAIT_TIMEOUT) {
					mode_ = Mode::Native;
				}
#endif
				return mode_;
			}

#ifdef SRO_DIAGNOSTICS
			void Finish(std::int64_t start, std::int64_t end, bool available, const Counts& counts, bool blocked)
			{
				++draw_;
				if (!file_) {
					return;
				}

				const auto written = std::fprintf(file_.get(), "%llu,%lld,%lld,%s,%d,%u,%u,%u,%u,%u,%u,"
					"%u,%u,%u,%u,%u,%u,%d,%d,%u,%llu,%u,%u,%u,%ld,%u,%lld,%u,%llu,%u,%u,%u,%u,"
					"%u,%u,%u,%u,%ld,%ld,%d,%d\n",
					draw_, start, end, ModeName(), static_cast<int>(available),
					counts.calls, counts.uploads, counts.reusedPrevious, counts.drawHits, counts.crossDrawHits, counts.fallbacks,
					counts.simdUpdates, counts.simdBones, counts.verified, counts.mismatches, counts.nativePrepares,
					counts.sameFrame, static_cast<int>(blocked), static_cast<int>(originalAllocate != nullptr),
					counts.requests, counts.bytes, counts.wraps, counts.rotations, counts.exhausted,
					counts.poolStatus, counts.sleeps, counts.sleepTicks, counts.reusedMeshes, counts.reusedBytes,
					counts.selections, counts.vertexHits, counts.pixelHits, counts.shaderMismatches,
					counts.lighting.writes, counts.lighting.reused, counts.lighting.binds, counts.lighting.mismatchedLayout,
					counts.lighting.uploadError, counts.lighting.recoveryError, counts.crowdCPU, counts.jobCount);
				if (written < 0 || (draw_ % 60 == 0 && std::fflush(file_.get()) != 0)) {
					file_.reset();
					SKSE::log::warn("Palette diagnostics write failed");
				}
			}
#endif

		private:
			static constexpr std::array names{ "off", "draw", "reuse", "verify", "simd", "pool", "mesh",
				"audit", "lookup", "material", "lighting", "utility", "hints", "hot", "constants", "crowd", "update", "jobs" };
			static_assert(static_cast<std::size_t>(Mode::Jobs) + 1 == names.size());
			Mode mode_{ Mode::Native };
#ifdef SRO_DIAGNOSTICS
			std::array<HANDLE, names.size()> events_{};
			DWORD eventCount_{};
			std::uint64_t draw_{};
			std::unique_ptr<FILE, decltype(&std::fclose)> file_{ nullptr, std::fclose };
#endif
		};

		ID3D11DeviceContext* CurrentContext()
		{
			return *reinterpret_cast<ID3D11DeviceContext**>(base + contextSlot);
		}

		bool MatchesCode(std::uintptr_t rva, std::size_t length, std::uint64_t expected);

		bool SupportsGeometryPool()
		{
			// Check the dynamic shape's allocate/copy/unmap sequence, allocator
			// (including its Sleep call), unmap helper and native slot creation.
			return MatchesCode(0x1308A31, 0x55, 0x9220840be08f3ee9ull) &&
				MatchesCode(allocateTarget, 0x137, 0x76a778aa05c1499dull) &&
				MatchesCode(0xD6C9E0, 0x22, 0x81ebc26ddaa9b727ull) &&
				MatchesCode(0xD7237C, 0x9C, 0x546600046dffd3c8ull) &&
				*reinterpret_cast<decltype(&Sleep)*>(base + sleepImport) != nullptr;
		}

		GeometryRing CurrentGeometryRing()
		{
			constexpr auto n = GeometryRing::slots;
			return {
				std::span<ID3D11Buffer*, n>(reinterpret_cast<ID3D11Buffer**>(base + 0x3025F18), n),
				std::span<ID3D11Query*, n>(reinterpret_cast<ID3D11Query**>(base + 0x3026168), n),
				std::span<std::uint8_t, n>(reinterpret_cast<std::uint8_t*>(base + 0x3026164), n),
				*reinterpret_cast<const UINT*>(base + 0x3025F30),
				*reinterpret_cast<const UINT*>(base + 0x3025F34)
			};
		}

		bool SupportsPoseReplacement()
		{
			// Check after plugins have loaded, including both math operators.
			return MatchesCode(prepareTarget, 0x26E, 0xed8094d674bf895eull) &&
				MatchesCode(0x2AB750, 0xF7, 0x16fb54bac8067471ull) &&
				MatchesCode(0x185E80, 0x189, 0x369bc1e161ef67b1ull);
		}

		bool HasBuffers(const RE::NiSkinInstance& skin)
		{
			static_assert(Pose::bytesPerBone == PaletteCache::bytesPerBone);
			const auto bones = skin.skinData ? skin.skinData->bones : 0;
			return bones && skin.numMatrices == bones && skin.numRegisters == 3 &&
				bones <= skin.allocatedSize / PaletteCache::bytesPerBone &&
				bones <= PaletteCache::nativeBufferBytes / PaletteCache::bytesPerBone &&
				skin.boneMatrices && skin.prevBoneMatrices && skin.boneMatrices != skin.prevBoneMatrices;
		}

		class PoseExperiment
		{
		public:
			void BeginDraw(Mode mode)
			{
				if (mode == previousMode_ || state_ == State::Blocked) {
					return;
				}
				previousMode_ = mode;
				if (mode != Mode::Simd && mode != Mode::Verify) {
					state_ = State::Native;
				} else if (!SupportsPoseReplacement()) {
					state_ = State::Blocked;
					SKSE::log::warn("Palette SIMD disabled for this session, native pose code has changed");
				} else {
					state_ = State::Checking;
				}
			}

			void FinishDraw(const Counts& counts)
			{
				if (state_ == State::Checking && previousMode_ == Mode::Simd && counts.verified) {
					state_ = State::Ready;
				}
				if (counts.mismatches) {
					SKSE::log::warn("Palette SIMD disabled for this session, pose or motion history mismatch");
				}
			}

			bool Blocked() const { return state_ == State::Blocked; }

			bool TryPrepare(RE::NiSkinInstance& skin, const RE::NiTransform* transform, Counts& counts, Mode selected)
			{
				if (state_ == State::Native || state_ == State::Blocked || !transform) {
					return false;
				}

				auto* lock = reinterpret_cast<CRITICAL_SECTION*>(&skin.lock);
				if (!TryEnterCriticalSection(lock)) {
					return false;
				}
				const auto release = SKSE::stl::scope_exit([lock] { LeaveCriticalSection(lock); });
				// Skyrim owns allocation, resizing and the first pose after a size change.
				if (!HasBuffers(skin) || !skin.boneWorldTransforms || !skin.skinData->boneData || !skin.rootParent) {
					return false;
				}
				const auto frame = *reinterpret_cast<const std::uint32_t*>(base + poseFrame);
				if (skin.frameID == frame) {
#ifdef SRO_DIAGNOSTICS
					++counts.sameFrame;
#endif
					return true;
				}

				if (state_ == State::Checking) {
					Verify(skin, transform, frame, counts);
				} else {
					if (selected >= Mode::Hot) {
						PrefetchTransforms(skin);
					}
					Pose::Update(skin, frame);
#ifdef SRO_DIAGNOSTICS
					++counts.simdUpdates;
					counts.simdBones += skin.numMatrices;
#endif
				}
				return true;
			}

		private:
			// Called with the skin lock held and the same bounds as Pose::Calculate.
			static void PrefetchTransforms(const RE::NiSkinInstance& skin)
			{
				const auto* transforms = skin.boneWorldTransforms;
				for (std::uint32_t i = 0; i < skin.numMatrices; ++i) {
					if (const auto* world = transforms[i]) {
						_mm_prefetch(reinterpret_cast<const char*>(world), _MM_HINT_T0);
						_mm_prefetch(reinterpret_cast<const char*>(&world->scale), _MM_HINT_T0);
					}
				}
			}

			void Verify(RE::NiSkinInstance& skin, const RE::NiTransform* transform, std::uint32_t frame, Counts& counts)
			{
				const auto size = skin.numMatrices * Pose::bytesPerBone;
				std::memcpy(before_.data(), skin.boneMatrices, size);
				std::memcpy(candidate_.data(), before_.data(), size);
				Pose::Calculate(skin, candidate_.data());

				// The native function recursively enters this CRITICAL_SECTION.
				// Only its output is visible to the renderer during validation.
				originalPrepare(&skin, transform);
				++counts.verified;
				if (!HasBuffers(skin) || skin.frameID != frame || skin.numMatrices * Pose::bytesPerBone != size ||
					std::memcmp(skin.boneMatrices, candidate_.data(), size) != 0 ||
					std::memcmp(skin.prevBoneMatrices, before_.data(), size) != 0) {
					++counts.mismatches;
					state_ = State::Blocked;
				}
			}

			enum class State { Native, Checking, Ready, Blocked };
			State state_{ State::Native };
			Mode previousMode_{ Mode::Native };
			std::array<std::byte, PaletteCache::nativeBufferBytes> before_, candidate_;
		};

		using Select = bool (*)(RE::BSShader*, std::uint32_t, std::uint32_t, std::uint8_t);
		constexpr std::uintptr_t selectTarget = 0x131FBD0;
		constexpr std::array<std::uintptr_t, 3> selectCalls{ 0x12F1A00, 0x12FECDD, 0x130E00F };
		constexpr std::uintptr_t bindVertex = 0xD6F9B0;
		constexpr std::uintptr_t bindPixel = 0xD6FD60;
		constexpr std::uintptr_t rendererAddress = 0x3028490;

		bool SupportsLookup()
		{
			// SetupTechnique in the lighting, effect and utility shaders.
			return MatchesCode(selectCalls[0], 5, 0xf30010feeda69b55ull) &&
				MatchesCode(selectCalls[1], 5, 0x417790ec44662b75ull) &&
				MatchesCode(selectCalls[2], 5, 0x77cde18d1605aa97ull) &&
				MatchesCode(selectTarget, 0x106, 0x1c4788b86e77424dull) &&
				MatchesCode(bindVertex, 14, 0xfdbda6f902326495ull) &&
				MatchesCode(bindPixel, 14, 0x1d29c5ec8d3f09a9ull);
		}

		class ShaderSelection
		{
		public:
			void BeginDraw(Mode mode)
			{
				if (state_ == State::Blocked) {
					return;
				}
				if (mode == Mode::Audit) {
					state_ = State::Checking;
				} else {
					state_ = mode == Mode::Lookup ? State::Ready : State::Native;
				}
			}

			bool TryBind(RE::BSShader& shader, std::uint32_t vertex, std::uint32_t pixel, bool vertexOnly, Counts& counts)
			{
				if (state_ == State::Native || state_ == State::Blocked) {
					return false;
				}

#ifdef SRO_DIAGNOSTICS
				++counts.selections;
				auto* vs = vertexSlots_.Find(shader.vertexShaders, vertex, counts.vertexHits);
				auto* ps = vertexOnly ? nullptr : pixelSlots_.Find(shader.pixelShaders, pixel, counts.pixelHits);
#else
				auto* vs = vertexSlots_.Find(shader.vertexShaders, vertex);
				auto* ps = vertexOnly ? nullptr : pixelSlots_.Find(shader.pixelShaders, pixel);
#endif
				if (state_ == State::Checking && (!IsCurrent(shader.vertexShaders, vertex, vs) ||
					(!vertexOnly && !IsCurrent(shader.pixelShaders, pixel, ps)))) {
					++counts.shaderMismatches;
					state_ = State::Blocked;
					return false;
				}
				if (!vs || (!vertexOnly && !ps)) {
					return false;
				}

				// Both setters update renderer dirty bits. A repeated technique
				// still needs the two native calls, including a null PS.
				auto* owner = reinterpret_cast<void*>(base + rendererAddress);
				using Setter = void (*)(void*, void*);
				reinterpret_cast<Setter>(base + bindVertex)(owner, vs);
				reinterpret_cast<Setter>(base + bindPixel)(owner, ps);
				return true;
			}

		private:
			template <class Set, class Shader>
			static bool IsCurrent(const Set& table, std::uint32_t id, Shader* candidate)
			{
				Shader key;
				key.id = id;
				const auto it = table.find(&key);
				return it == table.end() ? !candidate : *it == candidate;
			}

			enum class State { Native, Checking, Ready, Blocked };
			State state_{ State::Native };
			ShaderSlots<RE::BSGraphics::VertexShader> vertexSlots_;
			ShaderSlots<RE::BSGraphics::PixelShader> pixelSlots_;
		};

		LightingHooks::Path LightingPath(Mode mode)
		{
			if (mode >= Mode::Utility) {
				return LightingHooks::Path::Utility;
			}
			if (mode == Mode::Lighting) {
				return LightingHooks::Path::Geometry;
			}
			return mode == Mode::Material ? LightingHooks::Path::Material : LightingHooks::Path::Native;
		}

		// Modes are exposed as a contiguous prefix of the event table.
		// Check the dependency chain once for both the controls and hooks.
		Mode LastSupported()
		{
			if (!SupportsGeometryPool()) {
				return Mode::Simd;
			}
			if (!MatchesCode(lockShape, 0x24, 0xd65ac7adb8b3d006ull) ||
				!MatchesCode(unlockShape, 0x4E, 0x8248dc9234bca4b2ull) ||
				!MatchesCode(copyTarget, 0x60, 0x74d53685f791d05full) ||
				!MatchesCode(0xD6CAB0, 0x122, 0xca53ff7cd1d4055aull)) {
				return Mode::Pool;
			}
			if (!SupportsLookup()) {
				return Mode::Mesh;
			}

			const auto lighting = LightingHooks::Supported(base);
			if (lighting == LightingHooks::Path::Utility) {
#ifdef SRO_CROWD_JOBS
				// GetNumJobThreads, GetJobThread and the thread ID comparison
				// in ThreadIndByID on the checked 1.5.97 build.
				const auto fastest = MatchesRenderCode(base + 0xC32140, 0x71, 0x342985da393ee65ull) ?
					Mode::Jobs : Mode::Update;
#elif defined(SRO_CROWD_CPU)
				constexpr auto fastest = Mode::Update;
#else
				constexpr auto fastest = Mode::Constants;
#endif
				return MatchesPassLoop(base + passLoop) ? fastest : Mode::Utility;
			}
			if (lighting == LightingHooks::Path::Geometry) {
				return Mode::Lighting;
			}
			return lighting == LightingHooks::Path::Material ? Mode::Material : Mode::Lookup;
		}

#ifdef SRO_CROWD_JOBS
		JobAffinity::Workers CurrentJobs()
		{
			using GetThread = const RE::BSThread* (*)(unsigned);
			JobAffinity::Workers workers{};
			const auto count = reinterpret_cast<unsigned (*)()>(base + 0xC32140)();
			if (count != 16) {
				return workers;
			}
			const auto getThread = reinterpret_cast<GetThread>(base + 0xC32150);
			for (unsigned i = 0; i < workers.size(); ++i) {
				const auto* thread = getThread(i);
				if (thread) {
					workers[i] = { thread->thread, thread->threadID };
				}
			}
			return workers;
		}
#endif

		class Renderer
		{
		public:
			std::intptr_t Render(void* main, std::uintptr_t mode, char menu);
			bool Submit(RE::NiSkinInstance& skin, const RE::NiTransform* transform);
			void Prefetch(const RE::BSRenderPass& pass) const;
#ifdef SRO_DIAGNOSTICS
			void BeforeAllocate(UINT bytes);
			void RecordSleep(std::int64_t ticks);
#endif
			bool TryReuse(void* shape, UINT& offset);
			void RecordCopy(GeometryReuse::Bytes bytes);
			void InvalidateGeometry() { geometry_.Invalidate(); }
			bool TrySelect(RE::BSShader& shader, std::uint32_t vertex, std::uint32_t pixel, bool vertexOnly)
			{
				return selection_.TryBind(shader, vertex, pixel, vertexOnly, counts_);
			}

			RenderMode renderMode;
			LightingHooks lighting;

		private:
			Result Bind(RE::NiSkinInstance& skin);

			ID3D11DeviceContext* context_{};
			PaletteCache cache_;
			PoseExperiment pose_;
			ShaderSelection selection_;
#ifdef SRO_DIAGNOSTICS
			GeometryPool pool_;
#endif
			GeometryReuse geometry_;
#ifdef SRO_CROWD_CPU
			using Scheduling = CrowdAffinity<SRO_CROWD_CPU>;
			Scheduling scheduling_;
#endif
#ifdef SRO_CROWD_JOBS
			JobAffinity jobs_;
			void ScheduleJobs();
#endif
			Mode drawMode_{ Mode::Native };
			bool reuseGeometry_{};
			Counts counts_;
			bool available_{};
		};

		Renderer renderer;
		thread_local Renderer* active = nullptr;

#ifdef SRO_CROWD_JOBS
		void Renderer::ScheduleJobs()
		{
			using Status = JobAffinity::Status;
			const bool wanted = drawMode_ == Mode::Jobs && scheduling_.Current() == Scheduling::Status::Preferred;
			const auto previous = jobs_.Current();
			if (wanted && previous == Status::Unrestricted) {
				jobs_.Select(CurrentJobs());
			} else if (!wanted && previous == Status::Preferred) {
				jobs_.Release();
			}
			switch (jobs_.Current()) {
			case Status::Preferred:
#ifdef SRO_DIAGNOSTICS
				counts_.jobCount = static_cast<int>(JobAffinity::processors.size());
#endif
				break;
			case Status::Unavailable:
#ifdef SRO_DIAGNOSTICS
				counts_.jobCount = -1;
#endif
				if (previous != Status::Unavailable) {
					SKSE::log::warn("Job CPU preferences unavailable or externally changed");
				}
				break;
			case Status::Unrestricted:
				break;
			}
		}
#endif

		std::intptr_t Renderer::Render(void* main, std::uintptr_t mode, char menu)
		{
			counts_ = {};
			context_ = CurrentContext();
			const auto selected = renderMode.Begin();
			const auto path = LightingPath(selected);
			const auto technique = path == LightingHooks::Path::Native ? selected : Mode::Lookup;
			const bool mesh = technique == Mode::Mesh || technique == Mode::Audit || technique == Mode::Lookup;
			const auto palette = selected == Mode::Pool || mesh ? Mode::Simd : selected;
			available_ = cache_.BeginDraw(context_, palette);
			drawMode_ = available_ ? selected : Mode::Native;
			selection_.BeginDraw(available_ ? technique : Mode::Native);
			const auto upload = selected == Mode::Constants || selected >= Mode::Update ?
				LightingUpload::Update : LightingUpload::Discard;
			lighting.BeginDraw(available_ ? context_ : nullptr, path, upload);
			reuseGeometry_ = mesh && available_;
			if (reuseGeometry_) {
				geometry_.Invalidate();
			}
			pose_.BeginDraw(available_ ? palette : Mode::Native);
#ifdef SRO_DIAGNOSTICS
			counts_.poolStatus = pool_.BeginDraw(selected == Mode::Pool ? context_ : nullptr);
			const auto start = Tick();
#endif
			active = this;
			const auto result = originalDraw(main, mode, menu);
			active = nullptr;
#ifdef SRO_DIAGNOSTICS
			const auto end = Tick();
#endif
			pose_.FinishDraw(counts_);
			counts_.lighting = lighting.FinishDraw();
#ifdef SRO_CROWD_CPU
			const auto selection = drawMode_ >= Mode::Crowd ? Scheduling::Selection::Adaptive : Scheduling::Selection::Off;
			const auto previous = scheduling_.Current();
			switch (scheduling_.FinishDraw(selection, counts_.calls)) {
			case Scheduling::Status::Preferred:
#ifdef SRO_DIAGNOSTICS
				counts_.crowdCPU = SRO_CROWD_CPU;
#endif
				break;
			case Scheduling::Status::Unavailable:
#ifdef SRO_DIAGNOSTICS
				counts_.crowdCPU = -2;
#endif
				if (previous != Scheduling::Status::Unavailable) {
					SKSE::log::warn("Crowd CPU preference unavailable or externally changed on LP {}, previous status {}", SRO_CROWD_CPU, static_cast<int>(previous));
				}
				break;
			case Scheduling::Status::Unrestricted:
				break;
			}
#endif
#ifdef SRO_CROWD_JOBS
			ScheduleJobs();
#endif
			const auto& stats = counts_.lighting;
			if (FAILED(stats.uploadError) || stats.writes != stats.binds) {
				SKSE::log::warn("Lighting cache disabled: upload {}, restore {}, writes {}, binds {}",
					stats.uploadError, stats.recoveryError, stats.writes, stats.binds);
			}
			if (counts_.shaderMismatches) {
				SKSE::log::warn("Shader slot hints disabled for this session, technique mismatch");
			}
#ifdef SRO_DIAGNOSTICS
			renderMode.Finish(start, end, available_, counts_, pose_.Blocked());
#endif
			return result;
		}

		void Renderer::Prefetch(const RE::BSRenderPass& pass) const
		{
			if (drawMode_ < Mode::Hints) {
				return;
			}

			const auto hint = [](const void* address) {
				_mm_prefetch(static_cast<const char*>(address), _MM_HINT_T0);
			};

			// The 72-byte record commonly straddles two cache lines. Hint
			// both the header and the links, without reading the next pass.
			if (const auto* next = pass.passGroupNext) {
				hint(next);
				hint(&next->sceneLights);
			}
			if (pass.numLights && pass.sceneLights) {
				hint(pass.sceneLights);
			}
			if (const auto* shape = pass.geometry) {
				hint(&shape->skinInstance);
				hint(&shape->world);
				hint(&shape->previousWorld);
				hint(&shape->alphaProperty);
				hint(&shape->vertexDesc);
				hint(shape);
			}
			if (const auto* property = pass.shaderProperty) {
				hint(&property->material);
				hint(property);
			}
		}

		void HintPass(const RE::BSRenderPass* pass)
		{
			if (active && pass) {
				active->Prefetch(*pass);
			}
		}

		// The seven bytes are the two MOVs for pass and render flags in
		// the group traversal. Retain the original CALL and stack layout,
		// including any hooks at the entry to RenderPassImmediately.
		struct PassLoop : Xbyak::CodeGenerator
		{
			explicit PassLoop(void* memory) : CodeGenerator(passBytes, memory)
			{
				mov(rcx, rbx);
				mov(rax, reinterpret_cast<std::uintptr_t>(&HintPass));
				call(rax);
				mov(edx, ptr[r13]);
				mov(r9d, r12d);
				mov(rax, base + passLoop + 7);
				jmp(rax);
				ready();
			}
		};

		bool Renderer::TryReuse(void* shape, UINT& offset)
		{
			if (!reuseGeometry_ || context_ != CurrentContext()) {
				return false;
			}

			using Lock = const std::byte* (*)(void*);
			using Unlock = void (*)(void*);
			const auto* data = reinterpret_cast<Lock>(base + lockShape)(shape);
			const auto unlock = SKSE::stl::scope_exit([shape] {
				reinterpret_cast<Unlock>(base + unlockShape)(shape);
			});
			const auto size = *reinterpret_cast<const UINT*>(static_cast<const std::byte*>(shape) + 0x170);
			if (!data || !size || size > GeometryRing::capacity) {
				return false;
			}

			const auto hit = geometry_.Find(CurrentGeometryRing(), { data, size });
			if (!hit) {
				return false;
			}
			offset = *hit;
#ifdef SRO_DIAGNOSTICS
			++counts_.reusedMeshes;
			counts_.reusedBytes += size;
#endif
			return true;
		}

		void Renderer::RecordCopy(GeometryReuse::Bytes bytes)
		{
			if (reuseGeometry_ && context_ == CurrentContext()) {
				geometry_.Record(CurrentGeometryRing(), bytes);
			}
		}

#ifdef SRO_DIAGNOSTICS
		void Renderer::BeforeAllocate(UINT bytes)
		{
			++counts_.requests;
			counts_.bytes += bytes;
			const auto ring = CurrentGeometryRing();
			if (!ring.Wraps(bytes)) {
				return;
			}
			++counts_.wraps;
			if (counts_.poolStatus != S_OK || CurrentContext() != context_) {
				return;
			}

			using Rotation = GeometryPool::Rotation;
			switch (pool_.BeforeAllocate(ring, bytes)) {
			case Rotation::Native:
				break;
			case Rotation::Exchanged:
				++counts_.rotations;
				break;
			case Rotation::Exhausted:
				++counts_.exhausted;
				break;
			case Rotation::Incompatible:
			case Rotation::QueryFailed:
				counts_.poolStatus = pool_.Status();
				SKSE::log::warn("Dynamic geometry pool disabled, HRESULT {}", counts_.poolStatus);
				break;
			}
		}

		void Renderer::RecordSleep(std::int64_t ticks)
		{
			++counts_.sleeps;
			counts_.sleepTicks += ticks;
		}
#endif

		Result Renderer::Bind(RE::NiSkinInstance& skin)
		{
			if (!available_ || CurrentContext() != context_) {
				return Result::Fallback;
			}

			auto& next = *reinterpret_cast<UINT*>(base + ringIndex);
			auto** buffers = reinterpret_cast<ID3D11Buffer**>(base + ringBuffers);
			if (next >= 4 || !buffers[next] || !buffers[(next + 1) & 3]) {
				return Result::Fallback;
			}

			{
				auto* lock = reinterpret_cast<CRITICAL_SECTION*>(&skin.lock);
				if (!TryEnterCriticalSection(lock)) {
					return Result::Fallback;
				}
				const auto release = SKSE::stl::scope_exit([lock] { LeaveCriticalSection(lock); });
				if (!HasBuffers(skin)) {
					return Result::Fallback;
				}

				const auto size = skin.numMatrices * Pose::bytesPerBone;
				cache_.Stage(reinterpret_cast<std::uintptr_t>(&skin),
					{ static_cast<const std::byte*>(skin.boneMatrices), size },
					{ static_cast<const std::byte*>(skin.prevBoneMatrices), size });
			}

			const auto result = cache_.BindStaged();
			if (result != Result::Fallback) {
				// Mirror the two native slot allocations, including the final scratch pointer.
				*reinterpret_cast<ID3D11Buffer**>(base + ringScratch) = buffers[(next + 1) & 3];
				next = (next + 2) & 3;
			}
			return result;
		}

		bool Renderer::Submit(RE::NiSkinInstance& skin, const RE::NiTransform* transform)
		{
#if defined(SRO_DIAGNOSTICS) || defined(SRO_CROWD_CPU)
			++counts_.calls;
#endif
			if (drawMode_ >= Mode::Hot) {
				cache_.PrefetchEntry(reinterpret_cast<std::uintptr_t>(&skin));
			}
			if (!available_ || !pose_.TryPrepare(skin, transform, counts_, drawMode_)) {
				originalPrepare(&skin, transform);
#ifdef SRO_DIAGNOSTICS
				++counts_.nativePrepares;
#endif
			}
			if (!available_) {
				return false;
			}
			const auto result = Bind(skin);
#ifdef SRO_DIAGNOSTICS
			switch (result) {
			case Result::Uploaded:
				++counts_.uploads;
				break;
			case Result::ReusedPrevious:
				++counts_.reusedPrevious;
				break;
			case Result::DrawHit:
				++counts_.drawHits;
				break;
			case Result::CrossDrawHit:
				++counts_.crossDrawHits;
				break;
			case Result::Fallback:
				++counts_.fallbacks;
				break;
			}
#endif
			return result != Result::Fallback;
		}

		bool SelectHook(RE::BSShader* shader, std::uint32_t vertex, std::uint32_t pixel, std::uint8_t vertexOnly)
		{
			if (active && shader && active->TrySelect(*shader, vertex, pixel, vertexOnly != 0)) {
				return true;
			}
			return reinterpret_cast<Select>(base + selectTarget)(shader, vertex, pixel, vertexOnly);
		}

		std::intptr_t DrawHook(void* main, std::uintptr_t mode, char menu)
		{
			static thread_local bool drawing = false;
			const auto* game = RE::Main::GetSingleton();
			if (drawing || !game || game->threadID != GetCurrentThreadId()) {
				auto* outer = std::exchange(active, nullptr);
				const auto restore = SKSE::stl::scope_exit([outer] { active = outer; });
				return originalDraw(main, mode, menu);
			}
			drawing = true;
			const auto reset = SKSE::stl::scope_exit([] {
				active = nullptr;
				drawing = false;
			});
			return renderer.Render(main, mode, menu);
		}

#ifdef SRO_DIAGNOSTICS
		void* AllocateHook(void* owner, UINT bytes, UINT* offset)
		{
			if (active && offset && owner == reinterpret_cast<void*>(base + 0x3028490)) {
				auto* outer = std::exchange(active, nullptr);
				outer->BeforeAllocate(bytes);
				active = outer;
			}
			return originalAllocate(owner, bytes, offset);
		}
#endif

		int CopyHook(void* dest, std::size_t capacity, const void* src, std::size_t bytes)
		{
			const auto result = reinterpret_cast<Copy>(base + copyTarget)(dest, capacity, src, bytes);
			if (active && result == 0 && dest && src && bytes == capacity && bytes <= GeometryRing::capacity) {
				active->RecordCopy({ static_cast<const std::byte*>(src), bytes });
			}
			return result;
		}

		void STDMETHODCALLTYPE EndGeometryPage(ID3D11DeviceContext* context, ID3D11Asynchronous* query)
		{
			renderer.InvalidateGeometry();
			context->End(query);
		}

		bool ReuseGeometry(void* shape, UINT* offset)
		{
			return active && active->TryReuse(shape, *offset);
		}

#ifdef SRO_DIAGNOSTICS
		void WINAPI SleepHook(DWORD milliseconds)
		{
			if (!active) {
				return originalSleep(milliseconds);
			}
			const auto start = Tick();
			originalSleep(milliseconds);
			active->RecordSleep(Tick() - start);
		}
#endif

		bool PrepareHook(RE::NiSkinInstance* skin, const RE::NiTransform* transform)
		{
			auto* owner = std::exchange(active, nullptr);
			const auto restore = SKSE::stl::scope_exit([owner] { active = owner; });
			if (owner && skin) {
				return owner->Submit(*skin, transform);
			}
			originalPrepare(skin, transform);
			return false;
		}

		bool MatchesCode(std::uintptr_t rva, std::size_t length, std::uint64_t expected)
		{
			return MatchesRenderCode(base + rva, length, expected);
		}

		// Entered after the dynamic shape's null check. The original function
		// already reserved shadow space and holds the shape in R13. Both paths
		// return to Skyrim before it decides which skin partitions to draw.
		struct GeometryUpload : Xbyak::CodeGenerator
		{
			explicit GeometryUpload(void* memory) : CodeGenerator(geometryBytes, memory)
			{
				Xbyak::Label native;
				mov(rcx, rax);
				lea(rdx, ptr[rsp + 0x54]);
				mov(rax, reinterpret_cast<std::uintptr_t>(&ReuseGeometry));
				call(rax);
				test(al, al);
				jz(native);
				mov(rax, base + 0x1308A86);
				jmp(rax);

				L(native);
				lea(r8, ptr[rsp + 0x54]);
				mov(edx, ptr[r13 + 0x170]);
				mov(rax, base + 0x1308A41);
				jmp(rax);
				ready();
			}
		};

		// Entered by JMP with the hook result in AL and the native stack intact.
		// Both paths keep Skyrim's original TLS restore and register epilogue.
		struct Continuation : Xbyak::CodeGenerator
		{
			explicit Continuation(void* memory) : CodeGenerator(continuationBytes, memory)
			{
				Xbyak::Label native;
				test(al, al);
				jz(native);
				mov(rax, base + 0x131F78F);
				jmp(rax);
				L(native);
				mov(rdi, ptr[rbp + 0x48]);
				mov(r12, ptr[rbp + 0x50]);
				mov(rax, base + 0x131F6B8);
				jmp(rax);
				ready();
			}
		};
	}

	LightingHooks* LightingHooks::Current()
	{
		return active ? &active->lighting : nullptr;
	}

	void Install()
	{
		auto& trampoline = SKSE::GetTrampoline();
		base = REL::Module::get().base();
		constexpr std::array<unsigned char, 5> stockDraw{ 0xE8, 0x2E, 0, 0, 0 };
		if (REL::Module::get().version() != REL::Version(1, 5, 97, 0) ||
			trampoline.free_size() < trampolineBytes ||
			std::memcmp(reinterpret_cast<const void*>(base + drawCall), stockDraw.data(), stockDraw.size()) != 0 ||
			!MatchesCode(0x131F630, 0x17B, 0x17ee202aa4c5e8ddull) ||
			!MatchesCode(0xD6FFD0, 0x79, 0xfe1c5cdc4dba72c3ull)) {
			SKSE::log::warn("Palette cache unavailable, unsupported runtime, modified renderer or insufficient trampoline");
			return;
		}
		// Only diagnostics can change the active path after installation.
#ifdef SRO_DIAGNOSTICS
		const auto supported = LastSupported();
#else
		const auto supported = StartupMode(LastSupported());
#endif
		const auto lighting = LightingPath(supported);
		if (!renderer.renderMode.Start(supported)) {
			SKSE::log::warn("Palette cache unavailable, failed to initialize controls or CSV");
			return;
		}

		originalDraw = reinterpret_cast<Draw>(base + drawTarget);
		originalPrepare = reinterpret_cast<Prepare>(base + prepareTarget);
		auto* target = trampoline.allocate(continuationBytes);
		Continuation continuation(target);
		FlushInstructionCache(GetCurrentProcess(), target, continuation.getSize());
		trampoline.write_call<5>(base + prepareCall, PrepareHook);
		trampoline.write_branch<6>(base + prepareCall + 5, reinterpret_cast<std::uintptr_t>(target));
#ifdef SRO_DIAGNOSTICS
		if (supported >= Mode::Pool) {
			originalAllocate = reinterpret_cast<Allocate>(base + allocateTarget);
			originalSleep = *reinterpret_cast<decltype(&Sleep)*>(base + sleepImport);
			trampoline.write_call<6>(base + sleepCall, SleepHook);
			trampoline.write_call<5>(base + allocateCall, AllocateHook);
		} else {
			SKSE::log::warn("Dynamic geometry hooks unavailable, renderer code changed");
		}
#endif
		if (supported >= Mode::Mesh) {
			auto* upload = trampoline.allocate(geometryBytes);
			GeometryUpload geometry(upload);
			FlushInstructionCache(GetCurrentProcess(), upload, geometry.getSize());
			trampoline.write_call<6>(base + endCall, EndGeometryPage);
			trampoline.write_call<5>(base + copyCall, CopyHook);
			trampoline.write_branch<6>(base + shapeUpload, reinterpret_cast<std::uintptr_t>(upload));
		} else {
			SKSE::log::warn("Dynamic mesh reuse unavailable, renderer code changed");
		}
		if (supported >= Mode::Lookup) {
			for (auto call : selectCalls) {
				trampoline.write_call<5>(base + call, SelectHook);
			}
		} else {
			SKSE::log::warn("Shader slot experiment unavailable, renderer code changed");
		}
		LightingHooks::Install(trampoline, base, lighting);
		if (supported >= Mode::Hints) {
			auto* memory = trampoline.allocate(passBytes);
			PassLoop prefetch(memory);
			FlushInstructionCache(GetCurrentProcess(), memory, prefetch.getSize());
			trampoline.write_branch<6>(base + passLoop, reinterpret_cast<std::uintptr_t>(memory));
		} else if (lighting == LightingHooks::Path::Utility) {
			SKSE::log::warn("Render pass prefetch unavailable, group traversal changed");
		}
		if (lighting != LightingHooks::Path::Utility) {
			SKSE::log::warn("Lighting hooks limited by renderer compatibility, highest mode {}", static_cast<int>(supported));
		}
		trampoline.write_call<5>(base + drawCall, DrawHook);
		SKSE::log::info("Palette cache installed, initial mode {} with native validation, PID {}",
			renderer.renderMode.ModeName(), GetCurrentProcessId());
	}
}
