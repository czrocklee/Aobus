// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "testing/TestFixtureSupport.h"
#include "tui/command/CommandCompletion.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/playback/OutputDeviceController.h"
#include "tui/preference/Preferences.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/track/TrackTableHitRegions.h"
#include <ao/CoreIds.h>
#include <ao/audio/OutputCatalog.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>

#include <ftxui/component/event.hpp>
#include <ftxui/screen/box.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ao::library::test
{
  struct TrackSpec;
}

namespace ao::rt
{
  class AppRuntime;
  class AppRuntimeOwner;
}

namespace ao::rt::test
{
  class ControlledSleeper;
  class QueuedExecutor;
}

namespace ao::tui
{
  class LibraryController;
  class LibraryScanController;
  class ListAuthoringController;
  class ListOrderController;
  class SettingsEditor;
  class TrackEditController;
} // namespace ao::tui

namespace ao::tui::test
{
  struct RenderedElement;

  inline constexpr auto kTitleResizeHandle = TrackColumnResizeHandle{
    .field = rt::TrackField::Title,
    .box = ftxui::Box{.x_min = 8, .x_max = 20, .y_min = 2, .y_max = 2},
    .columns = 20,
    .availableColumns = 100,
  };

  ftxui::Event clickBox(ftxui::Box const& box);

  struct EventControllerFixture final
  {
    ao::test::TempDir tempDir{};
    std::unique_ptr<rt::test::ControlledSleeper> sleeperPtr{};
    rt::test::QueuedExecutor* executor = nullptr;
    std::unique_ptr<rt::AppRuntimeOwner> runtimeOwnerPtr;
    rt::AppRuntime& runtime;
    uimodel::TrackPresentationCatalog presentationCatalog;
    uimodel::ListPresentations listPresentations;
    ShellInteractionModel shell{};
    HitRegions hitRegions{};
    std::int32_t layoutCheckpointCount = 0;
    uimodel::TrackColumnLayouts trackColumnLayouts;
    TrackColumnResizePreview trackColumnResizePreview{};
    std::vector<audio::OutputDeviceSelection> recordedOutputSelections{};
    OutputDeviceController outputDevices;
    uimodel::ActivityStatusViewModel activityStatusViewModel;
    std::unique_ptr<LibraryScanController> libraryScanPtr{};
    std::unique_ptr<ListOrderController> listOrderPtr{};
    std::unique_ptr<TrackEditController> trackEditPtr{};
    std::unique_ptr<ListAuthoringController> listAuthoringPtr{};
    Preferences preferences{};
    uimodel::KeymapModel settingsKeymap{defaultKeymap()};
    std::unique_ptr<SettingsEditor> settingsPtr;
    std::size_t refreshRequestCount = 0;
    std::size_t exitRequestCount = 0;
    bool exitWaiting = false;

    explicit EventControllerFixture(bool useControlledSleeper = false);
    ~EventControllerFixture();

    EventControllerFixture(EventControllerFixture const&) = delete;
    EventControllerFixture& operator=(EventControllerFixture const&) = delete;
    EventControllerFixture(EventControllerFixture&&) = delete;
    EventControllerFixture& operator=(EventControllerFixture&&) = delete;

    LibraryController makeLibrary();

    /// Every collaborator an EventController requires, all owned by this fixture.
    EventController makeEvents(LibraryController& library,
                               KeymapPlan const& keymapPlan = defaultKeymapPlan(),
                               InputCompletionCallback commandCompletion = {},
                               FilterQuery filterCompletion = {});
    EventController makeFilterEvents(LibraryController& library, FilterQuery const& query);

    TrackId addTrack(library::test::TrackSpec const& spec) const;

    ListId addList(std::string name) const;

    void addReadyAudioProvider() const;

    void addReadyAudioProvider(audio::OutputCatalogEntry status) const;

    bool tryWaitForPlayback(TrackId trackId);

    rt::PlaybackPositionRevision observedPositionRevision{};
  };

  void press(EventController& controller, char key);
  void typeCommand(EventController& controller, std::string_view text);
  void enterCommand(EventController& controller, std::string_view text);
  void enterQuickFilter(EventController& controller, std::string_view text);
  RenderedElement renderPalette(EventControllerFixture& fixture, LibraryController const& library);

  void openList(LibraryController& library, ListId listId);
  std::vector<std::string> trackTitles(LibraryController const& library);
  std::int32_t presentationIndex(LibraryController const& library, rt::TrackPresetId const& presentationId);

  rt::PlaybackSnapshot currentPlayback(EventControllerFixture& fixture);
  void prepareSeekablePlayback(EventControllerFixture& fixture, LibraryController const& library);
  std::string lastNotification(EventControllerFixture const& fixture);
  std::size_t notificationCount(EventControllerFixture const& fixture);
} // namespace ao::tui::test
