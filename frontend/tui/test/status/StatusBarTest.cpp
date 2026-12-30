// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/status/StatusBar.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/playback/QualityPanel.h"
#include "tui/shell/Render.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("Render - expanded status bar advertises frequent workspace actions")
  {
    auto const shell = ShellInteractionModel{};
    auto const rendered = renderElement(statusBar(StatusBarViewState{.shell = &shell}), 140, 1);

    CHECK_FALSE(rendered.text.contains("Ready"));
    CHECK_FALSE(rendered.text.contains("3 / 8 tracks"));
    CHECK(lineIndexContaining(rendered.text, "/ Filter") == 0);
    CHECK(rendered.text.contains("/ Filter"));
    CHECK(rendered.text.contains(": command"));
    CHECK(rendered.text.contains("l lists"));
    CHECK(rendered.text.contains("p view"));
    CHECK(rendered.text.contains("d detail"));
    CHECK(rendered.text.contains("? help"));
    CHECK_FALSE(rendered.text.contains("n notif"));
    CHECK_FALSE(rendered.text.contains("a pipeline"));
    CHECK_FALSE(rendered.text.contains("o output"));
    CHECK_FALSE(rendered.text.contains("groups"));
    CHECK_FALSE(rendered.text.contains("Ctrl+L current"));
    CHECK_FALSE(rendered.text.contains("Q quit"));
    CHECK_FALSE(rendered.text.contains("C clear filter"));
    CHECK_FALSE(rendered.text.contains("Mode:"));
    CHECK_FALSE(rendered.text.contains("Filter:"));
    CHECK_FALSE(rendered.text.contains("view:"));

    auto const optShortcutBox = findTextCells(rendered.screen, "/ Filter");
    REQUIRE(optShortcutBox);
    CHECK(optShortcutBox->x_min > 0);
    CHECK_FALSE(rendered.text.contains("│"));

    auto const shortcutPixel = rendered.screen.PixelAt(optShortcutBox->x_min, optShortcutBox->y_min);
    checkDefaultSurface(shortcutPixel);
    CHECK(shortcutPixel.bold);
    auto const& label = rendered.screen.PixelAt(optShortcutBox->x_max, optShortcutBox->y_min);
    checkDefaultSurface(label);
    CHECK_FALSE(label.dim);
    CHECK_FALSE(label.bold);
  }

  TEST_CASE("Render - compact status bar keeps input, Settings, and help entry points")
  {
    auto const shell = ShellInteractionModel{};
    auto const rendered = renderElement(statusBar(StatusBarViewState{.terminalColumns = 80, .shell = &shell}), 80, 1);

    CHECK_FALSE(rendered.text.contains("Ready"));
    CHECK_FALSE(rendered.text.contains("3 / 8 tracks"));
    CHECK(lineIndexContaining(rendered.text, "/ Filter") == 0);
    CHECK(rendered.text.contains(": command"));
    CHECK(rendered.text.contains("? help"));
    CHECK(rendered.text.contains("l lists"));
    CHECK_FALSE(rendered.text.contains("v view"));
    CHECK_FALSE(rendered.text.contains("d detail"));
    CHECK_FALSE(rendered.text.contains("Q quit"));
  }

  TEST_CASE("Render - narrow status distinguishes processing and urgency with or without a filter")
  {
    auto const restore = usePalette(ftxui::Terminal::Color::Palette1);
    auto const check =
      [](uimodel::ActivityStatusKind const kind, std::string_view const marker, std::string_view const label)
    {
      CAPTURE(kind);
      auto box = ftxui::Box{};
      auto const activity = uimodel::ActivityStatusViewState{.compact = {.kind = kind, .text = std::string(120, 'a')}};
      auto const render = [&](std::int32_t const columns, std::string const& filter)
      {
        return renderElement(statusBar(StatusBarViewState{
                               .activityStatus = &activity,
                               .terminalColumns = columns,
                               .filterDraft = filter,
                               .activityStatusBox = &box,
                             }),
                             columns,
                             1);
      };
      auto const filtered = render(80, "Bach");
      CHECK(filtered.text.contains("Bach"));
      REQUIRE(boxColumns(box) == 3);
      auto const& pixel = filtered.screen.PixelAt(box.x_min + 1, 0);
      CHECK(pixel.character == marker);
      CHECK(pixel.bold);
      checkDefaultSurface(pixel);

      auto const narrow = render(38, "");
      INFO(narrow.text);
      REQUIRE(boxColumns(box) == 5);
      CHECK(narrow.screen.PixelAt(box.x_min + 2, 0).character == marker);
      CHECK(narrow.text.contains("Settings"));
      auto const normal = render(80, "");
      INFO(normal.text);
      CHECK(normal.text.contains(label));
    };
    check(uimodel::ActivityStatusKind::Processing, "…", "work");
    check(uimodel::ActivityStatusKind::Warning, "!", "warn");
    check(uimodel::ActivityStatusKind::Error, "X", "error");
  }

  TEST_CASE("Render - Settings and help survive long workspace text in narrow terminals")
  {
    for (auto const* locale : {"en", "de", "zh-Hans"})
    {
      auto const catalog = ao::test::messageCatalog(locale);

      for (auto const columns : {36, 80, 140})
      {
        INFO(locale);
        INFO(columns);
        auto box = ftxui::Box{};
        auto const activity = uimodel::ActivityStatusViewState{
          .compact = {.kind = uimodel::ActivityStatusKind::Warning, .text = std::string(200, 'w')},
        };
        auto const rendered = renderElement(statusBar(catalog,
                                                      StatusBarViewState{
                                                        .activityStatus = &activity,
                                                        .terminalColumns = columns,
                                                        .filterDraft = std::string(200, 'f'),
                                                        .settingsButtonBox = &box,
                                                      },
                                                      defaultKeymapPlan()),
                                            columns,
                                            1);
        CHECK(rendered.text.contains(i18n::requiredText(catalog, i18n::SharedMessageId::SettingsTitle)));
        CHECK(rendered.text.contains(i18n::requiredText(catalog, i18n::TuiMessageId::ShellDetailHelp)));
        REQUIRE(hasHitArea(box));
        CHECK(box.x_min >= 0);
        CHECK(box.x_max < columns);
      }
    }
  }

  TEST_CASE("Render - List creation warnings fit alongside the active pane controls")
  {
    for (auto const& locale : i18n::availableCatalogLocales())
    {
      auto const catalog = ao::test::messageCatalog(locale.tag);
      auto const reason = i18n::requiredText(catalog, i18n::TuiMessageId::ListFilterRequired);
      auto const activity = uimodel::ActivityStatusViewState{
        .compact = {.kind = uimodel::ActivityStatusKind::Warning, .text = std::string{reason}, .hasDetails = true},
      };

      for (auto const columns : {80, 100, 144})
      {
        CAPTURE(locale.tag, columns);
        auto shell = ShellInteractionModel{};

        if (columns >= 100)
        {
          shell.focusNavigation();
        }

        auto const state = StatusBarViewState{
          .activityStatus = &activity,
          .terminalColumns = columns,
          .hasTrackSelection = true,
          .shell = &shell,
        };
        auto const rendered = renderElement(statusBar(catalog, state, defaultKeymapPlan()), columns, 1);
        INFO(rendered.text);
        CHECK(rendered.text.contains(reason));

        if (shell.isNavigationFocused())
        {
          CHECK(rendered.text.contains(i18n::requiredText(catalog, i18n::TuiMessageId::NavigationSearch)));
        }
        else
        {
          auto const filterLabel = i18n::requiredText(catalog, i18n::TuiMessageId::ShellFilterLabel);
          CHECK(rendered.text.contains("/ " + std::string{filterLabel}));
          CHECK(rendered.text.contains(i18n::requiredText(catalog, i18n::SharedMessageId::SettingsTitle)));
          CHECK(rendered.text.contains(i18n::requiredText(catalog, i18n::TuiMessageId::ShellDetailHelp)));
        }
      }
    }
  }

  TEST_CASE("Render - workspace errors leave room for the rebound command shortcut when Filter is unbound")
  {
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.library.openQuickFilter", {}}, {"tui.shell.openCommandPalette", {"F12"}}});
    auto const activity = uimodel::ActivityStatusViewState{
      .compact = {.kind = uimodel::ActivityStatusKind::Error, .text = "Cannot open the selected audio track."},
    };
    auto const state = StatusBarViewState{
      .activityStatus = &activity,
      .terminalColumns = 80,
      .hasTrackSelection = true,
      .navigationDocked = true,
    };
    auto const rendered = renderText(statusBar(state, KeymapPlan{model}), 80);
    INFO(rendered);
    CHECK(rendered.contains("error Cannot"));
    CHECK(rendered.contains("F12 command"));
  }

  TEST_CASE("Render - Settings hints follow rebinding and hidden entry clears its hit box")
  {
    auto shell = ShellInteractionModel{};
    auto box = ftxui::Box{};
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.shell.openSettings", {"F12"}}});
    auto plan = KeymapPlan{model};
    auto const state = StatusBarViewState{.terminalColumns = 80, .shell = &shell, .settingsButtonBox = &box};
    auto rendered = renderElement(statusBar(state, plan), 80, 1);
    CHECK(rendered.text.contains("F12 Settings"));
    auto const help = renderElement(helpPane(ao::test::englishMessageCatalog(), plan, 120), 120, 80).text;
    CHECK(help.contains("F12"));
    CHECK_FALSE(help.contains(":settings"));
    CHECK(help.contains("Settings"));
    model.applyOverrides({{"tui.shell.openSettings", {}}});
    plan = KeymapPlan{model};
    rendered = renderElement(statusBar(state, plan), 80, 1);
    CHECK(rendered.text.contains("Settings"));
    CHECK_FALSE(rendered.text.contains("F12"));
    REQUIRE(hasHitArea(box));
    shell.beginInput(ShellInputMode::QuickFilter);
    rendered = renderElement(statusBar(state, plan), 80, 1);
    CHECK_FALSE(hasHitArea(box));
    shell.closeInput();
    rendered = renderElement(statusBar(state, plan), 80, 1);
    REQUIRE(hasHitArea(box));
    shell.openOverlay(Overlay::Help);
    rendered = renderElement(statusBar(state, plan), 80, 1);
    CHECK_FALSE(hasHitArea(box));
  }

  TEST_CASE("Render - status bar shows filter only when applied")
  {
    auto const shell = ShellInteractionModel{};
    auto const rendered = renderText(statusBar(StatusBarViewState{.filterDraft = "Aimer", .shell = &shell}), 140);

    CHECK(rendered.contains("F Aimer"));
    CHECK(rendered.contains("C clear filter"));
    CHECK_FALSE(rendered.contains("/ Filter"));
    CHECK_FALSE(rendered.contains("Filter:"));
  }

  TEST_CASE("Render - an applied filter remains visible when its entry shortcut is unbound")
  {
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.library.editQuickFilter", {}}});
    auto const plan = KeymapPlan{model};
    auto const shell = ShellInteractionModel{};
    auto const rendered = renderText(statusBar(StatusBarViewState{.filterDraft = "Aimer", .shell = &shell}, plan), 140);

    CHECK(rendered.contains("Filter Aimer"));
    CHECK_FALSE(rendered.contains("F Aimer"));
  }

  TEST_CASE("Render - overlay status retains activity without repeating panel chrome")
  {
    struct Case final
    {
      Overlay overlay = Overlay::None;
      std::string_view label{};
      std::string_view hint{};
    };

    auto const cases = std::vector<Case>{
      {.overlay = Overlay::QualityPanel, .label = "Pipeline", .hint = "Esc close"},
      {.overlay = Overlay::OutputDevices, .label = "Output", .hint = "Enter select  Esc close"},
      {.overlay = Overlay::PresentationPanel, .label = "Views", .hint = "Enter select  Esc close"},
      {.overlay = Overlay::Notifications, .label = "Notifications", .hint = "Esc close"},
      {.overlay = Overlay::Help, .label = "Help", .hint = "Esc close"},
      {.overlay = Overlay::ListChooser, .label = "Lists", .hint = "L sidebar  Enter open  Esc close"},
    };
    auto const activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Warning,
          .text = "Partial import",
          .dismissible = true,
        },
    };

    for (auto const& item : cases)
    {
      auto shell = ShellInteractionModel{};
      shell.openOverlay(item.overlay);

      auto const rendered = renderText(statusBar(StatusBarViewState{.activityStatus = &activity, .shell = &shell}));

      CHECK(rendered.contains("Partial import"));
      CHECK_FALSE(rendered.contains(item.label));
      CHECK_FALSE(rendered.contains(item.hint));
      CHECK_FALSE(rendered.contains("/ command"));
    }
  }

  TEST_CASE("Render - overlay activity leaves empty status cells non-interactive")
  {
    auto const activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Warning,
          .text = "Partial import",
          .hasDetails = true,
        },
    };

    for (auto const overlay : {Overlay::QualityPanel, Overlay::Help, Overlay::Notifications})
    {
      auto shell = ShellInteractionModel{};
      shell.openOverlay(overlay);

      for (std::int32_t const columns : {48, 100, 180})
      {
        auto hitRegions = HitRegions{};
        auto const rendered = renderElement(statusBar(StatusBarViewState{
                                              .activityStatus = &activity,
                                              .terminalColumns = columns,
                                              .shell = &shell,
                                              .activityStatusBox = &hitRegions.activityStatusBox,
                                            }),
                                            columns,
                                            1);
        CAPTURE(overlay, columns);
        CHECK(rendered.text.contains("Partial import"));
        CHECK(hasHitArea(hitRegions.activityStatusBox));
        CHECK(hitRegions.activityStatusBox.x_max < columns - 1);
        CHECK(hitRegions.hitTestButton(1, 0, {.isOverlayActive = true}).hoveredButton == HoveredButton::ActivityStatus);
        CHECK(hitRegions.hitTestButton(columns - 1, 0, {.isOverlayActive = true}).hoveredButton == HoveredButton::None);
      }
    }
  }

  TEST_CASE("Render - audio pipeline interaction hint appears once with the status row")
  {
    struct LocaleCase final
    {
      std::string_view locale;
      std::string_view hint;
    };
    auto const cases = std::to_array<LocaleCase>({
      {.locale = "en", .hint = "Esc close"},
      {.locale = "zh-Hans", .hint = "Esc 关闭"},
      {.locale = "fr", .hint = "Esc fermer"},
    });
    auto const& keymapPlan = defaultKeymapPlan();
    auto shell = ShellInteractionModel{};
    shell.openOverlay(Overlay::QualityPanel);
    auto const activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Warning,
          .text = "Partial import",
          .dismissible = true,
        },
    };

    for (auto const& item : cases)
    {
      auto const textCatalog = ao::test::messageCatalog(item.locale);

      for (std::int32_t const columns : {100, 48})
      {
        auto const rendered = renderElement(
          ftxui::vbox({
            qualityPanel(textCatalog, rt::PlaybackTransportSnapshot{}, keymapPlan, columns).elementPtr,
            statusBar(textCatalog,
                      StatusBarViewState{.activityStatus = &activity, .terminalColumns = columns, .shell = &shell},
                      keymapPlan),
          }),
          columns,
          20);
        CAPTURE(item.locale, columns);
        INFO(rendered.text);
        REQUIRE(rendered.text.contains(item.hint));
        CHECK(rendered.text.find(item.hint) == rendered.text.rfind(item.hint));
        CHECK(rendered.text.contains("Partial import"));
      }
    }
  }

  TEST_CASE("Render - status slot shows activity compact state")
  {
    auto const shell = ShellInteractionModel{};
    auto const activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Warning,
          .text = "Partial import",
          .dismissible = true,
          .hasDetails = true,
        },
    };
    auto activityBox = ftxui::Box{};

    auto const rendered = renderElement(
      statusBar(StatusBarViewState{.activityStatus = &activity, .shell = &shell, .activityStatusBox = &activityBox}),
      180,
      1);

    CHECK(rendered.text.contains("warn"));
    CHECK(rendered.text.contains("Partial import"));
    CHECK_FALSE(rendered.text.contains("Ready"));
    CHECK(activityBox.x_min == 0);
    CHECK(activityBox.y_min == 0);
  }

  TEST_CASE("Render - activity progress rail rejects non-positive widths")
  {
    CHECK(activityProgressRail(0.5, 4) == "[==--]");
    CHECK(activityProgressRail(0.5, 0).empty());
    CHECK(activityProgressRail(0.5, -1).empty());
  }

  TEST_CASE("Render - idle status bar clears stale activity hit box")
  {
    auto const shell = ShellInteractionModel{};
    auto activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Info,
          .text = "Ready",
          .dismissible = true,
        },
    };
    auto activityBox = ftxui::Box{};

    renderElement(
      statusBar(StatusBarViewState{.activityStatus = &activity, .shell = &shell, .activityStatusBox = &activityBox}),
      180,
      1);
    REQUIRE(hasHitArea(activityBox));

    activity = uimodel::ActivityStatusViewState{};
    renderElement(
      statusBar(StatusBarViewState{.activityStatus = &activity, .shell = &shell, .activityStatusBox = &activityBox}),
      180,
      1);

    CHECK_FALSE(hasHitArea(activityBox));
  }

  TEST_CASE("Render - hovered status slot uses a readable interactive surface")
  {
    auto const shell = ShellInteractionModel{};
    auto const activity = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Warning,
          .text = "Partial import",
          .dismissible = true,
          .hasDetails = true,
        },
    };

    auto const rendered = renderElement(
      statusBar(StatusBarViewState{.activityStatus = &activity, .shell = &shell, .activityStatusHovered = true}),
      180,
      1);

    auto const optWarnBox = findTextCells(rendered.screen, "warn");
    REQUIRE(optWarnBox);
    auto const pixel = rendered.screen.PixelAt(optWarnBox->x_min, optWarnBox->y_min);
    checkInteractiveSurface(pixel);
  }

  TEST_CASE("Render - text input leaves bottom status bar in workspace layout")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "view albums"});

    auto const rendered = renderText(statusBar(StatusBarViewState{.terminalColumns = 100, .shell = &shell}));

    CHECK_FALSE(rendered.contains("Command"));
    CHECK_FALSE(rendered.contains(":view albums"));
    CHECK_FALSE(rendered.contains("Tab complete"));
    CHECK(rendered.contains("/ Filter"));
    CHECK(rendered.contains(": command"));
  }
} // namespace ao::tui::test
