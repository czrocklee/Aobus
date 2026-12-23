// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/test/support/SettingsEditorTestSupport.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/input/Keymap.h"
#include "tui/preference/Preferences.h"
#include "tui/preference/SettingsEditor.h"
#include "tui/preference/TerminalTitleFormat.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace ao::tui::test
{
  SettingsFixture::SettingsFixture()
    : catalog{ao::test::englishMessageCatalog()}
    , keymap{defaultKeymap()}
    , editor{catalog,
             preferences,
             keymap,
             SettingsEditor::Outputs{
               .applyPreferences = [&](Preferences const& candidate) -> Result<>
               {
                 if (fail)
                 {
                   return makeError(Error::Code::InvalidInput, "save denied");
                 }

                 preferences = candidate;

                 if (!candidate.language.empty())
                 {
                   catalog = ao::test::requireValue(i18n::MessageCatalog::create(candidate.language));
                 }

                 return {};
               },
               .applyKeymap = [&](uimodel::KeymapModel const& candidate) -> Result<>
               {
                 if (fail)
                 {
                   return makeError(Error::Code::InvalidInput, "save denied");
                 }

                 keymap = candidate;
                 return {};
               },
               .coverMode = [] { return std::string{"off"}; },
               .previewTerminalTitle = [&](std::string_view expression) -> Result<std::optional<std::string>>
               {
                 ++previewCalls;
                 auto planRes = compileTerminalTitleFormat(expression);

                 if (!planRes)
                 {
                   return std::unexpected{planRes.error()};
                 }

                 return *planRes ? std::optional{playingTitle} : std::nullopt;
               },
             }}
  {
    // Keyboard-editing scenarios start with an explicitly unbound action.
    keymap.applyOverrides({{"tui.shell.openSettings", {}}});
  }

  void SettingsFixture::page(SettingsPage target)
  {
    while (editor.page() != target)
    {
      REQUIRE(editor.tryHandleEvent(ftxui::Event::Tab));
    }
  }

  void SettingsFixture::click(std::string_view const label, std::int32_t const columns)
  {
    auto const rendered = renderElement(editor.renderModal(columns, 24), columns, 24);
    auto const optBox = findTextCells(rendered.screen, label);
    REQUIRE(optBox);
    REQUIRE(editor.tryHandleEvent(ftxui::Event::Mouse(
      "",
      ftxui::Mouse{
        .button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = optBox->x_min, .y = optBox->y_min})));
  }

  std::string SettingsFixture::render(std::int32_t const columns, std::int32_t const rows) const
  {
    return renderElement(editor.renderModal(columns, rows), columns, rows).text;
  }
} // namespace ao::tui::test
