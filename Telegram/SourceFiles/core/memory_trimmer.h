#pragma once

#include "base/basic_types.h"

namespace Core {

// M5 (F28): centralized, debounced memory trim. All heavy caches are
// regenerable, so trimming never removes user data or visual features.
void ScheduleMemoryTrim(bool aggressive, crl::time delayMs);
void CancelScheduledMemoryTrim();
void RunMemoryTrimNow(bool aggressive);

// Smart Opera GX-style RAM limiter governor.
struct RamLimiterStats {
	bool enabled = false;
	bool hardMode = false;
	int limitMb = 512;
	double currentMb = 0.;
	int zone = 0; // 0 = ok / off (<80%), 1 = soft pressure (80-95%), 2 = high (>=95%)
	int trimCount = 0;
	double totalFreedMb = 0.;
};

void StartRamLimiter();
void SyncRamLimiterConfig();
[[nodiscard]] RamLimiterStats GetRamLimiterStats();

} // namespace Core
