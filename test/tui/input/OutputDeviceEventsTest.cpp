// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/playback/OutputDeviceController.h"
#include "tui/playback/OutputDevicePanel.h"
#include "tui/playback/OutputDeviceRowHitRegion.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/audio/BackendIds.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/Device.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <algorithm>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("EventController - output shortcut toggles the output overlay")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("o")));
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("o")));
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("EventController - output commands and mouse clicks select devices")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto& outputDevices = fixture.outputDevices;
    outputDevices.refresh();
    REQUIRE(outputDevices.viewState().rows.size() > 1);
    auto const outputRow = outputDevices.viewState().rows[1];
    auto& hitRegions = fixture.hitRegions;
    hitRegions.outputDeviceButtonBox = ftxui::Box{.x_min = 4, .x_max = 9, .y_min = 0, .y_max = 0};
    hitRegions.outputDeviceRows = {
      OutputDeviceRowHitRegion{
        .rowIndex = 1,
        .kind = outputRow.kind,
        .backendId = outputRow.backendId,
        .deviceId = outputRow.deviceId,
        .profileId = outputRow.profileId,
        .box = ftxui::Box{.x_min = 2, .x_max = 30, .y_min = 3, .y_max = 3},
      },
    };
    auto controller = fixture.makeEvents(library);

    auto const clickBadge = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 6, .y = 0};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickBadge)));
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);

    auto const clickOrigin =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 0, .y = 0};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", clickOrigin)));
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);

    auto const clickRow = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 3};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickRow)));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(currentPlayback(fixture).transport.output.selectedDevice.backendId == audio::BackendId{"test_backend"});

    enterCommand(controller, "output");
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(currentPlayback(fixture).transport.output.selectedDevice.backendId == audio::BackendId{"test_backend"});
  }

  TEST_CASE("EventController - stale output row clicks keep the picker open")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto& outputDevices = fixture.outputDevices;
    outputDevices.refresh();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.outputDeviceRows = {
      OutputDeviceRowHitRegion{
        .rowIndex = 1,
        .kind = uimodel::OutputDeviceRow::Kind::DeviceProfile,
        .backendId = audio::BackendId{"stale_backend"},
        .deviceId = audio::DeviceId{"stale_device"},
        .profileId = audio::kProfileShared,
        .box = ftxui::Box{.x_min = 2, .x_max = 30, .y_min = 3, .y_max = 3},
      },
    };
    auto controller = fixture.makeEvents(library);

    fixture.shell.openOverlay(Overlay::OutputDevices);

    auto const clickRow = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 3};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickRow)));

    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);
    CHECK(currentPlayback(fixture).transport.output.selectedDevice.backendId == audio::BackendId{"test_backend"});
  }

  TEST_CASE("EventController - output selector handles page and boundary navigation keys")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider(rt::test::makePipeWireOutputStatus());
    auto library = fixture.makeLibrary();
    auto const& outputDevices = fixture.outputDevices;
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("o")));
    REQUIRE(fixture.shell.overlay() == Overlay::OutputDevices);
    REQUIRE(outputDevices.selectedRow() == 2);
    CHECK(outputDevices.viewState().rows[2].isActive);
    fixture.hitRegions.overlayPanel.navigationBox = {.x_min = 2, .x_max = 38, .y_min = 3, .y_max = 5};

    CHECK(controller.tryHandleEvent(ftxui::Event::PageDown));
    CHECK(outputDevices.selectedRow() == 3);
    CHECK(controller.tryHandleEvent(ftxui::Event::PageUp));
    CHECK(outputDevices.selectedRow() < 3);
    CHECK(controller.tryHandleEvent(ftxui::Event::End));
    CHECK(outputDevices.selectedRow() == 3);
    CHECK(controller.tryHandleEvent(ftxui::Event::Home));
    CHECK(outputDevices.selectedRow() == 0);
    CHECK(fixture.recordedOutputSelections.empty());
  }

  TEST_CASE("EventController - Enter leaves an unavailable output request unchanged until navigation")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto const available = currentPlayback(fixture).transport.output.selectedDevice;
    auto const* const missingId = GENERATE("node:missing", "");
    CAPTURE(missingId);
    auto const missing = audio::OutputDeviceSelection{
      .backendId = audio::kBackendPipeWire,
      .deviceId = audio::DeviceId{missingId},
      .profileId = audio::kProfileShared,
    };
    fixture.runtime.playback().commands().setOutputDevice(missing);
    fixture.executor->drain();
    REQUIRE(currentPlayback(fixture).transport.output.optPendingOutputSelection == missing);
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("o")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    fixture.executor->drain();

    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);
    CHECK(fixture.recordedOutputSelections.empty());
    CHECK(currentPlayback(fixture).transport.output.optPendingOutputSelection == missing);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    fixture.executor->drain();

    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(fixture.recordedOutputSelections == std::vector{available});
    CHECK_FALSE(currentPlayback(fixture).transport.output.optPendingOutputSelection);
  }

  TEST_CASE("EventController - output routing consent is explicit and stale picker actions do not write")
  {
    using RowKind = uimodel::OutputDeviceRow::Kind;
    auto fixture = EventControllerFixture{};
    auto status = rt::test::makePipeWireOutputStatus();
    status.devices.insert(
      status.devices.begin(), audio::Device{.isDefault = true, .backendId = audio::kBackendPipeWire});
    fixture.addReadyAudioProvider(std::move(status));
    auto const fixed = audio::OutputDeviceSelection{
      .backendId = audio::kBackendPipeWire,
      .deviceId = audio::DeviceId{"node:device1"},
      .profileId = audio::kProfileShared,
    };
    auto allowed = fixed;
    allowed.routingPolicy = audio::OutputRoutingPolicy::AllowSystemReroute;
    auto const systemDefault =
      audio::OutputDeviceSelection{.backendId = audio::kBackendPipeWire, .profileId = audio::kProfileShared};
    auto& commands = fixture.runtime.playback().commands();
    commands.setOutputDevice(fixed);
    fixture.executor->drain();
    REQUIRE(currentPlayback(fixture).transport.output.selectedDevice == fixed);

    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("o")));
    auto& picker = fixture.outputDevices;
    auto& hitRegions = fixture.hitRegions;
    auto const renderPicker = [&]
    {
      return renderText(outputDevicePanel(ao::test::englishMessageCatalog(),
                                          picker.viewState(),
                                          picker.selectedRow(),
                                          defaultKeymapPlan(),
                                          &hitRegions.outputDeviceRows,
                                          40,
                                          &hitRegions.overlayPanel.navigationBox),
                        40);
    };

    REQUIRE(renderPicker().contains("[ ] Let system use other outputs"));
    auto const policyHit =
      std::ranges::find(hitRegions.outputDeviceRows, RowKind::RoutingPolicy, &OutputDeviceRowHitRegion::kind);
    REQUIRE(policyHit != hitRegions.outputDeviceRows.end());
    auto const staleClick = clickBox(policyHit->box);

    SECTION("keyboard toggles the checkbox after navigating to it")
    {
      REQUIRE(picker.selectedRow() > policyHit->rowIndex);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Home));
      REQUIRE(picker.selectedRow() == policyHit->rowIndex);
      CHECK(fixture.recordedOutputSelections.empty());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    }

    SECTION("click toggles only the checkbox")
    {
      REQUIRE(controller.tryHandleEvent(staleClick));
    }

    fixture.executor->drain();
    REQUIRE(fixture.recordedOutputSelections == std::vector{allowed});
    CHECK(currentPlayback(fixture).transport.output.selectedDevice == allowed);
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);

    // Replay the old unchecked mouse hit before another frame, even though the row index and tuple are unchanged.
    REQUIRE(controller.tryHandleEvent(staleClick));
    CHECK(fixture.recordedOutputSelections == std::vector{allowed});
    REQUIRE(renderPicker().contains("[x] Let system use other outputs"));

    commands.setOutputDevice(systemDefault);
    fixture.executor->drain();
    CHECK(std::ranges::none_of(
      picker.viewState().rows, [](auto const& row) { return row.kind == RowKind::RoutingPolicy; }));
    REQUIRE(controller.tryHandleEvent(staleClick));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.recordedOutputSelections == std::vector{allowed});
    CHECK(currentPlayback(fixture).transport.output.selectedDevice == systemDefault);
    CHECK(fixture.shell.overlay() == Overlay::OutputDevices);
  }
} // namespace ao::tui::test
