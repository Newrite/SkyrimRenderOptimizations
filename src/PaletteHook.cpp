#include "PaletteHook.h"
#include "BoneLimitExtender.h"
#ifdef SRO_BONE_LIMIT_EXTENDER
#	include "BoneLimitRingGate.h"
#endif
#include "GeometryCode.h"
#include "GeometryPool.h"
#include "GeometryReuse.h"
#ifdef SRO_INSTALL_DIAGNOSTICS
#	include "InstallDiagnostics.h"
#endif
#include "LightingHooks.h"
#include "RenderCode.h"
#include "RenderMode.h"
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
#include <cstring>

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
#ifdef SRO_BONE_LIMIT_EXTENDER
		bool boneLimitExtenderPalettes{};
		BoneLimitRingGate boneLimitRing;

		bool CommitBoneLimitRing()
		{
			auto& next = *reinterpret_cast<UINT*>(base + ringIndex);
			std::span<ID3D11Buffer* const, 4> slots(reinterpret_cast<ID3D11Buffer**>(base + ringBuffers), 4);
			auto& scratch = *reinterpret_cast<ID3D11Buffer**>(base + ringScratch);
			return boneLimitRing.TryCommit(next, slots, scratch);
		}
#endif
		Draw originalDraw{};
		Prepare originalPrepare{};
#ifdef SRO_DIAGNOSTICS
		Allocate originalAllocate{};
		decltype(&Sleep) originalSleep{};
