/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/win/memory_trim_win.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cstdlib>

namespace Platform {
namespace {

bool gHardLimitActive = false;
int gHardLimitMb = 0;

struct ProcessMemoryCountersEx2 {
	DWORD cb;
	DWORD PageFaultCount;
	SIZE_T PeakWorkingSetSize;
	SIZE_T WorkingSetSize;
	SIZE_T QuotaPeakPagedPoolUsage;
	SIZE_T QuotaPagedPoolUsage;
	SIZE_T QuotaPeakNonPagedPoolUsage;
	SIZE_T QuotaNonPagedPoolUsage;
	SIZE_T PagefileUsage;
	SIZE_T PeakPagefileUsage;
	SIZE_T PrivateUsage;
	SIZE_T PrivateWorkingSetSize;
	ULONG64 SharedCommitUsage;
};

} // namespace

double CurrentWorkingSetMb() {
	const auto proc = GetCurrentProcess();
	// Prefer PrivateWorkingSetSize (exact metric shown in Windows Task Manager).
	ProcessMemoryCountersEx2 pmc2{};
	pmc2.cb = sizeof(pmc2);
	if (K32GetProcessMemoryInfo(
			proc,
			reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc2),
			sizeof(pmc2))
		&& pmc2.PrivateWorkingSetSize > 0) {
		return double(pmc2.PrivateWorkingSetSize) / (1024.0 * 1024.0);
	}
	PROCESS_MEMORY_COUNTERS_EX pmc{};
	pmc.cb = sizeof(pmc);
	if (K32GetProcessMemoryInfo(
			proc,
			reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
			sizeof(pmc))) {
		return double(pmc.WorkingSetSize) / (1024.0 * 1024.0);
	}
	return 0.0;
}

void ApplyWorkingSetLimit(int limitMb, bool hard) {
	const auto proc = GetCurrentProcess();
	if (limitMb <= 0 || !hard) {
		if (gHardLimitActive) {
			constexpr auto kDefaultMin = SIZE_T(120) * 1024 * 1024;
			constexpr auto kDefaultMax = SIZE_T(2048) * 1024 * 1024;
			SetProcessWorkingSetSizeEx(
				proc,
				kDefaultMin,
				kDefaultMax,
				QUOTA_LIMITS_HARDWS_MAX_DISABLE | QUOTA_LIMITS_HARDWS_MIN_DISABLE);
			gHardLimitActive = false;
			gHardLimitMb = 0;
		}
		return;
	}

	gHardLimitActive = true;
	gHardLimitMb = std::clamp(limitMb, 200, 4096);
	const auto maxBytes = SIZE_T(gHardLimitMb) * 1024 * 1024;
	const auto minBytes = std::min(SIZE_T(64) * 1024 * 1024, maxBytes / 2);
	if (!SetProcessWorkingSetSizeEx(
			proc,
			minBytes,
			maxBytes,
			QUOTA_LIMITS_HARDWS_MAX_ENABLE | QUOTA_LIMITS_HARDWS_MIN_DISABLE)) {
		SetProcessWorkingSetSizeEx(proc, minBytes, maxBytes, 0);
	}
}

void SoftTrimWorkingSetToLimit(int limitMb) {
	const auto proc = GetCurrentProcess();
	_heapmin();
	HeapCompact(GetProcessHeap(), 0);
	const auto clampedMb = std::clamp(limitMb, 200, 4096);
	const auto maxBytes = SIZE_T(clampedMb) * 1024 * 1024;
	const auto minBytes = std::min(SIZE_T(96) * 1024 * 1024, maxBytes / 2);
	SetProcessWorkingSetSizeEx(proc, minBytes, maxBytes, 0);
}

void HardTrimWorkingSet() {
	const auto proc = GetCurrentProcess();
	_heapmin();
	HeapCompact(GetProcessHeap(), 0);
	// Flush cold/unused pages to pagefile; works without admin rights and
	// immediately reduces Private Working Set shown in Task Manager.
	K32EmptyWorkingSet(proc);
}

void TrimProcessMemory(bool aggressive) {
	// Merge free heap blocks, then compact the default process heap.
	_heapmin();
	HeapCompact(GetProcessHeap(), 0);
	if (aggressive) {
		if (gHardLimitActive && gHardLimitMb > 0) {
			ApplyWorkingSetLimit(gHardLimitMb, true);
			return;
		}
		// Keep a resident floor inside the acceptance target (100-300 MB)
		// instead of paging the process out completely. The ceiling leaves
		// headroom for an active session after restore.
		constexpr auto kIdleResidentMin = SIZE_T(120) * 1024 * 1024;
		constexpr auto kIdleResidentMax = SIZE_T(512) * 1024 * 1024;
		SetProcessWorkingSetSizeEx(
			GetCurrentProcess(),
			kIdleResidentMin,
			kIdleResidentMax,
			0);
	}
}

} // namespace Platform
