// SPDX-License-Identifier: MIT

#include "tui/track/TrackSection.h"

#include "i18n/testing/MessageCatalogTestSupport.h"

#include <catch2/catch_test_macros.hpp>

namespace ao::tui::test
{
  TEST_CASE("TrackSection - display names fall back consistently")
  {
    auto const& english = ao::test::englishMessageCatalog();
    CHECK(trackSectionDisplayName(english, TrackSection{.primaryText = "Album A"}) == "Album A");
    CHECK(trackSectionDisplayName(english, TrackSection{}) == "Untitled Section");

    auto const german = ao::test::messageCatalog("de-AT");
    CHECK(trackSectionDisplayName(german, TrackSection{}) == "Unbenannter Abschnitt");
  }
} // namespace ao::tui::test
