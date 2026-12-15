#pragma once

#include <Windows.h>

#include <cstddef>
#include <memory>
#include <new>

namespace SkinPalettes
{
	// A fixed CPU helped only with a crowd on the measured host. The values
	// are skin submissions per draw, including all passes, not actor counts.
	// 25 actors measured 495..537, 50 measured 919..959.
	class CrowdLoad
	{
	public:
		enum class Demand { Normal, Heavy };

		Demand Observe(unsigned submissions)
		{
			if (submissions >= enter) {
				if (++consecutive_ >= settleDraws) {
					demand_ = Demand::Heavy;
					consecutive_ = 0;
				}
			} else {
				consecutive_ = 0;
				if (submissions < leave) {
					demand_ = Demand::Normal;
				}
			}
			return demand_;
		}

	private:
		static constexpr unsigned enter = 900;
		static constexpr unsigned leave = 750;
		static constexpr unsigned settleDraws = 8;
		Demand demand_{ Demand::Normal };
		unsigned consecutive_{};
	};

	// Optional Win10 CPU Sets. Retain the Win7 client target and resolve
	// the entry points only on the first request.
	namespace CpuSet
	{
		struct Functions
		{
			using Query = BOOL(WINAPI*)(PSYSTEM_CPU_SET_INFORMATION, ULONG, PULONG, HANDLE, ULONG);
			using Get = BOOL(WINAPI*)(HANDLE, PULONG, ULONG, PULONG);
			using Set = BOOL(WINAPI*)(HANDLE, const ULONG*, ULONG);

			bool Available() const { return systemSets && processSets && threadSets && selectThread; }

			Query systemSets;
			Get processSets;
			Get threadSets;
			Set selectThread;
		};

		inline const Functions& Api()
		{
			static const auto api = [] {
				const auto kernel = GetModuleHandleW(L"kernel32.dll");
				if (!kernel) {
					return Functions{};
				}
				return Functions{
					reinterpret_cast<Functions::Query>(GetProcAddress(kernel, "GetSystemCpuSetInformation")),
					reinterpret_cast<Functions::Get>(GetProcAddress(kernel, "GetProcessDefaultCpuSets")),
					reinterpret_cast<Functions::Get>(GetProcAddress(kernel, "GetThreadSelectedCpuSets")),
					reinterpret_cast<Functions::Set>(GetProcAddress(kernel, "SetThreadSelectedCpuSets"))
				};
			}();
			return api;
		}

		inline bool Owns(HANDLE thread, ULONG id)
		{
			ULONG current{}, count{};
			return Api().threadSets(thread, &current, 1, &count) && count == 1 && current == id;
		}

		inline bool FindSet(unsigned cpu, ULONG& id, unsigned& core)
		{
			ULONG bytes{};
			if ((!Api().systemSets(nullptr, 0, &bytes, GetCurrentProcess(), 0) &&
					GetLastError() != ERROR_INSUFFICIENT_BUFFER) || !bytes) {
				return false;
			}
			std::unique_ptr<std::byte[]> storage{ new (std::nothrow) std::byte[bytes] };
			auto* data = reinterpret_cast<SYSTEM_CPU_SET_INFORMATION*>(storage.get());
			ULONG size{};
			if (!data || !Api().systemSets(data, bytes, &size, GetCurrentProcess(), 0) || size > bytes) {
				return false;
			}

			// Windows returns variable length records. CPU set IDs do not
			// coincide with logical processor numbers.
			for (ULONG offset = 0; size - offset >= sizeof(*data); ) {
				const auto& entry = *reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(storage.get() + offset);
				if (entry.Size < sizeof(entry) || entry.Size > size - offset ||
					entry.Size % alignof(SYSTEM_CPU_SET_INFORMATION)) {
					return false;
				}
				if (entry.Type == CpuSetInformation && entry.CpuSet.Group == 0 &&
					entry.CpuSet.LogicalProcessorIndex == cpu && !entry.CpuSet.Parked && !entry.CpuSet.Allocated) {
					id = entry.CpuSet.Id;
					core = entry.CpuSet.CoreIndex;
					return true;
				}
				offset += entry.Size;
			}
			return false;
		}

		inline bool Unrestricted(HANDLE target, unsigned cpu)
		{
			DWORD_PTR allowed{}, system{};
			GROUP_AFFINITY thread{};
			ULONG processSets{}, threadSets{};
			return GetActiveProcessorGroupCount() == 1 &&
				GetProcessAffinityMask(GetCurrentProcess(), &allowed, &system) &&
				allowed == system && (allowed & (DWORD_PTR{ 1 } << cpu)) &&
				GetThreadGroupAffinity(target, &thread) && !thread.Group && thread.Mask == allowed &&
				Api().processSets(GetCurrentProcess(), nullptr, 0, &processSets) && !processSets &&
				Api().threadSets(target, nullptr, 0, &threadSets) && !threadSets;
		}
	}

	// Owned by the primary Draw thread for its lifetime. Select a CPU set
	// only on an unrestricted thread. Leave the hard mask and ideal CPU
	// alone, including when another component changes scheduling policy.
	template <unsigned Cpu>
	class CrowdAffinity
	{
	public:
		CrowdAffinity() = default;
		CrowdAffinity(const CrowdAffinity&) = delete;
		CrowdAffinity& operator=(const CrowdAffinity&) = delete;

		enum class Selection { Off, Adaptive };
		enum class Status { Unrestricted, Preferred, Unavailable };

		Status Current() const { return state_; }

		Status FinishDraw(Selection selection, unsigned submissions)
		{
			if (state_ == Status::Unavailable) {
				return state_;
			}
			const auto load = load_.Observe(selection == Selection::Adaptive ? submissions : 0);
			const bool wanted = load == CrowdLoad::Demand::Heavy &&
				GetWindowThreadProcessId(GetForegroundWindow(), nullptr) == GetCurrentThreadId();

			if (state_ == Status::Preferred) {
				state_ = KeepOrRelease(wanted);
			} else if (wanted) {
				state_ = Select();
			}
			return state_;
		}

	private:
		static_assert(Cpu < sizeof(DWORD_PTR) * 8);

		Status KeepOrRelease(bool wanted) const
		{
			const auto thread = GetCurrentThread();
			if (owner_ != GetCurrentThreadId() || !CpuSet::Owns(thread, set_)) {
				// Never clear someone else's selection.
				return Status::Unavailable;
			}
			if (wanted) {
				return Status::Preferred;
			}
			return CpuSet::Api().selectThread(thread, nullptr, 0) ?
				Status::Unrestricted : Status::Unavailable;
		}

		Status Select()
		{
			const auto thread = GetCurrentThread();
			unsigned core{};
			if (!CpuSet::Api().Available() || !CpuSet::FindSet(Cpu, set_, core) ||
				!CpuSet::Unrestricted(thread, Cpu) || !CpuSet::Api().selectThread(thread, &set_, 1)) {
				return Status::Unavailable;
			}
			owner_ = GetCurrentThreadId();
			return Status::Preferred;
		}

		CrowdLoad load_;
		Status state_{ Status::Unrestricted };
		ULONG set_{};
		DWORD owner_{};
	};
}
