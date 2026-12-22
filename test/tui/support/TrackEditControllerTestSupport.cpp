// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/test/support/TrackEditControllerTestSupport.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/track/edit/TrackEditController.h"
#include <ao/uimodel/library/property/TrackPropertiesFormSpec.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>

#include <cstddef>
#include <string_view>

namespace ao::tui::test::track_edit
{
  ftxui::Event applyEvent()
  {
    return ftxui::Event::CtrlS;
  }

  void focusRowInput(TrackEditController& controller, std::string_view const label)
  {
    auto const spec = uimodel::buildTrackPropertiesFormSpec(ao::test::englishMessageCatalog());
    auto targetIndex = spec.metadataRows.size();

    for (std::size_t i = 0; i < spec.metadataRows.size(); ++i)
    {
      if (spec.metadataRows[i].label == label)
      {
        targetIndex = i;
        break;
      }
    }

    REQUIRE(targetIndex < spec.metadataRows.size());

    for (std::size_t step = 0; step < 50; ++step)
    {
      controller.tryHandleEvent(ftxui::Event::ArrowUp);
    }

    for (std::size_t step = 0; step < targetIndex; ++step)
    {
      controller.tryHandleEvent(ftxui::Event::ArrowDown);
    }
  }

  void typeText(TrackEditController& controller, std::string_view const text)
  {
    for (auto const character : text)
    {
      controller.tryHandleEvent(ftxui::Event::Character(character));
    }
  }

  void replaceField(TrackEditController& controller, std::string_view const label, std::string_view const value)
  {
    focusRowInput(controller, label);
    controller.tryHandleEvent(ftxui::Event::End);

    for (std::size_t step = 0; step < 64; ++step)
    {
      controller.tryHandleEvent(ftxui::Event::Backspace);
    }

    typeText(controller, value);
  }

  void clearField(TrackEditController& controller, std::string_view const label)
  {
    focusRowInput(controller, label);
    controller.tryHandleEvent(ftxui::Event::CtrlD);
  }
} // namespace ao::tui::test::track_edit
