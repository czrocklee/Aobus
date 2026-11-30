// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/TrackPresentation.h>
#include <ao/uimodel/library/list/SmartListEditing.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <optional>

namespace ao::uimodel::test
{
  TEST_CASE("SmartListPresentation - maps builtin options in the supplied order after Auto")
  {
    auto const presets = std::array{rt::builtinTrackPresentationPreset(rt::BuiltinPreset::Albums),
                                    rt::builtinTrackPresentationPreset(rt::BuiltinPreset::ListOrder)};
    auto const albumsId = rt::TrackPresetId{rt::BuiltinPreset::Albums};
    auto const listOrderId = rt::TrackPresetId{rt::BuiltinPreset::ListOrder};

    CHECK(resolveSmartListTrackPresentationIndex(albumsId, presets, {}) == 1);
    CHECK(resolveSmartListTrackPresentationIndex(listOrderId, presets, {}) == 2);
    CHECK(resolveSmartListTrackPresentationId(1, true, presets, {}) == albumsId);
    CHECK(resolveSmartListTrackPresentationId(2, true, presets, {}) == listOrderId);
  }

  TEST_CASE("SmartListPresentation - Auto and invalid selections stay an absent preference")
  {
    auto const presets = rt::builtinTrackPresentationPresets();

    CHECK(resolveSmartListTrackPresentationIndex(std::nullopt, presets, {}) == kSmartListAutoTrackPresentationIndex);
    CHECK_FALSE(resolveSmartListTrackPresentationId(kSmartListAutoTrackPresentationIndex, true, presets, {}));
    CHECK_FALSE(resolveSmartListTrackPresentationId(999, false, presets, {}));
  }

  TEST_CASE("SmartListPresentation - falls back for out-of-range manual selection")
  {
    auto const presets = rt::builtinTrackPresentationPresets();

    CHECK(resolveSmartListTrackPresentationId(presets.size() + 1, true, presets, {}) ==
          rt::TrackPresetId{rt::BuiltinPreset::Library});
  }

  TEST_CASE("SmartListPresentation - round-trips full custom ids after the builtins")
  {
    auto const presets = rt::builtinTrackPresentationPresets();
    auto const firstId = rt::TrackPresetId{rt::CustomPresetId{0x76543210}};
    auto const secondId = rt::TrackPresetId{rt::CustomPresetId{0xfedcba9876543210ULL}};
    auto const customs = std::array{
      rt::CustomTrackPresentationPreset{.label = "Focus", .spec = {.presetId = firstId}},
      rt::CustomTrackPresentationPreset{.label = "Focus", .spec = {.presetId = secondId}},
    };

    auto const firstIndex = resolveSmartListTrackPresentationIndex(firstId, presets, customs);
    auto const secondIndex = resolveSmartListTrackPresentationIndex(secondId, presets, customs);

    CHECK(firstIndex == presets.size() + 1);
    CHECK(secondIndex == presets.size() + 2);
    CHECK(resolveSmartListTrackPresentationId(firstIndex, true, presets, customs) == firstId);
    CHECK(resolveSmartListTrackPresentationId(secondIndex, true, presets, customs) == secondId);

    auto const missingId = rt::TrackPresetId{rt::CustomPresetId{0x3c}};
    CHECK(resolveSmartListTrackPresentationIndex(missingId, presets, customs) == kSmartListAutoTrackPresentationIndex);
    CHECK(resolveSmartListTrackPresentationId(presets.size() + customs.size() + 1, true, presets, customs) ==
          rt::TrackPresetId{rt::BuiltinPreset::Library});
  }
} // namespace ao::uimodel::test