#endif

		thread_local std::uint64_t retirementGeneration{};

		ID3D11DeviceContext* const& CurrentContext()
		{
			return *reinterpret_cast<ID3D11DeviceContext**>(base + contextSlot);
		}

		bool MatchesCode(std::uintptr_t rva, std::size_t length, std::uint64_t expected);

		bool SupportsGeometryPool()
		{
			// Allocator including End and Sleep, slot creation, and all known
			// consumers of the native vertex/index buffer array on 1.5.97.
			return CheckRenderRanges("geometryReserve", base, {
				{ allocateTarget, 0x137, 0x76a778aa05c1499dull },
				{ 0xD6C9E0, 0x22, 0x81ebc26ddaa9b727ull },
				{ 0xD6CA30, 0x22, 0xe1f2bc8b23035ff7ull },
				{ 0xD6CAB0, 0x122, 0xca53ff7cd1d4055aull },
				{ 0xD6CBE0, 0x278, 0xebf77aa6c12efc08ull },
				{ 0xD6CE60, 0x2CA, 0x9fec858a14818a23ull },
				{ 0xD6D5F0, 0x22, 0x27893b0c2f82591bull },
				{ 0xD6D620, 0x12A, 0x32bdd4c74d1304f1ull },
				{ 0xD6D750, 0x126, 0xa0443a1fd9fd4936ull },
				{ 0xD7237C, 0x9C, 0x546600046dffd3c8ull },
			}) &&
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
				*reinterpret_cast<const UINT*>(base + 0x3025F34),
				CurrentContext(), retirementGeneration
			};
		}

		bool SupportsPoseReplacement()
		{
			// Check after plugins have loaded, including both math operators.
			return CheckRenderRanges("poseCandidate", base, {
				{ prepareTarget, 0x26E, 0xed8094d674bf895eull },
				{ 0x2AB750, 0xF7, 0x16fb54bac8067471ull },
				{ 0x185E80, 0x189, 0x369bc1e161ef67b1ull },
			});
		}

		bool HasBuffers(const RE::NiSkinInstance& skin)
		{
			static_assert(Pose::bytesPerBone == PaletteCache::bytesPerBone);
			const auto bones = skin.skinData ? skin.skinData->bones : 0;
			return PaletteCache::FitsNativeBoneCount(bones) && skin.numMatrices == bones && skin.numRegisters == 3 &&
				bones <= skin.allocatedSize / PaletteCache::bytesPerBone &&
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
					SKSE::log::info("Palette SIMD enabled after {} verified poses", counts.verified);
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
			return CheckRenderRanges("shaderLookup", base, {
				{ selectCalls[0], 5, 0xf30010feeda69b55ull },
				{ selectCalls[1], 5, 0x417790ec44662b75ull },
				{ selectCalls[2], 5, 0x77cde18d1605aa97ull },
				{ selectTarget, 0x106, 0x1c4788b86e77424dull },
				{ bindVertex, 14, 0xfdbda6f902326495ull },
				{ bindPixel, 14, 0x1d29c5ec8d3f09a9ull },
			});
		}

		class ShaderSelection
		{
		public:
			void BeginDraw(Mode mode)
			{
#ifdef SRO_DIAGNOSTICS
				stats_ = {};
				if (state_ == State::Blocked) {
					return;
				}
				if (mode == Mode::Audit) {
					state_ = State::Checking;
					return;
				}
#endif
				state_ = mode == Mode::Lookup ? State::Ready : State::Native;
			}

#ifdef SRO_DIAGNOSTICS
			ShaderStats Stats() const { return stats_; }
#endif

			bool TryBind(RE::BSShader& shader, std::uint32_t vertex, std::uint32_t pixel, bool vertexOnly)
			{
#ifdef SRO_DIAGNOSTICS
				if (state_ == State::Native || state_ == State::Blocked) {
					return false;
				}

				++stats_.selections;
				auto* vs = vertexSlots_.Find(shader.vertexShaders, vertex, stats_.vertexHits);
				auto* ps = vertexOnly ? nullptr : pixelSlots_.Find(shader.pixelShaders, pixel, stats_.pixelHits);
				if (state_ == State::Checking && (!IsCurrent(shader.vertexShaders, vertex, vs) ||
					(!vertexOnly && !IsCurrent(shader.pixelShaders, pixel, ps)))) {
					++stats_.mismatches;
					state_ = State::Blocked;
					return false;
				}
#else
				if (state_ != State::Ready) {
					return false;
				}
				auto* vs = vertexSlots_.Find(shader.vertexShaders, vertex);
				auto* ps = vertexOnly ? nullptr : pixelSlots_.Find(shader.pixelShaders, pixel);
#endif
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
#ifdef SRO_DIAGNOSTICS
			template <class Set, class Shader>
			static bool IsCurrent(const Set& table, std::uint32_t id, Shader* candidate)
			{
				Shader key;
				key.id = id;
				const auto it = table.find(&key);
				return it == table.end() ? !candidate : *it == candidate;
			}

			ShaderStats stats_;
#endif
			enum class State { Native, Checking, Ready, Blocked };
			State state_{ State::Native };
			ShaderSlots<RE::BSGraphics::VertexShader> vertexSlots_;
			ShaderSlots<RE::BSGraphics::PixelShader> pixelSlots_;
		};

		HookSites InspectRenderer(std::uintptr_t sco)
		{
			constexpr GeometrySignature scoUpload{ 0xa2c6dd1b2038d3baull };
			constexpr std::uintptr_t uploadBlock = 0x1308A31;
			const bool stockUpload = CheckRenderRanges("geometryUpload", base, { { uploadBlock, 0x55, 0x9220840be08f3ee9ull } });
			const bool knownUpload = stockUpload || scoUpload.Matches(base + uploadBlock, sco);
			constexpr std::array<unsigned char, 5> stockDraw{ 0xE8, 0x2E, 0, 0, 0 };
			const bool draw = std::memcmp(reinterpret_cast<const void*>(base + drawCall), stockDraw.data(), stockDraw.size()) == 0;
			constexpr auto checkMesh = [] {
				return CheckRenderRanges("mesh", base, {
					{ lockShape, 0x24, 0xd65ac7adb8b3d006ull },
					{ unlockShape, 0x4E, 0x8248dc9234bca4b2ull },
					{ copyTarget, 0x60, 0x74d53685f791d05full }
				});
			};
#ifdef SRO_INSTALL_DIAGNOSTICS
			const bool ringCompatible = SupportsGeometryPool();
			const bool meshCompatible = checkMesh();
			SKSE::log::info("SRO preflight stage=DataLoaded stockUpload={} knownUpload={} SCOloaded={} SleepImportPresent={} "
				"geometryRingIndex={} geometryUsedBytes={} geometryReservePageBytes={}",
				stockUpload, knownUpload, sco != 0, *reinterpret_cast<decltype(&Sleep)*>(base + sleepImport) != nullptr,
				*reinterpret_cast<const UINT*>(base + 0x3025F30), *reinterpret_cast<const UINT*>(base + 0x3025F34),
				GeometryRing::capacity);
			CheckRenderRanges("draw", base, { { drawCall, 5, 0x76cc3cd6d46cc589ull } });
			ReportSunSites(base);
#	ifdef SRO_DISABLE_PASS_HINTS
			MatchesPassLoop(base + passLoop);
#	endif
#else
			const bool ringCompatible = knownUpload && SupportsGeometryPool();
			const bool meshCompatible = stockUpload && checkMesh();
#endif
			const bool stockPaletteSetter = CheckRenderRanges("palettes", base,
				{ { paletteSetter, paletteSetterBytes, paletteSetterStockHash } });
			const bool paletteBuffer = CheckRenderRanges("palettes", base, { { 0xD6FFD0, 0x79, 0xfe1c5cdc4dba72c3ull } });
			bool palette = stockPaletteSetter && paletteBuffer;
#ifdef SRO_BONE_LIMIT_EXTENDER
			if (!stockPaletteSetter && paletteBuffer && GetModuleHandleW(L"skyrimbonelimitfix.dll")) {
				const auto* game = RE::Main::GetSingleton();
				const auto renderThread = game ? game->threadID : 0;
				if (!renderThread) {
					SKSE::log::info("Bone Limit Extender palette path skipped, main thread ID unavailable at DataLoaded (callback thread {})",
						GetCurrentThreadId());
				} else if (SupportsBoneLimitExtender(base)) {
					// DataLoaded can run on a loader thread. DrawHook uses
					// Main::threadID to admit the engine's render thread.
					boneLimitRing.SetOwner(renderThread);
					boneLimitExtenderPalettes = true;
					palette = true;
					SKSE::log::info("Bone Limit Extender ring owner thread {}, DataLoaded callback thread {}",
						renderThread, GetCurrentThreadId());
				}
			}
#endif
			return {
				.draw = draw,
				.palette = palette,
				.pose = SupportsPoseReplacement(),
				.allocator = knownUpload && ringCompatible,
				.mesh = stockUpload && meshCompatible,
				.lookup = SupportsLookup(),
				.materials = LightingHooks::Supported(base),
#ifdef SRO_DISABLE_PASS_HINTS
				.passLoop = false
#else
				.passLoop = MatchesPassLoop(base + passLoop)
#endif
			};
		}

		Mode StartupPreset()
		{
#ifdef SRO_CROWD_JOBS
			// GetNumJobThreads, GetJobThread and the ThreadIndByID comparison.
			return MatchesCode(0xC32140, 0x71, 0x342985da393ee65ull) ? Mode::Jobs : Mode::Update;
#elif defined(SRO_CROWD_CPU)
			return Mode::Update;
#else
			return Mode::Constants;
#endif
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
			void RetirePage(ID3D11DeviceContext* context, ID3D11Asynchronous* query);
			void InvalidateGeometry() { geometry_.Invalidate(); }
			bool TrySelect(RE::BSShader& shader, std::uint32_t vertex, std::uint32_t pixel, bool vertexOnly)
			{
				return selection_.TryBind(shader, vertex, pixel, vertexOnly);
			}

			bool Start(const RenderPlan& plan)
			{
				plan_ = plan;
#ifdef SRO_DIAGNOSTICS
				const auto directory = SKSE::log::log_directory();
				return directory && renderMode_.Start(StartupPreset(), plan_, *directory);
#else
				renderMode_.SetPreset(StartupPreset());
				return true;
#endif
			}

			const char* PresetName() const { return renderMode_.ModeName(); }
			LightingHooks lighting;

		private:
			Result Bind(RE::NiSkinInstance& skin);

			ID3D11DeviceContext* context_{};
			RenderPlan plan_;
			RenderMode renderMode_;
			PaletteCache cache_;
			PoseExperiment pose_;
			ShaderSelection selection_;
			GeometryPool pool_;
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
			const auto selected = renderMode_.Begin();
			const bool immediate = context_ && context_->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE;
			drawMode_ = immediate ? selected : Mode::Native;

			const auto palette = drawMode_ >= Mode::Simd ? Mode::Simd : drawMode_;
			available_ = plan_.palettes && cache_.BeginDraw(context_, palette);
			pose_.BeginDraw(plan_.pose && available_ ? palette : Mode::Native);

			const auto technique = drawMode_ >= Mode::Lookup ? Mode::Lookup : drawMode_;
			selection_.BeginDraw(plan_.lookup ? technique : Mode::Native);
			const MaterialPaths materials{
				.lighting = plan_.materials.lighting && drawMode_ >= Mode::Material,
				.utility = plan_.materials.utility && drawMode_ >= Mode::Utility
			};
			const auto upload = drawMode_ == Mode::Constants || drawMode_ >= Mode::Update ?
				LightingUpload::Update : LightingUpload::Discard;
			lighting.BeginDraw(context_, materials, upload);

			reuseGeometry_ = plan_.mesh && drawMode_ >= Mode::Mesh;
			if (reuseGeometry_) {
				geometry_.Invalidate();
			}

			const bool reserve = plan_.allocator && (drawMode_ == Mode::Pool || drawMode_ >= Mode::Constants);
			const auto previousStatus = pool_.Status();
			const auto poolStatus = pool_.BeginDraw(reserve ? context_ : nullptr);
			if (FAILED(poolStatus) && poolStatus != previousStatus) {
				SKSE::log::warn("Dynamic geometry reserve unavailable, HRESULT {}", poolStatus);
			}
#ifdef SRO_DIAGNOSTICS
			counts_.poolStatus = poolStatus;
			counts_.reservePages = pool_.Pages();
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
			const auto selection = available_ && drawMode_ >= Mode::Crowd ? Scheduling::Selection::Adaptive : Scheduling::Selection::Off;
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
#ifdef SRO_DIAGNOSTICS
			counts_.shaders = selection_.Stats();
			if (counts_.shaders.mismatches) {
				SKSE::log::warn("Shader slot hints disabled for this session, technique mismatch");
			}
			renderMode_.Finish(start, end, available_, plan_.allocator, counts_, pose_.Blocked());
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
		}

		void Renderer::RecordSleep(std::int64_t ticks)
		{
			++counts_.sleeps;
			counts_.sleepTicks += ticks;
		}
#endif

		void Renderer::RetirePage(ID3D11DeviceContext* context, ID3D11Asynchronous* query)
		{
#ifdef SRO_DIAGNOSTICS
			++counts_.wraps;
#endif
			if (pool_.Status() != S_OK || context != context_ || context != CurrentContext()) {
				return;
			}

			const auto rotation = pool_.AfterEnd(CurrentGeometryRing(), query);
			using Rotation = GeometryPool::Rotation;
			if (rotation == Rotation::Incompatible || rotation == Rotation::QueryFailed) {
				SKSE::log::warn("Dynamic geometry reserve disabled, HRESULT {}", pool_.Status());
			}
#ifdef SRO_DIAGNOSTICS
			counts_.poolStatus = pool_.Status();
			counts_.rotations += rotation == Rotation::Exchanged;
			counts_.exhausted += rotation == Rotation::Exhausted;
#endif
		}

		Result Renderer::Bind(RE::NiSkinInstance& skin)
		{
			if (!available_ || CurrentContext() != context_) {
				return Result::Fallback;
			}

			auto& next = *reinterpret_cast<UINT*>(base + ringIndex);
			auto** buffers = reinterpret_cast<ID3D11Buffer**>(base + ringBuffers);
#ifdef SRO_BONE_LIMIT_EXTENDER
			if (boneLimitExtenderPalettes) {
				if (!boneLimitRing.Allowed()) {
					return Result::Fallback;
				}
			} else
#endif
			if (next >= 4 || !buffers[next] || !buffers[(next + 1) & 3]) {
				return Result::Fallback;
			}

			{
				auto* lock = reinterpret_cast<CRITICAL_SECTION*>(&skin.lock);
				if (!TryEnterCriticalSection(lock)) {
					return Result::Fallback;
				}
				const auto release = SKSE::stl::scope_exit([lock] { LeaveCriticalSection(lock); });
#if defined(SRO_DIAGNOSTICS) && defined(SRO_BONE_LIMIT_EXTENDER)
				if (boneLimitExtenderPalettes) {
					const auto bones = (std::max)(static_cast<UINT>(skin.numMatrices),
						skin.skinData ? static_cast<UINT>(skin.skinData->bones) : 0u);
					counts_.boneLimitMaxBones = (std::max)(counts_.boneLimitMaxBones, bones);
					counts_.boneLimitOverStock += bones > PaletteCache::nativeBoneLimit;
				}
#endif
				if (!HasBuffers(skin)) {
					return Result::Fallback;
				}

				const auto size = skin.numMatrices * Pose::bytesPerBone;
				cache_.Stage(reinterpret_cast<std::uintptr_t>(&skin),
					{ static_cast<const std::byte*>(skin.boneMatrices), size },
					{ static_cast<const std::byte*>(skin.prevBoneMatrices), size });
			}

#ifdef SRO_BONE_LIMIT_EXTENDER
			if (boneLimitExtenderPalettes) {
				bool rejected{};
				const auto result = cache_.BindStagedAfter(CommitBoneLimitRing, rejected);
#	ifdef SRO_DIAGNOSTICS
				counts_.boneLimitRingFallbacks += rejected;
				counts_.boneLimitOptimized += result != Result::Fallback;
#	endif
				return result;
			}
#endif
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
				active->BeforeAllocate(bytes);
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

			// End can itself be wrapped. Never exchange during a nested
			// allocation, or if another End ran while retiring our page.
			const auto retiring = ++retirementGeneration;
			auto* outer = std::exchange(active, nullptr);
			const auto restore = SKSE::stl::scope_exit([outer] { active = outer; });
			context->End(query);
			if (outer && retirementGeneration == retiring) {
				outer->RetirePage(context, query);
			}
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
#ifdef SRO_BONE_LIMIT_EXTENDER
			// A non-render SetBones call reaches this hook before either
			// extended allocation. Stop before proceeding to native code.
			if (boneLimitExtenderPalettes) {
				const auto thread = GetCurrentThreadId();
				if (boneLimitRing.ObserveThread(thread)) {
					SKSE::log::warn("Bone Limit Extender palette optimization disabled for this process, "
						"setter thread {} differs from render thread {}; native allocations retained",
						thread, boneLimitRing.Owner());
				}
			}
#endif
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

	void Install(bool npcRenderProbe)
	{
		auto& trampoline = SKSE::GetTrampoline();
		if (const auto version = REL::Module::get().version(); version != REL::Version(1, 5, 97, 0)) {
			SKSE::log::warn("Unsupported render runtime {}", version.string());
			return;
		}
		const bool hasTrampoline = trampoline.free_size() >= trampolineBytes;
		if (npcRenderProbe) {
			SKSE::log::warn("NpcRenderProbe loaded, skipping shared render hook sites");
		}
		if (!hasTrampoline) {
			SKSE::log::warn("Insufficient render trampoline, remaining {} requested {}", trampoline.free_size(), trampolineBytes);
		}
#ifndef SRO_INSTALL_DIAGNOSTICS
		if (npcRenderProbe || !hasTrampoline) {
			return;
		}
#endif

		base = REL::Module::get().base();
		// All plugins have loaded by DataLoaded. CommonLib logs an error
		// when GetPluginInfo is used to probe an absent optional plugin.
		const auto sco = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"SkyrimCPUOptimizations.dll"));
		const auto sites = [sco] {
#ifdef SRO_INSTALL_DIAGNOSTICS
			const InstallDiagnostics diagnostics(base);
#endif
			return InspectRenderer(sco);
		}();
		const auto owner = sco ?
			ShaderOwner::SkyrimCPUOptimizations : ShaderOwner::Local;
		const auto plan = PlanHooks(sites, owner);
#ifdef SRO_INSTALL_DIAGNOSTICS
		SKSE::log::info("SRO preflight stage=DataLoaded draw={} palettes={} pose={} allocator={} mesh={} lookup={} "
			"lightingMaterial={} utilityMaterial={} passHints={} reservedForSCO={} anyPlan={} npcRenderProbe={} hasTrampoline={}",
			sites.draw, sites.palette, sites.pose, sites.allocator, sites.mesh, sites.lookup,
			sites.materials.lighting, sites.materials.utility, sites.passLoop,
			owner == ShaderOwner::SkyrimCPUOptimizations, plan.Any(), npcRenderProbe, hasTrampoline);
		if (npcRenderProbe || !hasTrampoline) {
			return;
		}
#endif
		if (!plan.Any()) {
			SKSE::log::warn("No compatible render paths, draw site intact {}", sites.draw);
			return;
		}
		if (!renderer.Start(plan)) {
			SKSE::log::warn("Renderer disabled, failed to initialize controls or CSV");
			return;
		}

		originalDraw = reinterpret_cast<Draw>(base + drawTarget);
		if (plan.palettes) {
			originalPrepare = reinterpret_cast<Prepare>(base + prepareTarget);
			auto* target = trampoline.allocate(continuationBytes);
			Continuation continuation(target);
			FlushInstructionCache(GetCurrentProcess(), target, continuation.getSize());
			trampoline.write_call<5>(base + prepareCall, PrepareHook);
			trampoline.write_branch<6>(base + prepareCall + 5, reinterpret_cast<std::uintptr_t>(target));
		}

		if (plan.allocator) {
			trampoline.write_call<6>(base + endCall, EndGeometryPage);
#ifdef SRO_DIAGNOSTICS
			originalSleep = *reinterpret_cast<decltype(&Sleep)*>(base + sleepImport);
			trampoline.write_call<6>(base + sleepCall, SleepHook);
#endif
		}
		if (plan.mesh) {
#ifdef SRO_DIAGNOSTICS
			originalAllocate = reinterpret_cast<Allocate>(base + allocateTarget);
			trampoline.write_call<5>(base + allocateCall, AllocateHook);
#endif
			auto* upload = trampoline.allocate(geometryBytes);
			GeometryUpload geometry(upload);
			FlushInstructionCache(GetCurrentProcess(), upload, geometry.getSize());
			trampoline.write_call<5>(base + copyCall, CopyHook);
			trampoline.write_branch<6>(base + shapeUpload, reinterpret_cast<std::uintptr_t>(upload));
		}

		if (plan.lookup) {
			for (auto call : selectCalls) {
				trampoline.write_call<5>(base + call, SelectHook);
			}
		}

		LightingHooks::Install(trampoline, base, plan.materials);
		if (plan.passLoop) {
			auto* memory = trampoline.allocate(passBytes);
			PassLoop prefetch(memory);
			FlushInstructionCache(GetCurrentProcess(), memory, prefetch.getSize());
			trampoline.write_branch<6>(base + passLoop, reinterpret_cast<std::uintptr_t>(memory));
		}

		trampoline.write_call<5>(base + drawCall, DrawHook);
		SKSE::log::info("Render hooks PID {} preset {} palettes={} poseCandidate={} mesh={} shaderLookup={} "
			"reservedForSCO={} lightingMaterial={} utilityMaterial={} passHints={} geometryReserve={}",
			GetCurrentProcessId(), renderer.PresetName(), plan.palettes, plan.pose, plan.mesh, plan.lookup,
			owner == ShaderOwner::SkyrimCPUOptimizations, plan.materials.lighting, plan.materials.utility, plan.passLoop, plan.allocator);
	}
}
