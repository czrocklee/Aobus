// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/platform/SignalExitWatcher.h"
#include <ao/Contract.h>
#include <ao/compat/MoveOnlyFunction.h>

#include <fcntl.h>
#include <signal.h> // NOLINT(modernize-deprecated-headers) -- POSIX signal APIs require this header.
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <stop_token>
#include <thread>
#include <tuple>
#include <utility>

// Apple SDKs declare this POSIX function before defining a function-like
// macro with the same name. Remove the macro so the qualified call resolves to
// the declared function; #undef is a no-op on implementations without it.
#undef sigemptyset

namespace ao::tui
{
  namespace
  {
    // Async-signal-safe process state must be reachable from the C signal handler.
    std::atomic<std::int32_t> gSignalWriteFd{-1};        // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
    std::atomic<std::uint32_t> gActiveSignalHandlers{0}; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

    static_assert(decltype(gSignalWriteFd)::is_always_lock_free);
    static_assert(decltype(gActiveSignalHandlers)::is_always_lock_free);

    // POSIX signal handlers must use the C ABI int parameter type. The active
    // count lets teardown wait for a handler that already captured the pipe fd
    // before the global slot was cleared.
    void exitSignalHandler(int /*signal*/) // NOLINT(aobus-modernize-use-sized-integer-types)
    {
      auto const savedErrno = errno;
      gActiveSignalHandlers.fetch_add(1);

      if (auto const fd = gSignalWriteFd.load(); fd >= 0)
      {
        auto const token = std::byte{1};
        [[maybe_unused]] auto const ignored = ::write(fd, &token, sizeof(token));
      }

      gActiveSignalHandlers.fetch_sub(1);
      errno = savedErrno;
    }
  } // namespace

  class SignalExitWatcher::Impl final
  {
  public:
    explicit Impl(compat::MoveOnlyFunction<void()> onExit);
    ~Impl();

    Impl(Impl const&) = delete;
    Impl& operator=(Impl const&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    void requestExit();

  private:
    class State final
    {
    public:
      explicit State(compat::MoveOnlyFunction<void()> onExit)
        : _onExit{std::move(onExit)}
      {
        if (::pipe(_pipe.data()) == 0 && !tryMakeWriteEndNonBlocking())
        {
          closePipe();
        }
      }

      ~State() { closePipe(); }

      State(State const&) = delete;
      State& operator=(State const&) = delete;
      State(State&&) = delete;
      State& operator=(State&&) = delete;

      bool hasPipe() const noexcept { return _pipe[0] >= 0 && _pipe[1] >= 0; }
      std::int32_t writeFd() const noexcept { return static_cast<std::int32_t>(_pipe[1]); }

      void requestExit()
      {
        if (hasPipe())
        {
          wake();
        }
        else
        {
          invokeExitCallback();
        }
      }

      void run(std::stop_token const& stopToken)
      {
        auto const wakeOnStop = std::stop_callback{stopToken, [this] noexcept { wake(); }};

        while (!stopToken.stop_requested())
        {
          auto token = std::byte{};
          auto const result = ::read(_pipe[0], &token, 1);

          if (result > 0)
          {
            if (!stopToken.stop_requested())
            {
              invokeExitCallback();
            }

            continue;
          }

          if (result < 0 && errno == EINTR)
          {
            continue;
          }

          break;
        }
      }

    private:
      void wake() const noexcept
      {
        if (_pipe[1] >= 0)
        {
          auto const token = std::byte{1};
          [[maybe_unused]] auto const ignored = ::write(_pipe[1], &token, sizeof(token));
        }
      }

      bool tryMakeWriteEndNonBlocking() const
      {
        if (auto const flags = ::fcntl(_pipe[1], F_GETFL, 0); flags >= 0)
        {
          // fcntl is a variadic POSIX API even when this command consumes one integer argument.
          auto const result =
            ::fcntl(_pipe[1], F_SETFL, flags | O_NONBLOCK); // NOLINT(cppcoreguidelines-pro-type-vararg)
          return result == 0;
        }

        return false;
      }

      void closePipe()
      {
        // Close the handler-facing write end first. Teardown has already
        // cleared the global fd and waited for active handlers.
        closeFd(_pipe[1]);
        closeFd(_pipe[0]);
      }

      static void closeFd(int& fd)
      {
        if (fd >= 0)
        {
          std::ignore = ::close(fd);
          fd = -1;
        }
      }

      void invokeExitCallback() noexcept
      {
        try
        {
          if (_onExit)
          {
            _onExit();
          }
        }
        catch (...)
        {
          AO_FATAL_EXCEPTION(std::current_exception(), "POSIX signal-exit callback");
        }
      }

      compat::MoveOnlyFunction<void()> _onExit;
      std::array<int, 2> _pipe{-1, -1};
    };
    using SignalAction = struct sigaction;

    static bool tryInstall(int const signal, SignalAction& oldAction)
    {
      auto action = SignalAction{};
      action.sa_handler = exitSignalHandler;
      ::sigemptyset(&action.sa_mask);
      action.sa_flags = 0;
      return ::sigaction(signal, &action, &oldAction) == 0;
    }

    static void restore(int const signal, SignalAction const& oldAction, bool const installed)
    {
      if (installed)
      {
        std::ignore = ::sigaction(signal, &oldAction, nullptr);
      }
    }

    std::shared_ptr<State> _statePtr;
    SignalAction _oldInt{};
    SignalAction _oldTerm{};
    SignalAction _oldHup{};
    bool _intInstalled = false;
    bool _termInstalled = false;
    bool _hupInstalled = false;
    bool _ownsSignalHandlers = false;
    std::jthread _thread{};
  };

