#pragma once

#include "LightingBuffer.h"
#include "PaletteCache.h"
#include "RenderPlan.h"

#include <array>
#include <cstdint>

#ifdef SRO_DIAGNOSTICS
#	include <SKSE/SKSE.h>
#	include <cstdio>
#	include <filesystem>
#	include <format>
#	include <memory>
#	include <share.h>
#endif

namespace SkinPalettes
{
#ifdef SRO_DIAGNOSTICS
	inline std::int64_t Tick()
	{
		LARGE_INTEGER qpc;
		QueryPerformanceCounter(&qpc);
		return qpc.QuadPart;
	}
	struct ShaderStats
	{
		unsigned selections{}, vertexHits{}, pixelHits{}, mismatches{};
	};
#endif

	struct Counts
	{
		unsigned verified{}, mismatches{};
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
		ShaderStats shaders;
		int crowdCPU{ -1 };
		int jobCount{};
		std::int64_t sleepTicks{};
		HRESULT poolStatus{ S_FALSE };
		unsigned reservePages{};
		unsigned boneLimitOptimized{}, boneLimitOverStock{}, boneLimitRingFallbacks{};
		unsigned boneLimitMaxBones{};
#endif
	};

	// Only the render thread consumes the events and owns the CSV.
	class RenderMode
	{
	public:
		RenderMode() = default;
		RenderMode(const RenderMode&) = delete;
		RenderMode& operator=(const RenderMode&) = delete;

#ifdef SRO_DIAGNOSTICS
		~RenderMode() { Close(); }

		bool Start(Mode preset, const RenderPlan& plan, const std::filesystem::path& directory)
		{
			if (eventCount_) {
				return false;
			}

			// A partial set of events would accept requests with no draw hook.
			auto rollback = SKSE::stl::scope_exit([this] { Close(); });
			mode_ = preset;
			const auto pid = GetCurrentProcessId();
			const auto last = static_cast<std::size_t>(preset);
			for (std::size_t i = 0; i <= last; ++i) {
				const auto mode = static_cast<Mode>(i);
				if (!Available(mode, plan)) {
					continue;
				}

				const auto name = std::format("Local\\SkyEngine-Palette-{}-{}", pid, names[i]);
				auto event = CreateEventA(nullptr, FALSE, FALSE, name.c_str());
				if (!event || GetLastError() == ERROR_ALREADY_EXISTS) {
					if (event) {
						CloseHandle(event);
					}
					return false;
				}

				modes_[eventCount_] = mode;
				events_[eventCount_++] = event;
			}

			const auto path = directory / std::format("skyengine-palette-{}-{}.csv", pid, Tick());
			file_.reset(_wfsopen(path.c_str(), L"wb", _SH_DENYWR));
			if (!file_) {
				return false;
			}
			const auto written = std::fputs("draw,start_qpc,end_qpc,mode,available,calls,uploads,reused_previous,"
				"draw_hits,cross_draw_hits,fallbacks,simd_updates,simd_bones,verified,mismatches,"
				"native_prepares,same_frame,simd_blocked,geometry_available,dynamic_requests,dynamic_bytes,"
				"dynamic_wraps,pool_rotations,pool_exhausted,pool_status,buffer_sleeps,buffer_sleep_qpc,"
				"mesh_hits,mesh_reused_bytes,selections,vs_hits,ps_hits,shader_mismatches,"
				"lighting_writes,lighting_hits,lighting_binds,lighting_skips,lighting_error,lighting_recovery_error,crowd_cpu,preferred_jobs,reserve_pages,"
				"bone_limit_optimized,bone_limit_over_stock,bone_limit_ring_fallbacks,bone_limit_max_bones\n",
				file_.get());
			if (written < 0 || std::fflush(file_.get()) != 0) {
				return false;
			}

			rollback.release();
			return true;
		}
#else
		void SetPreset(Mode preset) { mode_ = preset; }
#endif

		const char* ModeName() const { return names[static_cast<std::size_t>(mode_)]; }

		Mode Begin()
		{
#ifdef SRO_DIAGNOSTICS
			const auto result = WaitForMultipleObjects(eventCount_, events_.data(), FALSE, 0);
			if (result < eventCount_) {
				mode_ = modes_[result];
			} else if (result != WAIT_TIMEOUT) {
				mode_ = Mode::Native;
			}
#endif
			return mode_;
		}

#ifdef SRO_DIAGNOSTICS
		void Finish(std::int64_t start, std::int64_t end, bool available, bool tracksAllocator, const Counts& counts, bool blocked)
		{
			++draw_;
			if (!file_) {
				return;
			}

			const auto written = std::fprintf(file_.get(), "%llu,%lld,%lld,%s,%d,%u,%u,%u,%u,%u,%u,"
				"%u,%u,%u,%u,%u,%u,%d,%d,%u,%llu,%u,%u,%u,%ld,%u,%lld,%u,%llu,%u,%u,%u,%u,"
				"%u,%u,%u,%u,%ld,%ld,%d,%d,%u,%u,%u,%u,%u\n",
				draw_, start, end, ModeName(), static_cast<int>(available),
				counts.calls, counts.uploads, counts.reusedPrevious, counts.drawHits, counts.crossDrawHits, counts.fallbacks,
				counts.simdUpdates, counts.simdBones, counts.verified, counts.mismatches, counts.nativePrepares,
				counts.sameFrame, static_cast<int>(blocked), static_cast<int>(tracksAllocator),
				counts.requests, counts.bytes, counts.wraps, counts.rotations, counts.exhausted,
				counts.poolStatus, counts.sleeps, counts.sleepTicks, counts.reusedMeshes, counts.reusedBytes,
				counts.shaders.selections, counts.shaders.vertexHits, counts.shaders.pixelHits, counts.shaders.mismatches,
				counts.lighting.writes, counts.lighting.reused, counts.lighting.binds, counts.lighting.mismatchedLayout,
				counts.lighting.uploadError, counts.lighting.recoveryError, counts.crowdCPU, counts.jobCount, counts.reservePages,
				counts.boneLimitOptimized, counts.boneLimitOverStock, counts.boneLimitRingFallbacks, counts.boneLimitMaxBones);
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
		void Close()
		{
			file_.reset();
			while (eventCount_) {
				CloseHandle(events_[--eventCount_]);
			}
		}

		// Presets are cumulative. Register named events only for the feature
		// they add. An absent allocator no longer hides all later controls.
		static bool Available(Mode mode, const RenderPlan& plan)
		{
			switch (mode) {
			case Mode::Native:
			case Mode::Constants:
			case Mode::Update:
				return true;
			case Mode::Draw:
			case Mode::Reuse:
			case Mode::Crowd:
			case Mode::Jobs:
				return plan.palettes;
			case Mode::Verify:
			case Mode::Simd:
				return plan.pose;
			case Mode::Pool:
				return plan.allocator;
			case Mode::Mesh:
				return plan.mesh;
			case Mode::Audit:
			case Mode::Lookup:
				return plan.lookup;
			case Mode::Material:
			case Mode::Lighting:
				return plan.materials.lighting;
			case Mode::Utility:
				return plan.materials.utility;
			case Mode::Hints:
				return plan.passLoop;
			case Mode::Hot:
				return plan.palettes;
			}
			return false;
		}

		std::array<HANDLE, names.size()> events_{};
		std::array<Mode, names.size()> modes_{};
		DWORD eventCount_{};
		std::uint64_t draw_{};
		std::unique_ptr<FILE, decltype(&std::fclose)> file_{ nullptr, std::fclose };
#endif
	};
}
