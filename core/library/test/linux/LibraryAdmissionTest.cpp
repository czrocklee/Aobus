// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/LockFile.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/library/LibraryInitialization.h>
#include <ao/library/LibrarySchemaPolicy.h>
#include <ao/library/MusicLibrary.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_test_macros.hpp>
#include <fcntl.h>
#include <lmdb.h>
#include <sys/types.h>

#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <system_error>
#include <utility>

namespace ao::library::test
{
  namespace
  {
    using detail::LockFile;

    struct FileGate final
    {
      std::filesystem::path path;
      std::function<void(std::int32_t)> afterCall;
    };

    FileGate*& pendingGate()
    {
      static constinit thread_local FileGate* gate = nullptr;
      return gate;
    }

    std::int32_t observe(char const* path, std::int32_t const result)
    {
      auto const savedError = errno;

      if (auto const* gate = pendingGate(); gate != nullptr && gate->path.native() == path)
      {
        pendingGate() = nullptr;
        gate->afterCall(result);
      }

      errno = savedError;
      return result;
    }

    struct CloseProbe final
    {
      std::filesystem::path database;
      bool openLocked = false;
      bool writerLocked = false;
    };

    CloseProbe*& closeProbe()
    {
      static constinit thread_local CloseProbe* probe = nullptr;
      return probe;
    }

    bool isLocked(std::filesystem::path const& path)
    {
      auto const res = LockFile::acquire(path, LockFile::Mode::Exclusive, LockFile::Creation::RequireExisting);
      return !res && res.error().code == Error::Code::ResourceBusy;
    }
  } // namespace

  extern "C"
  {
    int nativeOpen(char const* path, int flags, ...) asm("__real_open");
    int gatedOpen(char const* path, int flags, ...) asm("__wrap_open");
    int nativeAccess(char const* path, int mode) asm("__real_access");
    int gatedAccess(char const* path, int mode) asm("__wrap_access");
    void nativeClose(::MDB_env* environment) asm("__real_mdb_env_close");
    void observedClose(::MDB_env* environment) asm("__wrap_mdb_env_close");

    int gatedOpen(char const* path, int flags, ...)
    {
      mode_t mode = 0;

      if ((flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE)
      {
        // The x86-64 ABI defines va_list as an array consumed by the C macros.
        // NOLINTNEXTLINE(aobus-modernize-local-initialization-style)
        std::va_list args;
        // NOLINTBEGIN(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
        va_start(args, flags);
        mode = va_arg(args, mode_t);
        va_end(args);
        // NOLINTEND(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
      }

      return observe(path, nativeOpen(path, flags, mode));
    }

    int gatedAccess(char const* path, int mode)
    {
      return observe(path, nativeAccess(path, mode));
    }

    void observedClose(::MDB_env* environment)
    {
      nativeClose(environment);

      if (auto* probe = std::exchange(closeProbe(), nullptr); probe != nullptr)
      {
        probe->openLocked = isLocked(probe->database / ".aobus-open.lock");
        probe->writerLocked = isLocked(probe->database / ".aobus-writer.lock");
      }
    }
  }

  TEST_CASE("MusicLibrary - a replacement starts during unlocked inspection", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const& database = temp.path();
    auto const lock = database / ".aobus-open.lock";
    auto const data = database / "data.mdb";
    auto const saved = database / "saved.mdb";
    REQUIRE(std::ofstream{data}.put('x'));
    auto gate = FileGate{};
    bool finishReplacement = false;

    SECTION("before the data lookup")
    {
      gate.path = lock;
    }

    SECTION("between the permission and file size checks")
    {
      gate.path = data;
    }

    SECTION("the replacement finishes before the file size check")
    {
      gate.path = data;
      finishReplacement = true;
    }

    std::int32_t callResult = 0;
    std::int32_t callError = 0;
    auto optReplacement = std::optional<LockFile>{};
    auto optLockError = std::optional<Error::Code>{};
    auto renameError = std::error_code{};
    gate.afterCall = [&](std::int32_t result)
    {
      callResult = result;
      callError = errno;
      auto replacementRes = LockFile::acquire(lock, LockFile::Mode::Exclusive);

      if (!replacementRes)
      {
        optLockError = replacementRes.error().code;
        return;
      }

      std::filesystem::rename(data, saved, renameError);

      if (!finishReplacement)
      {
        optReplacement.emplace(std::move(*replacementRes));
      }
    };

    auto const clear = utility::ScopedRegistration{[] { pendingGate() = nullptr; }};
    pendingGate() = &gate;
    auto const res = MusicLibrary::open(database, database, {.schemaPolicy = LibrarySchemaPolicy::RequireExisting});
    REQUIRE(pendingGate() == nullptr);

    if (gate.path == lock)
    {
      REQUIRE(callResult == -1);
      REQUIRE(callError == ENOENT);
    }
    else
    {
      REQUIRE(callResult == 0);
    }

    REQUIRE_FALSE(optLockError);
    REQUIRE_FALSE(renameError);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == (finishReplacement ? Error::Code::NotFound : Error::Code::ResourceBusy));
    CHECK_FALSE(std::filesystem::exists(data));
    std::filesystem::rename(saved, data);
    optReplacement.reset();
    CHECK(LockFile::acquire(lock, LockFile::Mode::Exclusive));
  }

  TEST_CASE("MusicLibrary - a writer finishes initialization before the preview checks its lease", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto const& database = temp.path();
    auto const openLock = database / ".aobus-open.lock";
    auto const writerLock = database / ".aobus-writer.lock";
    {
      auto sharedRes = LockFile::acquire(openLock, LockFile::Mode::Shared);
      REQUIRE(sharedRes);
      auto leaseRes = LockFile::acquire(writerLock, LockFile::Mode::Exclusive);
      REQUIRE(leaseRes);
      auto optLease = std::optional{std::move(*leaseRes)};
      auto gate = FileGate{
        writerLock,
        [&](std::int32_t descriptor)
        {
          REQUIRE(descriptor >= 0);
          REQUIRE(openTestMusicLibrary(database, database));
          optLease.reset();
        },
      };
      auto const clear = utility::ScopedRegistration{[] { pendingGate() = nullptr; }};
      pendingGate() = &gate;
      auto const res = MusicLibrary::initialize(database, InitializationMode::Preview);
      REQUIRE(pendingGate() == nullptr);
      CHECK(ao::test::requireValue(res) == InitializationStatus::AlreadyInitialized);
    }
    CHECK(LockFile::acquire(writerLock, LockFile::Mode::Exclusive));
    CHECK(LockFile::acquire(openLock, LockFile::Mode::Exclusive));
  }

  TEST_CASE("MusicLibrary - initialization holds both locks through environment close", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};

    for (auto const mode : {InitializationMode::Apply, InitializationMode::Preview})
    {
      auto probe = CloseProbe{temp.path()};
      auto const clear = utility::ScopedRegistration{[] { closeProbe() = nullptr; }};
      closeProbe() = &probe;
      REQUIRE(MusicLibrary::initialize(temp.path(), mode));
      CHECK(probe.openLocked);
      CHECK(probe.writerLocked);
    }
  }
} // namespace ao::library::test
