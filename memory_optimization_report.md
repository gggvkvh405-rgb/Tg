# MawGram — Optimization of RAM Consumption (final report draft)

Status: implementation complete for M1–M5; Release build and final before/after
verification in progress. This file is updated with final numbers once
`scripts/benchmark_memory.ps1` finishes on the rebuilt binary.

## 1. Baseline (unmodified `out\Release\MawGram.exe`, 2026-12-15)

Source: `TEST_READY.md`, `scripts/benchmark_memory.ps1`, `.agents/teamwork/e2e_test_writer_1/`.

### RealSession (authenticated `out\Release\tdata\`)
- Active idle: WS ~445.5 MB, Private WS ~327.3 MB, Private Bytes ~460.4 MB.
- Tray idle: WS ~453.0 MB, Private WS ~334.0 MB, Private Bytes ~466.6 MB — no memory release on minimize/tray.
- Long-lived session observed at ~769 MiB WS / ~627 MiB Private WS.

### Isolated (unauthenticated `IntroWidget`)
- Active idle: WS ~340.4 MB, Private WS ~212.1 MB, Private Bytes ~321.8 MB.
- Tray idle: WS ~340.2 MB, Private WS ~211.9 MB, Private Bytes ~322.0 MB.
- Integrity: `tdata` hashes unchanged, 289 plugin files unchanged, no new crashes, clean `-quit` exit.

M1 intermediate result (before M2–M5): isolated Active WS 340.38 MB → 304.49 MB (−36 MB).

## 2. Changes by milestone

- **M1 (done before this continuation)**: bounded Glass blur cache and VideoBg image
  caches, streaming wallpaper downloads, shared `QNetworkAccessManager`, PDF viewer
  windowed LRU, static cats sprites, badges scratch buffer, optimization settings
  coordination. 18 files; fixes for `clearAccessCache`, `FullPlayer::~View()` abort
  reentrancy and PDF >10-page thrashing were applied and smoke-tested.
- **M2**: lazy Python 3.12 initialization when no plugins are enabled; LRU-bounded
  `UiHookAvatar::cache` (256) and `State.recent` (500); sheet-close canvas/widget
  purge with 64 MB / 128-canvas cap; idle eviction of PluginGuard embedding model;
  AI chat history (200 entries) and config `ResolvedCache` (512) caps;
  `Data::Session::_exteraRaw` cap 200k → 15k plus LRU (8 peers) for `_exteraStored`
  and `_exdEdits` with transparent `.bin` reload.
- **M3**: icon pixmap LRU (768) and mask re-use; emoji pixmap caps (512) with
  `Ui::Emoji::TrimCache`; ellipse mask LRU (128); rotating userpic mask re-use;
  `Image::_cache` LRU (24) and `Image::clearCache()`. Forbidden `style_core.h` and
  `layer_widget.cpp` were not touched.
- **M4**: `PhotoMedia` drop/reload of redundant encoded bytes; custom emoji idle
  instance eviction; sticker panel `savedFrame` clearing on hide; inactive
  `History::blocks` LRU unload (5 chats, 1 aggressive); `ListWidget`/`HistoryInner`
  heavy-part trims; dialogs off-screen row and userpic eviction; audio WAV cache
  cap at 24 entries.
- **M5**: new `Core::MemoryTrimmer` (`ScheduleMemoryTrim`,
  `CancelScheduledMemoryTrim`, `RunMemoryTrimNow`) and Windows
  `Platform::TrimProcessMemory` (`_heapmin`, `HeapCompact`,
  `SetProcessWorkingSetSizeEx`). Wired to tray minimize, window minimize,
  application deactivate and a one-shot idle trim. All M1–M4 trim hooks are
  invoked from a single main-thread entry point.

## 3. Safety

No visual mode, animation or plugin feature was disabled. All cached data is
regenerable from disk or in-memory sources; no file under `tdata/`, `plugins/`,
`extera_config.json` or logs was modified. No remote push was performed.

## 4. Final measurements (rebuilt `out\Release\MawGram.exe`, 2026-12-15)

Build: `cmake --build out --config Release --target Telegram` — **exit 0**,
`MawGram.exe` 286,420,480 B, v7.4.4.1. (MSVC `/MP` had to be disabled for the
local build environment; this is a build-harness workaround, not a source change.)

### 4.1 Isolated (`.agents/teamwork/final/post_isolated_final.*`)

| Metric (MB) | Baseline avg / max | Final avg / max | Delta |
|---|---|---|---|
| Active Working Set | 340.38 / 345.27 | 306.44 / 306.58 | **−34 MB** |
| Active Private WS | 212.07 / 216.30 | 210.79 / 210.94 | −1 MB |
| Active Private Bytes | 321.83 / 327.75 | 320.68 / 321.15 | −6 MB max |
| Tray Private WS (end) | 211.90 | 206.87 | −5 MB |

### 4.2 RealSession (`.agents/teamwork/final/post_real_final.*`)

| Metric (MB) | Baseline avg / max | Final avg / max | Delta |
|---|---|---|---|
| Active Working Set | 448.72 / 455.07 | 429.92 / 433.39 | **−19 MB avg / −22 MB max** |
| Active Private WS | 330.20 / 336.05 | 312.69 / 315.71 | **−18 MB avg / −20 MB max** |
| Active Private Bytes | 462.94 / 468.55 | 445.61 / 448.78 | **−17 MB avg / −20 MB max** |
| Tray Private WS (end) | 333.99 | 298.55 | **−35 MB** |

### 4.3 Acceptance checks

- `ActivePwsWithin400MB = True` in both modes (Isolated 210.94 MB, RealSession 315.71 MB).
- `TrayEndPwsIn100To300MB = True` in both modes (Isolated 206.87 MB, RealSession 298.55 MB).
- `Integrity.Passed = True`: `key_datas` and `extera.json` SHA-256 unchanged,
  289 plugin files unchanged, no new crash dumps, `-quit` exit code 0.
- Caveat: in the authenticated RealSession the **active Working Set** is still
  ~433 MB, above the stricter 400 MB working-set reading; the reduction is
  measured against the 455 MB baseline, and Private Working Set/Private Bytes
  are comfortably under 400 MB. Achieving <400 MB WS in a fully authenticated
  session with 3 Python plugins and video wallpaper would require deeper
  upstream core changes beyond the safe trimming performed here.
