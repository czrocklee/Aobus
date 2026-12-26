// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "uimodel/status/activity/ActivityStatusFeedProjection.h"
#include "uimodel/test/status/activity/ActivityStatusFeedProjectionTestSupport.h"
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/LibraryTaskEvents.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_test_macros.hpp>

namespace ao::uimodel::test
{
  TEST_CASE("ActivityStatusFeedProjection - language replacement refreshes grouped warnings and keeps detail sources")
  {
    auto const notifications = feed({
      entry(rt::NotificationId{1}, rt::NotificationSeverity::Warning, "First warning"),
      entry(rt::NotificationId{2}, rt::NotificationSeverity::Warning, "Second warning"),
    });
    auto projection = ActivityStatusFeedProjection{ao::test::englishMessageCatalog(), notifications};
    auto const previous = projection.viewState().compact.text;
    projection.setTextCatalog(ao::test::messageCatalog("de"), notifications);
    CHECK(projection.viewState().compact.text != previous);
    CHECK(projection.viewState().compact.kind == ActivityStatusKind::Warning);
    auto const& items = projection.viewState().detail.items;
    REQUIRE(items.size() == 2);
    CHECK(items[0].id == rt::NotificationId{2});
    CHECK(items[0].message == "Second warning");
    CHECK(items[1].id == rt::NotificationId{1});
    CHECK(items[1].message == "First warning");
  }

  TEST_CASE("ActivityStatusFeedProjection - live language change refreshes active progress without losing fraction")
  {
    auto projection = ActivityStatusFeedProjection{ao::test::englishMessageCatalog(), feed({})};
    projection.handleLibraryTaskProgress(
      libraryTaskProgress(rt::LibraryTaskProgressKind::Scanning, "track.flac", 0.625));
    auto const previous = projection.viewState().compact.text;
    auto const& optTask = projection.viewState().detail.optLibraryTask;
    REQUIRE(optTask);
    auto const previousDetail = optTask->message;
    projection.setTextCatalog(ao::test::messageCatalog("de"), feed({}));
    CHECK(projection.viewState().compact.text != previous);
    CHECK(projection.viewState().compact.kind == ActivityStatusKind::Processing);
    CHECK(projection.viewState().compact.optProgressFraction == 0.625);
    REQUIRE(optTask);
    CHECK(optTask->message != previousDetail);
    CHECK(optTask->message.contains("track.flac"));
    CHECK(optTask->progressFraction == 0.625);
  }

  TEST_CASE("ActivityStatusFeedProjection - projects compact state from runtime priority")
  {
    auto feedProjection = ActivityStatusFeedProjection{ao::test::englishMessageCatalog(), feed({})};

    SECTION("initial state is idle without surfacing historical info")
    {
      feedProjection = ActivityStatusFeedProjection{
        ao::test::englishMessageCatalog(),
        feed({entry(rt::NotificationId{1}, rt::NotificationSeverity::Info, "Saved playlist")})};

      CHECK(feedProjection.viewState().compact.kind == ActivityStatusKind::Idle);
      CHECK(feedProjection.viewState().detail.items.empty());
      CHECK_FALSE(hasDetailContent(feedProjection.viewState().detail));
    }

    SECTION("library progress owns the compact readout")
    {
      feedProjection.handleLibraryTaskProgress(
        libraryTaskProgress(rt::LibraryTaskProgressKind::Scanning, "long-file-name.flac", 0.625));

      auto const& compact = feedProjection.viewState().compact;
      CHECK(compact.kind == ActivityStatusKind::Processing);
      CHECK(compact.text == "Scanning library");
      CHECK(compact.optProgressFraction == 0.625);
      CHECK(!compact.optAutoDismissTimeout);
    }

    SECTION("progress finish clears the task without synthesizing an outcome")
    {
      feedProjection.handleLibraryTaskProgress(
        libraryTaskProgress(rt::LibraryTaskProgressKind::Updating, "track.flac", 0.8));
      feedProjection.handleLibraryProgressFinished(libraryTaskProgressFinished(), feed({}));

      auto const& compact = feedProjection.viewState().compact;
      CHECK(compact.kind == ActivityStatusKind::Idle);
      CHECK(compact.text.empty());
      CHECK_FALSE(compact.optAutoDismissTimeout);
      CHECK_FALSE(feedProjection.viewState().detail.optLibraryTask);
    }

    SECTION("notification during task is deferred and errors appear when progress finishes")
    {
      feedProjection.handleLibraryTaskProgress(
        libraryTaskProgress(rt::LibraryTaskProgressKind::Scanning, "album.flac", 0.4));

      auto const error = entry(
        rt::NotificationId{4}, rt::NotificationSeverity::Error, "Import failed", rt::NotificationLifetime::pinned());
      auto const currentFeed = feed({error});
      feedProjection.handleFeedUpdated(postedUpdate(currentFeed, rt::NotificationId{4}));
      CHECK(feedProjection.viewState().compact.kind == ActivityStatusKind::Processing);

      feedProjection.handleLibraryProgressFinished(libraryTaskProgressFinished(), currentFeed);

      auto const& compact = feedProjection.viewState().compact;
      CHECK(compact.kind == ActivityStatusKind::Error);
      CHECK(compact.text == "Import failed");
      CHECK(!compact.optAutoDismissTimeout);
    }

    SECTION("deferred persistent notification is ignored when removed before progress finishes")
    {
      feedProjection.handleLibraryTaskProgress(
        libraryTaskProgress(rt::LibraryTaskProgressKind::Scanning, "album.flac", 0.4));

      auto const error = entry(
        rt::NotificationId{15}, rt::NotificationSeverity::Error, "Import failed", rt::NotificationLifetime::pinned());
      feedProjection.handleFeedUpdated(postedUpdate(feed({error}), rt::NotificationId{15}));

      feedProjection.handleLibraryProgressFinished(libraryTaskProgressFinished(), feed({}));

      CHECK(feedProjection.viewState().compact.kind == ActivityStatusKind::Idle);
      CHECK(feedProjection.viewState().detail.items.empty());
    }

    SECTION("finished pulse carries no terminal status")
    {
      feedProjection.handleLibraryTaskProgress(
        libraryTaskProgress(rt::LibraryTaskProgressKind::Scanning, "album.flac", 0.4));
      feedProjection.handleLibraryProgressFinished(libraryTaskProgressFinished(), feed({}));

      CHECK(feedProjection.viewState().compact.kind == ActivityStatusKind::Idle);
      CHECK_FALSE(feedProjection.viewState().detail.optLibraryTask);
    }

    SECTION("info does not override persistent warnings")
    {
      auto const warningFeed =
        feed({entry(rt::NotificationId{2}, rt::NotificationSeverity::Warning, "Partial import")});
      feedProjection.handleFeedUpdated(postedUpdate(warningFeed, rt::NotificationId{2}));

      auto const infoFeed = feed({
        entry(rt::NotificationId{2}, rt::NotificationSeverity::Warning, "Partial import"),
        entry(rt::NotificationId{3}, rt::NotificationSeverity::Info, "Saved playlist"),
      });
      feedProjection.handleFeedUpdated(postedUpdate(infoFeed, rt::NotificationId{3}));

      CHECK(feedProjection.viewState().compact.kind == ActivityStatusKind::Warning);
      CHECK(feedProjection.viewState().compact.text == "Partial import");
    }
  }

