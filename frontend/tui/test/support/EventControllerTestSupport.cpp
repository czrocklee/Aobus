// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/test/support/EventControllerTestSupport.h"

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/test/PlaybackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/app/ListAuthoringOutputs.h"
#include "tui/command/CommandCompletion.h"
#include "tui/command/CommandPalettePanel.h"
#include "tui/common/MouseBindings.h"
#include "tui/input/EventController.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/library/LibraryScanController.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/list/ListOrderController.h"
#include "tui/preference/Preferences.h"
#include "tui/preference/SettingsEditor.h"
#include "tui/preference/TerminalTitleFormat.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/TrackPresentationNavigation.h"
#include "tui/track/edit/TrackEditController.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/audio/OutputCatalog.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/playback/output/OutputDeviceIntent.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
    , runtime{runtimeOwnerPtr->runtime()}
    , presentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()}
    , listPresentations{presentationCatalog, runtime.library().changes()}
    , trackColumnLayouts{runtime.library().changes()}
    , outputDevices{runtime.playback(),
                    ao::test::englishMessageCatalog(),
                    uimodel::OutputDeviceIntent::recordedBy([this](audio::OutputDeviceSelection const& selection)
                                                            { recordedOutputSelections.push_back(selection); })}
    , activityStatusViewModel{runtime.notifications(),
                              ao::test::englishMessageCatalog(),
                              [](uimodel::ActivityStatusViewState const&) {}}
  {
    auto const fixturePath = audio::test::requireAudioFixture("basic_metadata.flac").string();
    addTrack(library::test::TrackSpec{.title = "First", .uri = fixturePath});
    addTrack(library::test::TrackSpec{.title = "Second", .uri = fixturePath});
  }

  EventControllerFixture::~EventControllerFixture() = default;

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
                                                     FilterQuery filterCompletion)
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
      auto listOutputs = makeListAuthoringOutputs(runtime, listPresentations, library, shell);
      listOutputs.terminalSize = {};
      listAuthoringPtr = std::make_unique<ListAuthoringController>(runtime.async(),
                                                                   editing,
                                                                   runtime.sources(),
                                                                   runtime.completion(),
                                                                   runtime.notifications(),
                                                                   ao::test::englishMessageCatalog(),
                                                                   std::move(listOutputs));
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
            return makeFailure(planRes.error());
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
    return makeEvents(library, defaultKeymapPlan(), command, query);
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

  void EventControllerFixture::addReadyAudioProvider(audio::OutputCatalogEntry status) const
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

  void press(EventController& controller, char const key)
  {
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(key)));
  }

  void typeCommand(EventController& controller, std::string_view text)
  {
    CHECK(controller.tryHandleEvent(ftxui::Event::Character(":")));

    for (char const ch : text)
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character(std::string{ch})));
    }
  }

  void enterCommand(EventController& controller, std::string_view text)
  {
    typeCommand(controller, text);
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
  }

  void enterQuickFilter(EventController& controller, std::string_view text)
  {
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));

    for (char const ch : text)
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::Character(std::string{ch})));
    }

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
  }

  RenderedElement renderPalette(EventControllerFixture& fixture, LibraryController const& library)
  {
    auto& hit = fixture.hitRegions;
    return renderElement(
      mousePanel(commandPalettePanel(library.textCatalog(), fixture.shell, defaultKeymapPlan(), 60, &hit.completion),
                 hit.inputPanel),
      60,
      15);
  }

  void openList(LibraryController& library, ListId const listId)
  {
    REQUIRE(library.openList(listId));
    REQUIRE(library.currentListId() == listId);
  }

  std::vector<std::string> trackTitles(LibraryController const& library)
  {
    auto titles = std::vector<std::string>{};

    for (std::size_t index = 0; index < library.tracks().size(); ++index)
    {
      titles.push_back(library.tracks()[index].title);
    }

    return titles;
  }

  std::int32_t presentationIndex(LibraryController const& library, rt::TrackPresetId const& presentationId)
  {
    auto const& entries = library.presentationEntries();
    auto const it = std::ranges::find(entries, presentationId, &TrackPresentationNavEntry::id);
    return it == entries.end() ? -1 : static_cast<std::int32_t>(it - entries.begin());
  }

  rt::PlaybackSnapshot currentPlayback(EventControllerFixture& fixture)
  {
    return fixture.runtime.playback().snapshot();
  }

  void prepareSeekablePlayback(EventControllerFixture& fixture, LibraryController const& library)
  {
    REQUIRE_FALSE(library.tracks().empty());
    fixture.addReadyAudioProvider();
    auto const startTrackId = library.tracks()[0].id;
    auto& playback = fixture.runtime.playback();
    REQUIRE(playback.commands().startFromView(library.activeViewId(), startTrackId));
    REQUIRE(fixture.tryWaitForPlayback(startTrackId));
    REQUIRE(playback.snapshot().transport.duration > std::chrono::milliseconds{0});
  }

  std::string lastNotification(EventControllerFixture const& fixture)
  {
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    return std::get<std::string>(feed.entries.back().message);
  }

  std::size_t notificationCount(EventControllerFixture const& fixture)
  {
    return fixture.runtime.notifications().feed().entries.size();
  }
} // namespace ao::tui::test
