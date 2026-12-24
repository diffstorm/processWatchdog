# Changelog

All notable changes to this project will be documented in this file.

## [1.4.9] - 2026-12-24

### Fixed
- **`f_read()` 1-byte out-of-bounds write**: reading an exact-size buffer (used by
  `stats_read_from_file()`) wrote a trailing `'\0'` one byte past the buffer end, corrupting
  the adjacent `Statistic_t` slot or overflowing the global `stats[]` array at `MAX_APPS - 1`.
- **Network command buffer over-read (ASan stack-buffer-overflow)**: `cmd_parse_network()`
  logged raw `data` with `%s` and copied app names with unbounded `strncpy()` on non-NUL-terminated
  buffers; all log calls now use `%.*s`, name copies are bounded to `length`, and hex dump bytes
  are cast to `unsigned char`.
- **CPU usage `/proc/<pid>/stat` off-by-one**: `get_process_cpu_usage()` incremented its field
  counter before checking, summing field 13 (`cmajflt`) instead of field 17 (`cstime`). Now
  uses the unified `read_proc_stat()` / `parse_proc_stat_line()` parser and checks
  `clock_gettime(CLOCK_MONOTONIC)` return status.
- **Post-fork child safety**: `process_start()` no longer logs (`LOGD`/`LOGE`, which lock a
  non-recursive mutex shared with hook threads) or calls `exit()` in the forked child; it now
  uses the async-signal-safe `process_prepare_child()` (including resetting `SIGCHLD`/`SIGPIPE`)
  and `_exit(EXIT_FAILURE)`.
- **`run_command()` safety**: added `argv` bounds check and empty-command guard before `execv()`.
- **`toLower()` / `format_timestamp()` edge cases**: added `(unsigned char)` cast and `NULL`
  guard in `toLower()`, and explicit NUL-termination when `strftime()` returns `0`.
- **UDP `start` consistency**: `NET_CMD_START` now shares `action_start_app()` with file/auto
  starts so `stats_started_at()` and start logs are recorded consistently.

### Changed
- **Unified duplicated logic across modules**:
  - Shared `circuit_state_t` enum (`CIRCUIT_CLOSED`/`OPEN`/`HALF_OPEN`), `process_cooldown_ack_required()`,
    and `find_app_by_name()` across `apps`, `config`, `process`, `status`, `main`, and `test`.
  - Consolidated failure reporting (`handle_app_failure()`), lifecycle actions (`action_*_app()`),
    and status replies (`send_status_response()`) in `main.c`.
  - Consolidated `log.c` file write/rotation into `log_write_to_file()`, timestamp formatting into
    `format_timestamp()`, `/proc/<pid>/stat` reading into `read_proc_stat()` / `parse_proc_stat_line()`,
    post-fork child preparation into `process_prepare_child()`, and `SIGTERM`→`SIGKILL`+reap into
    `process_terminate_pid()`.
  - Decoupled `MAX_PATH_LENGTH` (`1024`) and `UDP_BUF_SIZE` (`1024`) from `MAX_CMD_LENGTH`.
- **Periodic intervals use monotonic clock**: `main.c` `uptime` (1-min resource sampling, 15-min
  stats flush, interval periodic reboot) switched from `time(NULL)` to `get_monotonic_time()` so
  NTP/system clock jumps cannot skew intervals (`REBOOT_MODE_DAILY_TIME` remains wall-clock).
- **`progress_timeout` validation**: moved to post-parse in `config.c` (key-order independent) and
  changed to warn-only without silently mutating the configured value at runtime; updated `README.md`.

### Added
- **CI sanitizers gate**: added an ASan + UBSan job running both GTest (`ctest`) and `-t all`
  integration tests, and gated the `release` job on `[build, gtest, sanitizers]`.
- **Expanded test coverage**: added GTest unit tests (`ControlCommandNameTruncation`, `ToLower`,
  `TimestampFormat`, `MonotonicAndProcessStartTime`, `FileReadWriteExactSizeNoOverflow`,
  `ParseProcStatLine`) and `-t all` integration tests (`filecmd`, `stats`, `process_lifecycle`
  graceful `SIGTERM` + `SIGKILL` fallback, `hook_timeout`).

## [1.4.8] - 2026-12-24

### Changed
- Raised maximum app `cmd` length from 255 to 1023 characters (`MAX_APP_CMD_LENGTH`: `256` →
  `1024`) to support longer startup commands, matching hook commands and fitting within
  `INI_MAX_LINE` (`1200`).
