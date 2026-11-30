// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "playback/OutputDeviceListItems.h"

#include "test/linux-gtk/GtkApplicationTestSupport.h"
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>

#include <catch2/catch_test_macros.hpp>

namespace ao::gtk::test
{
  TEST_CASE("OutputDeviceRowItem - retains the rendered request when the view changes")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto const fixed = audio::OutputDeviceSelection{.backendId = audio::kBackendPipeWire,
                                                    .deviceId = audio::DeviceId{"node:device1"},
                                                    .profileId = audio::kProfileShared};
    auto row = uimodel::OutputDeviceRow{
      .kind = uimodel::OutputDeviceRow::Kind::RoutingPolicy, .optRoutingPolicySelection = fixed};
    auto const itemPtr = OutputDeviceRowItem::create(row);
    row.optRoutingPolicySelection->routingPolicy = audio::OutputRoutingPolicy::AllowSystemReroute;

    CHECK(itemPtr->row().optRoutingPolicySelection == fixed);
  }
} // namespace ao::gtk::test
