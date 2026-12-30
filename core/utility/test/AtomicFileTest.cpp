// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/utility/AtomicFile.h>

#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "utility/AtomicFileTransaction.h"
#include <ao/Error.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#ifndef _WIN32
#include <catch2/generators/catch_generators.hpp>
#endif
#include <gsl-lite/gsl-lite.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#ifdef __linux__
#include <fcntl.h>
#include <linux/limits.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <tuple>
#endif
#ifdef _WIN32
#include <thread>
#include <vector>
#endif

#ifdef _WIN32
namespace
{
  std::filesystem::path extendedWindowsPath(std::filesystem::path const& path)
  {
    return std::filesystem::path{L"\\\\?\\" + std::filesystem::absolute(path).wstring()};
  }
} // namespace
#endif

namespace ao::utility::test
{
  namespace
  {
    enum class FailureStage : std::uint8_t
    {
      None,
      Normalize,
      Parent,
      Create,
      Write,
      Synchronize,
      Close,
      Replace,
    };

    struct ScriptedAtomicFileState final
    {
      FailureStage failureStage = FailureStage::None;
      std::string targetContents = "old";
      std::string temporaryContents{};
      bool temporaryExists = false;
      bool cleanupFails = false;
      std::size_t cleanupAttempts = 0;
      std::size_t dataSyncAttempts = 0;
      std::size_t parentSyncAttempts = 0;
      bool targetPublishedAtParentSync = false;
      bool temporaryCommittedAtParentSync = false;
    };

    std::string_view failureStageName(FailureStage const stage)
    {
      switch (stage)
      {
        case FailureStage::None: return "None";
        case FailureStage::Normalize: return "Normalize";
        case FailureStage::Parent: return "Parent";
        case FailureStage::Create: return "Create";
        case FailureStage::Write: return "Write";
        case FailureStage::Synchronize: return "Synchronize";
        case FailureStage::Close: return "Close";
        case FailureStage::Replace: return "Replace";
      }

      std::unreachable();
    }

    Result<> scriptedResult(ScriptedAtomicFileState const& state, FailureStage const stage)
    {
      if (state.failureStage == stage)
      {
        return makeFailure(Error::Code::IoError, "{} failure", failureStageName(stage));
      }

      return {};
    }

    class ScriptedTemporaryFile final
    {
    public:
      explicit ScriptedTemporaryFile(ScriptedAtomicFileState& state)
        : _state{&state}
      {
      }

      ~ScriptedTemporaryFile() noexcept
      {
        if (_active && _state->temporaryExists)
        {
          ++_state->cleanupAttempts;

          if (!_state->cleanupFails)
          {
            _state->temporaryExists = false;
          }
        }
      }

      ScriptedTemporaryFile(ScriptedTemporaryFile const&) = delete;
      ScriptedTemporaryFile& operator=(ScriptedTemporaryFile const&) = delete;

      ScriptedTemporaryFile(ScriptedTemporaryFile&& other) noexcept
        : _state{other._state}, _active{std::exchange(other._active, false)}
      {
      }

      ScriptedTemporaryFile& operator=(ScriptedTemporaryFile&&) = delete;

      Result<> writeAll(std::string_view data)
      {
        if (_state->failureStage == FailureStage::Write)
        {
          _state->temporaryContents = data.substr(0, data.size() / 2);
        }
        else
        {
          _state->temporaryContents = data;
        }

        return scriptedResult(*_state, FailureStage::Write);
      }

      Result<> synchronizeData() const
      {
        ++_state->dataSyncAttempts;
        return scriptedResult(*_state, FailureStage::Synchronize);
      }
      Result<> closeForReplacement() const { return scriptedResult(*_state, FailureStage::Close); }

      Result<> replaceTarget(std::filesystem::path const& /*targetPath*/, detail::AtomicReplacementMode /*mode*/)
      {
        if (auto const res = scriptedResult(*_state, FailureStage::Replace); !res)
        {
          return res;
        }

        _state->targetContents = _state->temporaryContents;
        _state->temporaryExists = false;
        _active = false;
        return {};
      }

