# macOS portability compromises

Native macOS compiles with Clang 23 from the Homebrew `llvm` formula targeting
`-mmacosx-version-min=15.0`, pairing Homebrew `libc++` headers with Apple's
system `/usr/lib/libc++.1.dylib` ([macOS development](macos.md)). Never define
`_LIBCPP_DISABLE_AVAILABILITY`: Apple availability annotations guard symbols
absent from the system dylib, and suppressing them turns compile errors into
process-load failures.

## Removable deviations

Each entry below compensates for an upstream library or toolchain gap and must
be retired once its condition holds and `./ao check --extend` passes on Linux,
macOS, and Windows.

| #   | Deviation                          | Location                                                                                    | Root cause                                                                                                                                          | Retire when                                                                                                                     |
| --- | ---------------------------------- | ------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------- |
| 1   | `ao::compat::MoveOnlyFunction`     | `include/ao/compat/MoveOnlyFunction.h`                                                      | `libc++` omits `std::move_only_function`                                                                                                            | `libc++` defines `__cpp_lib_move_only_function`                                                                                 |
| 3   | `ao::compat::AtomicSharedPtr`      | `include/ao/compat/AtomicSharedPtr.h`                                                       | `libc++` omits `std::atomic<std::shared_ptr<T>>`                                                                                                    | `libc++` defines `__cpp_lib_atomic_shared_ptr`                                                                                  |
| 4   | `libc++` `expected` shim           | `script/ao/macos-vcpkg-bootstrap.sh`, `bazel/macos_cc_config.bzl`                           | `libc++` C++26 `std::expected::operator==` hidden-friend constraint self-recurses via ADL                                                           | `libc++` constrains `expected` equality without self-reference                                                                  |
| 5   | `-Wno-c2y-extensions`              | `bazel/compiler_policy.bzl`                                                                 | FakeIt `Method()` expands `__COUNTER__`, diagnosed by Clang under `-Wpedantic`                                                                      | FakeIt stops expanding `__COUNTER__` or Clang drops the warning                                                                 |
| 6   | `StringMaker<file_time_type>`      | `test/FilesystemTestSupport.h`                                                              | Darwin `file_time_type` uses `__int128` ticks with no `operator<<` for Catch2 decomposition                                                         | Catch2 formats `__int128` or Darwin changes its `file_clock` representation                                                     |
| 7   | `c4core` `C4_CPP=17`               | `bazel/imports.bzl` (Darwin Clang only)                                                     | `c4core` maps C++26 to C++23 likelihood attributes rejected by Darwin Clang 22 in `rapidyaml`                                                       | Darwin Clang compiles `rapidyaml` consumers in C++26 without `C4_CPP=17`                                                        |
| 8   | Objective-C++26 flag mapping       | `bazel/macos_cc_config.bzl`, `app/macos-appkit/DesktopApplication.mm`                       | `apple_support` omits Objective-C++26 standard flags (`DesktopApplication.mm` asserts version)                                                      | Composed `apple_support` supplies Objective-C++26 flags directly in Debug and Release                                           |
| 9   | `__cpp_lib_chrono` clock branches  | `lib/library/FileClockConversion.h`, `test/FilesystemTestSupport.h`                         | `libc++` lacks `utc_clock` and `clock_cast` (`__cpp_lib_chrono < 201907L`)                                                                          | `libc++` defines `__cpp_lib_chrono >= 201907L` (keep the UTC/`clock_cast` path used by MSVC)                                    |
| 10  | Howard Hinnant `date` tz fallback  | `config/vcpkg/vcpkg.json`, `bazel/imports.bzl`, `app/uimodel/field/TrackFieldFormatter.cpp` | Homebrew `llvm` builds `libc++` with `_LIBCPP_HAS_TIME_ZONE_DATABASE 0`                                                                             | `libc++` ships an enabled C++20 tzdb (`__cpp_lib_chrono >= 201907L`)                                                            |
| 11  | lexy `-Wno-pragma-clang-attribute` | `config/vcpkg/triplets/*-aobus-osx.cmake`                                                   | `libc++` 23 opens `std` with a function-only `#pragma clang attribute` region, and lexy's `-Werror` library build forward-declares only types there | lexy stops forward-declaring iterator tags inside `_LIBCPP_BEGIN_NAMESPACE_STD`, or `libc++` stops diagnosing the unused region |

