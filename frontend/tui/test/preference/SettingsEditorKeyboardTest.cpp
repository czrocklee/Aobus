// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/input/Keymap.h"
#include "tui/preference/SettingsEditor.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/test/support/SettingsEditorTestSupport.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/uimodel/input/KeyChord.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace ao::tui::test
{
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
    CHECK(rendered.contains(i18n::requiredText(fixture.catalog, i18n::TuiMessageId::ShellDetailEditQuickFilter)));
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
} // namespace ao::tui::test