    private:
      ScriptedAtomicFileState* _state;
      bool _active = true;
    };

    class ScriptedAtomicFileOperations final
    {
    public:
      explicit ScriptedAtomicFileOperations(ScriptedAtomicFileState& state)
        : _state{state}
      {
      }

      Result<std::filesystem::path> normalizeTargetPath(std::filesystem::path const& targetPath) const
      {
        if (auto const res = scriptedResult(_state, FailureStage::Normalize); !res)
        {
          return makeFailure(res.error());
        }

        return targetPath;
      }

      Result<> createParentDirectories(std::filesystem::path const& /*parentPath*/) const
      {
        return scriptedResult(_state, FailureStage::Parent);
      }

      Result<ScriptedTemporaryFile> createPrivateTemporaryFile(std::filesystem::path const& /*parentPath*/) const
      {
        if (auto const res = scriptedResult(_state, FailureStage::Create); !res)
        {
          return makeFailure(res.error());
        }

        _state.temporaryExists = true;
        return ScriptedTemporaryFile{_state};
      }

      void synchronizeParentDirectoryBestEffort(std::filesystem::path const& /*parentPath*/) noexcept
      {
        ++_state.parentSyncAttempts;
        _state.targetPublishedAtParentSync = _state.targetContents == _state.temporaryContents;
        _state.temporaryCommittedAtParentSync = !_state.temporaryExists;
      }

    private:
      ScriptedAtomicFileState& _state;
    };

    bool isTemporaryArtifact(std::filesystem::path const& path)
    {
      auto const name = path.filename().string();
      return name.starts_with(".temp.") || name.starts_with(".ao.tmp.");
    }
  } // namespace

  TEST_CASE("AtomicFile transaction - preserves the target on every pre-replacement failure")
  {
    constexpr auto kFailureStages = std::array{
      FailureStage::Normalize,
      FailureStage::Parent,
      FailureStage::Create,
      FailureStage::Write,
      FailureStage::Synchronize,
      FailureStage::Close,
      FailureStage::Replace,
    };

    for (auto const stage : kFailureStages)
    {
      CAPTURE(static_cast<std::uint8_t>(stage));
      auto state = ScriptedAtomicFileState{.failureStage = stage};
      auto operations = ScriptedAtomicFileOperations{state};

      auto const res = detail::runAtomicReplacement(
        operations, "/state/config.yaml", "new contents", detail::AtomicReplacementMode::Durable);

      CHECK_FALSE(res);
      CHECK(state.targetContents == "old");
      CHECK(state.parentSyncAttempts == 0);

      auto const temporaryWasCreated = stage >= FailureStage::Write;
      auto const expectedCleanupAttempts = temporaryWasCreated ? std::size_t{1} : std::size_t{0};
      CHECK(state.cleanupAttempts == expectedCleanupAttempts);
      CHECK_FALSE(state.temporaryExists);
    }
  }

  TEST_CASE("AtomicFile transaction - retains the primary error when temporary cleanup fails")
  {
    auto state = ScriptedAtomicFileState{.failureStage = FailureStage::Write, .cleanupFails = true};
    auto operations = ScriptedAtomicFileOperations{state};

    auto const res = detail::runAtomicReplacement(
      operations, "/state/config.yaml", "new contents", detail::AtomicReplacementMode::Durable);

    REQUIRE_FALSE(res);
    CHECK(res.error().message == "Write failure");
    CHECK(state.targetContents == "old");
    CHECK(state.cleanupAttempts == 1);
    CHECK(state.temporaryExists);
  }

  TEST_CASE("AtomicFile transaction - publishes complete contents before best-effort parent synchronization")
  {
    auto state = ScriptedAtomicFileState{};
    auto operations = ScriptedAtomicFileOperations{state};

    auto const res = detail::runAtomicReplacement(
      operations, "/state/config.yaml", "new contents", detail::AtomicReplacementMode::Durable);

    REQUIRE(res);
    CHECK(state.targetContents == "new contents");
    CHECK_FALSE(state.temporaryExists);
    CHECK(state.cleanupAttempts == 0);
    CHECK(state.dataSyncAttempts == 1);
    CHECK(state.parentSyncAttempts == 1);
    CHECK(state.targetPublishedAtParentSync);
    CHECK(state.temporaryCommittedAtParentSync);
  }

