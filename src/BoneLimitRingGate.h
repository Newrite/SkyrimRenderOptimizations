#pragma once

#include <Windows.h>
#include <atomic>
#include <span>

struct ID3D11Buffer;

namespace SkinPalettes
{
	// Skyrim's two verified extender calls are both after PrepareHook.
	// An off-thread caller announces itself here before it can resize a
	// slot. Once that happens SRO leaves the palette ring to Skyrim and BLE.
	class BoneLimitRingGate
	{
	public:
		explicit BoneLimitRingGate(DWORD owner = 0) : owner_(owner), stopped_(!owner) {}
		void SetOwner(DWORD owner)
		{
			owner_.store(owner, std::memory_order_relaxed);
			stopped_.store(!owner, std::memory_order_release);
		}
		DWORD Owner() const { return owner_.load(std::memory_order_relaxed); }
		bool Allowed() const { return !stopped_.load(std::memory_order_relaxed); }

		// True only for the first off-thread caller.
		bool ObserveThread(DWORD thread)
		{
			if (stopped_.load(std::memory_order_acquire) || thread == Owner()) {
				return false;
			}
			AcquireSRWLockExclusive(&lock_);
			const bool first = !stopped_.exchange(true, std::memory_order_relaxed);
			ReleaseSRWLockExclusive(&lock_);
			return first;
		}

		bool TryCommit(UINT& next, std::span<ID3D11Buffer* const, 4> slots, ID3D11Buffer*& scratch)
		{
			if (!TryAcquireSRWLockExclusive(&lock_)) {
				return false;
			}
			// Slot pointers are copied only. SRO never calls COM methods on
			// borrowed native buffers and holds no lock over D3D11 commands.
			const bool valid = Allowed() && next < slots.size() && slots[next] && slots[(next + 1) & 3];
			if (valid) {
				scratch = slots[(next + 1) & 3];
				next = (next + 2) & 3;
			}
			ReleaseSRWLockExclusive(&lock_);
			return valid;
		}

	private:
		SRWLOCK lock_ = SRWLOCK_INIT;
		std::atomic<DWORD> owner_;
		std::atomic<bool> stopped_;
	};
}
