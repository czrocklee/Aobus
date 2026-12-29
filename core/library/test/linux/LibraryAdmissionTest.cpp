// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/LockFile.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/library/LibrarySchemaPolicy.h>
#include <ao/library/MusicLibrary.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_test_macros.hpp>
#include <fcntl.h>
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
  } // namespace

  extern "C"
  {
    int nativeOpen(char const* path, int flags, ...) asm("__real_open");
    int gatedOpen(char const* path, int flags, ...) asm("__wrap_open");
    int nativeAccess(char const* path, int mode) asm("__real_access");
    int gatedAccess(char const* path, int mode) asm("__wrap_access");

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
} // namespace ao::library::test
