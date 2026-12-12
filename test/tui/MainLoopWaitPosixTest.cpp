// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/MainLoopWaitPosix.h"

#include "test/tui/MainLoopWaitTestSupport.h"

#include <catch2/catch_test_macros.hpp>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <tuple>

namespace ao::tui::test
{
  namespace
  {
    // A pipe whose read end stands in for terminal input.
    class InputPipe final
    {
    public:
      InputPipe() { REQUIRE(::pipe(_fds.data()) == 0); }

      ~InputPipe()
      {
        closeWriteEnd();
        std::ignore = ::close(_fds[0]);
      }

      InputPipe(InputPipe const&) = delete;
      InputPipe& operator=(InputPipe const&) = delete;
      InputPipe(InputPipe&&) = delete;
      InputPipe& operator=(InputPipe&&) = delete;

      std::int32_t readFd() const { return _fds[0]; }

      void makeReadable() const
      {
        auto const byte = std::byte{1};
        REQUIRE(::write(_fds[1], &byte, 1) == 1);
      }

      void drain() const
      {
        auto byte = std::byte{};
        REQUIRE(::read(_fds[0], &byte, 1) == 1);
      }

      void closeWriteEnd()
      {
        if (_fds[1] >= 0)
        {
          std::ignore = ::close(_fds[1]);
          _fds[1] = -1;
        }
      }

    private:
      std::array<int, 2> _fds{-1, -1};
    };
  } // namespace

  TEST_CASE("MainLoopWait - readable descriptor input ends each wait until it is drained")
  {
    auto const input = InputPipe{};
    auto const waitPtr = createPosixMainLoopWait(input.readFd());

    input.makeReadable();

    CHECK(waitElapsed(*waitPtr, {}, kUnreachedTimeout) < kPromptLatency);
    CHECK(waitElapsed(*waitPtr, {}, kUnreachedTimeout) < kPromptLatency);

    input.drain();

    CHECK(waitElapsed(*waitPtr, {}, kShortTimeout) >= kShortTimeout - kEarlyReturnThreshold);
  }

  TEST_CASE("MainLoopWait - a hung-up input descriptor ends one wait, then waits ignore it")
  {
    auto input = InputPipe{};
    auto const waitPtr = createPosixMainLoopWait(input.readFd());

    input.closeWriteEnd();

    CHECK(waitElapsed(*waitPtr, {}, kUnreachedTimeout) < kPromptLatency);
    CHECK(waitElapsed(*waitPtr, {}, kShortTimeout) >= kShortTimeout - kEarlyReturnThreshold);
  }
} // namespace ao::tui::test
