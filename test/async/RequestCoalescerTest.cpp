// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/async/RequestCoalescer.h>

#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace ao::async::test
{
  TEST_CASE("RequestCoalescer - equal keys share one ordered flight")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::string>;

    auto coalescer = Coalescer{};
    auto optFirstToken = std::optional<Coalescer::FlightToken>{};
    auto optOtherToken = std::optional<Coalescer::FlightToken>{};
    std::int32_t starts = 0;
    auto observed = std::vector<std::string>{};
    auto const first = coalescer.request(
      1,
      [&](std::string const& value) { observed.push_back("first:" + value); },
      [&](Coalescer::FlightToken token)
      {
        ++starts;
        optFirstToken = std::move(token);
      });
    auto const second = coalescer.request(
      1,
      [&](std::string const& value) { observed.push_back("second:" + value); },
      [&](Coalescer::FlightToken) { ++starts; });
    auto const other = coalescer.request(
      2,
      [&](std::string const& value) { observed.push_back("other:" + value); },
      [&](Coalescer::FlightToken token)
      {
        ++starts;
        optOtherToken = std::move(token);
      });

    REQUIRE(optFirstToken);
    REQUIRE(optOtherToken);
    CHECK(starts == 2);

    coalescer.complete(*optFirstToken, "ready");
    coalescer.complete(*optOtherToken, "done");

    CHECK(observed == std::vector<std::string>{"first:ready", "second:ready", "other:done"});
  }

  TEST_CASE("RequestCoalescer - callback-free work reserves a flight for later interests")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    auto coalescer = Coalescer{};
    auto optToken = std::optional<Coalescer::FlightToken>{};
    auto observed = std::vector<std::int32_t>{};
    auto const start = [&](Coalescer::FlightToken token) { optToken = std::move(token); };

    SECTION("Explicit prefetch")
    {
      coalescer.prefetch(1, start);
    }

    SECTION("Request with an empty callback")
    {
      CHECK_FALSE(coalescer.request(1, {}, start));
    }

    REQUIRE(optToken);
    std::int32_t extraStarts = 0;
    auto const unexpectedStart = [&](Coalescer::FlightToken) { ++extraStarts; };
    coalescer.prefetch(1, unexpectedStart);
    CHECK_FALSE(coalescer.request(1, {}, unexpectedStart));
    auto const request = coalescer.request(1, [&](std::int32_t value) { observed.push_back(value); }, unexpectedStart);
    CHECK(extraStarts == 0);

    coalescer.complete(*optToken, 42);
    CHECK(observed == std::vector<std::int32_t>{42});
  }

  TEST_CASE("RequestCoalescer - cancellation affects only its own interest", "[concurrency]")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    auto coalescer = Coalescer{};
    auto optToken = std::optional<Coalescer::FlightToken>{};
    auto firstCalled = std::atomic_bool{false};
    bool secondCalled = false;
    auto first = coalescer.request(
      1, [&](std::int32_t) { firstCalled = true; }, [&](Coalescer::FlightToken value) { optToken = std::move(value); });
    auto const second = coalescer.request(1, [&](std::int32_t) { secondCalled = true; }, [](Coalescer::FlightToken) {});
    auto cancellationThread = std::jthread{[request = std::move(first)] mutable { request.reset(); }};
    cancellationThread.join();

    REQUIRE(optToken);
    coalescer.complete(*optToken, 3);

    CHECK_FALSE(firstCalled.load());
    CHECK(secondCalled);
  }

  TEST_CASE("RequestCoalescer - completion retires a flight after every waiter cancels", "[concurrency]")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    auto coalescer = Coalescer{};
    auto optFirstToken = std::optional<Coalescer::FlightToken>{};
    auto optReplacementToken = std::optional<Coalescer::FlightToken>{};
    std::int32_t starts = 0;
    std::int32_t calls = 0;
    auto first = coalescer.request(
      1,
      [&](std::int32_t) { ++calls; },
      [&](Coalescer::FlightToken token)
      {
        ++starts;
        optFirstToken = std::move(token);
      });
    auto second = coalescer.request(1, [&](std::int32_t) { ++calls; }, [&](Coalescer::FlightToken) { ++starts; });

    first.reset();
    second.reset();
    REQUIRE(optFirstToken);
    coalescer.complete(*optFirstToken, 3);

    CHECK(starts == 1);
    CHECK(calls == 0);

    auto const replacement = coalescer.request(
      1,
      [&](std::int32_t) { ++calls; },
      [&](Coalescer::FlightToken token)
      {
        ++starts;
        optReplacementToken = std::move(token);
      });
    REQUIRE(optReplacementToken);
    coalescer.complete(*optReplacementToken, 4);

    CHECK(starts == 2);
    CHECK(calls == 1);
  }

  TEST_CASE("RequestCoalescer - request handles may outlive the owner", "[concurrency]")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    auto request = Coalescer::Request{};

    {
      auto coalescer = Coalescer{};
      request = coalescer.request(1, [](std::int32_t) {}, [](Coalescer::FlightToken) {});
    }

    auto worker = std::jthread{[request = std::move(request)] mutable { request.reset(); }};
    worker.join();
  }

  TEST_CASE("RequestCoalescer - completion permits a reentrant same-key flight")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    auto coalescer = Coalescer{};
    auto optFirstToken = std::optional<Coalescer::FlightToken>{};
    auto optNestedToken = std::optional<Coalescer::FlightToken>{};
    std::int32_t starts = 0;
    auto observed = std::vector<std::int32_t>{};
    auto nested = Coalescer::Request{};
    auto const first = coalescer.request(
      1,
      [&](std::int32_t value)
      {
        observed.push_back(value);
        nested = coalescer.request(
          1,
          [&](std::int32_t nestedValue) { observed.push_back(nestedValue); },
          [&](Coalescer::FlightToken token)
          {
            ++starts;
            optNestedToken = std::move(token);
          });
      },
      [&](Coalescer::FlightToken token)
      {
        ++starts;
        optFirstToken = std::move(token);
      });

    REQUIRE(optFirstToken);
    coalescer.complete(*optFirstToken, 4);
    REQUIRE(optNestedToken);
    coalescer.complete(*optNestedToken, 5);

    CHECK(starts == 2);
    CHECK(observed == std::vector<std::int32_t>{4, 5});
  }

  TEST_CASE("RequestCoalescer - an earlier callback may cancel a later callback")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    auto coalescer = Coalescer{};
    auto optToken = std::optional<Coalescer::FlightToken>{};
    auto later = Coalescer::Request{};
    auto observed = std::vector<std::int32_t>{};
    auto const earlier = coalescer.request(
      1,
      [&](std::int32_t value)
      {
        observed.push_back(value);
        later.reset();
      },
      [&](Coalescer::FlightToken value) { optToken = std::move(value); });
    later =
      coalescer.request(1, [&](std::int32_t value) { observed.push_back(-value); }, [](Coalescer::FlightToken) {});

    REQUIRE(optToken);
    coalescer.complete(*optToken, 3);

    CHECK(observed == std::vector<std::int32_t>{3});
  }

  TEST_CASE("RequestCoalescer - callback exceptions do not stop fanout")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    auto coalescer = Coalescer{};
    auto optToken = std::optional<Coalescer::FlightToken>{};
    bool laterCalled = false;
    auto const throwing = coalescer.request(
      1,
      [](std::int32_t) { throw std::runtime_error{"callback"}; },
      [&](Coalescer::FlightToken value) { optToken = std::move(value); });
    auto const later = coalescer.request(1, [&](std::int32_t) { laterCalled = true; }, [](Coalescer::FlightToken) {});

    REQUIRE(optToken);
    CHECK_THROWS_AS(coalescer.complete(*optToken, 0), std::runtime_error);
    CHECK(laterCalled);
  }

  TEST_CASE("RequestCoalescer - starter failure rolls back only the matching flight")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    std::int32_t starts = 0;
    std::int32_t failedReleases = 0;
    std::int32_t replacementReleases = 0;
    auto coalescer = Coalescer{};

    SECTION("The failed flight permits a retry")
    {
      bool retained = false;
      CHECK_THROWS_AS(coalescer.request(
                        1,
                        [](std::int32_t) {},
                        [&](Coalescer::FlightToken token)
                        {
                          ++starts;
                          retained = coalescer.tryRetainDependency(
                            token, utility::ScopedRegistration{[&] { ++failedReleases; }});
                          throw std::runtime_error{"start"};
                        }),
                      std::runtime_error);

      CHECK(retained);
      CHECK(failedReleases == 1);
      auto const retry = coalescer.request(1, [](std::int32_t) {}, [&](Coalescer::FlightToken) { ++starts; });

      CHECK(starts == 2);
    }

    SECTION("An outer starter failure preserves a reentrant replacement")
    {
      auto replacement = Coalescer::Request{};
      auto optReplacementToken = std::optional<Coalescer::FlightToken>{};
      auto observed = std::vector<std::int32_t>{};
      bool failedRetained = false;
      bool replacementRetained = false;
      CHECK_THROWS_AS(coalescer.request(
                        1,
                        [&](std::int32_t value) { observed.push_back(-value); },
                        [&](Coalescer::FlightToken failedToken)
                        {
                          ++starts;
                          failedRetained = coalescer.tryRetainDependency(
                            failedToken, utility::ScopedRegistration{[&] { ++failedReleases; }});
                          coalescer.clear();
                          replacement = coalescer.request(
                            1,
                            [&](std::int32_t value) { observed.push_back(value); },
                            [&](Coalescer::FlightToken token)
                            {
                              ++starts;
                              replacementRetained = coalescer.tryRetainDependency(
                                token, utility::ScopedRegistration{[&] { ++replacementReleases; }});
                              optReplacementToken = std::move(token);
                            });
                          throw std::runtime_error{"start"};
                        }),
                      std::runtime_error);

      REQUIRE(optReplacementToken);
      CHECK(failedRetained);
      CHECK(replacementRetained);
      CHECK(failedReleases == 1);
      CHECK(replacementReleases == 0);
      coalescer.prefetch(1, [&](Coalescer::FlightToken) { ++starts; });
      CHECK(starts == 2);
      coalescer.complete(*optReplacementToken, 7);
      CHECK(failedReleases == 1);
      CHECK(replacementReleases == 1);
      CHECK(observed == std::vector<std::int32_t>{7});
    }
  }

  TEST_CASE("RequestCoalescer - duplicate and foreign completions are ignored", "[concurrency]")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    auto coalescer = Coalescer{};
    auto foreignCoalescer = Coalescer{};
    auto optToken = std::optional<Coalescer::FlightToken>{};
    auto optForeignToken = std::optional<Coalescer::FlightToken>{};
    auto observed = std::vector<std::int32_t>{};
    auto foreignObserved = std::vector<std::int32_t>{};
    auto const request = coalescer.request(
      1,
      [&](std::int32_t value) { observed.push_back(value); },
      [&](Coalescer::FlightToken value) { optToken = std::move(value); });
    auto const foreignRequest = foreignCoalescer.request(
      1,
      [&](std::int32_t value) { foreignObserved.push_back(value); },
      [&](Coalescer::FlightToken value) { optForeignToken = std::move(value); });

    REQUIRE(optToken);
    REQUIRE(optForeignToken);
    coalescer.complete(*optForeignToken, 0);
    CHECK(observed.empty());
    CHECK(foreignObserved.empty());

    coalescer.complete(*optToken, 1);
    CHECK(observed == std::vector<std::int32_t>{1});
    coalescer.complete(*optToken, 2);
    CHECK(observed == std::vector<std::int32_t>{1});

    foreignCoalescer.complete(*optForeignToken, 3);
    CHECK(foreignObserved == std::vector<std::int32_t>{3});
  }

  TEST_CASE("RequestCoalescer - clear fences late completion from a replacement flight", "[concurrency]")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    auto coalescer = Coalescer{};
    auto optOldToken = std::optional<Coalescer::FlightToken>{};
    auto optReplacementToken = std::optional<Coalescer::FlightToken>{};
    auto observed = std::vector<std::int32_t>{};
    auto const oldRequest = coalescer.request(
      1,
      [&](std::int32_t value) { observed.push_back(value); },
      [&](Coalescer::FlightToken token) { optOldToken = std::move(token); });

    REQUIRE(optOldToken);
    coalescer.clear();

    auto const replacementRequest = coalescer.request(
      1,
      [&](std::int32_t value) { observed.push_back(value); },
      [&](Coalescer::FlightToken token) { optReplacementToken = std::move(token); });

    REQUIRE(optReplacementToken);
    coalescer.complete(*optOldToken, 1);
    CHECK(observed.empty());

    coalescer.complete(*optReplacementToken, 2);
    CHECK(observed == std::vector<std::int32_t>{2});
  }

  TEST_CASE("RequestCoalescer - exact-flight dependencies are retained until retirement", "[concurrency]")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    std::int32_t releases = 0;
    bool releasedBeforeCallback = false;
    auto coalescer = Coalescer{};
    auto optToken = std::optional<Coalescer::FlightToken>{};
    auto const request = coalescer.request(
      1,
      [&](std::int32_t) { releasedBeforeCallback = releases == 1; },
      [&](Coalescer::FlightToken token) { optToken = std::move(token); });

    REQUIRE(optToken);
    CHECK(coalescer.tryRetainDependency(*optToken, utility::ScopedRegistration{[&] { ++releases; }}));
    CHECK(releases == 0);

    coalescer.complete(*optToken, 4);

    CHECK(releases == 1);
    CHECK(releasedBeforeCallback);
  }

  TEST_CASE("RequestCoalescer - clear and stale tokens release dependencies immediately", "[concurrency]")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    std::int32_t releases = 0;
    auto coalescer = Coalescer{};
    auto optToken = std::optional<Coalescer::FlightToken>{};
    coalescer.prefetch(1, [&](Coalescer::FlightToken token) { optToken = std::move(token); });

    REQUIRE(optToken);
    CHECK(coalescer.tryRetainDependency(*optToken, utility::ScopedRegistration{[&] { ++releases; }}));
    coalescer.clear();
    CHECK(releases == 1);

    CHECK_FALSE(coalescer.tryRetainDependency(*optToken, utility::ScopedRegistration{[&] { ++releases; }}));
    CHECK(releases == 2);
  }

  TEST_CASE("RequestCoalescer - retired tokens cannot affect a reentrant replacement", "[concurrency]")
  {
    using Coalescer = RequestCoalescer<std::int32_t, std::int32_t>;

    std::int32_t staleReleases = 0;
    bool staleAccepted = true;
    auto coalescer = Coalescer{};
    auto optFirstToken = std::optional<Coalescer::FlightToken>{};
    auto optReplacementToken = std::optional<Coalescer::FlightToken>{};
    auto observed = std::vector<std::int32_t>{};
    auto replacement = Coalescer::Request{};
    auto const first = coalescer.request(
      1,
      [&](std::int32_t)
      {
        replacement = coalescer.request(
          1,
          [&](std::int32_t value) { observed.push_back(value); },
          [&](Coalescer::FlightToken token) { optReplacementToken = std::move(token); });
        // The outer fanout still holds the retired flight alive.
        staleAccepted =
          coalescer.tryRetainDependency(*optFirstToken, utility::ScopedRegistration{[&] { ++staleReleases; }});
        coalescer.complete(*optFirstToken, 2);
      },
      [&](Coalescer::FlightToken token) { optFirstToken = std::move(token); });

    REQUIRE(optFirstToken);
    coalescer.complete(*optFirstToken, 1);

    REQUIRE(optReplacementToken);
    CHECK_FALSE(staleAccepted);
    CHECK(staleReleases == 1);
    CHECK(observed.empty());

    coalescer.complete(*optReplacementToken, 3);
    CHECK(observed == std::vector<std::int32_t>{3});
  }
} // namespace ao::async::test