Retirement and maintenance invariants:

- **`ao::compat` seams (1 and 3):** `ao::compat::detail::Portable*` and the
  feature-macro-switched `ao::compat` aliases compile and run unit tests on
  Linux, macOS, and Windows. Because `ao::compat` switches silently once
  `libc++` defines a macro, check these macros explicitly during `llvm`
  upgrades, migrate call sites back to `std::`, and delete the header and unit
  test across all three platforms together.
- **`expected.h` shim placement (4):** The bootstrap asserts that exactly five
  C++26 gates are patched (failing closed if an `llvm` update alters
  `__expected/expected.h`) and injects **only** that single header ahead of
  built-in `libc++` via command-line `-isystem`. Never stage a duplicate
  `libc++` tree (breaks `<cstdint>` `#include_next`) or pass the SDK
  `usr/include` via `-isystem` (places SDK C headers ahead of `libc++` wrappers
  such as `<cstdlib>` instead of leaving them sysroot-discovered). Retire by
  removing the bootstrap transform, toolchain include, and lint-fixture wiring,
  and verifying `std::vector<std::expected<T, E>>` reallocation under
  `-std=gnu++26`.
- **`c4core`, Objective-C++26, and `file_clock` scopes (7–9):** Keep Linux Clang
  outside the Darwin `C4_CPP=17` condition and retain the separate MSVC `c4core`
  setting. Keep the language-version `static_assert` in `DesktopApplication.mm`
  when removing the explicit Objective-C++26 flag mapping. When retiring the
  `__cpp_lib_chrono` branches in `FileClockConversion.h` and
  `FilesystemTestSupport.h`, drop both preprocessor guards and retain the
  `to_utc` and `clock_cast` path required by MSVC's `file_clock`.
- **`date` removal and `TZ` verification (10):** When retiring `date`, remove it
  from `config/vcpkg/vcpkg.json`, `bazel/imports.bzl`, and `app/uimodel`, delete
  `TrackFieldLocalTimeProbeMacos.cpp` and `ao_track_field_local_time_probe`, and
  drop `fatal_probe_support` from `uimodel_test`. While active, verify
  process-isolated zone probing under both `TZ=UTC` and `TZ=UTC+7`:

```bash
bazel test //test:uimodel_test --nocache_test_results --test_env=TZ=UTC --test_filter='TrackFieldFormatter*'
bazel test //test:uimodel_test --nocache_test_results --test_env=TZ=UTC+7 --test_filter='TrackFieldFormatter*'
```

## Permanent platform differences

These handle genuine Darwin operating-system contracts and must not be removed:

| Darwin contract                                                        | Handling and location                                                                                                         |
| ---------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------- |
| `mdb_mode_t` is 16-bit (`uint16_t`) rather than 32-bit                 | Conditional alias in `include/ao/lmdb/Environment.h`, checked by `static_assert` in `lib/lmdb/Environment.cpp`.               |
| `<signal.h>` defines `sigemptyset` and `sigaddset` as macros           | `#undef` after `<signal.h>` per C11 7.1.4 in `lib/utility/Fatal.cpp` and `app/tui/SignalExitWatcherPosix.cpp`.                |
| `environ` is declared only for main executables, and `/proc` is absent | Darwin-specific environment and executable lookup in `test/fatal/ProbeProcessPosix.cpp`.                                      |
| LMDB named POSIX semaphores outlive an aborted child process           | `test/lmdb/LmdbProbeScratch.cpp` reopens and closes environments before deleting scratch directories to avoid `ENOSPC` leaks. |

Darwin LMDB locks each environment with two named POSIX semaphores that unlink
only on the last clean close or the next exclusive open of the same lock file;
without `LmdbProbeScratch` cleanup after a fatal-probe `abort()`, orphaned slots
accumulate until `kern.posix.sem.max` is exhausted and `mdb_env_open` fails with
`ENOSPC`.