  SignalExitWatcher::Impl::Impl(compat::MoveOnlyFunction<void()> onExit)
    : _statePtr{std::make_shared<State>(std::move(onExit))}
  {
    if (!_statePtr->hasPipe())
    {
      return;
    }

    _thread = std::jthread{[statePtr = _statePtr](std::stop_token const& stopToken) { statePtr->run(stopToken); }};

    std::int32_t expected = -1;
    _ownsSignalHandlers = gSignalWriteFd.compare_exchange_strong(expected, _statePtr->writeFd());

    if (_ownsSignalHandlers)
    {
      _intInstalled = tryInstall(SIGINT, _oldInt);
      _termInstalled = tryInstall(SIGTERM, _oldTerm);
      _hupInstalled = tryInstall(SIGHUP, _oldHup);
    }
  }

  SignalExitWatcher::Impl::~Impl()
  {
    if (_ownsSignalHandlers)
    {
      restore(SIGINT, _oldInt, _intInstalled);
      restore(SIGTERM, _oldTerm, _termInstalled);
      restore(SIGHUP, _oldHup, _hupInstalled);
      auto expected = _statePtr->writeFd();
      std::ignore = gSignalWriteFd.compare_exchange_strong(expected, -1);

      while (gActiveSignalHandlers.load() != 0)
      {
        std::this_thread::yield();
      }
    }

    if (_thread.joinable() && _thread.get_id() == std::this_thread::get_id())
    {
      std::ignore = _thread.request_stop();
      // The worker retains State until the callback that destroyed this watcher returns.
      _thread.detach();
    }
  }

  void SignalExitWatcher::Impl::requestExit()
  {
    auto const statePtr = _statePtr;
    statePtr->requestExit();
  }

  SignalExitWatcher::SignalExitWatcher(compat::MoveOnlyFunction<void()> onExit)
    : _implPtr{std::make_unique<Impl>(std::move(onExit))}
  {
  }

  SignalExitWatcher::~SignalExitWatcher() = default;

  void SignalExitWatcher::requestExit()
  {
    _implPtr->requestExit();
  }
} // namespace ao::tui
