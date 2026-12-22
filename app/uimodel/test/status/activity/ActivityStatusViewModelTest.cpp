// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "runtime/library/LibraryOwner.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/library/WritableMusicLibrary.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/LibraryJobs.h>
#include <ao/rt/library/LibraryScan.h>
#include <ao/rt/library/ScanPlan.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_test_macros.hpp>
#include <gsl-lite/gsl-lite.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <utility>
#include <vector>

namespace ao::uimodel::test
{
  TEST_CASE("ActivityStatusViewModel - projects runtime feed updates")
  {
    auto executor = rt::test::InlineExecutor{};
    auto sleeper = rt::test::ControlledSleeper{};
    auto asyncRuntime = async::Runtime{executor, 1, &sleeper};
    auto notifications = rt::NotificationService{asyncRuntime};
    auto now = std::chrono::steady_clock::time_point{};
    auto latest = ActivityStatusViewState{};
    std::int32_t renderCount = 0;
    auto viewModel = ActivityStatusViewModel{
      notifications,
      ao::test::englishMessageCatalog(),
      [&](ActivityStatusViewState const& view)
      {
        latest = view;
        ++renderCount;
      },
      ActivityStatusViewModelOptions{.clock = [&] { return now; }},
    };

    SECTION("persistent warnings render and compact dismiss keeps the feed")
    {
      auto const renderCountBeforePost = renderCount;
      notifications.post(rt::NotificationSeverity::Warning, "Partial import", rt::NotificationLifetime::pinned());
      REQUIRE(notifications.feed().entries.size() == 1);
      auto const id = notifications.feed().entries.front().id;

      CHECK(renderCount == renderCountBeforePost + 1);
      CHECK(latest.compact.kind == ActivityStatusKind::Warning);
      CHECK(latest.compact.text == "Partial import");
      CHECK(latest.compact.dismissible);
      CHECK_FALSE(latest.compact.optAutoDismissTimeout);
      CHECK_FALSE(viewModel.compactAutoDismissRemaining());

      viewModel.dismissCompact();

      CHECK(latest.compact.kind == ActivityStatusKind::Idle);
      auto const feed = notifications.feed();
      REQUIRE(feed.entries.size() == 1);
      CHECK(feed.entries.front().id == id);
      REQUIRE(latest.detail.items.size() == 1);
      CHECK(latest.detail.items.front().message == "Partial import");
    }

    SECTION("retained info compact expires presentation-locally through the injected clock")
    {
      notifications.post(rt::NotificationSeverity::Info, "Saved playlist", rt::NotificationLifetime::history());

      CHECK(latest.compact.kind == ActivityStatusKind::Info);
      CHECK(latest.compact.text == "Saved playlist");
      REQUIRE(latest.compact.optAutoDismissTimeout);
      CHECK(viewModel.compactAutoDismissRemaining() == kActivityStatusDefaultAutoDismissTimeout);

      now += kActivityStatusDefaultAutoDismissTimeout - std::chrono::milliseconds{1};
      CHECK(viewModel.compactAutoDismissRemaining() == std::chrono::milliseconds{1});
      CHECK_FALSE(viewModel.tryAutoDismissCompactIfDue());
      CHECK(latest.compact.kind == ActivityStatusKind::Info);

      now += std::chrono::milliseconds{1};
      CHECK(viewModel.compactAutoDismissRemaining() == std::chrono::steady_clock::duration::zero());
      CHECK(viewModel.tryAutoDismissCompactIfDue());
      CHECK_FALSE(viewModel.compactAutoDismissRemaining());
      CHECK(latest.compact.kind == ActivityStatusKind::Idle);
      CHECK_FALSE(latest.compact.optAutoDismissTimeout);
      CHECK(notifications.feed().entries.size() == 1);
    }

    SECTION("language replacement preserves the visible notification deadline")
    {
      notifications.post(rt::NotificationRequest{
        .severity = rt::NotificationSeverity::Info,
        .message = rt::NotificationReport{.templateId = rt::NotificationReportTemplate::PlaybackSequenceFinished},
        .lifetime = rt::NotificationLifetime::history(),
      });
      REQUIRE(latest.compact.kind == ActivityStatusKind::Info);
      REQUIRE(latest.compact.optAutoDismissTimeout);
      auto const previousText = latest.compact.text;
      auto const sourceId = notifications.feed().entries.front().id;
      now += kActivityStatusDefaultAutoDismissTimeout - std::chrono::milliseconds{1};

      viewModel.setTextCatalog(ao::test::messageCatalog("de"));

      CHECK(latest.compact.text != previousText);
      CHECK(notifications.feed().entries.front().id == sourceId);
      CHECK_FALSE(viewModel.tryAutoDismissCompactIfDue());
      now += std::chrono::milliseconds{1};
      CHECK(viewModel.tryAutoDismissCompactIfDue());
      CHECK(latest.compact.kind == ActivityStatusKind::Idle);
    }

    SECTION("runtime-transient info does not create a presentation-local deadline")
    {
      notifications.post(rt::NotificationSeverity::Info, "Saved playlist", rt::NotificationLifetime::transient());

      CHECK(latest.compact.kind == ActivityStatusKind::Info);
      CHECK_FALSE(latest.compact.optAutoDismissTimeout);
    }

    SECTION("unrelated notification updates do not extend the compact auto-dismiss deadline")
    {
      auto const reportKey = rt::NotificationReportKey{"background.task"};
      auto request = rt::NotificationRequest{
        .message = "Background task started",
        .lifetime = rt::NotificationLifetime::pinned(),
      };
      notifications.createOrUpdate(reportKey, request);
      notifications.post(rt::NotificationSeverity::Info, "Saved playlist", rt::NotificationLifetime::history());

      REQUIRE(latest.compact.text == "Saved playlist");
      REQUIRE(latest.compact.optAutoDismissTimeout);
      auto const revision = latest.compactRevision;

      now += kActivityStatusDefaultAutoDismissTimeout - std::chrono::milliseconds{1};
      request.message = "Background task advanced";
      notifications.createOrUpdate(reportKey, request);

      CHECK(latest.compact.text == "Saved playlist");
      CHECK(latest.compactRevision == revision);

      now += std::chrono::milliseconds{1};
      CHECK(viewModel.tryAutoDismissCompactIfDue());
      CHECK(latest.compact.kind == ActivityStatusKind::Idle);
    }

    SECTION("visible transient updates render the accepted update once")
    {
      auto const reportKey = rt::NotificationReportKey{"playlist.save"};
      auto request = rt::NotificationRequest{
        .message = "Saving playlist",
        .lifetime = rt::NotificationLifetime::history(),
      };
      notifications.createOrUpdate(reportKey, request);
      REQUIRE(latest.compact.kind == ActivityStatusKind::Info);
      REQUIRE(latest.compact.text == "Saving playlist");

      auto const renderCountBeforeUpdate = renderCount;
      request.message = "Playlist saved";
      notifications.createOrUpdate(reportKey, request);

      CHECK(renderCount == renderCountBeforeUpdate + 1);
      CHECK(latest.compact.kind == ActivityStatusKind::Info);
      CHECK(latest.compact.text == "Playlist saved");
    }

    CHECK(renderCount > 0);
  }

