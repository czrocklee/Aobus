// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/portal/LibraryImportExportWorkflow.h"

#include "async/testing/ExecutorTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "linux-gtk/portal/ImportExportCallbacks.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryJobs.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/library/LibraryTaskEvents.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::gtk::test
{
  namespace
  {
    // The workflow borrows the callbacks for its whole life, so only an lvalue
    // may name them.
    static_assert(std::is_constructible_v<portal::LibraryImportExportWorkflow,
                                          async::Runtime&,
                                          rt::LibraryJobs&,
                                          rt::NotificationService&,
                                          portal::ImportExportCallbacks const&,
                                          i18n::MessageCatalog>);
    static_assert(!std::is_constructible_v<portal::LibraryImportExportWorkflow,
                                           async::Runtime&,
                                           rt::LibraryJobs&,
                                           rt::NotificationService&,
                                           portal::ImportExportCallbacks&&,
                                           i18n::MessageCatalog>);

    portal::LibraryImportExportWorkflow makeWorkflow(GtkRuntimeFixture& fixture,
                                                     portal::ImportExportCallbacks const& callbacks)
    {
      auto& runtime = fixture.runtime();

      return portal::LibraryImportExportWorkflow{runtime.async(),
                                                 fixture.owner().libraryJobs(),
                                                 runtime.notifications(),
                                                 callbacks,
                                                 ao::test::englishMessageCatalog()};
    }

    bool hasNotification(GtkRuntimeFixture& fixture, rt::NotificationSeverity severity, std::string_view message)
    {
      auto const feed = fixture.runtime().notifications().feed();

      return std::ranges::any_of(
        feed.entries,
        [&](auto const& entry)
        { return entry.severity == severity && std::get<std::string>(entry.message) == message; });
    }

    bool hasNotificationContaining(GtkRuntimeFixture& fixture,
                                   rt::NotificationSeverity severity,
                                   std::string_view messageFragment)
    {
      auto const feed = fixture.runtime().notifications().feed();

      return std::ranges::any_of(
        feed.entries,
        [&](auto const& entry)
        { return entry.severity == severity && std::get<std::string>(entry.message).contains(messageFragment); });
    }

    bool hasErrorNotification(GtkRuntimeFixture& fixture)
    {
      auto const feed = fixture.runtime().notifications().feed();
      return std::ranges::any_of(
        feed.entries, [](auto const& entry) { return entry.severity == rt::NotificationSeverity::Error; });
    }

    portal::ImportExportCallbacks confirmingCallbacks()
    {
      return portal::ImportExportCallbacks{
        .requestLibraryRestoreConfirmation = [](rt::ImportReport const&, std::function<void(bool)> completion)
        { completion(true); },
      };
    }

    std::vector<std::string> trackTitles(GtkRuntimeFixture& fixture)
    {
      auto titles = std::vector<std::string>{};

      for (auto const trackId : rt::test::runtimeTrackIds(fixture.runtime()))
      {
        titles.push_back(rt::test::runtimeTrackSpec(fixture.runtime(), trackId).title);
      }

      return titles;
    }

    bool hasLibraryTrackTitle(GtkRuntimeFixture& fixture, std::string_view expectedTitle)
    {
      auto const titles = trackTitles(fixture);
      return std::ranges::any_of(titles, [&](std::string const& title) { return title == expectedTitle; });
    }

    std::vector<std::string> trackUris(GtkRuntimeFixture& fixture)
    {
      auto uris = std::vector<std::string>{};
      auto const snapshot = fixture.runtime().library().snapshot();

      for (auto const trackId : rt::test::runtimeTrackIds(fixture.runtime()))
      {
        auto const optRow = snapshot.trackRow(trackId);
        REQUIRE(optRow);
        REQUIRE(optRow->optUriPath);
        uris.push_back(optRow->optUriPath->lexically_relative(fixture.runtime().musicRoot()).generic_string());
      }

      return uris;
    }

    void copyMetadataFixtureToLibrary(GtkRuntimeFixture& fixture)
    {
      auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
      std::filesystem::copy_file(sourceFile, fixture.runtime().musicRoot() / "song.flac");
    }

    std::string readTextFile(std::filesystem::path const& path)
    {
      auto input = std::ifstream{path};
      return std::string{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    }
  } // namespace

  TEST_CASE("LibraryImportExportWorkflow - scan reports up-to-date empty library")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const callbacks = confirmingCallbacks();
    auto workflow = makeWorkflow(fixture, callbacks);

    std::int32_t progressFinishedCount = 0;
    auto const progressFinishedSub = fixture.runtime().jobProgress().onProgressFinished(
      [&progressFinishedCount](rt::LibraryTaskProgressFinished const&) noexcept { ++progressFinishedCount; });

    workflow.scan();

    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture, &progressFinishedCount]
      { return progressFinishedCount == 1 && !fixture.runtime().notifications().feed().entries.empty(); }));

    CHECK(progressFinishedCount == 1);
    auto const feed = fixture.runtime().notifications().feed();
    REQUIRE(feed.entries.size() == 1);
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Info);
    CHECK(std::get<std::string>(feed.entries.back().message) == "Library is up to date");
  }

  TEST_CASE("LibraryImportExportWorkflow - scan drops duplicate requests and mutates only when files change",
            "[concurrency]")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto activeChanges = std::vector<bool>{};
    auto callbacks = confirmingCallbacks();
    callbacks.onScanActiveChanged = [&activeChanges](bool active) { activeChanges.push_back(active); };
    auto workflow = makeWorkflow(fixture, callbacks);

    copyMetadataFixtureToLibrary(fixture);

    auto progressEvents = std::vector<rt::LibraryTaskProgressUpdated>{};
    auto finishedEvents = std::vector<std::pair<rt::LibraryTaskProgressId, std::size_t>>{};
    auto changeEvents = std::vector<rt::LibraryChangeSet>{};
    auto optActiveDuringPlanning = std::optional<bool>{};
    auto const progressFinishedSub = fixture.runtime().jobProgress().onProgressFinished(
      [&finishedEvents, &progressEvents](rt::LibraryTaskProgressFinished const& event) noexcept
      { finishedEvents.emplace_back(event.id, progressEvents.size()); });
    auto const progressSub = fixture.runtime().jobProgress().onProgress(
      [&](rt::LibraryTaskProgressUpdated const& event)
      {
        progressEvents.push_back(event);

        if (event.kind == rt::LibraryTaskProgressKind::Scanning && !optActiveDuringPlanning)
        {
          optActiveDuringPlanning = !activeChanges.empty() && activeChanges.back();
          workflow.scan();
        }
      });
    auto const changeSub = fixture.runtime().library().changes().onChanged(
      [&changeEvents](rt::LibraryChangeSet const& event) noexcept { changeEvents.push_back(event); });

    workflow.scan();
    CHECK(activeChanges == std::vector<bool>{true});
    workflow.scan();
    auto const feed = fixture.runtime().notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    auto const& rejection = feed.entries.back();
    CHECK(rejection.severity == rt::NotificationSeverity::Info);
    CHECK(rejection.lifetime.kind() == rt::NotificationLifetimeKind::Transient);
    CHECK(std::get<std::string>(rejection.message) == "A library scan is already running");
    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture] { return hasNotification(fixture, rt::NotificationSeverity::Info, "Library scan complete"); }));
    CHECK(optActiveDuringPlanning == true);
    CHECK(activeChanges == std::vector<bool>{true, false});
    REQUIRE(finishedEvents.size() == 2);
    auto const scanningId = finishedEvents[0].first;
    auto const applyingId = finishedEvents[1].first;
    CHECK(scanningId != rt::kInvalidLibraryTaskProgressId);
    CHECK(applyingId != rt::kInvalidLibraryTaskProgressId);
    CHECK(scanningId != applyingId);
    CHECK(finishedEvents[0].second == 1);
    CHECK(finishedEvents[1].second == progressEvents.size());
    REQUIRE(progressEvents.size() >= 3);
    CHECK(progressEvents[0].id == scanningId);
    CHECK(progressEvents[0].kind == rt::LibraryTaskProgressKind::Scanning);
    CHECK(progressEvents[0].subject == "song.flac");
    CHECK(progressEvents[0].fraction == 0.0);
    CHECK(progressEvents[1].id == applyingId);
    CHECK(progressEvents[1].kind == rt::LibraryTaskProgressKind::Updating);
    CHECK(progressEvents[1].subject == "song.flac");
    CHECK(progressEvents[1].fraction == 0.0);

    // Only pending same-phase updates coalesce; an already delivered initial
    // fingerprint value remains observable before the terminal value.
    double fingerprintFraction = 0.0;

    for (std::size_t index = 2; index < progressEvents.size(); ++index)
    {
      auto const& event = progressEvents[index];
      CAPTURE(index, event.fraction);
      CHECK(event.id == applyingId);
      CHECK(event.kind == rt::LibraryTaskProgressKind::Fingerprinting);
      CHECK(event.subject == "song.flac");
      CHECK(event.fraction >= fingerprintFraction);
      CHECK(event.fraction <= 1.0);
      fingerprintFraction = event.fraction;
    }

    CHECK(fingerprintFraction == 1.0);
    CHECK(trackTitles(fixture) == std::vector<std::string>{"Test Title"});
    auto const appliedTrackIds = rt::test::runtimeTrackIds(fixture.runtime());
    auto const appliedRevision = fixture.runtime().library().snapshot().revision();
    REQUIRE(changeEvents.size() == 1);
    CHECK(changeEvents[0].tracksInserted == appliedTrackIds);
    CHECK(changeEvents[0].libraryRevision == appliedRevision);

    finishedEvents.clear();
    progressEvents.clear();
    changeEvents.clear();

    workflow.scan();

    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture, &finishedEvents]
      {
        return finishedEvents.size() == 1 &&
               hasNotification(fixture, rt::NotificationSeverity::Info, "Library is up to date");
      }));

    CHECK(activeChanges == std::vector<bool>{true, false, true, false});
    CHECK_FALSE(hasErrorNotification(fixture));
    REQUIRE(finishedEvents.size() == 1);
    REQUIRE(progressEvents.size() == 1);
    CHECK(progressEvents[0].id != rt::kInvalidLibraryTaskProgressId);
    CHECK(progressEvents[0].id != scanningId);
    CHECK(progressEvents[0].id != applyingId);
    CHECK(finishedEvents[0].first == progressEvents[0].id);
    CHECK(finishedEvents[0].second == 1);
    CHECK(progressEvents[0].kind == rt::LibraryTaskProgressKind::Scanning);
    CHECK(progressEvents[0].subject == "song.flac");
    CHECK(progressEvents[0].fraction == 0.0);
    CHECK(changeEvents.empty());
    CHECK(fixture.runtime().library().snapshot().revision() == appliedRevision);
    CHECK(rt::test::runtimeTrackIds(fixture.runtime()) == appliedTrackIds);
    CHECK(trackTitles(fixture) == std::vector<std::string>{"Test Title"});
  }

  TEST_CASE("LibraryImportExportWorkflow - fast bootstrap keeps rescans blocked through audio identity indexing",
            "[concurrency]")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto activeChanges = std::vector<bool>{};
    auto callbacks = confirmingCallbacks();
    callbacks.onScanActiveChanged = [&activeChanges](bool active) { activeChanges.push_back(active); };
    auto workflow = makeWorkflow(fixture, callbacks);

    copyMetadataFixtureToLibrary(fixture);
    auto& runtime = fixture.runtime();
    auto const additionalFixture = audio::test::requireAudioFixture("hires.flac");
    auto const additionalPath = runtime.musicRoot() / "additional.flac";
    auto copyError = std::error_code{};
    auto optActiveAtHandoff = std::optional<bool>{};
    auto optActiveDuringBackfill = std::optional<bool>{};
    std::int32_t finishedCount = 0;
    auto const finishedSub = runtime.jobProgress().onProgressFinished(
      [&finishedCount](rt::LibraryTaskProgressFinished const&) noexcept { ++finishedCount; });
    auto const progressSub = runtime.jobProgress().onProgress(
      [&](rt::LibraryTaskProgressUpdated const& event)
      {
        if (event.kind == rt::LibraryTaskProgressKind::IndexingAudioIdentity && !optActiveDuringBackfill)
        {
          optActiveDuringBackfill = !activeChanges.empty() && activeChanges.back();
          workflow.scan();
        }
      });
    auto const notificationSub = runtime.notifications().onFeedUpdated(
      [&](rt::NotificationFeedUpdate const& update)
      {
        if (update.mutationKind != rt::NotificationFeedMutationKind::Posted || optActiveAtHandoff)
        {
          return;
        }

        if (update.feedPtr->entries.back().message ==
            rt::NotificationMessage{"Library ready; indexing audio identity in background"})
        {
          // The bootstrap plan is already applied, but the backfill has not yet finished.
          optActiveAtHandoff = !activeChanges.empty() && activeChanges.back();
          std::filesystem::copy_file(additionalFixture, additionalPath, copyError);
          workflow.scan();
        }
      });

    workflow.scan(portal::ScanRequestMode::FastBootstrap);

    REQUIRE(tryPumpGtkEventsUntil([&activeChanges] { return activeChanges.size() >= 2 && !activeChanges.back(); }));
    REQUIRE_FALSE(copyError);
    CHECK(optActiveAtHandoff == true);
    CHECK(optActiveDuringBackfill == true);
    CHECK(activeChanges == std::vector<bool>{true, false});
    CHECK(finishedCount == 3);
    CHECK(trackUris(fixture) == std::vector<std::string>{"song.flac"});

    std::filesystem::rename(runtime.musicRoot() / "song.flac", runtime.musicRoot() / "renamed.flac");
    workflow.scan();

    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture] { return hasNotification(fixture, rt::NotificationSeverity::Info, "Relinked 1 file"); }));
    CHECK(activeChanges == std::vector<bool>{true, false, true, false});
    CHECK(finishedCount == 5);
    CHECK_FALSE(hasErrorNotification(fixture));
    auto uris = trackUris(fixture);
    std::ranges::sort(uris);
    CHECK(uris == std::vector<std::string>{"additional.flac", "renamed.flac"});
  }

  TEST_CASE("LibraryImportExportWorkflow - scan reports relinked moved files")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const callbacks = confirmingCallbacks();
    auto workflow = makeWorkflow(fixture, callbacks);

    copyMetadataFixtureToLibrary(fixture);
    workflow.scan();
    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture] { return hasNotification(fixture, rt::NotificationSeverity::Info, "Library scan complete"); }));

    auto const movedPath = fixture.runtime().musicRoot() / "renamed.flac";
    std::filesystem::rename(fixture.runtime().musicRoot() / "song.flac", movedPath);

    workflow.scan();

    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture] { return hasNotification(fixture, rt::NotificationSeverity::Info, "Relinked 1 file"); }));

    CHECK(trackUris(fixture) == std::vector<std::string>{"renamed.flac"});
  }

  TEST_CASE("LibraryImportExportWorkflow - scan reports missing files needing review")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const callbacks = confirmingCallbacks();
    auto workflow = makeWorkflow(fixture, callbacks);

    copyMetadataFixtureToLibrary(fixture);
    workflow.scan();
    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture] { return hasNotification(fixture, rt::NotificationSeverity::Info, "Library scan complete"); }));

    std::filesystem::remove(fixture.runtime().musicRoot() / "song.flac");

    workflow.scan();

    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture]
      { return hasNotification(fixture, rt::NotificationSeverity::Warning, "1 missing file needs review"); }));
  }

  TEST_CASE("LibraryImportExportWorkflow - scan reports missing files even when errors occur")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const callbacks = confirmingCallbacks();
    auto workflow = makeWorkflow(fixture, callbacks);

    copyMetadataFixtureToLibrary(fixture);
    workflow.scan();
    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture] { return hasNotification(fixture, rt::NotificationSeverity::Info, "Library scan complete"); }));

    std::filesystem::remove(fixture.runtime().musicRoot() / "song.flac");
    {
      auto out = std::ofstream{fixture.runtime().musicRoot() / "corrupted.flac", std::ios::binary};
      out << "NOT A FLAC FILE";
    }

    workflow.scan();

    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture]
      {
        return hasNotification(
          fixture, rt::NotificationSeverity::Warning, "Scan completed with errors; 1 missing file needs review");
      }));
  }

  TEST_CASE("LibraryImportExportWorkflow - scan reports error-only plans without up-to-date success")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const callbacks = confirmingCallbacks();
    auto workflow = makeWorkflow(fixture, callbacks);

    auto const restrictedDir = fixture.runtime().musicRoot() / "restricted_dir";
    std::filesystem::create_directories(restrictedDir);
    auto const accessGuard = ao::test::ScopedDirectoryAccessGuard{restrictedDir, ao::test::DeniedDirectoryAccess::Read};

    if (!accessGuard.isEffective())
    {
      SKIP("Directory read permissions cannot be restricted for this process.");
    }

    workflow.scan();

    // The count is what makes this actionable: "scan failed" alone leaves the
    // reader no way to tell one bad file from a whole unreadable library.
    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture]
      {
        return hasNotification(
          fixture, rt::NotificationSeverity::Error, "Library scan found 1 unreadable file and no usable changes");
      }));

    CHECK_FALSE(hasNotification(fixture, rt::NotificationSeverity::Info, "Library is up to date"));
  }

  TEST_CASE("LibraryImportExportWorkflow - export writes scanned track metadata to YAML")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const callbacks = confirmingCallbacks();
    auto workflow = makeWorkflow(fixture, callbacks);
    auto const target = fixture.tempDir().path() / "library_backup.yaml";

    copyMetadataFixtureToLibrary(fixture);
    workflow.scan();
    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture] { return hasNotification(fixture, rt::NotificationSeverity::Info, "Library scan complete"); }));
    REQUIRE(hasLibraryTrackTitle(fixture, "Test Title"));
    workflow.exportTo(target, rt::ExportMode::Full);

    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture, &target]
      {
        return std::filesystem::exists(target) &&
               hasNotification(fixture, rt::NotificationSeverity::Info, "Library exported successfully");
      }));

    auto const exportedYaml = readTextFile(target);
    CHECK(std::string_view{exportedYaml}.contains("Test Title"));
    CHECK(std::string_view{exportedYaml}.contains("Test Artist"));
  }

  TEST_CASE("LibraryImportExportWorkflow - import restores track metadata through runtime changes")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto sourceFixture = GtkRuntimeFixture{};
    auto targetFixture = GtkRuntimeFixture{};
    auto const callbacks = confirmingCallbacks();
    auto sourceWorkflow = makeWorkflow(sourceFixture, callbacks);
    auto targetWorkflow = makeWorkflow(targetFixture, callbacks);
    auto const target = sourceFixture.tempDir().path() / "roundtrip.yaml";

    copyMetadataFixtureToLibrary(sourceFixture);
    sourceWorkflow.scan();
    REQUIRE(tryPumpGtkEventsUntil(
      [&sourceFixture]
      { return hasNotification(sourceFixture, rt::NotificationSeverity::Info, "Library scan complete"); }));

    sourceWorkflow.exportTo(target, rt::ExportMode::Full);
    REQUIRE(tryPumpGtkEventsUntil(
      [&sourceFixture, &target]
      {
        return std::filesystem::exists(target) &&
               hasNotification(sourceFixture, rt::NotificationSeverity::Info, "Library exported successfully");
      }));

    copyMetadataFixtureToLibrary(targetFixture);

    targetWorkflow.importFrom(target);

    REQUIRE(tryPumpGtkEventsUntil(
      [&targetFixture]
      { return hasNotification(targetFixture, rt::NotificationSeverity::Info, "Library imported successfully"); }));

    CHECK(trackTitles(targetFixture) == std::vector<std::string>{"Test Title"});
    auto const allTracks = ao::test::requireValue(targetFixture.runtime().sources().acquire(rt::kAllTracksListId));
    CHECK(allTracks->size() == 1);
  }

  TEST_CASE("LibraryImportExportWorkflow - restore waits for explicit preview confirmation")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto confirmation = std::function<void(bool)>{};
    auto optPreview = std::optional<rt::ImportReport>{};
    auto const callbacks = portal::ImportExportCallbacks{
      .requestLibraryRestoreConfirmation =
        [&confirmation, &optPreview](rt::ImportReport const& report, std::function<void(bool)> completion)
      {
        optPreview = report;
        confirmation = std::move(completion);
      },
    };
    auto workflow = makeWorkflow(fixture, callbacks);
    auto const importPath = fixture.tempDir().path() / "restore.yaml";
    {
      auto yaml = std::ofstream{importPath};
      yaml << R"(version: 1
export-mode: full
library:
  resources: []
  tracks:
    - uri: restored.flac
      title: Restored
  lists: []
)";
    }

    workflow.importFrom(importPath);

    REQUIRE(tryPumpGtkEventsUntil([&confirmation] { return static_cast<bool>(confirmation); }));
    REQUIRE(optPreview);
    CHECK(optPreview->tracksCreated == 1);
    CHECK_FALSE(hasLibraryTrackTitle(fixture, "Restored"));

    confirmation(false);
    drainGtkEvents();

    CHECK_FALSE(hasLibraryTrackTitle(fixture, "Restored"));
  }

  TEST_CASE("LibraryImportExportWorkflow - confirmation becomes inert after workflow destruction")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto confirmation = std::function<void(bool)>{};
    auto const callbacks = portal::ImportExportCallbacks{
      .requestLibraryRestoreConfirmation = [&confirmation](
                                             rt::ImportReport const&, std::function<void(bool)> completion)
      { confirmation = std::move(completion); },
    };
    auto const importPath = fixture.tempDir().path() / "restore.yaml";
    {
      auto yaml = std::ofstream{importPath};
      yaml << R"(version: 1
export-mode: full
library:
  resources: []
  tracks:
    - uri: restored.flac
      title: Restored
  lists: []
)";
    }

    auto const retireBeforeConfirmation = GENERATE(false, true);
    auto& runtime = fixture.runtime();
    std::int32_t resetCount = 0;
    auto const changeSub = runtime.library().changes().onChanged(
      [&resetCount](rt::LibraryChangeSet const& changes) noexcept { resetCount += changes.libraryReset ? 1 : 0; });
    auto retireWork = utility::ScopedRegistration{[&fixture]
                                                  {
                                                    // Seal the write lane before stopping its worker pool.
                                                    fixture.owner().shutdown();
                                                    drainGtkEvents();
                                                  }};
    auto workflowPtr = std::make_unique<portal::LibraryImportExportWorkflow>(runtime.async(),
                                                                             fixture.owner().libraryJobs(),
                                                                             runtime.notifications(),
                                                                             callbacks,
                                                                             ao::test::englishMessageCatalog());
    workflowPtr->importFrom(importPath);
    REQUIRE(tryPumpGtkEventsUntil([&confirmation] { return static_cast<bool>(confirmation); }));
    REQUIRE(trackTitles(fixture).empty());
    REQUIRE(resetCount == 0);

    if (retireBeforeConfirmation)
    {
      workflowPtr.reset();
    }

    confirmation(true);

    if (!retireBeforeConfirmation)
    {
      REQUIRE(tryPumpGtkEventsUntil(
        [&fixture, &resetCount]
        {
          return resetCount == 1 &&
                 hasNotification(fixture, rt::NotificationSeverity::Info, "Library imported successfully");
        }));
    }

    retireWork.reset();

    if (retireBeforeConfirmation)
    {
      CHECK(resetCount == 0);
      CHECK(trackTitles(fixture).empty());
      CHECK(runtime.notifications().feed().entries.empty());
    }
    else
    {
      CHECK(resetCount == 1);
      CHECK(trackTitles(fixture) == std::vector<std::string>{"Restored"});
      CHECK(hasNotification(fixture, rt::NotificationSeverity::Info, "Library imported successfully"));
    }
  }

  TEST_CASE("LibraryImportExportWorkflow - destruction after commit suppresses frontend completion", "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<rt::test::ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto runtimePtr =
      std::make_unique<rt::AppRuntimeOwner>(ao::test::requireValue(rt::AppRuntimeOwner::open(rt::AppRuntimeDependencies{
        .executorPtr = std::move(executorPtr),
        .musicRoot = tempDir.path() / "music",
        .databasePath = tempDir.path() / "db",
        .musicLibraryPinnedMapBytes = library::test::kTestMusicLibraryMapBytes,
        .workspaceConfigStorePtr = std::make_unique<rt::ConfigStore>(tempDir.path() / "config.yaml"),
      })));
    auto& runtime = runtimePtr->runtime();
    auto confirmation = std::function<void(bool)>{};
    auto const callbacks = portal::ImportExportCallbacks{
      .requestLibraryRestoreConfirmation = [&confirmation](
                                             rt::ImportReport const&, std::function<void(bool)> completion)
      { confirmation = std::move(completion); },
    };
    auto const importPath = tempDir.path() / "restore.yaml";
    {
      auto yaml = std::ofstream{importPath};
      yaml << R"(version: 1
export-mode: full
library:
  resources: []
  tracks:
    - uri: restored.flac
      title: Restored
  lists: []
)";
    }

    auto retireWork = utility::ScopedRegistration{[&runtimePtr, executor]
                                                  {
                                                    runtimePtr->shutdown();
                                                    executor->runUntilIdle();
                                                  }};
    auto workflowPtr = std::make_unique<portal::LibraryImportExportWorkflow>(runtime.async(),
                                                                             runtimePtr->libraryJobs(),
                                                                             runtime.notifications(),
                                                                             callbacks,
                                                                             ao::test::englishMessageCatalog());
    workflowPtr->importFrom(importPath);

    while (!confirmation)
    {
      executor->checkQueued();
      REQUIRE(executor->tryRunOne());
    }

    executor->runUntilIdle();
    bool publishedReset = false;
    auto const changeSubscription = runtime.library().changes().onChanged(
      [&publishedReset](rt::LibraryChangeSet const& changeSet) noexcept { publishedReset = changeSet.libraryReset; });
    confirmation(true);

    // Publication proves that the commit and runtime replica update completed.
    // Leave the later frontend hop pending so destruction can invalidate it.
    while (!publishedReset)
    {
      executor->checkQueued();
      REQUIRE(executor->tryRunOne());
    }

    auto const trackIds = rt::test::runtimeTrackIds(runtime);
    REQUIRE(trackIds.size() == 1);
    auto const snapshot = runtime.library().snapshot();
    auto const optRestoredRow = snapshot.trackRow(trackIds.front());
    REQUIRE(optRestoredRow);
    CHECK(optRestoredRow->title == "Restored");

    workflowPtr.reset();
    retireWork.reset();

    CHECK_FALSE(std::ranges::any_of(
      runtime.notifications().feed().entries,
      [](auto const& entry) { return std::get<std::string>(entry.message) == "Library imported successfully"; }));
  }

  TEST_CASE("LibraryImportExportWorkflow - import reports read errors without mutation")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const callbacks = confirmingCallbacks();
    auto workflow = makeWorkflow(fixture, callbacks);

    workflow.importFrom(fixture.tempDir().path() / "missing.yaml");

    REQUIRE(tryPumpGtkEventsUntil(
      [&fixture]
      {
        return hasNotificationContaining(fixture, rt::NotificationSeverity::Error, "Import failed: Failed to read");
      }));

    CHECK_FALSE(hasNotification(fixture, rt::NotificationSeverity::Error, "Import failed: Internal error"));
  }

  TEST_CASE("LibraryImportExportWorkflow - destruction cancels pending import without internal error", "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<rt::test::ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto runtimePtr =
      std::make_unique<rt::AppRuntimeOwner>(ao::test::requireValue(rt::AppRuntimeOwner::open(rt::AppRuntimeDependencies{
        .executorPtr = std::move(executorPtr),
        .musicRoot = tempDir.path() / "music",
        .databasePath = tempDir.path() / "db",
        .musicLibraryPinnedMapBytes = library::test::kTestMusicLibraryMapBytes,
        .workspaceConfigStorePtr = std::make_unique<rt::ConfigStore>(tempDir.path() / "config.yaml"),
      })));
    auto& runtime = runtimePtr->runtime();

    auto const callbacks = portal::ImportExportCallbacks{};
    auto const importPath = tempDir.path() / "missing-import.yaml";
    auto retireWork = utility::ScopedRegistration{[&runtimePtr, executor]
                                                  {
                                                    runtimePtr->shutdown();
                                                    executor->runUntilIdle();
                                                  }};

    {
      auto workflowPtr = std::make_unique<portal::LibraryImportExportWorkflow>(runtime.async(),
                                                                               runtimePtr->libraryJobs(),
                                                                               runtime.notifications(),
                                                                               callbacks,
                                                                               ao::test::englishMessageCatalog());
      workflowPtr->importFrom(importPath);

      executor->checkQueued();
      REQUIRE(executor->tryRunOne());
      executor->checkQueued(std::chrono::seconds{2});

      workflowPtr.reset();
    }

    retireWork.reset();

    CHECK(runtime.notifications().feed().entries.empty());
  }
} // namespace ao::gtk::test
