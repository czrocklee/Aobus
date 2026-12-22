// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/MainLoopWaitPosix.h"

#include "tui/platform/MainLoopWait.h"
#include "tui/test/support/MainLoopWaitTestSupport.h"

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/loop.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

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

    // Replaces standard input, which FTXUI reads keys from, with a pipe.
    class StandardInputPipe final
    {
    public:
      StandardInputPipe()
        : _savedStdin{::dup(STDIN_FILENO)}
      {
        REQUIRE(_savedStdin >= 0);
        REQUIRE(::pipe(_fds.data()) == 0);
        REQUIRE(::dup2(_fds[0], STDIN_FILENO) == STDIN_FILENO);
        std::ignore = ::close(_fds[0]);
      }

      ~StandardInputPipe()
      {
        std::ignore = ::close(_fds[1]);
        std::ignore = ::dup2(_savedStdin, STDIN_FILENO);
        std::ignore = ::close(_savedStdin);
      }

      StandardInputPipe(StandardInputPipe const&) = delete;
      StandardInputPipe& operator=(StandardInputPipe const&) = delete;
      StandardInputPipe(StandardInputPipe&&) = delete;
      StandardInputPipe& operator=(StandardInputPipe&&) = delete;

      void write(std::string_view const bytes) const
      {
        REQUIRE(std::cmp_equal(::write(_fds[1], bytes.data(), bytes.size()), bytes.size()));
      }

    private:
      int _savedStdin = -1;
      std::array<int, 2> _fds{-1, -1};
    };

    // FTXUI gives up on a partial escape or UTF-8 sequence after 50 ms without input.
    constexpr auto kParserTimeout = std::chrono::milliseconds{50};
    constexpr auto kSplitInterval = std::chrono::milliseconds{25};

    struct SplitInput final
    {
      std::vector<ftxui::Event> events;
      MainLoopWait::Clock::duration measuredInterval{};
    };

    // Writes `first`, runs FTXUI turns from the terminal wait for `interval` while
    // another thread posts unrelated work and wakes the wait every millisecond,
    // then writes `second`.
    SplitInput receiveSplitInput(std::string_view const first,
                                 std::string_view const second,
                                 std::chrono::milliseconds const interval)
    {
      auto result = SplitInput{};
      auto const input = StandardInputPipe{};
      auto screen = ftxui::ScreenInteractive::FixedSize(10, 1);
      screen.HandlePipedInput(false);
      auto const componentPtr = ftxui::CatchEvent(ftxui::Renderer([] { return ftxui::text(""); }),
                                                  [&result](ftxui::Event const& event)
                                                  {
                                                    if (event != ftxui::Event::Custom)
                                                    {
                                                      result.events.push_back(event);
                                                    }

                                                    return true;
                                                  });
      auto loop = ftxui::Loop{&screen, componentPtr};
      auto const waitPtr = createPosixMainLoopWait(STDIN_FILENO);
      auto const runTurnsFor = [&](MainLoopWait::Clock::duration const duration)
      {
        auto const end = MainLoopWait::Clock::now() + duration;

        while (MainLoopWait::Clock::now() < end)
        {
          std::ignore = waitPtr->waitUntil({}, end);
          loop.RunOnce();
        }
      };
      auto poster = std::jthread{[&screen, &waitPtr](std::stop_token const& stopToken)
                                 {
                                   while (!stopToken.stop_requested())
                                   {
                                     screen.PostEvent(ftxui::Event::Custom);
                                     waitPtr->wake();
                                     std::this_thread::sleep_for(std::chrono::milliseconds{1});
                                   }
                                 }};

      input.write(first);
      auto const start = MainLoopWait::Clock::now();
      runTurnsFor(interval);
      result.measuredInterval = MainLoopWait::Clock::now() - start;
      input.write(second);
      runTurnsFor(std::chrono::milliseconds{5});
      poster.request_stop();
      poster.join();
      return result;
    }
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

  TEST_CASE("MainLoopWait - frequent wakes keep an escape sequence split across reads intact")
  {
    auto const input = receiveSplitInput("\x1B", "[A", kSplitInterval);

    if (input.measuredInterval >= kParserTimeout)
    {
      SKIP("the turns stalled past FTXUI's escape timeout");
    }

    CHECK(input.events == std::vector{ftxui::Event::ArrowUp});
  }

  TEST_CASE("MainLoopWait - frequent wakes keep a UTF-8 character split across reads intact")
  {
    auto const input = receiveSplitInput("\xC3", "\xA9", kSplitInterval);

    if (input.measuredInterval >= kParserTimeout)
    {
      SKIP("the turns stalled past FTXUI's escape timeout");
    }

    // Event equality compares only the bytes, so check the kind as well.
    REQUIRE(input.events.size() == 1);
    CHECK(input.events.front().is_character());
    CHECK(input.events.front().character() == "\xC3\xA9");
  }

  TEST_CASE("MainLoopWait - an Escape still pending when a mouse report arrives stays its own event")
  {
    auto const input = receiveSplitInput("\x1B", "\x1B[<0;3;1M", kSplitInterval);

    if (input.measuredInterval >= kParserTimeout)
    {
      SKIP("the turns stalled past FTXUI's escape timeout");
    }

    REQUIRE(input.events.size() == 2);
    CHECK(input.events.front() == ftxui::Event::Escape);
    CHECK(input.events.back().is_mouse());
  }

  TEST_CASE("MainLoopWait - a lone Escape still times out between frequent wakes")
  {
    auto const input = receiveSplitInput("\x1B", "", kParserTimeout + std::chrono::milliseconds{30});

    CHECK(input.events == std::vector{ftxui::Event::Escape});
  }
} // namespace ao::tui::test