  TEST_CASE("AtomicFile transaction - visibility-only publication skips durability barriers")
  {
    auto state = ScriptedAtomicFileState{.failureStage = FailureStage::Synchronize};
    auto operations = ScriptedAtomicFileOperations{state};

    auto const res = detail::runAtomicReplacement(
      operations, "/cache/cover.png", "new contents", detail::AtomicReplacementMode::VisibilityOnly);

    REQUIRE(res);
    CHECK(state.targetContents == "new contents");
    CHECK_FALSE(state.temporaryExists);
    CHECK(state.cleanupAttempts == 0);
    CHECK(state.dataSyncAttempts == 0);
    CHECK(state.parentSyncAttempts == 0);
  }

  TEST_CASE("AtomicFile - writes data atomically with owner-only permissions")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const targetPath = std::filesystem::path{tempDir.path()} / "config.yaml";

    auto const res = writeAtomically(targetPath, "version: 1\n");
    CHECK(res.has_value());

    REQUIRE(std::filesystem::exists(targetPath));

    auto in = std::ifstream{targetPath};
    auto const content = std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    CHECK(content == "version: 1\n");

    CHECK(ao::test::hasPrivateManagedFileAccess(targetPath));
  }

  TEST_CASE("AtomicFile - preserves empty and embedded-null payloads")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const targetPath = tempDir.path() / "opaque.bin";

    REQUIRE(writeAtomically(targetPath, ""));
    CHECK(ao::test::readFile(targetPath).empty());

    auto const payload = std::string{"left\0right", 10};
    REQUIRE(writeAtomically(targetPath, payload));
    CHECK(ao::test::readFile(targetPath) == payload);
  }

  TEST_CASE("AtomicFile - a bare filename is replaced in the current directory")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const previous = std::filesystem::current_path();
    auto const expectedPath = tempDir.path() / "state.yaml";
    auto restoreError = std::error_code{};
    {
      auto const restoreDirectory = gsl_lite::finally([&] { std::filesystem::current_path(previous, restoreError); });
      std::filesystem::current_path(tempDir.path());
      REQUIRE(writeAtomically("state.yaml", "before"));
      REQUIRE(ao::test::readFile(expectedPath) == "before");
      REQUIRE(publishAtomically("state.yaml", "after"));
      CHECK(ao::test::readFile(expectedPath) == "after");
    }
    REQUIRE_FALSE(restoreError);

    for (auto const& entry : std::filesystem::directory_iterator{tempDir.path()})
    {
      CHECK(entry.path() == expectedPath);
    }
  }

#ifdef __linux__
  TEST_CASE("AtomicFile - replaces a bare filename when the current directory exceeds PATH_MAX")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const component = std::string(128, 'd');
    auto const previous = ::open(".", O_PATH | O_DIRECTORY | O_CLOEXEC);
    REQUIRE(previous >= 0);
    auto const closePrevious = gsl_lite::finally([previous] { std::ignore = ::close(previous); });

    bool restored = false;
    auto cleanupError = std::error_code{};
    {
      auto const restoreDirectory = gsl_lite::finally([&] { restored = ::fchdir(previous) == 0; });
      REQUIRE(::chdir(tempDir.path().c_str()) == 0);

      std::size_t depth = 0;
      // Remove from the bottom up so cleanup never needs the long absolute path.
      auto const cleanup = gsl_lite::finally(
        [&]
        {
          for (; depth > 0 && !cleanupError; --depth)
          {
            if (::chdir("..") != 0)
            {
              cleanupError.assign(errno, std::generic_category());
              return;
            }

            std::ignore = std::filesystem::remove_all(component, cleanupError);
          }
        });

      auto absoluteCwd = tempDir.path();

      while (absoluteCwd.native().size() <= PATH_MAX)
      {
        REQUIRE(::mkdir(component.c_str(), S_IRWXU) == 0);
        REQUIRE(::chdir(component.c_str()) == 0);
        ++depth;
        absoluteCwd /= component;
      }

      auto const accessResult = ::access(absoluteCwd.c_str(), F_OK);
      auto const accessError = errno;
      REQUIRE(accessResult == -1);
      REQUIRE(accessError == ENAMETOOLONG);

      REQUIRE(writeAtomically("state.yaml", "durable contents\n"));
      REQUIRE(ao::test::readFile("state.yaml") == "durable contents\n");
      REQUIRE(publishAtomically("state.yaml", "published contents\n"));
      CHECK(ao::test::readFile("state.yaml") == "published contents\n");
    }
    REQUIRE(restored);
    CHECK_FALSE(cleanupError);
  }