- Added a shared `MAX_CMD_LENGTH` (`1024`) in `src/hook.h` and aliased both
  `MAX_HOOK_CMD_LENGTH` and `MAX_APP_CMD_LENGTH` to it.
- Documented the 1023-character limit for `cmd` in `README.md`.

## [1.4.7] - 2026-12-14

### Fixed
- **Hook failures were invisible**: `SIGCHLD` was set to `SIG_IGN`, so the kernel auto-reaped
  hook children and `waitpid()` returned `ECHILD` instead of the exit status — a failing hook
  never logged anything. `SIGCHLD` is now left at its default and children are reaped
  explicitly (apps in `process_is_running()` / `process_kill()`, hooks in their worker thread).
  `process_is_running()` reaps exited apps first, so a crashed app is never mistaken for a
  running zombie; the app's exit status / signal is now logged.
- **Long hook commands were silently broken**: inih's line limit was 200 characters (the
  `INI_MAX_LINE` override in `config.c` never reached `ini.c`), so longer lines were split; the
  tail of a webhook URL even parsed as a bogus `key:value` line and was ignored. The limit is
  now 1200, hook commands may be up to 1023 characters (`MAX_HOOK_CMD_LENGTH`), and over-long
  lines are rejected at startup.
- **`on_crash` / `on_heartbeat_timeout` / `on_progress_timeout` fired every 500 ms** while a
  restart was held back (backoff, `max_retries`, open circuit, cooldown), also inflating crash
  statistics. Each failure is now reported (log, stats, hook, circuit-breaker) exactly once.
- **Circuit-breaker never opened for crash loops**: a successful (re)start reset the failure
  count, so an app that starts and then crashes kept resetting it. Failures now accumulate
  within `circuit_breaker_window`; `HALF_OPEN` closes only after a trial run survives a window.
- **Cooldown was unreachable** (and with it `on_cooldown_start` and manual ack): the cooldown
  code sat behind an early return. Opening the circuit now starts the cooldown; expiry allows
  a `HALF_OPEN` trial; the Nth consecutive cooldown waits for `resume<app>` / `k<app>`.
- **`resume<app>` / `k<app>` restarted only on the next tick**: the restart was attempted
  before the open circuit was cleared. State is now cleared first (including backoff).

### Added
- Hook stdout/stderr is captured (first 512 bytes) and logged with the result: completion at
  NOTICE (heartbeat hooks at DEBUG), failures / signals / timeouts at WARNING.
- `on_stop` is triggered for running apps on watchdog shutdown, and shutdown waits (up to
  `hook_timeout`) for in-flight hooks to finish.
- Integration tests: hook failure detection, long hook lines, over-long line rejection
  (`-t hooks`), and the circuit-breaker / cooldown state machine (`-t anti_flap`).

## [1.4.6] - 2026-12-07

### Added
- **Event Hooks**: Run custom scripts asynchronously on lifecycle and heartbeat events
  - Global (`[processWatchdog]`) and per-app (`[app:<Name>]`) hook configuration (`on_start`, `on_restart`, `on_crash`, `on_stop`, `on_heartbeat`, `on_first_heartbeat`, `on_heartbeat_timeout`, `on_progress_timeout`, `on_circuit_open`, `on_cooldown_start`)
  - Executes each hook in a detached throwaway pthread with an isolated child process (`/bin/sh -c`) and configurable `hook_timeout` (default `10`s)
  - Passes event context via `WATCHDOG_EVENT`, `WATCHDOG_APP`, `WATCHDOG_PID`, `WATCHDOG_RETRY_COUNT`, `WATCHDOG_FAILURE_COUNT`, `WATCHDOG_TIMESTAMP`
  - Added unit (`HookTest.EventKeyAndNameMapping`) and integration (`-t hooks`) tests

## [1.4.5] - 2026-08-08

### Added
- **UDP Status Command**: Get real-time status of processes via UDP
  - New `s<app>` UDP command (e.g., `sBot`); an empty or `*` name returns **all apps**
  - JSON response with: app, status, circuit state, **pid, cpu, mem_kb**, cooldown remaining, failure count, ack requirement
  - Status values: `running`, `stopped`, `crashed`, `cooldown`, `circuit_open`
  - Circuit states: `closed`, `open`, `half_open`, `disabled` (if not configured)
  - `ack_required` field indicates if manual acknowledgment is needed before resuming
- **Status client** (`-s [app]`, `-j` for raw JSON): query a running watchdog and print an
  aligned table (or JSON), instead of hand-crafting UDP packets.
