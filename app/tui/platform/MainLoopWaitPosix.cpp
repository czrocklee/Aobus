// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/MainLoopWaitPosix.h"

#include "tui/platform/MainLoopWait.h"
#include <ao/rt/Log.h>

#include <fcntl.h>
#include <sys/poll.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <thread>
#include <tuple>
#include <utility>

namespace ao::tui
{
  namespace
  {
    bool tryConfigurePipeEnd(int const fd)
    {
      // fcntl is a variadic POSIX API even when a command consumes one integer argument.
      auto const statusFlags = ::fcntl(fd, F_GETFL, 0);     // NOLINT(cppcoreguidelines-pro-type-vararg)
      auto const descriptorFlags = ::fcntl(fd, F_GETFD, 0); // NOLINT(cppcoreguidelines-pro-type-vararg)
      return statusFlags >= 0 && descriptorFlags >= 0 &&
             ::fcntl(fd, F_SETFL, statusFlags | O_NONBLOCK) == 0 &&   // NOLINT(cppcoreguidelines-pro-type-vararg)
             ::fcntl(fd, F_SETFD, descriptorFlags | FD_CLOEXEC) == 0; // NOLINT(cppcoreguidelines-pro-type-vararg)
    }

    void closeFd(int& fd) noexcept
    {
      if (fd >= 0)
      {
        std::ignore = ::close(fd);
        fd = -1;
      }
    }

    std::int32_t pollTimeoutMilliseconds(MainLoopWait::Clock::duration const remaining)
    {
      if (remaining <= MainLoopWait::Clock::duration::zero())
      {
        return 0;
      }

      auto const milliseconds = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
      return static_cast<std::int32_t>(
        std::min<std::chrono::milliseconds::rep>(milliseconds, std::numeric_limits<std::int32_t>::max()));
    }

    class PosixMainLoopWait final : public MainLoopWait
    {
    public:
      PosixMainLoopWait(std::int32_t const inputFd, bool const ownsInput)
        : _inputFd{inputFd}, _ownsInput{ownsInput}
      {
        if (::pipe(_wakePipe.data()) != 0 || !tryConfigurePipeEnd(_wakePipe[0]) || !tryConfigurePipeEnd(_wakePipe[1]))
        {
          APP_LOG_WARN("TUI: main-loop wake pipe unavailable (errno {}); turns follow deadlines only", errno);
          closeFd(_wakePipe[1]);
          closeFd(_wakePipe[0]);
        }
      }

      ~PosixMainLoopWait() override
      {
        closeFd(_wakePipe[1]);
        closeFd(_wakePipe[0]);

        if (_ownsInput)
        {
          closeFd(_inputFd);
        }
      }

      PosixMainLoopWait(PosixMainLoopWait const&) = delete;
      PosixMainLoopWait& operator=(PosixMainLoopWait const&) = delete;
      PosixMainLoopWait(PosixMainLoopWait&&) = delete;
      PosixMainLoopWait& operator=(PosixMainLoopWait&&) = delete;

      void wake() noexcept override
      {
        if (_wakePipe[1] >= 0)
        {
          // A full pipe already holds a pending wake, so EAGAIN loses nothing.
          auto const token = std::byte{1};
          std::ignore = ::write(_wakePipe[1], &token, sizeof(token));
        }
      }

      Outcome waitUntil(Clock::time_point const earliestTime, Clock::time_point const deadline) override
      {
        std::this_thread::sleep_until(earliestTime);

        // poll() ignores negative descriptors, so an absent channel needs no special case.
        auto fds = std::array<::pollfd, 2>{
          {
            {.fd = _wakePipe[0], .events = POLLIN, .revents = 0},
            {.fd = _watchesInput ? _inputFd : -1, .events = POLLIN, .revents = 0},
          },
        };
        auto const ready = ::poll(fds.data(), fds.size(), pollTimeoutMilliseconds(deadline - Clock::now()));

        if (ready < 0 && errno != EINTR)
        {
          // A persistent failure would otherwise log on every turn.
          if (!std::exchange(_pollFailureLogged, true))
          {
            APP_LOG_WARN("TUI: main-loop wait failed (errno {}); turns follow deadlines", errno);
          }

          std::this_thread::sleep_until(deadline);
          return Outcome::Turn;
        }

        if (fds[0].revents != 0)
        {
          drainWakes();
        }

        // A hung-up or invalid terminal stays ready forever; stop watching it so
        // the exit path does not spin while it settles.
        if ((fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0)
        {
          _watchesInput = false;
        }

        return Outcome::Turn;
      }

    private:
      void drainWakes() const noexcept
      {
        auto buffer = std::array<std::byte, 64>{};

        while (::read(_wakePipe[0], buffer.data(), buffer.size()) > 0)
        {
        }
      }

      std::int32_t _inputFd;
      bool _ownsInput;
      bool _watchesInput = true;
      bool _pollFailureLogged = false;
      std::array<int, 2> _wakePipe{-1, -1};
    };
  } // namespace

  std::unique_ptr<MainLoopWait> createTerminalMainLoopWait()
  {
    if (::isatty(STDIN_FILENO) != 0)
    {
      return std::make_unique<PosixMainLoopWait>(STDIN_FILENO, false);
    }

    // FTXUI reads keyboard input from the controlling terminal when standard
    // input is redirected; without one it has no terminal input to wait on.
    auto const ttyFd = ::open("/dev/tty", O_RDONLY | O_NOCTTY | O_CLOEXEC); // NOLINT(cppcoreguidelines-pro-type-vararg)
    return std::make_unique<PosixMainLoopWait>(ttyFd, ttyFd >= 0);
  }

  std::unique_ptr<MainLoopWait> createMainLoopWait()
  {
    return std::make_unique<PosixMainLoopWait>(-1, false);
  }

  std::unique_ptr<MainLoopWait> createPosixMainLoopWait(std::int32_t const inputFd)
  {
    return std::make_unique<PosixMainLoopWait>(inputFd, false);
  }
} // namespace ao::tui