  TEST_CASE("ActivityStatusFeedProjection - overlapping tasks retain detail until both finish")
  {
    auto feedProjection = ActivityStatusFeedProjection{ao::test::englishMessageCatalog(), feed({})};
    auto const scanId = rt::LibraryTaskProgressId{11};
    auto const exportId = rt::LibraryTaskProgressId{12};
    feedProjection.handleLibraryTaskProgress(
      libraryTaskProgress(rt::LibraryTaskProgressKind::Scanning, "album.flac", 0.4, scanId));
    feedProjection.handleLibraryTaskProgress(
      libraryTaskProgress(rt::LibraryTaskProgressKind::Exporting, "backup.yaml", 0.0, exportId));

    auto const& compact = feedProjection.viewState().compact;
    REQUIRE(compact.kind == ActivityStatusKind::Processing);
    CHECK(compact.text == "Exporting: backup.yaml");

    auto const notifications = feed({entry(rt::NotificationId{1}, rt::NotificationSeverity::Warning, "Warning")});
    feedProjection.handleFeedUpdated(postedUpdate(notifications, rt::NotificationId{1}));
    auto const& detail = feedProjection.viewState().detail;
    REQUIRE(detail.items.size() == 1);
    REQUIRE(detail.optLibraryTask);
    CHECK(detail.optLibraryTask->message == "Exporting: backup.yaml");

    SECTION("finishing the foreground export restores the scan")
    {
      feedProjection.handleLibraryProgressFinished(libraryTaskProgressFinished(exportId), notifications);
      CHECK(compact.kind == ActivityStatusKind::Processing);
      CHECK(compact.text == "Scanning library");
      CHECK(compact.optProgressFraction == 0.4);
      REQUIRE(detail.optLibraryTask);
      CHECK(detail.optLibraryTask->message == "Scanning: album.flac");
      CHECK(detail.optLibraryTask->progressFraction == 0.4);
      feedProjection.handleLibraryProgressFinished(libraryTaskProgressFinished(scanId), notifications);
    }

    SECTION("finishing the background scan leaves the export visible")
    {
      feedProjection.handleLibraryProgressFinished(libraryTaskProgressFinished(scanId), notifications);
      CHECK(compact.kind == ActivityStatusKind::Processing);
      CHECK(compact.text == "Exporting: backup.yaml");
      REQUIRE(detail.optLibraryTask);
      CHECK(detail.optLibraryTask->message == "Exporting: backup.yaml");
      feedProjection.handleLibraryProgressFinished(libraryTaskProgressFinished(exportId), notifications);
    }

    CHECK(compact.kind == ActivityStatusKind::Warning);
    CHECK(compact.text == "Warning");
    CHECK_FALSE(detail.optLibraryTask);
  }
} // namespace ao::uimodel::test