- **Resume over UDP** (`k<app>`): clear cooldown / circuit-breaker state and restart — the
  UDP equivalent of the `resume<app>` file command.
- **Tests**: lean GTest unit/contract suite (parsing, backoff, status-JSON contract) and
  `-t` integration checks (`config_parse`, `status_json`, `heartbeat_timeout`) run via
  `-t all`; both wired into CI.

### Changed
- Enabled control commands (`start<app>`, `stop<app>`, `restart<app>`, `s<app>`, `k<app>`) via UDP
- Server module now tracks sender address for UDP responses
- `-t` now returns a pass/fail exit status (`-t all` gates CI); signal handlers log the
  shutdown cause from the main loop, not from signal context
- Updated README.md (quick-start, status client, testing model, UDP command reference)

### Fixed
- **Progress/stagnation detection was silently disabled**: `config_parse_file()`
  unconditionally reset `progress_timeout` to 0 after parsing, discarding the value read
  from the INI. Because the whole feature is gated on `progress_timeout > 0`, stagnation
  detection never ran for any app despite being documented and shipped default-on. Removed
  the stray reset (the initial `memset` still defaults omitting apps to 0). Added the
  `progress_timeout_config` regression test.
- **Silent permanent outage on UDP-poll failure**: the main loop exited with the default
  `EXIT_NORMALLY`, which the supervisor script treats as a clean stop (no respawn). Now
  exits with `EXIT_RESTART` so the watchdog is restarted. A signal-interrupted poll
  (`EINTR`) is treated as "no data", not a failure.
- **Remote out-of-bounds read in the UDP command parser**: `parse_number` had an unbounded
  scan (ignored length / NUL), signed-`char` `isdigit` UB, and a `char` counter that could
  index before the buffer. Now bounded and `unsigned char`-safe; malformed-datagram tests added.
- **Undefined behaviour in restart backoff**: `base_delay * (1 << (retry_count - 1))` could
  shift past the int width and overflow negative past the 1-hour cap (restart storm) for a
  large `max_retries`. Inputs are now clamped.
- **Divide-by-zero in first-heartbeat stats** guarded (potential `SIGFPE`).
- **Async-signal-unsafe signal handlers**: handlers called `LOGN`/`exit()` (mutex + stdio),
  which could self-deadlock at shutdown. Reduced to flag-setting via `sigaction`; the cause
  is logged from the main loop and the forced-exit path uses `_exit`.
- **Uninitialised reads** on failed `stat`, `sysinfo`, and `clock_gettime` return paths.
- **Potential crash from `localtime`** returning `NULL` (bad `time_t`); replaced with
  `localtime_r` + NULL guards in the timestamp, stats and daily-reboot paths.
- **Config handler rejections were silently accepted**: `config_parse_file` only treated a
  negative `ini_parse` result as failure, but a handler rejecting a bad value returns the
  (positive) line number — so invalid app names, out-of-range integers and duplicate
  sections booted anyway. Any non-zero result is now a failure.
- **Integer overflow in `parse_number`**: a long digit run in a UDP datagram overflowed the
  `int` accumulator (signed-overflow UB); it now clamps at `INT32_MAX` (rejected as an
  invalid pid downstream).
- **Two unchecked `clock_gettime` calls** in the restart/backoff path (uninitialised
  `ts.tv_sec` on failure) now use the checked `get_monotonic_time()` wrapper.
- **`sysconf(_SC_CLK_TCK)` used as a divisor** without checking for `<= 0` (garbage CPU% or
  `SIGFPE`); now guarded.
- **Socket fd leak** in `udp_start` on `setsockopt`/`bind` failure (missing `close`).
- **`circuit_breaker_window * 2`** could overflow `int`; widened to `long`.
- **Config validation**: reject an app section with no `cmd`, a duplicate `[app:X]`, and a
  too-long `cmd` (now checked before it is stored truncated).

### Removed
- Unused, buggy helpers `substring` and `find_replace_text`.

### Build
- CI now cross-builds and publishes Linux binaries for `x86_64`, `aarch64` and `armv7`.

## [1.4.4] - 2026-08-08

### Added
- **Circuit-Breaker (Anti-Flap)**: Prevents cascading failures by opening circuit after repeated failures
  - New `circuit_breaker_threshold` config (0 = disabled, N = failures to open)
  - New `circuit_breaker_window` config (default: 300s/5min for failure counting)
  - Circuit states: CLOSED → OPEN → HALF_OPEN (after 2x window)
  - Automatic retry after circuit opens (one trial)
  - Full exponential backoff integration
  - Clear log messages for state transitions

