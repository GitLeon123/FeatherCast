# FeatherCast 0.14.0

FeatherCast 0.14.0 cuts hidden and post-use system usage by **80%–99%**, fixes
60+ confirmed Windows and Android bugs, and further speeds up search and
rendering without compromising smoothness, features, or ranking accuracy,
alongside Android companion 1.4.0.

## Changes since 0.13.0

- **80%–99% lower idle RAM, GPU, thread, and handle usage**:
  - Deferred Direct3D 11, Direct2D, DirectComposition, DirectWrite, secondary
    windows, Shell COM/`AppsFolder` discovery (when `apps-cache.bin` is valid),
    and WinHTTP/WPAD off hidden startup and first overlay open, and expanded
    `/DELAYLOAD` to 25 system DLLs (leaving only 7 eager imports).
  - Added two-tier deep-idle teardown (45s hidden): keeps short-idle reopens
    instant (~6.3 ms median) while releasing the GPU device stack, text
    formats/layouts, icon bitmaps, search snapshots, catalog caches, plugin
    hosts, and shell notifications on deep idle, alongside delayed EcoQoS and
    timer-resolution throttling (restored synchronously on hotkey trigger).
  - Cut hidden tray startup idle to **2.43 MB WS / 3.67 MB Commit / 0.00 MB GPU**
    under `Super` (−95% WS, −89% Commit, −100% GPU) and **0.54 MB WS / 2.42 MB
    Commit / 2 threads / 148 handles / 0.00 MB GPU** under `Alt+Space` (−99% WS,
    −93% Commit, −94% threads), and post-use deep idle to **−82%–90% WS/PrivWS,
    −79%–82% Commit, and −99.96% GPU**.
  - Started `InputBroker.exe` only when an exclusive Win-key shortcut is active,
    switched bare `PrintScreen` to `RegisterHotKey`, and closed SQLite
    (`feathercast.db` / `-wal` / `-shm`) on idle.
- **Smaller heap structures and faster search/rendering**:
  - Compacted `DisplayItem` via `std::variant` (~2,656 B → 448 B), deduplicated
    `SearchSnapshot` buckets to `uint32_t` pool indices, compacted
    `PreparedSearchItem` with a 64-bit boundary bitset, shared `fileIndex_` via
    `shared_ptr`, and capped file-content indexing batches (~512 MB → ~16 MB
    peak).
  - Improved 5k–50k search p95 latency by **21%–34%**, pipeline p95 by
    **14%–47%** (app search **3.0× faster**), cached DirectWrite render p95 by
    **20%**, and input latency by **34%**, with bit-identical pipeline checksums.
  - Replaced 2D screenshot blur buffers with 1D scratch (−99.9% peak RAM),
    pooled screen recording and Phone Screen BGRA frames, switched Core Audio
    volume reads to event-driven callbacks, and moved plugin host IPC to
    overlapped named pipes with idle host reaping.
- **60+ native and Android bug fixes & Android companion 1.4.0 (version code 7)**:
  - **Windows core & services**: Fixed NSIS `/D=` quoting for paths with spaces,
    `InputBroker` shutdown deadlock and handle race, unjoined broker client
    thread `std::terminate()`, D2D cross-factory stroke mismatch on DPI change /
    device loss, missing `return 0;` in `WM_DISCOVERY_FAILED`, `PerformanceGovernor`
    low-end/WARP promotion bug, corrupt `settings.json` rename lock, timer
    backward-clock wipe, `ParseGitHubReleaseJson` nested-object / `https://`
    validation, `run_command` `./` URL hijack & UNC stalls, Library MSAA/save
    rollback/validation bugs, and cropped text annotation shifts.
  - **Phone Link (Windows & Android 1.4.0)**: Merged `PhoneService` accept +
    beacon threads with adaptive backoff, fixed `SendFile`/`AcceptLoop`
    lock-order deadlock, Mark-of-the-Web TOCTOU gap, screen mirroring startup
    race, and closed-session frame handling. On Android, gated reconnects on
    Wi-Fi/tether interfaces with burst `MulticastLock` (−80%–95% offline
    battery wakeups), streamed API 29+ downloads directly via `MediaStore`
    `IS_PENDING`, eliminated 20s status storms and `onResume` photo bursts, and
    fixed `ScreenCaptureService` display listener leak / audio buffer overflow,
    `CallWatcher` out-of-order delivery, `MediaWatcher` async album art, and
    `NotifyListener` ghost notifications.

## Downloads

- `FeatherCast-0.14.0-win64.exe`: Windows installer.
- `FeatherCast-0.14.0-win64.zip`: portable Windows package.
- `FeatherCast-Phone.apk`: signed Android companion (1.4.0, version code 7),
  also included in both Windows packages.
- SHA-256 sidecars for each download.

## Verification

Local Windows Debug and Release builds passed with warnings treated as errors
(`/WX`), all 31 CTest targets passed in both Debug and Release, all 4 search
pipeline checksums matched baseline bit-for-bit, self-tests and static CRT
audits passed on all three executables, and live apples-to-apples profiling
confirmed 80%–99% idle system usage reductions with ~6.3 ms warm reopen latency.
