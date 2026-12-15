#pragma once

#include "CrowdAffinity.h"

#include <array>

namespace SkinPalettes
{
	// Explicit local experiment for the measured 8C/16T layout. Only the
	// six regular BSJobs workers are selected. Reserve LP8 for Main::Draw
	// and leave the first core out of the worker set.
	class JobAffinity
	{
	public:
		struct Worker
		{
			HANDLE thread{};
			DWORD id{};
		};

		static constexpr std::array<unsigned, 6> processors{ 2, 4, 6, 10, 12, 14 };
		using Workers = std::array<Worker, processors.size()>;
		enum class Status { Unrestricted, Preferred, Unavailable };

		JobAffinity() = default;
		JobAffinity(const JobAffinity&) = delete;
		JobAffinity& operator=(const JobAffinity&) = delete;
		~JobAffinity() { Release(); }

		Status Current() const { return state_; }

		Status Select(const Workers& workers)
		{
			if (state_ != Status::Unrestricted) {
				return state_;
			}
			if (!CpuSet::Api().Available() || GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) != 16 ||
				!Acquire(workers)) {
				Release();
				state_ = Status::Unavailable;
				return state_;
			}

			for (auto& target : targets_) {
				const auto handle = target.handle.get();
				if (!CpuSet::Unrestricted(handle, target.cpu) ||
					!CpuSet::Api().selectThread(handle, &target.set, 1)) {
					Release();
					state_ = Status::Unavailable;
					return state_;
				}
				++selected_;
			}
			state_ = Status::Preferred;
			return state_;
		}

		Status Release()
		{
			while (selected_) {
				auto& target = targets_[--selected_];
				const auto handle = target.handle.get();
				if (!CpuSet::Owns(handle, target.set) || !CpuSet::Api().selectThread(handle, nullptr, 0)) {
					// A replacement by the user or a mod belongs to them.
					state_ = Status::Unavailable;
				}
			}
			for (auto& target : targets_) {
				target.handle.reset();
			}
			if (state_ == Status::Preferred) {
				state_ = Status::Unrestricted;
			}
			return state_;
		}

	private:
		struct Close
		{
			void operator()(HANDLE handle) const { CloseHandle(handle); }
		};
		struct Target
		{
			std::unique_ptr<void, Close> handle;
			ULONG set{};
			unsigned cpu{};
		};

		bool Acquire(const Workers& workers)
		{
			const auto process = GetCurrentProcess();
			for (std::size_t i = 0; i < targets_.size(); ++i) {
				const auto [thread, id] = workers[i];
				auto& target = targets_[i];
				HANDLE copy{};
				if (!thread || !id || id == GetCurrentThreadId() ||
					!DuplicateHandle(process, thread, process, &copy, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
					return false;
				}
				target.handle.reset(copy);
				target.cpu = processors[i];
				unsigned core{};
				if (GetThreadId(copy) != id || GetProcessIdOfThread(copy) != GetCurrentProcessId() ||
					WaitForSingleObject(copy, 0) != WAIT_TIMEOUT || !CpuSet::Unrestricted(copy, target.cpu) ||
					!CpuSet::FindSet(target.cpu, target.set, core) || core != target.cpu) {
					return false;
				}
			}
			return true;
		}

		std::array<Target, processors.size()> targets_{};
		std::size_t selected_{};
		Status state_{ Status::Unrestricted };
	};
}
