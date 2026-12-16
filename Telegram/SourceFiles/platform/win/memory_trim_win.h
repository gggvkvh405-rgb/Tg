#pragma once

namespace Platform {

// M5 (F28): compact the process heap and, when aggressive, ask Windows
// to trim the working set. Safe to call repeatedly from the GUI thread.
void TrimProcessMemory(bool aggressive);

// Opera GX-style RAM limiter helpers (Windows Working Set management).
[[nodiscard]] double CurrentWorkingSetMb();
void ApplyWorkingSetLimit(int limitMb, bool hard);
void SoftTrimWorkingSetToLimit(int limitMb);
void HardTrimWorkingSet();

} // namespace Platform