#endif

#ifndef _WIN32
  TEST_CASE("AtomicFile - replacement paths preserve relative POSIX components")
  {
    auto const target = std::filesystem::path{"link/../state.yaml"};
    auto const pathRes = atomicReplacementPath(target);
    REQUIRE(pathRes);
    CHECK(*pathRes == target);
  }

  TEST_CASE("AtomicFile - rejects POSIX targets that do not name a file without leaving artifacts")
  {
    auto const [operation, replace] =
      GENERATE(std::pair{"writeAtomically", &writeAtomically}, std::pair{"publishAtomically", &publishAtomically});
    auto const* const target = GENERATE("", ".", "..", "new-parent/", "new-parent/.", "new-parent/..");
    CAPTURE(operation, target);

    auto const tempDir = ao::test::TempDir{};
    // Keep both the current directory and its parent inside the fixture for the dot-dot case.
    auto const cwd = tempDir.path() / "cwd";
    REQUIRE(std::filesystem::create_directory(cwd));

    auto const previous = std::filesystem::current_path();
    auto restoreError = std::error_code{};
    auto const res = [&]
    {
      auto const restoreDirectory = gsl_lite::finally([&] { std::filesystem::current_path(previous, restoreError); });
      std::filesystem::current_path(cwd);
      return replace(std::filesystem::path{target}, "content");
    }();
    REQUIRE_FALSE(restoreError);

    CHECK(std::filesystem::is_empty(cwd));

    for (auto const& entry : std::filesystem::directory_iterator{tempDir.path()})
    {
      CHECK(entry.path() == cwd);
    }

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
  }
#endif

  TEST_CASE("AtomicFile - rejects an embedded null in the target before preparing its parent")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const invalidName = std::filesystem::path{std::string{"a\0b", 3}};
    auto const target = tempDir.path() / "parent" / invalidName;
    CHECK_FALSE(atomicReplacementPath(target));
    auto const res = publishAtomically(target, "content");
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
    CHECK(std::filesystem::is_empty(tempDir.path()));
  }

  TEST_CASE("AtomicFile - overwrites existing file")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const targetPath = std::filesystem::path{tempDir.path()} / "state.yaml";

    CHECK(writeAtomically(targetPath, "old").has_value());
    CHECK(writeAtomically(targetPath, "new").has_value());

    auto in = std::ifstream{targetPath};
    auto const content = std::string{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    CHECK(content == "new");
  }

  TEST_CASE("AtomicFile - visibility-only publication replaces complete private contents")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const targetPath = std::filesystem::path{tempDir.path()} / "derived.bin";

    REQUIRE(writeAtomically(targetPath, "old"));
    REQUIRE(publishAtomically(targetPath, "new"));
    CHECK(ao::test::readFile(targetPath) == "new");
    CHECK(ao::test::hasPrivateManagedFileAccess(targetPath));
  }

  TEST_CASE("AtomicFile - fails when parent directory is not writable")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const readonlyDir = std::filesystem::path{tempDir.path()} / "readonly";
    std::filesystem::create_directories(readonlyDir);
    auto const denied = ao::test::ScopedDirectoryAccessGuard{readonlyDir, ao::test::DeniedDirectoryAccess::Write};

    if (!denied.isEffective())
    {
      SKIP("the current process bypasses directory write restrictions");
    }

    auto const targetPath = readonlyDir / "config.yaml";
    auto const res = writeAtomically(targetPath, "version: 1\n");
    CHECK_FALSE(res.has_value());
  }

  TEST_CASE("AtomicFile - fails to overwrite a directory")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const targetPath = std::filesystem::path{tempDir.path()} / "dir";
    std::filesystem::create_directories(targetPath);
    auto const sentinelPath = targetPath / "sentinel.bin";
    {
      auto sentinel = std::ofstream{sentinelPath, std::ios::binary};
      REQUIRE(sentinel);
      sentinel << "untouched";
      REQUIRE(sentinel.good());
    }

    auto const res = writeAtomically(targetPath, "content");
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
    CHECK(std::filesystem::is_directory(targetPath));
    CHECK(ao::test::readFile(sentinelPath) == "untouched");

    for (auto const& entry : std::filesystem::directory_iterator{tempDir.path()})
    {
      CHECK_FALSE(isTemporaryArtifact(entry.path()));
    }
  }

