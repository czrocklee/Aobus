// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/NotificationService.h>

#include "async/testing/ExecutorTestSupport.h"
#include <ao/async/Runtime.h>
#include <ao/rt/NotificationIds.h>
#include <ao/rt/NotificationState.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    struct NotificationServiceFixture final
    {
      explicit NotificationServiceFixture(NotificationFeedLimits limits = {})
        : runtime{executor, 1}, service{runtime, limits}
      {
      }

      InlineExecutor executor;
      async::Runtime runtime;
      NotificationService service;
    };
  } // namespace

  TEST_CASE("NotificationService - post publishes one immutable snapshot")
  {
    auto fixture = NotificationServiceFixture{};
    auto& service = fixture.service;
    auto updates = std::vector<NotificationFeedUpdate>{};
    auto const sub =
      service.onFeedUpdated([&](NotificationFeedUpdate const& update) noexcept { updates.push_back(update); });

    service.post(NotificationSeverity::Info, "test message", NotificationLifetime::history());

    REQUIRE(updates.size() == 1);
    auto const& update = updates.front();
    CHECK(update.mutationKind == NotificationFeedMutationKind::Posted);
    CHECK(update.id == NotificationId{1});
    REQUIRE(update.feedPtr);
    REQUIRE(update.feedPtr->entries.size() == 1);
    CHECK(update.feedPtr->entries.front().id == NotificationId{1});
    CHECK(std::get<std::string>(update.feedPtr->entries.front().message) == "test message");
  }

  TEST_CASE("NotificationService - request post stores product notification state")
  {
    auto fixture = NotificationServiceFixture{};
    auto const report = NotificationReport{
      .templateId = NotificationReportTemplate::PlaybackDecodeFailed,
      .trackId = TrackId{7},
      .subject = "Song",
      .detail = "bad frame",
    };

    fixture.service.post(NotificationRequest{
      .severity = NotificationSeverity::Error,
      .message = report,
      .lifetime = NotificationLifetime::pinned(),
    });

    auto const feed = fixture.service.feed();
    REQUIRE(feed.entries.size() == 1);
    auto const& entry = feed.entries.front();
    CHECK(entry.id == NotificationId{1});
    CHECK(entry.severity == NotificationSeverity::Error);
    CHECK(entry.lifetime == NotificationLifetime::pinned());
    REQUIRE(std::holds_alternative<NotificationReport>(entry.message));
    CHECK(std::get<NotificationReport>(entry.message) == report);
  }

  TEST_CASE("NotificationService - invalid bounded input publishes nothing and preserves identity")
  {
    auto limits = NotificationFeedLimits{};
    limits.maxTextBytes = 32;
    auto fixture = NotificationServiceFixture{limits};
    auto& service = fixture.service;
    std::int32_t updateCount = 0;
    auto const sub = service.onFeedUpdated([&](NotificationFeedUpdate const&) noexcept { ++updateCount; });

    service.post(NotificationSeverity::Info, std::string(33, 'x'), NotificationLifetime::history());
    service.post(NotificationSeverity::Info,
                 "invalid duration",
                 NotificationLifetime::transient(std::chrono::milliseconds::zero()));
    service.createOrUpdate(NotificationReportKey{},
                           NotificationRequest{
                             .message = "empty key",
                             .lifetime = NotificationLifetime::history(),
                           });

    CHECK(service.feed().entries.empty());
    CHECK(updateCount == 0);

    service.post(NotificationSeverity::Info, "accepted", NotificationLifetime::history());

    REQUIRE(service.feed().entries.size() == 1);
    CHECK(service.feed().entries.front().id == NotificationId{1});
  }

  TEST_CASE("NotificationService - structured report bounds cover subject and detail")
  {
    auto limits = NotificationFeedLimits{};
    limits.maxTextBytes = 32;
    auto fixture = NotificationServiceFixture{limits};
    auto& service = fixture.service;
    std::int32_t updateCount = 0;
    auto const sub = service.onFeedUpdated([&](NotificationFeedUpdate const&) noexcept { ++updateCount; });

    service.post(NotificationRequest{
      .message =
        NotificationReport{
          .templateId = NotificationReportTemplate::PlaybackDecodeFailed,
          .subject = std::string(33, 's'),
          .detail = "short",
        },
      .lifetime = NotificationLifetime::history(),
    });
    service.post(NotificationRequest{
      .message =
        NotificationReport{
          .templateId = NotificationReportTemplate::PlaybackDecodeFailed,
          .subject = "short",
          .detail = std::string(33, 'd'),
        },
      .lifetime = NotificationLifetime::history(),
    });

    CHECK(service.feed().entries.empty());
    CHECK(updateCount == 0);

    auto const report = NotificationReport{
      .templateId = NotificationReportTemplate::PlaybackDecodeFailed,
      .trackId = TrackId{7},
      .subject = "Song",
      .detail = "bad frame",
    };
    service.post(NotificationRequest{
      .message = report,
      .lifetime = NotificationLifetime::history(),
    });

    REQUIRE(service.feed().entries.size() == 1);
    CHECK(service.feed().entries.front().id == NotificationId{1});
    REQUIRE(std::holds_alternative<NotificationReport>(service.feed().entries.front().message));
    CHECK(std::get<NotificationReport>(service.feed().entries.front().message) == report);
  }

  TEST_CASE("NotificationService - history eviction is atomic and pinned exhaustion rejects")
  {
    auto limits = NotificationFeedLimits{};
    limits.maxEntries = 3;
    auto fixture = NotificationServiceFixture{limits};
    auto& service = fixture.service;
    auto updates = std::vector<NotificationFeedUpdate>{};
    auto const sub =
      service.onFeedUpdated([&](NotificationFeedUpdate const& update) noexcept { updates.push_back(update); });

    service.post(NotificationSeverity::Info, "first", NotificationLifetime::history());
    service.post(NotificationSeverity::Info, "second", NotificationLifetime::history());
    service.post(NotificationSeverity::Info, "third", NotificationLifetime::history());
    REQUIRE(updates.size() == 3);
    REQUIRE(service.feed().entries.size() == 3);

    service.post(NotificationSeverity::Warning, "pinned one", NotificationLifetime::pinned());
    REQUIRE(updates.size() == 4);
    REQUIRE(updates.back().feedPtr);
    REQUIRE(updates.back().feedPtr->entries.size() == 3);
    CHECK(std::get<std::string>(updates.back().feedPtr->entries[0].message) == "second");
    CHECK(std::get<std::string>(updates.back().feedPtr->entries[1].message) == "third");
    CHECK(std::get<std::string>(updates.back().feedPtr->entries[2].message) == "pinned one");
    auto const firstPinnedId = updates.back().id;
    service.post(NotificationSeverity::Warning, "pinned two", NotificationLifetime::pinned());
    REQUIRE(updates.size() == 5);
    REQUIRE(updates.back().feedPtr);
    REQUIRE(updates.back().feedPtr->entries.size() == 3);
    CHECK(std::get<std::string>(updates.back().feedPtr->entries[0].message) == "third");
    CHECK(updates.back().feedPtr->entries[1].id == firstPinnedId);
    CHECK(std::get<std::string>(updates.back().feedPtr->entries[2].message) == "pinned two");
    auto const secondPinnedId = updates.back().id;
    service.post(NotificationSeverity::Warning, "pinned three", NotificationLifetime::pinned());
    REQUIRE(updates.size() == 6);
    REQUIRE(updates.back().feedPtr);
    REQUIRE(updates.back().feedPtr->entries.size() == 3);
    CHECK(updates.back().feedPtr->entries[0].id == firstPinnedId);
    CHECK(updates.back().feedPtr->entries[1].id == secondPinnedId);
    CHECK(std::get<std::string>(updates.back().feedPtr->entries[2].message) == "pinned three");
    auto const thirdPinnedId = updates.back().id;

    service.post(NotificationSeverity::Error, "no room", NotificationLifetime::pinned());

    CHECK(updates.size() == 6);
    REQUIRE(service.feed().entries.size() == 3);
    CHECK(service.feed().entries[0].id == firstPinnedId);
    CHECK(service.feed().entries[1].id == secondPinnedId);
    CHECK(service.feed().entries[2].id == thirdPinnedId);
  }

  TEST_CASE("NotificationService - eviction skips a pinned head and removes the oldest history entry")
  {
    auto fixture = NotificationServiceFixture{{.maxEntries = 3}};
    auto& service = fixture.service;
    service.post(NotificationSeverity::Warning, "pinned", NotificationLifetime::pinned());
    service.post(NotificationSeverity::Info, "older", NotificationLifetime::history());
    service.post(NotificationSeverity::Info, "newer", NotificationLifetime::history());

    auto const key = NotificationReportKey{"runtime.operation.current"};
    auto request = NotificationRequest{.message = "incoming", .lifetime = NotificationLifetime::history()};
    service.createOrUpdate(key, request);

    auto const feed = service.feed();
    REQUIRE(feed.entries.size() == 3);
    CHECK(feed.entries[0].id == NotificationId{1});
    CHECK(feed.entries[1].id == NotificationId{3});
    CHECK(feed.entries[2].id == NotificationId{4});

    service.post(NotificationSeverity::Info, "later", NotificationLifetime::history());
    request.message = "updated";
    service.createOrUpdate(key, request);

    auto const updated = service.feed();
    REQUIRE(updated.entries.size() == 3);
    CHECK(updated.entries[0].id == NotificationId{1});
    CHECK(updated.entries[1].id == NotificationId{4});
    CHECK(updated.entries[2].id == NotificationId{5});
    CHECK(std::get<std::string>(updated.entries[1].message) == "updated");
  }

  TEST_CASE("NotificationService - zero capacity rejects history without publishing")
  {
    auto fixture = NotificationServiceFixture{{.maxEntries = 0}};
    auto& service = fixture.service;
    bool published = false;
    auto const sub = service.onFeedUpdated([&](NotificationFeedUpdate const&) noexcept { published = true; });

    service.post(NotificationSeverity::Info, "no room", NotificationLifetime::history());

    CHECK_FALSE(published);
    CHECK(service.feed().entries.empty());
  }

  TEST_CASE("NotificationService - a sole keyed report becomes evictable only after changing to history")
  {
    auto fixture = NotificationServiceFixture{{.maxEntries = 1}};
    auto& service = fixture.service;
    auto updates = std::vector<NotificationFeedUpdate>{};
    auto const sub =
      service.onFeedUpdated([&](NotificationFeedUpdate const& update) noexcept { updates.push_back(update); });
    auto const key = NotificationReportKey{"runtime.operation.current"};
    auto request = NotificationRequest{.message = "report", .lifetime = NotificationLifetime::pinned()};
    service.createOrUpdate(key, request);
    REQUIRE(updates.size() == 1);
    REQUIRE(updates.front().feedPtr);

    service.post(NotificationSeverity::Info, "incoming", NotificationLifetime::history());

    REQUIRE(updates.size() == 1);
    CHECK(service.feed().entries == updates.front().feedPtr->entries);
    request.lifetime = NotificationLifetime::history();
    service.createOrUpdate(key, request);
    service.post(NotificationSeverity::Info, "incoming", NotificationLifetime::history());

    REQUIRE(updates.size() == 3);

    for (auto const& update : updates)
    {
      REQUIRE(update.feedPtr);
      REQUIRE(update.feedPtr->entries.size() == 1);
      CHECK(update.feedPtr->entries.front().id == update.id);
    }

    CHECK(updates[0].mutationKind == NotificationFeedMutationKind::Posted);
    CHECK(updates[0].id == NotificationId{1});
    CHECK(updates[0].feedPtr->entries.front().lifetime == NotificationLifetime::pinned());
    CHECK(updates[1].mutationKind == NotificationFeedMutationKind::ReportUpdated);
    CHECK(updates[1].id == NotificationId{1});
    CHECK(updates[1].feedPtr->entries.front().lifetime == NotificationLifetime::history());
    CHECK(updates[2].mutationKind == NotificationFeedMutationKind::Posted);
    CHECK(updates[2].id == NotificationId{2});
    CHECK(std::get<std::string>(updates[2].feedPtr->entries.front().message) == "incoming");
    CHECK(service.feed().entries == updates[2].feedPtr->entries);
  }

  TEST_CASE("NotificationService - keyed report coalesces and suppresses identical updates")
  {
    auto fixture = NotificationServiceFixture{};
    auto& service = fixture.service;
    auto updates = std::vector<NotificationFeedUpdate>{};
    auto const sub =
      service.onFeedUpdated([&](NotificationFeedUpdate const& update) noexcept { updates.push_back(update); });
    auto const key = NotificationReportKey{"playback.skipped.current"};
    auto request = NotificationRequest{
      .severity = NotificationSeverity::Warning,
      .message =
        NotificationReport{
          .templateId = NotificationReportTemplate::PlaybackTracksSkipped,
          .count = 1,
        },
      .lifetime = NotificationLifetime::history(),
    };

    service.createOrUpdate(key, request);
    REQUIRE(service.feed().entries.size() == 1);
    auto const createdId = service.feed().entries.front().id;
    service.createOrUpdate(key, request);
    std::get<NotificationReport>(request.message).count = 2;
    service.createOrUpdate(key, request);

    REQUIRE(updates.size() == 2);
    CHECK(updates[0].mutationKind == NotificationFeedMutationKind::Posted);
    CHECK(updates[1].mutationKind == NotificationFeedMutationKind::ReportUpdated);
    CHECK(updates[1].id == createdId);
    REQUIRE(service.feed().entries.size() == 1);
    auto const feed = service.feed();
    auto const& entry = feed.entries.front();
    CHECK(entry.id == createdId);
    REQUIRE(entry.optReportKey);
    CHECK(*entry.optReportKey == key);
    REQUIRE(std::holds_alternative<NotificationReport>(entry.message));
    CHECK(std::get<NotificationReport>(entry.message).count == 2);
  }

  TEST_CASE("NotificationService - contract-fulfilling feed observers see committed updates")
  {
    // The feed cannot act on an observer failure: publication is already
    // committed. The owning Signal emission boundary accepts ordinary handlers
    // so it can diagnose an escaping exception before aborting.
    auto fixture = NotificationServiceFixture{};
    auto& service = fixture.service;
    std::int32_t firstObserverCount = 0;
    std::int32_t laterObserverCount = 0;
    auto const firstSub = service.onFeedUpdated([&](NotificationFeedUpdate const&) { ++firstObserverCount; });
    auto const laterSub = service.onFeedUpdated([&](NotificationFeedUpdate const&) noexcept { ++laterObserverCount; });

    CHECK_NOTHROW(service.post(NotificationSeverity::Warning, "committed", NotificationLifetime::history()));
    CHECK_NOTHROW(service.post(NotificationSeverity::Info, "later", NotificationLifetime::history()));

    CHECK(firstObserverCount == 2);
    CHECK(laterObserverCount == 2);
  }

  TEST_CASE("NotificationService - reentrant report update preserves immutable publication order")
  {
    auto fixture = NotificationServiceFixture{};
    auto& service = fixture.service;
    auto const key = NotificationReportKey{"runtime.operation.current"};
    auto updatedRequest = NotificationRequest{
      .message = "updated",
      .lifetime = NotificationLifetime::history(),
    };
    auto observedFeeds = std::vector<std::shared_ptr<NotificationFeedState const>>{};
    auto observedMessages = std::vector<std::string>{};
    bool observedNullFeed = false;
    auto const mutatingSub = service.onFeedUpdated(
      [&](NotificationFeedUpdate const& update) noexcept
      {
        if (update.mutationKind == NotificationFeedMutationKind::Posted)
        {
          service.createOrUpdate(key, updatedRequest);
        }
      });
    auto const observingSub = service.onFeedUpdated(
      [&](NotificationFeedUpdate const& update) noexcept
      {
        if (!update.feedPtr)
        {
          observedNullFeed = true;
          return;
        }

        if (update.feedPtr->entries.size() != 1)
        {
          return;
        }

        observedFeeds.push_back(update.feedPtr);
        observedMessages.emplace_back(std::get<std::string>(update.feedPtr->entries.front().message));
      });

    service.createOrUpdate(key,
                           NotificationRequest{
                             .message = "initial",
                             .lifetime = NotificationLifetime::history(),
                           });

    CHECK_FALSE(observedNullFeed);
    REQUIRE(observedFeeds.size() == 2);
    CHECK(observedMessages == std::vector<std::string>{"initial", "updated"});
    CHECK(std::get<std::string>(observedFeeds[0]->entries.front().message) == "initial");
    CHECK(std::get<std::string>(observedFeeds[1]->entries.front().message) == "updated");
    CHECK(std::get<std::string>(service.feed().entries.front().message) == "updated");
  }

  TEST_CASE("NotificationService - reentrant post advances the id watermark before publication")
  {
    auto fixture = NotificationServiceFixture{};
    auto& service = fixture.service;
    bool nestedPosted = false;
    auto const sub = service.onFeedUpdated(
      [&](NotificationFeedUpdate const&) noexcept
      {
        if (!nestedPosted)
        {
          nestedPosted = true;
          service.post(NotificationSeverity::Info, "nested", NotificationLifetime::history());
        }
      });

    service.post(NotificationSeverity::Info, "outer", NotificationLifetime::history());

    REQUIRE(service.feed().entries.size() == 2);
    CHECK(service.feed().entries[0].id == NotificationId{1});
    CHECK(service.feed().entries[1].id == NotificationId{2});
    CHECK(std::get<std::string>(service.feed().entries[0].message) == "outer");
    CHECK(std::get<std::string>(service.feed().entries[1].message) == "nested");
  }
} // namespace ao::rt::test
