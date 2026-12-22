// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/preference/SettingsEditor.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/test/support/SettingsEditorTestSupport.h"
#include <ao/i18n/MessageCatalog.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/screen.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("SettingsEditor - title format previews drafts and rejects invalid expressions before saving")
  {
    using ftxui::Event;
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    fixture.click("Terminal title format");
    fixture.editor.tryHandleEvent(Event::Return);
    CHECK(fixture.render().contains("Preview: Playing track"));
    auto const original = fixture.preferences.terminalTitleFormat;
    fixture.editor.tryHandleEvent(Event::Home);
    fixture.editor.tryHandleEvent(Event::CtrlK);
    fixture.editor.tryHandleEvent(Event::Character("$unknown"));
    CHECK(fixture.render().contains("Invalid format:"));
    fixture.editor.tryHandleEvent(Event::Return);
    CHECK(fixture.preferences.terminalTitleFormat == original);
    fixture.editor.tryHandleEvent(Event::Home);
    fixture.editor.tryHandleEvent(Event::CtrlK);
    fixture.editor.tryHandleEvent(Event::Character(R"("Custom title")"));
    CHECK(fixture.render(48).contains("Preview: Playing track"));
    CHECK(fixture.preferences.terminalTitleFormat == original);
    fixture.editor.tryHandleEvent(Event::Return);
    CHECK(fixture.preferences.terminalTitleFormat == R"("Custom title")");
    fixture.editor.tryHandleEvent(Event::Return);
    fixture.editor.tryHandleEvent(Event::Home);
    fixture.editor.tryHandleEvent(Event::CtrlK);
    fixture.editor.tryHandleEvent(Event::Escape);
    CHECK(fixture.preferences.terminalTitleFormat == R"("Custom title")");
    CHECK(fixture.editor.isActive());
  }

  TEST_CASE("SettingsEditor - drawing a title draft only reads its prepared preview")
  {
    using ftxui::Event;
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    fixture.click("Terminal title format");
    REQUIRE(fixture.editor.tryHandleEvent(Event::Return));
    REQUIRE(fixture.previewCalls == 1);
    CHECK(fixture.render().contains("Preview: Playing track"));
    CHECK(fixture.render().contains("Preview: Playing track"));
    CHECK(fixture.previewCalls == 1);
    REQUIRE(fixture.editor.tryHandleEvent(Event::Home));
    CHECK(fixture.previewCalls == 1);
    fixture.playingTitle = "Next track";
    CHECK(fixture.render().contains("Preview: Playing track"));
    CHECK(fixture.editor.tryRefreshTitlePreview());
    CHECK(fixture.render().contains("Preview: Next track"));
    CHECK_FALSE(fixture.editor.tryRefreshTitlePreview());
    REQUIRE(fixture.editor.tryHandleEvent(Event::Escape));
    auto const calls = fixture.previewCalls;
    CHECK_FALSE(fixture.editor.tryRefreshTitlePreview());
    CHECK(fixture.previewCalls == calls);
  }

  TEST_CASE("SettingsEditor - invalid title drafts offer cancellation until corrected")
  {
    using ftxui::Event;
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    fixture.click("Terminal title format");
    REQUIRE(fixture.editor.tryHandleEvent(Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Home));
    REQUIRE(fixture.editor.tryHandleEvent(Event::CtrlK));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Character("$unknown")));
    auto const calls = fixture.previewCalls;
    auto const invalidFrame = fixture.render();
    CHECK(invalidFrame.contains("Invalid format:"));
    CHECK_FALSE(invalidFrame.contains("Enter Save"));
    CHECK(invalidFrame.contains("Esc Cancel"));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Return));
    CHECK_FALSE(fixture.editor.tryRefreshTitlePreview());
    CHECK(fixture.previewCalls == calls);
    REQUIRE(fixture.editor.tryHandleEvent(Event::Home));
    REQUIRE(fixture.editor.tryHandleEvent(Event::CtrlK));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Character("$title")));
    CHECK(fixture.render().contains("Enter Save"));
    CHECK(fixture.render().contains("Preview: Playing track"));
  }

  TEST_CASE("SettingsEditor - title editing requires activation instead of adjustment arrows")
  {
    using ftxui::Event;
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    fixture.click("Terminal title format");

    for (auto const& event : {Event::ArrowLeft, Event::ArrowRight, Event::Character(" ")})
    {
      REQUIRE(fixture.editor.tryHandleEvent(event));
      CHECK_FALSE(fixture.render().contains("Preview:"));
    }

    REQUIRE(fixture.editor.tryHandleEvent(Event::Return));
    CHECK(fixture.render().contains("Preview: Playing track"));
  }

  TEST_CASE("SettingsEditor - constrained title editor keeps the insertion point visible")
  {
    using ftxui::Event;
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    fixture.click("Terminal title format");
    REQUIRE(fixture.editor.tryHandleEvent(Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Home));
    REQUIRE(fixture.editor.tryHandleEvent(Event::CtrlK));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Character("$unknown")));

    for (auto const& [columns, rows] : {std::pair<int, int>{40, 14}, std::pair<int, int>{24, 16}})
    {
      CAPTURE(columns, rows);
      auto const rendered = renderElement(fixture.editor.renderModal(columns, rows), columns, rows);
      auto const optInputBox = findTextCells(rendered.screen, "$unknown");
      REQUIRE(optInputBox);
      CHECK(rendered.screen.PixelAt(optInputBox->x_max + 1, optInputBox->y_min).inverted);
      CHECK(stripAnsi(rendered.screen.ToString()).contains("Esc Cancel"));
    }
  }

  TEST_CASE("SettingsEditor - title value click opens editing and input clicks place the caret")
  {
    using ftxui::Event;
    auto fixture = SettingsFixture{};
    fixture.preferences.terminalTitleFormat = R"("AB")";
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    fixture.click("…");
    CHECK(fixture.render().contains("Preview: Playing track"));
    auto const rendered = renderElement(fixture.editor.renderModal(80, 24), 80, 24);
    auto const optInputBox = findTextCells(rendered.screen, R"("AB")");
    REQUIRE(optInputBox);
    REQUIRE(fixture.editor.tryHandleEvent(Event::Mouse("",
                                                       ftxui::Mouse{.button = ftxui::Mouse::Left,
                                                                    .motion = ftxui::Mouse::Pressed,
                                                                    .x = optInputBox->x_min + 2,
                                                                    .y = optInputBox->y_min})));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Character("X")));
    CHECK(fixture.preferences.terminalTitleFormat == R"("AB")");
    REQUIRE(fixture.editor.tryHandleEvent(Event::Return));
    CHECK(fixture.preferences.terminalTitleFormat == R"("AXB")");
  }

  TEST_CASE("SettingsEditor - empty title format disables after confirmation and failed saves can retry")
  {
    using ftxui::Event;
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    fixture.click("Terminal title format");
    fixture.editor.tryHandleEvent(Event::Return);
    fixture.editor.tryHandleEvent(Event::Home);
    fixture.editor.tryHandleEvent(Event::CtrlK);
    CHECK(fixture.render().contains("Preview: Off"));
    fixture.fail = true;
    fixture.editor.tryHandleEvent(Event::Return);
    CHECK_FALSE(fixture.preferences.terminalTitleFormat.empty());
    CHECK(fixture.render().contains("save denied"));
    fixture.fail = false;
    fixture.editor.tryHandleEvent(Event::CtrlR);
    CHECK(fixture.preferences.terminalTitleFormat.empty());
  }

  TEST_CASE("SettingsEditor - language choice applies on confirmation and refreshes its own labels")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowDown));
    CHECK(fixture.preferences.language.empty());
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.preferences.language == "de");
    CHECK(fixture.render().contains("Einstellungen"));
    CHECK(fixture.render().contains("Sprache"));
  }

  TEST_CASE("SettingsEditor - language chooser displays every catalog locale by its native name")
  {
    auto fixture = SettingsFixture{};

    for (auto const& locale : i18n::availableCatalogLocales())
    {
      INFO(locale.tag);
      fixture.preferences.language = locale.tag;
      fixture.editor.open();
      REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
      CHECK(fixture.render().contains(locale.selfName));
      REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
      CHECK(fixture.preferences.language == locale.tag);
    }
  }

  TEST_CASE("SettingsEditor - hover-only panel indicators use the live preference save path")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);

    for (std::int32_t step = 0; step < 4; ++step)
    {
      REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowDown));
    }

    CHECK(fixture.render().contains("Reveal indicators on hover"));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.preferences.revealIndicatorsOnHover);
    CHECK(fixture.preferences.panelSeparator == "single");
    fixture.fail = true;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowLeft));
    CHECK(fixture.preferences.revealIndicatorsOnHover);
    fixture.fail = false;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::CtrlR));
    CHECK_FALSE(fixture.preferences.revealIndicatorsOnHover);
  }

  TEST_CASE("SettingsEditor - cover renderer cycles in both directions and wraps")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowDown));

    for (auto const* mode : {"kitty", "blocks", "off", "auto"})
    {
      REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowRight));
      CHECK(fixture.preferences.coverArtMode == mode);
    }

    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowLeft));
    CHECK(fixture.preferences.coverArtMode == "off");
  }

  TEST_CASE("SettingsEditor - panel separation cycles without changing the cover renderer")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);

    for (std::int32_t step = 0; step < 3; ++step)
    {
      REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowDown));
    }

    CHECK(fixture.render().contains("Single │"));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowRight));
    CHECK(fixture.preferences.panelSeparator == "double");
    CHECK(fixture.render().contains("Double ││"));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowLeft));
    CHECK(fixture.preferences.panelSeparator == "single");
    fixture.click("Single │");
    CHECK(fixture.preferences.panelSeparator == "double");
    CHECK(fixture.preferences.coverArtMode == "auto");
    fixture.fail = true;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.preferences.panelSeparator == "double");
    fixture.fail = false;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::CtrlR));
    CHECK(fixture.preferences.panelSeparator == "single");
  }

  TEST_CASE("SettingsEditor - failed preference save preserves applied values until retry")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    fixture.fail = true;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.preferences.dimBackdrop);
    CHECK(fixture.render().contains("save denied"));
    fixture.fail = false;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::CtrlR));
    CHECK_FALSE(fixture.preferences.dimBackdrop);
    CHECK_FALSE(fixture.render().contains("save denied"));
  }

  TEST_CASE("SettingsEditor - save failures show localized context and retain the diagnostic")
  {
    for (auto const page : {SettingsPage::Appearance, SettingsPage::Keyboard})
    {
      auto fixture = SettingsFixture{};
      fixture.catalog = ao::test::messageCatalog("zh-Hans");
      fixture.fail = true;
      fixture.editor.open();
      fixture.page(page);
      REQUIRE(fixture.editor.tryHandleEvent(page == SettingsPage::Keyboard ? ftxui::Event::Character("r")
                                                                           : ftxui::Event::Return));
      auto const rendered = fixture.render();
      CHECK(rendered.contains("无法保存设置。"));
      CHECK(rendered.contains("save denied"));
      CHECK(rendered.contains("Ctrl+R"));
    }
  }

  TEST_CASE("SettingsEditor - successful retry leaves the close confirmation and restores editing")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    fixture.fail = true;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(fixture.render().contains("Close and discard"));
    fixture.fail = false;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::CtrlR));
    CHECK_FALSE(fixture.preferences.dimBackdrop);
    CHECK_FALSE(fixture.render().contains("Close and discard"));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Tab));
    CHECK(fixture.editor.page() == SettingsPage::Interaction);
  }

  TEST_CASE("SettingsEditor - discarding a failed candidate preserves effective preferences")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    fixture.fail = true;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::CtrlG));
    CHECK(fixture.preferences.dimBackdrop);
    CHECK_FALSE(fixture.render().contains("save denied"));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(fixture.editor.isActive());
  }

  TEST_CASE("SettingsEditor - all maintained languages and pseudo keep page controls visible")
  {
    auto fixture = SettingsFixture{};

    auto locales = std::vector<std::string_view>{"qps-ploc"};

    for (auto const& locale : i18n::availableCatalogLocales())
    {
      locales.push_back(locale.tag);
    }

    for (auto const locale : locales)
    {
      fixture.catalog = ao::test::messageCatalog(locale);
      fixture.editor.open();

      for (std::int32_t index = 0; index < 4; ++index)
      {
        INFO(locale);
        INFO(index);
        auto const rendered = fixture.render();
        CHECK(rendered.contains("Esc"));
        CHECK(rendered.contains("Tab"));
        REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Tab));
      }
    }
  }

  TEST_CASE("SettingsEditor - all pages keep close and page controls visible in a small terminal")
  {
    for (auto const columns : {36, 80})
    {
      INFO(columns);
      auto fixture = SettingsFixture{};
      fixture.editor.open();

      for (auto const page : std::array{
             SettingsPage::General,
             SettingsPage::Appearance,
             SettingsPage::Interaction,
             SettingsPage::Keyboard,
           })
      {
        CHECK(fixture.editor.page() == page);
        auto const rendered = fixture.render(columns, 24);
        CHECK(rendered.contains("Esc"));
        CHECK(rendered.contains("Tab"));
        REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Tab));
      }

      CHECK(fixture.editor.page() == SettingsPage::General);
      REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::TabReverse));
      CHECK(fixture.editor.page() == SettingsPage::Keyboard);
    }
  }

  TEST_CASE("SettingsEditor - mouse pages language and values use the live save path")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.click("Language");
    fixture.click("English");
    CHECK(fixture.preferences.language == "en");
    fixture.click("Appearance");
    CHECK(fixture.editor.page() == SettingsPage::Appearance);
    auto const previous = fixture.preferences.dimBackdrop;
    fixture.click("<");
    CHECK(fixture.preferences.dimBackdrop != previous);
    fixture.click("Interaction");
    CHECK(fixture.editor.page() == SettingsPage::Interaction);
    fixture.click("Esc Close");
    CHECK_FALSE(fixture.editor.isActive());
  }

  TEST_CASE("SettingsEditor - pointer motion and release leave the next click ready")
  {
    using ftxui::Event;
    using ftxui::Mouse;

    for (auto const motion : {Mouse::Moved, Mouse::Released})
    {
      CAPTURE(motion);
      auto fixture = SettingsFixture{};
      fixture.editor.open();
      fixture.page(SettingsPage::Appearance);
      auto const rendered = renderElement(fixture.editor.renderModal(80, 24), 80, 24);
      auto const optBox = findTextCells(rendered.screen, "<");
      REQUIRE(optBox);
      auto mouse = Mouse{.button = Mouse::Left, .motion = motion, .x = optBox->x_min, .y = optBox->y_min};
      auto const previous = fixture.preferences.dimBackdrop;

      REQUIRE(fixture.editor.tryHandleEvent(Event::Mouse("", mouse)));
      CHECK(fixture.preferences.dimBackdrop == previous);
      mouse.motion = Mouse::Pressed;
      auto const press = Event::Mouse("", mouse);
      REQUIRE(fixture.editor.tryHandleEvent(press));
      CHECK(fixture.preferences.dimBackdrop != previous);
      REQUIRE(fixture.editor.tryHandleEvent(press));
      CHECK(fixture.preferences.dimBackdrop != previous);

      fixture.click("<");
      CHECK(fixture.preferences.dimBackdrop == previous);
    }
  }

  TEST_CASE("SettingsEditor - mouse save failure keeps retry and discard available")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.click("Appearance");
    auto const previous = fixture.preferences.dimBackdrop;
    fixture.fail = true;
    fixture.click("<");
    CHECK(fixture.preferences.dimBackdrop == previous);
    fixture.fail = false;
    fixture.click("Ctrl+R Retry save");
    CHECK(fixture.preferences.dimBackdrop != previous);
    fixture.click("Esc Close");
    CHECK_FALSE(fixture.editor.isActive());
  }

  TEST_CASE("SettingsEditor - recovery footer exposes retry discard and keep editing")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    auto const previous = fixture.preferences.dimBackdrop;
    fixture.fail = true;
    fixture.click("Change");
    CHECK(fixture.preferences.dimBackdrop == previous);
    fixture.click("Esc Close");
    CHECK(fixture.render().contains("Close and discard unsaved changes?"));
    fixture.click("Esc Keep editing");
    CHECK(fixture.editor.isActive());
    fixture.click("Ctrl+G Discard changes");
    CHECK_FALSE(fixture.render().contains("Could not save"));
    CHECK(fixture.preferences.dimBackdrop == previous);
    fixture.click("Change");
    fixture.click("Esc Close");
    fixture.click("Enter Discard changes");
    CHECK_FALSE(fixture.editor.isActive());
    CHECK(fixture.preferences.dimBackdrop == previous);
  }

  TEST_CASE("SettingsEditor - terminal Soul switch persists independently of the title format")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Appearance);
    auto const format = fixture.preferences.terminalTitleFormat;

    for (std::int32_t index = 0; index < 6; ++index)
    {
      REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowDown));
    }

    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.preferences.terminalTitleSoul);
    CHECK(fixture.preferences.terminalTitleFormat == format);
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowRight));
    CHECK(fixture.preferences.terminalTitleSoul);
  }
} // namespace ao::tui::test
