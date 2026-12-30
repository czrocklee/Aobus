// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/CliRuntime.h"

#include "cli/CommandError.h"
#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/LoopExecutor.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/library/LibraryInitialization.h>
#include <ao/library/LibrarySchemaPolicy.h>
#include <ao/rt/CoreRuntime.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryDurability.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/utility/FilesystemInspection.h>
#include <ao/utility/PlatformDirectories.h>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <ostream>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <ao/utility/FileAccessPath.h>

#include <string_view>
#endif

namespace ao::cli
{
  struct CliRuntime::Storage final
  {
    std::optional<rt::CoreRuntime> optRuntime;
    std::uint64_t openingRevision = 0;
    async::LoopExecutor* loopExecutor = nullptr;
  };

  namespace
  {
#ifdef _WIN32
    bool hasWindowsNamespacePrefix(std::filesystem::path const& path)
    {
      auto const& name = path.native();
      auto const isSeparator = [](wchar_t unit) { return unit == L'\\' || unit == L'/'; };
      return name.size() >= 3 && isSeparator(name[0]) && isSeparator(name[1]) && (name[2] == L'?' || name[2] == L'.') &&
             (name.size() == 3 || isSeparator(name[3]));
    }

    void validateWindowsSpelling(std::filesystem::path const& path, std::string_view name)
    {
      if (hasWindowsNamespacePrefix(path))
      {
        throwCommandError(Error::Code::InvalidInput,
                          "Windows namespace paths are not supported for the {}; "
                          "use an ordinary path on a local drive without a namespace prefix",
                          name);
      }

      if (auto const spellingRes = utility::checkedFileSpelling(path); !spellingRes)
      {
        throwCommandError(spellingRes.error(), "invalid {}: {}", name, spellingRes.error().message);
      }
    }

    void validateWindowsLibraryPath(std::filesystem::path const& path, std::string_view name)
    {
      validateWindowsSpelling(path, name);

      if (!path.is_absolute())
      {
        auto ec = std::error_code{};
        auto const cwd = std::filesystem::current_path(ec);

        if (ec)
        {
          throwCommandError(Error::Code::IoError, "cannot determine the current directory: {}", ec.message());
        }

        validateWindowsSpelling(cwd / path, name);
      }
    }
#endif

    struct TaskCompletionState final
    {
      async::Executor& executor;
      bool completed = false;
    };

    class [[nodiscard]] TaskCompletionGuard final
    {
    public:
      explicit TaskCompletionGuard(std::weak_ptr<TaskCompletionState> statePtr) noexcept
        : _statePtr{std::move(statePtr)}
      {
      }

      TaskCompletionGuard(TaskCompletionGuard const&) = delete;
      TaskCompletionGuard& operator=(TaskCompletionGuard const&) = delete;
      // Moving the weak token disarms the source guard.
      TaskCompletionGuard(TaskCompletionGuard&&) noexcept = default;
      TaskCompletionGuard& operator=(TaskCompletionGuard&&) = delete;

      ~TaskCompletionGuard() noexcept
      {
        // Late frame cleanup must not touch the executor after runTask exits.
        if (auto statePtr = _statePtr.lock(); statePtr != nullptr)
        {
          try
          {
            auto& executor = statePtr->executor;
            executor.dispatch([statePtr = std::move(statePtr)] { statePtr->completed = true; });
          }
          catch (...)
          {
            // Without this notification the owner loop cannot finish runTask.
            AO_FATAL_EXCEPTION(std::current_exception(), "CLI task completion dispatch");
          }
        }
      }

    private:
      std::weak_ptr<TaskCompletionState> _statePtr;
    };

    async::Task<void> publishTaskCompletionAsync(async::Task<void> task,
                                                 [[maybe_unused]] TaskCompletionGuard notifyCompletion)
    {
      co_await std::move(task);
    }
  } // namespace

  CliRuntime::CliRuntime(std::ostream& out,
                         std::ostream& err,
                         std::uint64_t const musicLibraryPinnedMapBytes,
                         rt::LibraryDurability const musicLibraryDurability,
                         std::optional<std::filesystem::path> optCacheDirectory)
    : _io{.out = out, .err = err}
    , _musicLibraryPinnedMapBytes{musicLibraryPinnedMapBytes}
    , _musicLibraryDurability{musicLibraryDurability}
    , _optCacheDirectory{std::move(optCacheDirectory)}
    , _storagePtr{std::make_unique<Storage>()}
  {
  }

  CliRuntime::~CliRuntime()
  {
    if (!_storagePtr->optRuntime)
    {
      return;
    }

    _storagePtr->optRuntime->shutdown();

    while (_storagePtr->loopExecutor->tryRunReadyTurn())
    {
    }

    _storagePtr->optRuntime.reset();
    _storagePtr->loopExecutor = nullptr;
  }