  TEST_CASE("ActivityStatusViewModel - accepted history eviction projects one bounded snapshot")
  {
    auto executor = rt::test::InlineExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto limits = rt::NotificationFeedLimits{};
    limits.maxEntries = 1;
    auto notifications = rt::NotificationService{runtime, limits};
    auto latest = ActivityStatusViewState{};
    std::int32_t renderCount = 0;
    auto const viewModel = ActivityStatusViewModel{
      notifications,
      ao::test::englishMessageCatalog(),
      [&](ActivityStatusViewState const& view)
      {
        latest = view;
        ++renderCount;
      },
    };
    auto const renderCountBeforePosts = renderCount;

    notifications.post(rt::NotificationSeverity::Warning, "First warning", rt::NotificationLifetime::history());
    REQUIRE(notifications.feed().entries.size() == 1);
    auto const firstId = notifications.feed().entries.front().id;
    notifications.post(rt::NotificationSeverity::Warning, "Second warning", rt::NotificationLifetime::history());
    REQUIRE(notifications.feed().entries.size() == 1);
    auto const secondId = notifications.feed().entries.front().id;

    CHECK(secondId != firstId);
    CHECK(renderCount == renderCountBeforePosts + 2);
    REQUIRE(latest.detail.items.size() == 1);
    CHECK(latest.detail.items.front().id == secondId);
    CHECK(latest.detail.items.front().message == "Second warning");
    CHECK(latest.compact.kind == ActivityStatusKind::Warning);
    CHECK(latest.compact.text == "Second warning");
    REQUIRE(notifications.feed().entries.size() == 1);
    CHECK(notifications.feed().entries.front().id == secondId);

    auto const revision = latest.compactRevision;
    notifications.post(rt::NotificationSeverity::Warning, "Second warning", rt::NotificationLifetime::history());
    REQUIRE(latest.detail.items.size() == 1);
    CHECK(latest.detail.items.front().id != secondId);
    CHECK(latest.compact.text == "Second warning");
    CHECK(latest.compactRevision != revision);
  }

  TEST_CASE("ActivityStatusViewModel - projects events from LibraryJobs")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    auto executor = rt::test::QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto notifications = rt::NotificationService{runtime};
    auto changes = rt::test::makeLibraryChanges(executor);
    auto libraryOwner = rt::LibraryOwner{
      runtime, ao::test::requireValue(library::WritableMusicLibrary::acquire(libraryFixture.library())), changes};
    auto const stopRuntime = gsl_lite::finally(
      [&]
      {
        libraryOwner.beginClosing();
        runtime.requestStop();
        runtime.join();
        executor.drain();
      });
    auto& jobs = libraryOwner.libraryJobs();
    auto latest = ActivityStatusViewState{};
    auto rendered = std::vector<ActivityStatusViewState>{};
    auto const viewModel = ActivityStatusViewModel{
      notifications,
      ao::test::englishMessageCatalog(),
      [&](ActivityStatusViewState const& view)
      {
        latest = view;
        rendered.push_back(view);
      },
      ActivityStatusViewModelOptions{.libraryJobs = &jobs},
    };

    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    auto const targetFile = libraryFixture.root() / "first.flac";
    std::filesystem::copy_file(sourceFile, targetFile);
    auto plan = rt::LibraryScan{libraryFixture.library()}.buildPlan().value();
    std::filesystem::remove(targetFile);

    auto const res = rt::test::runQueuedTask(runtime, executor, jobs.applyScanPlanAsync(std::move(plan)));

    REQUIRE(res);
    REQUIRE(res->failureCount == 1);

    auto const* progressView = static_cast<ActivityStatusViewState const*>(nullptr);

    for (auto const& view : rendered)
    {
      if (view.compact.kind == ActivityStatusKind::Processing)
      {
        progressView = &view;
        break;
      }
    }

    REQUIRE(progressView != nullptr);
    CHECK(progressView->compact.text == "Updating library");
    REQUIRE(progressView->detail.optLibraryTask);
    CHECK(progressView->detail.optLibraryTask->message == "Updating: first.flac");
    CHECK(latest.compact.kind == ActivityStatusKind::Idle);
    CHECK(latest.compact.text.empty());
  }
} // namespace ao::uimodel::test