- **Cooldown (Anti-Flap)**: Prevents rapid restart loops with waiting period
  - New `cooldown_period` config (0 = disabled, N = seconds to wait)
  - New `cooldown_manual_ack_threshold` config (0 = auto-resume, N = require ack after N cooldowns)
  - Manual acknowledgment via `resume<app>` file command
  - Status logging during cooldown period
  - Automatic resume after cooldown if threshold not reached

- **File Command**: Manual acknowledgment for cooldown
  - `resume<app>` - Resume a cooled-down app after manual review

### Changed
- Updated help section in binary to document new config options
- Updated README.md with concise circuit-breaker and cooldown documentation
- Added FlapTest app to config.ini as example

## [1.4.3] - 2026-07-30

### Added
- **Progress Signal (Stagnation Detection)**: Optional feature to detect processes that are alive but stuck/making no progress
  - New `progress_timeout` config field (0 = disabled, >0 = seconds between progress signals)
  - Send `p<pid>+` when work completes (append `+` to heartbeat)
  - Process restarted if no progress signal within `progress_timeout` seconds
  - Full backward compatibility: existing processes work unchanged
  - Auto-adjustment: `progress_timeout` increased if <= `heartbeat_interval`
  - Validation: warnings for unreasonable values (>7 days)
  - Debug logging for progress signal reception
  - Unit tests for heartbeat parsing with/without `+` suffix
  - Comprehensive documentation with examples in 7 programming languages

### Changed
- Centralized `get_monotonic_time()` function in `utils.c`
- Updated test child script to support progress signal intervals: `python test_child.py 1 crash 45`
- Enhanced configuration validation with helpful warnings
- Added best practices documentation for progress timeout values

## [1.4.2] - 2026-07-27

### Changed
- Restart backoff logic now uses `CLOCK_MONOTONIC` for elapsed time calculations (was using wall-clock `time(NULL)`).

## [1.4.1] - 2026-05-26

### Added
- Restart policy with exponential backoff feature.
- Process start time verification to prevent PID reuse issues

## [1.4.0] - 2025-12-27

### Added
- Average heartbeat count tracking before crashes/resets.
- Child process isolation using `setsid()` to prevent signal propagation.
- Exponential backoff with configurable `max_retries` and `base_delay`.
- `--version` flag support (`--version` and `-v` both work).

### Changed
- Heartbeat timing now uses `CLOCK_MONOTONIC` to prevent issues with NTP adjustments and system clock changes.
- Restart backoff logic now uses `CLOCK_MONOTONIC` for elapsed time calculations.
- Signal handler variables now use `sig_atomic_t` for safe signal handling.
- CPU statistics use `float` instead of `double` to reduce memory footprint.
- Separated CPU and memory monitoring into independent functions.

### Fixed
- Static buffer in `printDate()` replaced with caller-provided buffer.
- Buffer overflow in stats filename generation (increased buffer size).
- Child processes now close inherited file descriptors before exec.

## [1.3.0] - 2025-08-24

### Added
- Flexible periodic reboot feature. Supports daily time (`HH:MM`) and intervals in hours (`h`), days (`d`), weeks (`w`), and months (`m`).

## [1.2.0] - 2025-08-23

### Added
- Monitor and log CPU and memory usage for each application.

## [1.1.0] - 2025-08-17

### Added
- CMake support for building the project.

### Changed
- Refactored code: inlined wrappers, tidied up, and reformatted.
- Modularized code: moved command parsing to `cmd.c`, heartbeat functions to `heartbeat.c`, process control functions to `process.c`, and INI parsing to `config.c`.

## [1.1.0] - 2025-06-30

### Changed
- Improved INI format for arrays of processes.

## [1.0.0] - 2025-04-26

### Changed
- Updated GitHub Actions for building and testing.
- Improved makefile.
- Enhanced application management: renamed `nWdtApps` to `n_apps`, improved start/restart/terminate functionality.
- Improved config parsing safety.
- Added support for non-heartbeat processes.
- Updated `test_child` to support non-heartbeat processes.
- Print unknown commands as hex with safe bounds and printable fallback.

### Fixed
- Quoting in `run.sh`.
- Reduced test time to 300 seconds.
- Set signal to USR1 for normal exit.
- Log file printing.

## [0.1.0] - 2024-08-31

### Added
- Initial project setup, CI creation, and basic makefile.

### Changed
- Replaced "ping" with "heartbeat" in code and INI configuration.
- Updated README.md and Makefile.
