// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/SettingsEditor.h"

#include "test/MessageCatalogTestSupport.h"
#include "test/TestFixtureSupport.h"
#include "test/tui/RenderTestSupport.h"
#include "tui/Keymap.h"
#include "tui/Preferences.h"
#include "tui/TerminalTitleFormat.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/uimodel/input/KeyChord.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    struct SettingsFixture final
    {
      i18n::MessageCatalog catalog{ao::test::englishMessageCatalog()};
      Preferences preferences;
      uimodel::KeymapModel keymap{defaultKeymap()};
      bool fail = false;
      std::string playingTitle = "Playing track";
      std::int32_t previewCalls = 0;
      SettingsEditor editor{
        catalog,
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
        }};

      SettingsFixture()
      {
        // Keyboard-editing scenarios start with an explicitly unbound action.
        keymap.applyOverrides({{"tui.shell.openSettings", {}}});
      }

      void page(SettingsPage target)
      {
        while (editor.page() != target)
        {
          REQUIRE(editor.tryHandleEvent(ftxui::Event::Tab));
        }
      }
      void click(std::string_view const label, std::int32_t const columns = 80)
      {
        auto const rendered = renderElement(editor.renderModal(columns, 24), columns, 24);
        auto const optBox = findTextCells(rendered.screen, label);
        REQUIRE(optBox);
        REQUIRE(editor.tryHandleEvent(ftxui::Event::Mouse(
          "",
          ftxui::Mouse{
            .button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = optBox->x_min, .y = optBox->y_min})));
      }

      std::string render(std::int32_t const columns = 80, std::int32_t const rows = 24) const
      {
        auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(columns), ftxui::Dimension::Fixed(rows));
        ftxui::Render(screen, editor.renderModal(columns, rows));
        return stripAnsi(screen.ToString());
      }
    };
  } // namespace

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

  TEST_CASE("SettingsEditor - confirming close discards a failed keymap candidate")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Keyboard);
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("a")));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("F12")));
    fixture.fail = true;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.editor.isActive());
    CHECK(fixture.keymap.chordsFor("tui.shell.openSettings").empty());
    fixture.editor.open();
    CHECK_FALSE(fixture.render().contains("Close and discard"));
  }

  TEST_CASE("SettingsEditor - resetting an action restores defaults and selected binding")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Keyboard);
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Insert));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("F12")));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("r")));
    CHECK(fixture.keymap.chordsFor("tui.shell.openSettings") == std::vector{*uimodel::KeyChord::parse(",")});
    CHECK(fixture.render().contains("[,]"));
  }

  TEST_CASE("SettingsEditor - restoring defaults rejects a chord owned by another action")
  {
    auto fixture = SettingsFixture{};
    fixture.keymap.applyOverrides({{"tui.shell.openSettings", {"F9"}}, {"track.orderMoveToBottom", {","}}});
    fixture.editor.open();
    fixture.page(SettingsPage::Keyboard);
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("r")));
    CHECK(fixture.keymap.chordsFor("tui.shell.openSettings") == std::vector{*uimodel::KeyChord::parse("F9")});
    CHECK(fixture.render().contains("Already assigned"));
  }

  TEST_CASE("SettingsEditor - replacing a chord removes the old binding and retains its siblings")
  {
    auto fixture = SettingsFixture{};
    REQUIRE(fixture.keymap.tryBind("tui.shell.openSettings", *uimodel::KeyChord::parse("F12")));
    REQUIRE(fixture.keymap.tryBind("tui.shell.openSettings", *uimodel::KeyChord::parse("F11")));
    fixture.editor.open();
    fixture.page(SettingsPage::Keyboard);
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Backspace));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("0")));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    auto const chords = fixture.keymap.chordsFor("tui.shell.openSettings");
    REQUIRE(chords.size() == 2);
    CHECK(std::ranges::contains(chords, *uimodel::KeyChord::parse("F10")));
    CHECK(std::ranges::contains(chords, *uimodel::KeyChord::parse("F11")));
    CHECK_FALSE(std::ranges::contains(chords, *uimodel::KeyChord::parse("F12")));
  }

  TEST_CASE("SettingsEditor - editing the current filter has a distinct keyboard label")
  {
    using ftxui::Event;
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Keyboard);
    REQUIRE(fixture.editor.tryHandleEvent(Event::Character("/")));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Character("tui.library.editQuickFilter")));
    auto const rendered = fixture.render();
    CHECK(rendered.contains(i18n::requiredText(fixture.catalog, i18n::MessageId::TuiShellDetailEditQuickFilter)));
    CHECK(rendered.contains("[F]"));
  }

  TEST_CASE("SettingsEditor - a saved Shift+M override does not block edits to a sibling chord")
  {
    using ftxui::Event;
    auto fixture = SettingsFixture{};
    fixture.keymap.applyOverrides({{"track.orderMoveToBottom", {"Shift+M", "F8"}}});
    fixture.editor.open();
    fixture.page(SettingsPage::Keyboard);
    REQUIRE(fixture.editor.tryHandleEvent(Event::Character("/")));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Character("track.orderMoveToBottom")));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Escape));
    REQUIRE(fixture.editor.tryHandleEvent(Event::ArrowRight));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(Event::Backspace));

    SECTION("replacing F8 preserves the override until the user removes it")
    {
      REQUIRE(fixture.editor.tryHandleEvent(Event::Character("9")));
      REQUIRE(fixture.editor.tryHandleEvent(Event::Return));
      REQUIRE(fixture.keymap.toOverrides() == uimodel::KeymapOverrides{{"track.orderMoveToBottom", {"Shift+M", "F9"}}});
      auto const plan = KeymapPlan{fixture.keymap};
      CHECK(plan.actionFor(Event::Character("M")) == KeyAction::OrderMoveToBottom);
      CHECK(plan.actionFor(Event::F9) == KeyAction::OrderMoveToBottom);
      CHECK_FALSE(plan.actionFor(Event::F8));
      CHECK(fixture.render().contains("Stored binding needs attention: tui.playback.toggleMute"));

      REQUIRE(fixture.editor.tryHandleEvent(Event::ArrowLeft));
      REQUIRE(fixture.editor.tryHandleEvent(Event::Delete));
      CHECK(KeymapPlan{fixture.keymap}.actionFor(Event::Character("M")) == KeyAction::ToggleMute);
    }

    SECTION("a new conflict reports the owner of the entered chord")
    {
      REQUIRE(fixture.editor.tryHandleEvent(Event::Character("1")));
      REQUIRE(fixture.editor.tryHandleEvent(Event::Return));
      CHECK(fixture.keymap.toOverrides() == uimodel::KeymapOverrides{{"track.orderMoveToBottom", {"Shift+M", "F8"}}});
      CHECK(fixture.render().contains("Already assigned to help"));
    }
  }

  TEST_CASE("SettingsEditor - adding and removing a binding preserves the other chords")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Keyboard);
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Insert));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("F12")));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.keymap.chordsFor("tui.shell.openSettings") == std::vector{*uimodel::KeyChord::parse("F12")});
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Insert));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("F11")));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::ArrowRight));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Delete));
    CHECK(fixture.render().contains("[F12]"));
    CHECK(fixture.keymap.chordsFor("tui.shell.openSettings") == std::vector{*uimodel::KeyChord::parse("F12")});
  }

  TEST_CASE("SettingsEditor - conflicting chord is rejected and failed save keeps live bindings unchanged")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Keyboard);
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Insert));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("Shift+Q")));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.keymap.chordsFor("tui.shell.openSettings").empty());
    CHECK(fixture.render().contains("Already assigned to quit"));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Insert));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("F12")));
    fixture.fail = true;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.keymap.chordsFor("tui.shell.openSettings").empty());
    CHECK(fixture.render().contains("F12"));
    fixture.fail = false;
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::CtrlR));
    CHECK(fixture.keymap.chordsFor("tui.shell.openSettings") == std::vector{*uimodel::KeyChord::parse("F12")});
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

  TEST_CASE("SettingsEditor - mouse wheel advances one keyboard row per render")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.click("Keyboard");
    auto const rendered = renderElement(fixture.editor.renderModal(80, 24), 80, 24);
    auto const optBox = findTextCells(rendered.screen, "Workspace shortcuts");
    REQUIRE(optBox);
    auto const descriptors = actionDescriptors();
    REQUIRE(descriptors.size() >= 3);
    auto const& expectedAction = descriptors[1].actionId;
    auto const chord = *uimodel::KeyChord::parse("F12");
    REQUIRE_FALSE(std::ranges::contains(fixture.keymap.chordsFor(expectedAction), chord));
    auto const before = fixture.keymap.toOverrides();
    auto const wheel = ftxui::Event::Mouse("",
                                           ftxui::Mouse{
                                             .button = ftxui::Mouse::WheelDown,
                                             .motion = ftxui::Mouse::Pressed,
                                             .x = optBox->x_min,
                                             .y = optBox->y_min,
                                           });
    REQUIRE(fixture.editor.tryHandleEvent(wheel));
    REQUIRE(fixture.editor.tryHandleEvent(wheel));
    CHECK(fixture.keymap.toOverrides() == before);
    fixture.click("a Add");
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("F12")));
    fixture.click("Enter Save");
    CHECK(std::ranges::contains(fixture.keymap.chordsFor(expectedAction), chord));
  }

  TEST_CASE("SettingsEditor - searching a keyboard action preserves its binding identity")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Keyboard);
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("tui.shell.openSettings")));
    auto const filtered = fixture.render(36, 24);
    CHECK(filtered.contains("Esc"));
    CHECK_FALSE(filtered.contains("Esc Close"));
    CHECK(filtered.contains("Esc Clear"));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("F12")));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    auto const chords = fixture.keymap.chordsFor("tui.shell.openSettings");
    REQUIRE(chords.size() == 1);
    CHECK(chords.front().toString() == "F12");
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.editor.isActive());
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(fixture.editor.isActive());
  }

  TEST_CASE("SettingsEditor - an empty keyboard search cannot edit or save the hidden selection")
  {
    auto fixture = SettingsFixture{};
    fixture.editor.open();
    fixture.page(SettingsPage::Keyboard);
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("/")));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("no such action")));
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.render().contains("No matches"));
    CHECK(fixture.keymap.chordsFor("tui.shell.openSettings").empty());
    REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Tab));
    CHECK(fixture.editor.page() == SettingsPage::General);
    CHECK_FALSE(fixture.render().contains("no such action"));
  }

  TEST_CASE("SettingsEditor - contextual footer wraps and clears search before closing")
  {
    for (auto const columns : {36, 80, 140})
    {
      INFO(columns);
      auto fixture = SettingsFixture{};
      fixture.editor.open();
      fixture.page(SettingsPage::Keyboard);
      auto const rendered = renderElement(fixture.editor.renderModal(columns, 24), columns, 24);
      CHECK_FALSE(rendered.text.contains("tui.shell.openSettings"));
      CHECK_FALSE(rendered.text.contains("save immediately"));
      CHECK_FALSE(rendered.text.contains("Delete Remove"));
      auto const optClose = findTextCells(rendered.screen, "Esc Close");
      REQUIRE(optClose);
      CHECK(rendered.screen.PixelAt(optClose->x_max + 1, optClose->y_min).character == " ");
      CHECK(rendered.screen.PixelAt(optClose->x_max + 2, optClose->y_min).character == "│");

      fixture.click("/ Search", columns);
      REQUIRE(fixture.editor.tryHandleEvent(ftxui::Event::Character("no such action")));
      auto const searching = fixture.render(columns);
      CHECK_FALSE(searching.contains("Enter Edit"));
      CHECK_FALSE(searching.contains("Esc Close"));
      fixture.click("Esc Clear", columns);
      CHECK(fixture.editor.isActive());
      CHECK_FALSE(fixture.render(columns).contains("No matches"));
      fixture.click("Esc Close", columns);
      CHECK_FALSE(fixture.editor.isActive());
    }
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