#ifdef _WIN32

  TEST_CASE("AtomicFile - a lone Windows surrogate cannot mask a directory creation error")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const blocker = tempDir.path() / "file";
    REQUIRE(writeAtomically(blocker, "untouched"));
    auto const unpairedSurrogate = std::wstring(1, static_cast<wchar_t>(0xD800));
    auto const target = blocker / unpairedSurrogate / "derived.bin";

    auto const res = publishAtomically(target, "content");
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
    CHECK(res.error().message.starts_with("Failed to create directory "));
    CHECK(ao::test::readFile(blocker) == "untouched");
  }

  TEST_CASE("AtomicFile - supports Windows paths beyond MAX_PATH")
  {
    auto const tempDir = ao::test::TempDir{};
    auto targetPath = tempDir.path();

    for (std::int32_t index = 0; index < 6; ++index)
    {
      targetPath /= std::string(48, static_cast<char>('a' + index));
    }

    targetPath /= "state.yaml";
    REQUIRE(targetPath.wstring().size() > 260);

    auto const pathRes = atomicReplacementPath(targetPath);
    REQUIRE(pathRes);
    CHECK(*pathRes == extendedWindowsPath(targetPath));

    auto const res = writeAtomically(targetPath, "long path content");
    auto const errorMessage = res ? std::string{} : res.error().message;
    INFO(errorMessage);
    REQUIRE(res);

    auto input = std::ifstream{extendedWindowsPath(targetPath), std::ios::binary};
    auto const content = std::string{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    CHECK(content == "long path content");
    input.close();

    auto ec = std::error_code{};
    std::filesystem::remove_all(extendedWindowsPath(tempDir.path()), ec);
    CHECK_FALSE(ec);
  }

  TEST_CASE("AtomicFile - concurrent Windows writers use distinct temp files", "[concurrency]")
  {
    constexpr std::size_t kWriterCount = 8;
    auto const tempDir = ao::test::TempDir{};
    auto targets = std::array<std::filesystem::path, kWriterCount>{};
    auto contents = std::array<std::string, kWriterCount>{};
    auto succeeded = std::array<bool, kWriterCount>{};
    auto writers = std::vector<std::jthread>{};
    writers.reserve(kWriterCount);

    for (std::size_t index = 0; index < kWriterCount; ++index)
    {
      contents[index] = "writer-" + std::to_string(index);
      targets[index] = tempDir.path() / ("state-" + std::to_string(index) + ".yaml");
      writers.emplace_back([&, index]
                           { succeeded[index] = writeAtomically(targets[index], contents[index]).has_value(); });
    }

    writers.clear();

    for (auto const result : succeeded)
    {
      CHECK(result);
    }

    for (std::size_t index = 0; index < kWriterCount; ++index)
    {
      auto input = std::ifstream{targets[index], std::ios::binary};
      auto const content = std::string{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
      CHECK(content == contents[index]);
    }

    for (auto const& entry : std::filesystem::directory_iterator{tempDir.path()})
    {
      CHECK_FALSE(entry.path().filename().string().starts_with(".ao.tmp."));
    }
  }
#endif
} // namespace ao::utility::test