  library::InitializationStatus CliRuntime::initializeLibrary(library::InitializationMode const mode)
  {
    AO_EXPECTS(!_storagePtr->optRuntime, "Cannot initialize a library with an open CLI session");
    auto const res =
      rt::CoreRuntime::initializeLibrary(databasePath(), mode, _musicLibraryPinnedMapBytes, _musicLibraryDurability);

    if (!res)
    {
      throwCommandError(res.error(), "failed to initialize library: {}", res.error().message);
    }

    return *res;
  }

  rt::CoreRuntime& CliRuntime::core()
  {
    if (!_storagePtr->optRuntime)
    {
      auto database = databasePath();
      // CliRuntime is invocation-thread confined; lazy construction binds the
      // loop executor to the thread that enters the first command callback.
      auto executorPtr = std::make_unique<async::LoopExecutor>();
      auto* const loopExecutor = executorPtr.get();

      // An absent cache directory is tolerated: cover reads re-extract from the media files on every request.
      auto const cacheDirectory = [this]
      {
        if (_optCacheDirectory)
        {
          return *_optCacheDirectory;
        }

        auto const cacheDirRes = utility::applicationCacheDirectory();
        return cacheDirRes ? *cacheDirRes : std::filesystem::path{};
      }();
      auto runtimeRes = rt::CoreRuntime::create(std::move(executorPtr),
                                                _options.root,
                                                std::move(database),
                                                cacheDirectory,
                                                _musicLibraryPinnedMapBytes,
                                                _musicLibraryDurability,
                                                nullptr,
                                                nullptr,
                                                nullptr,
                                                library::LibrarySchemaPolicy::RequireExisting);

      if (!runtimeRes)
      {
        auto const& error = runtimeRes.error();

        if (error.code == Error::Code::NotFound)
        {
          auto const& location = _options.optDatabasePath ? *_options.optDatabasePath : _options.root;
          auto ec = std::error_code{};
          auto const absolute = std::filesystem::absolute(location, ec);
          auto const* const hint =
            _options.optDatabasePath
              ? "Check --database. To create an empty library, run `init` with the same --database and music root."
              : "Check -C or AOBUS_ROOT. To create an empty library, run `aobus -C . init` from the intended music "
                "folder.";
          throwCommandError(error,
                            "failed to open library: no existing library at {}. {}",
                            utility::quoteDiagnosticPath(ec ? location : absolute),
                            hint);
        }

        throwCommandError(error, "failed to open library: {}", error.message);
      }

      _storagePtr->optRuntime.emplace(std::move(*runtimeRes));
      _storagePtr->openingRevision = _storagePtr->optRuntime->library().changes().appliedRevision();
      _storagePtr->loopExecutor = loopExecutor;
    }

    return *_storagePtr->optRuntime;
  }

  library::MusicLibrary const& CliRuntime::musicLibrary()
  {
    return core().musicLibrary();
  }

  rt::Library const& CliRuntime::library()
  {
    return core().library();
  }

  std::optional<std::uint64_t> CliRuntime::committedRevision() const noexcept
  {
    if (!_storagePtr->optRuntime)
    {
      return std::nullopt;
    }

    auto const revision = _storagePtr->optRuntime->library().changes().appliedRevision();
    return revision == _storagePtr->openingRevision ? std::nullopt : std::optional<std::uint64_t>{revision};
  }

  void CliRuntime::runTask(async::Task<void> task)
  {
    auto& asyncRuntime = core().async();
    auto const completionStatePtr = std::make_shared<TaskCompletionState>(asyncRuntime.callbackExecutor());
    // Arm the guard in the coroutine frame before spawn can reject the unstarted wrapper.
    auto completionFuture =
      asyncRuntime.spawn(publishTaskCompletionAsync(std::move(task), TaskCompletionGuard{completionStatePtr}));

    while (!completionStatePtr->completed)
    {
      _storagePtr->loopExecutor->runOneTurn();
    }

    completionFuture.get();
  }

  std::filesystem::path CliRuntime::databasePath() const
  {
    if (_options.root.empty())
    {
      throwCommandError(Error::Code::InvalidInput, "the library root must not be empty");
    }

#ifdef _WIN32
    validateWindowsLibraryPath(_options.root, "library root");
#endif
    if (!_options.optDatabasePath)
    {
      return rt::LibraryPaths{_options.root}.databasePath();
    }

#ifdef _WIN32
    validateWindowsLibraryPath(*_options.optDatabasePath, "database path");
#endif
    if (auto const rootRes = rt::validateLibraryDirectory(_options.root); !rootRes)
    {
      throwCommandError(rootRes.error(), "invalid library root: {}", rootRes.error().message);
    }

    return *_options.optDatabasePath;
  }
} // namespace ao::cli
