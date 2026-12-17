// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "test/MessageCatalogTestSupport.h"
#include "test/TestFixtureSupport.h"
#include "test/runtime/AsyncTestSupport.h"
#include "test/runtime/ExecutorTestSupport.h"
#include "test/tui/KeymapTestSupport.h"
#include "tui/CommandCompletion.h"
#include "tui/EventController.h"
#include "tui/HitRegions.h"
#include "tui/Keymap.h"
#include "tui/LibraryController.h"
#include "tui/LibraryScanController.h"
#include "tui/ListAuthoringController.h"
#include "tui/ListOrderController.h"
#include "tui/OutputDeviceController.h"
#include "tui/Preferences.h"
#include "tui/SettingsEditor.h"
#include "tui/ShellInteractionModel.h"
#include "tui/TrackEditController.h"
#include <ao/CoreIds.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>
#include <ao/uimodel/playback/output/OutputDeviceIntent.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <ftxui/component/event.hpp>
#include <ftxui/screen/box.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ao::library::test
{
  struct TrackSpec;
}

namespace ao::tui::test
{
  ftxui::Event clickBox(ftxui::Box const& box);

  struct EventControllerFixture final
  {
    ao::test::TempDir tempDir{};
    std::unique_ptr<rt::test::ControlledSleeper> sleeperPtr{};
    rt::test::QueuedExecutor* executor = nullptr;
    std::unique_ptr<rt::AppRuntimeOwner> runtimeOwnerPtr;
    rt::AppRuntime& runtime = runtimeOwnerPtr->runtime();
    uimodel::TrackPresentationCatalog presentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()};
    uimodel::ListPresentations listPresentations{presentationCatalog, runtime.library().changes()};
    ShellInteractionModel shell{};
    HitRegions hitRegions{};
    std::int32_t layoutCheckpointCount = 0;
    uimodel::TrackColumnLayouts trackColumnLayouts{runtime.library().changes()};
    TrackColumnResizePreview trackColumnResizePreview{};
    std::vector<audio::OutputDeviceSelection> recordedOutputSelections{};
    OutputDeviceController outputDevices{
      runtime.playback(),
      ao::test::englishMessageCatalog(),
      uimodel::OutputDeviceIntent::recordedBy([this](audio::OutputDeviceSelection const& selection)
                                              { recordedOutputSelections.push_back(selection); })};
    uimodel::ActivityStatusViewModel activityStatusViewModel{runtime.notifications(),
                                                             ao::test::englishMessageCatalog(),
                                                             [](uimodel::ActivityStatusViewState const&) {}};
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

    LibraryController makeLibrary();

    /// Every collaborator an EventController requires, all owned by this fixture.
    EventController makeEvents(LibraryController& library,
                               KeymapPlan const& keymapPlan = defaultKeymapPlan(),
                               InputCompletionCallback commandCompletion = {},
                               InputCompletionCallback filterCompletion = {});
    EventController makeFilterEvents(LibraryController& library, FilterQuery const& query);

    TrackId addTrack(library::test::TrackSpec const& spec) const;

    ListId addList(std::string name) const;

    void addReadyAudioProvider() const;

    void addReadyAudioProvider(audio::BackendProvider::Status status) const;

    bool tryWaitForPlayback(TrackId trackId);

    rt::PlaybackPositionRevision observedPositionRevision{};
  };
} // namespace ao::tui::test
