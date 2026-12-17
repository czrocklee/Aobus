// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "EventControllerTestSupport.h"

#include "test/MessageCatalogTestSupport.h"
#include "test/TestFixtureSupport.h"
#include "test/audio/AudioFixtureSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/runtime/AppRuntimeTestSupport.h"
#include "test/runtime/AsyncTestSupport.h"
#include "test/runtime/ExecutorTestSupport.h"
#include "test/runtime/PlaybackTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "test/tui/KeymapTestSupport.h"
#include "tui/CommandCompletion.h"
#include "tui/EventController.h"
#include "tui/Keymap.h"
#include "tui/LibraryController.h"
#include "tui/LibraryScanController.h"
#include "tui/ListAuthoringController.h"
#include "tui/ListOrderController.h"
#include "tui/Preferences.h"
#include "tui/SettingsEditor.h"
#include "tui/TerminalTitleFormat.h"
#include "tui/TrackEditController.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/audio/BackendProvider.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/library/LibraryEditing.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ao::tui::test
{
  namespace
  {
    std::unique_ptr<async::Executor> makeQueuedExecutor(rt::test::QueuedExecutor*& executor)
    {
      auto ownerPtr = std::make_unique<rt::test::QueuedExecutor>();
      executor = ownerPtr.get();
      return ownerPtr;
    }
  } // namespace

  ftxui::Event clickBox(ftxui::Box const& box)
  {
    REQUIRE_FALSE(box.IsEmpty());
    return ftxui::Event::Mouse(
      "", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = box.x_min, .y = box.y_min});
  }

  EventControllerFixture::EventControllerFixture(bool const useControlledSleeper)
    : sleeperPtr{useControlledSleeper ? std::make_unique<rt::test::ControlledSleeper>() : nullptr}
    , runtimeOwnerPtr{
        rt::test::makeRuntime(tempDir,
                              makeQueuedExecutor(executor),
                              nullptr,
                              sleeperPtr == nullptr ? nullptr : sleeperPtr.get()),
      }
  {
    auto const fixturePath = audio::test::requireAudioFixture("basic_metadata.flac").string();
    addTrack(library::test::TrackSpec{.title = "First", .uri = fixturePath});
    addTrack(library::test::TrackSpec{.title = "Second", .uri = fixturePath});
  }

  LibraryController EventControllerFixture::makeLibrary()
  {
    return LibraryController{runtime.library(),
                             runtime.views(),
                             runtime.workspace(),
                             ao::test::englishMessageCatalog(),
                             listPresentations,
                             trackColumnLayouts};
  }

  EventController EventControllerFixture::makeEvents(LibraryController& library,
                                                     KeymapPlan const& keymapPlan,
                                                     InputCompletionCallback commandCompletion,
                                                     InputCompletionCallback filterCompletion)
  {
    auto const editing = uimodel::LibraryEditing{runtimeOwnerPtr->libraryCommands()};

    if (libraryScanPtr == nullptr)
    {
      libraryScanPtr = std::make_unique<LibraryScanController>(
        runtime.async(), runtimeOwnerPtr->libraryJobs(), runtime.notifications(), ao::test::englishMessageCatalog());
    }

    if (listOrderPtr == nullptr)
    {
      listOrderPtr = std::make_unique<ListOrderController>(
        runtime.async(), editing, runtime.views(), runtime.notifications(), ao::test::englishMessageCatalog());
    }

    if (trackEditPtr == nullptr)
    {
      trackEditPtr = std::make_unique<TrackEditController>(runtime.async(),
                                                           editing,
                                                           runtime.notifications(),
                                                           ao::test::englishMessageCatalog(),
                                                           TrackEditController::Outputs{},
                                                           runtime.completion(),
                                                           runtime.textOrderingPolicy());
    }

    if (listAuthoringPtr == nullptr)
    {
      listAuthoringPtr = std::make_unique<ListAuthoringController>(runtime.async(),
                                                                   editing,
                                                                   runtime.views(),
                                                                   runtime.sources(),
                                                                   runtime.completion(),
                                                                   runtime.notifications(),
                                                                   ao::test::englishMessageCatalog(),
                                                                   ListAuthoringController::Outputs{});
    }

    settingsPtr = std::make_unique<SettingsEditor>(
      ao::test::englishMessageCatalog(),
      preferences,
      settingsKeymap,
      SettingsEditor::Outputs{
        .applyPreferences = [&](Preferences const& candidate) -> Result<>
        {
          preferences = candidate;
          return {};
        },
        .applyKeymap = [&](uimodel::KeymapModel const& candidate) -> Result<>
        {
          settingsKeymap = candidate;
          return {};
        },
        .coverMode = [] { return std::string{"off"}; },
        .previewTerminalTitle = [](std::string_view expression) -> Result<std::optional<std::string>>
        {
          auto planRes = compileTerminalTitleFormat(expression);

          if (!planRes)
          {
            return std::unexpected{planRes.error()};
          }

          return *planRes ? std::optional{std::string{"Aobus"}} : std::nullopt;
        },
      });
    hitRegions.trackTableRevision = library.trackRowsRevision();
    return EventController{shell,
                           library,
                           runtime.async(),
                           runtime.playback(),
                           keymapPlan,
                           EventControllerBindings{
                             .outputDevices = outputDevices,
                             .hitRegions = hitRegions,
                             .trackColumnLayouts = trackColumnLayouts,
                             .trackColumnResizePreview = trackColumnResizePreview,
                             .activityStatusViewModel = activityStatusViewModel,
                             .notifications = runtime.notifications(),
                             .libraryScan = *libraryScanPtr,
                             .listOrder = *listOrderPtr,
                             .trackEdit = *trackEditPtr,
                             .listAuthoring = *listAuthoringPtr,
                             .settings = *settingsPtr,
                             .preferences = preferences,
                             .requestRefresh = [this] { ++refreshRequestCount; },
                             .requestExit = [this] { ++exitRequestCount; },
                             .isExitWaiting = [this] { return exitWaiting; },
                             .commandCompletionCallback = std::move(commandCompletion),
                             .filterCompletionCallback = std::move(filterCompletion),
                             .requestLayoutCheckpoint = [this] { ++layoutCheckpointCount; },
                           }};
  }

  EventController EventControllerFixture::makeFilterEvents(LibraryController& library, FilterQuery const& query)
  {
    auto const command = [&library, query](std::string_view draft, std::size_t cursor, bool deferQuick)
    {
      return completeCommandDraft(
        library.textCatalog(), draft, cursor, {.filterCompleter = query, .deferQuick = deferQuick});
    };
    auto const filter = [query](std::string_view draft, std::size_t cursor, bool deferQuick)
    { return queryFilterDraft(draft, cursor, query, kInputCompletionResultLimit, deferQuick); };
    return makeEvents(library, defaultKeymapPlan(), command, filter);
  }

  TrackId EventControllerFixture::addTrack(library::test::TrackSpec const& spec) const
  {
    return rt::test::addRuntimeTrack(*runtimeOwnerPtr, spec, [this] { executor->drain(); });
  }

  ListId EventControllerFixture::addList(std::string name) const
  {
    return ao::test::requireValue(rt::test::runRuntimeTask(
      runtime, runtimeOwnerPtr->libraryCommands().createListAsync(rt::ListDraft{.name = std::move(name)})));
  }

  void EventControllerFixture::addReadyAudioProvider() const
  {
    rt::test::addReadyAudioProvider(runtime);
    executor->drain();
  }

  void EventControllerFixture::addReadyAudioProvider(audio::BackendProvider::Status status) const
  {
    rt::test::addReadyAudioProvider(runtime, std::move(status));
    executor->drain();
  }

  bool EventControllerFixture::tryWaitForPlayback(TrackId const trackId)
  {
    auto const settled = rt::test::tryWaitForPlaybackSettlement(
      *executor, observedPositionRevision, [this] { return runtime.playback().snapshot().transport.positionRevision; });
    observedPositionRevision = runtime.playback().snapshot().transport.positionRevision;
    return settled && runtime.playback().snapshot().transport.nowPlaying.trackId == trackId;
  }
} // namespace ao::tui::test
