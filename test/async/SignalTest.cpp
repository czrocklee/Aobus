// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/async/Signal.h>

#include <ao/async/LoopExecutor.h>
#include <ao/async/Subscription.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::async::test
{
  TEST_CASE("Signal - invokes move-only handlers in connection order")
  {
    auto signal = Signal<std::int32_t>{};
    auto observed = std::vector<std::int32_t>{};

    CHECK_FALSE(signal.hasConnectedHandlers());

    auto firstSub = signal.connect([&](std::int32_t value) noexcept { observed.push_back(value); });
    auto secondSub = signal.connect([tokenPtr = std::make_unique<std::int32_t>(10), &observed](
                                      std::int32_t value) noexcept { observed.push_back(*tokenPtr + value); });

    CHECK(signal.hasConnectedHandlers());

    signal.emit(2);

    CHECK(observed == std::vector<std::int32_t>{2, 12});

    firstSub.reset();
    secondSub.reset();
    CHECK_FALSE(signal.hasConnectedHandlers());
  }

  TEST_CASE("Signal - connection and disconnection during emission affect later eligibility")
  {
    auto signal = Signal<std::int32_t>{};
    auto observed = std::vector<std::int32_t>{};
    auto addedSubs = std::vector<Subscription>{};
    auto thirdSub = Subscription{};

    auto const firstSub = signal.connect(
      [&](std::int32_t value) noexcept
      {
        observed.push_back(value);

        if (value == 1)
        {
          addedSubs.push_back(signal.connect([&](std::int32_t inner) noexcept { observed.push_back(100 + inner); }));
          thirdSub.reset();
        }
      });
    auto const secondSub = signal.connect([&](std::int32_t value) noexcept { observed.push_back(10 + value); });
    thirdSub = signal.connect([&](std::int32_t value) noexcept { observed.push_back(20 + value); });

    signal.emit(1);
    CHECK(observed == std::vector<std::int32_t>{1, 11});

    signal.emit(2);
    CHECK(observed == std::vector<std::int32_t>{1, 11, 2, 12, 102});
  }

  TEST_CASE("Signal - nested emission defers disconnected handler cleanup until the outer emission returns")
  {
    auto signal = Signal<std::int32_t>{};
    auto observed = std::vector<std::int32_t>{};
    auto tokenPtr = std::make_shared<std::int32_t>(7);
    auto const weakTokenPtr = std::weak_ptr<std::int32_t>{tokenPtr};
    auto nestedSub = Subscription{};

    nestedSub = signal.connect(
      [&, tokenPtr = std::move(tokenPtr)](std::int32_t value) noexcept
      {
        observed.push_back(value);

        if (value == 1)
        {
          signal.emit(2);
          observed.push_back(*tokenPtr);
        }
        else
        {
          nestedSub.reset();
          observed.push_back(-value);
        }
      });
    auto const otherSub = signal.connect([&](std::int32_t value) noexcept { observed.push_back(value * 10); });

    signal.emit(1);

    CHECK(observed == std::vector<std::int32_t>{1, 2, -2, 20, 7, 10});
    CHECK(weakTokenPtr.expired());

    signal.emit(3);
    CHECK(observed == std::vector<std::int32_t>{1, 2, -2, 20, 7, 10, 30});
  }

  TEST_CASE("Signal - disconnectAll prevents remaining and future delivery")
  {
    auto signal = Signal<>{};
    std::int32_t callCount = 0;

    auto const firstSub = signal.connect(
      [&] noexcept
      {
        ++callCount;
        signal.disconnectAll();
      });
    auto const secondSub = signal.connect([&] noexcept { callCount += 10; });

    signal.emit();
    signal.emit();

    CHECK(callCount == 1);
    CHECK_FALSE(signal.hasConnectedHandlers());
  }

  TEST_CASE("Signal - emitAndDisconnect clears connections added during delivery and permits new ones afterward")
  {
    auto signal = Signal<>{};
    auto observed = std::vector<std::string_view>{};
    auto addedSub = Subscription{};
    bool accepted = false;
    auto const firstSub = signal.connect(
      [&]
      {
        observed.emplace_back("first");
        addedSub = signal.connect([&] { observed.emplace_back("added during delivery"); });
        accepted = static_cast<bool>(addedSub);
      });

    signal.emitAndDisconnect();
    CHECK(accepted);
    CHECK_FALSE(signal.hasConnectedHandlers());

    auto const freshSub = signal.connect([&] { observed.emplace_back("fresh"); });
    signal.emit();
    CHECK(observed == std::vector<std::string_view>{"first", "fresh"});
  }

  TEST_CASE("Signal - releasing a disconnected handler can replace another subscription and emit")
  {
    auto signal = Signal<std::int32_t>{};
    auto observed = std::vector<std::int32_t>{};
    auto replaced = Subscription{};
    auto onRelease = Subscription{[&]
                                  {
                                    replaced.reset();
                                    replaced =
                                      signal.connect([&](std::int32_t value) { observed.push_back(10 + value); });
                                    signal.emit(1);
                                  }};
    auto retiring = signal.connect([onRelease = std::move(onRelease)](std::int32_t)
                                   { [[maybe_unused]] auto const& lifetime = onRelease; });
    replaced = signal.connect([&](std::int32_t value) { observed.push_back(-value); });
    auto const kept = signal.connect([&](std::int32_t value) { observed.push_back(value); });

    retiring.reset();
    signal.emit(2);

    CHECK(observed == std::vector<std::int32_t>{1, 11, 2, 12});
  }

  TEST_CASE("Signal - subscription move assignment disconnects the replaced handler")
  {
    auto signal = Signal<>{};
    auto observed = std::vector<std::int32_t>{};
    auto firstSub = signal.connect([&] noexcept { observed.push_back(1); });
    auto secondSub = signal.connect([&] noexcept { observed.push_back(2); });

    firstSub = std::move(secondSub);

    CHECK(firstSub);
    CHECK_FALSE(secondSub);

    signal.emit();

    CHECK(observed == std::vector<std::int32_t>{2});
  }

  TEST_CASE("Signal - owns the non-throwing terminal emission boundary")
  {
    // Observation reports something that already happened, so a handler failure
    // carries no decision the publisher could act on. Handlers may use ordinary
    // throwing callables; emit owns the fatal containment boundary.
    STATIC_REQUIRE_FALSE(std::is_nothrow_invocable_v<Signal<>::Handler>);
    STATIC_REQUIRE_FALSE(std::is_nothrow_invocable_v<Signal<std::int32_t>::Handler, std::int32_t>);

    STATIC_REQUIRE(std::is_constructible_v<Signal<>::Handler, decltype([] noexcept {})>);
    STATIC_REQUIRE(std::is_constructible_v<Signal<>::Handler, decltype([] {})>);
    STATIC_REQUIRE(std::is_constructible_v<Signal<std::int32_t>::Handler, decltype([](std::int32_t) {})>);

    // Synchronous delivery is the terminal boundary. Deferred delivery may
    // still fail while constructing or admitting the owned task.
    STATIC_REQUIRE(noexcept(std::declval<Signal<std::int32_t>&>().emit(0)));
    STATIC_REQUIRE_FALSE(noexcept(std::declval<Signal<std::int32_t>&>().post(std::declval<LoopExecutor&>(), 0)));
  }

  TEST_CASE("Signal - a disconnecting handler does not starve later observers")
  {
    auto signal = Signal<>{};
    auto observed = std::vector<std::int32_t>{};
    auto tokenPtr = std::make_shared<std::int32_t>(1);
    auto const weakTokenPtr = std::weak_ptr<std::int32_t>{tokenPtr};
    auto firstSub = Subscription{};

    firstSub = signal.connect(
      [&, tokenPtr = std::move(tokenPtr)] noexcept
      {
        [[maybe_unused]] auto const& retainedTokenPtr = tokenPtr;
        observed.push_back(1);
        firstSub.reset();
      });
    auto const secondSub = signal.connect([&] noexcept { observed.push_back(2); });
    auto const laterSub = signal.connect([&] noexcept { observed.push_back(3); });

    signal.emit();

    CHECK(observed == std::vector<std::int32_t>{1, 2, 3});
    CHECK(weakTokenPtr.expired());
  }

  TEST_CASE("Signal - destroying the owner during emission invalidates remaining subscriptions")
  {
    auto signalPtr = std::make_unique<Signal<std::int32_t>>();
    auto observed = std::vector<std::int32_t>{};
    auto firstSub = Subscription{};
    auto secondSub = Subscription{};

    firstSub = signalPtr->connect(
      [&](std::int32_t value) noexcept
      {
        observed.push_back(value);
        firstSub.reset();
        signalPtr.reset();
      });
    secondSub = signalPtr->connect([&](std::int32_t value) noexcept { observed.push_back(100 + value); });

    auto* const signal = signalPtr.get();
    signal->emit(1);

    CHECK(signalPtr == nullptr);
    CHECK(observed == std::vector<std::int32_t>{1});

    secondSub.reset();
  }

  TEST_CASE("Signal - post owns decayed payload and defers reentrant posts to a later turn", "[concurrency]")
  {
    auto executor = LoopExecutor{};
    auto signal = Signal<std::string const&>{};
    auto observed = std::vector<std::string>{};
    auto const sub = signal.connect(
      [&](std::string const& value) noexcept
      {
        observed.push_back(value);

        if (value == "first")
        {
          signal.post(executor, std::string{"second"});
          observed.emplace_back("handler returned");
        }
      });
    auto payload = std::string{"first"};

    auto producer = std::jthread{[&] { signal.post(executor, payload); }};
    producer.join();
    payload = "changed";

    CHECK(observed.empty());
    REQUIRE(executor.tryRunReadyTurn());
    CHECK(observed == std::vector<std::string>{"first", "handler returned"});
    REQUIRE(executor.tryRunReadyTurn());
    CHECK(observed == std::vector<std::string>{"first", "handler returned", "second"});
    CHECK_FALSE(executor.tryRunReadyTurn());
  }

  TEST_CASE("Signal - posted emission becomes a no-op after owner destruction", "[concurrency]")
  {
    auto executor = LoopExecutor{};
    auto signalPtr = std::make_unique<Signal<std::int32_t>>();
    std::int32_t callCount = 0;
    auto sub = signalPtr->connect([&](std::int32_t) noexcept { ++callCount; });

    signalPtr->post(executor, 1);
    signalPtr.reset();

    REQUIRE(executor.tryRunReadyTurn());
    CHECK(callCount == 0);

    sub.reset();
  }
} // namespace ao::async::test
