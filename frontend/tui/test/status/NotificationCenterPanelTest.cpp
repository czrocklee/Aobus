// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/status/NotificationCenterPanel.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/common/AnchoredOverlay.h"
#include "tui/input/HitRegions.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/StatusBar.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/NotificationState.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/screen.hpp>

#include <cstdint>
#include <format>
#include <limits>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

namespace ao::tui::test
{
  namespace
  {
    std::string notificationHints(i18n::MessageCatalog const& catalog, std::string_view const target)
    {
      return i18n::requiredFormat(catalog,
                                  i18n::TuiMessageId::ShellNotificationFooter,
                                  {{"target", target}, {"hideKey", "x"}, {"closeKey", "Esc"}});
    }

    void checkNotificationHints(std::string_view const rendered, std::string_view const footer)
    {
      for (auto const hint : std::views::split(footer, std::string_view{"  "}))
      {
        CHECK(rendered.contains(std::string_view{hint}));
      }
    }
  } // namespace

  TEST_CASE("Render - notification hints keep each shortcut with its action and show close once")
  {
    auto shell = ShellInteractionModel{};
    shell.openOverlay(Overlay::Notifications);
    auto const& keymapPlan = defaultKeymapPlan();

    for (auto const& locale : i18n::availableCatalogLocales())
    {
      auto const textCatalog = ao::test::messageCatalog(locale.tag);
      auto const closeHint = notificationHints(textCatalog, "none");

      for (auto const hasActivity : {false, true})
      {
        auto activity = uimodel::ActivityStatusViewState{};

        if (hasActivity)
        {
          activity.compact = uimodel::ActivityCompactState{
            .kind = uimodel::ActivityStatusKind::Warning,
            .text = "Partial import",
            .dismissible = true,
          };
        }

        auto const footer = hasActivity ? notificationHints(textCatalog, "compact") : closeHint;

        for (std::int32_t const columns : {30, 48, 51, 100})
        {
          auto panel = NotificationCenterPanel{};
          auto const panelColumns =
            notificationCenterPanelColumns(textCatalog, activity, columns - kAnchoredOverlayHaloColumns);
          auto const rendered = renderElement(
            ftxui::vbox({
              panel.render(textCatalog, activity, panelColumns),
              statusBar(textCatalog,
                        StatusBarViewState{.activityStatus = &activity, .terminalColumns = columns, .shell = &shell},
                        keymapPlan),
            }),
            columns,
            20);
          CAPTURE(locale.tag, columns, hasActivity);
          INFO(rendered.text);

          checkNotificationHints(rendered.text, footer);

          if (columns == 100)
          {
            CHECK(rendered.text.contains(footer));
          }

          CHECK(rendered.text.find(closeHint) == rendered.text.rfind(closeHint));
          CHECK(rendered.text.contains("Partial import") == hasActivity);
        }
      }
    }
  }

  TEST_CASE("Render - narrow notification panels keep their body height when the highlighted detail scrolls away")
  {
    auto state = uimodel::ActivityStatusViewState{};
    state.detail.items = {
      {.id = rt::NotificationId{2}, .message = "Target", .dismissible = true},
      {.id = rt::NotificationId{1}, .message = "First\nSecond\nThird\nFourth\nFifth\nSixth\nLast"},
    };

    for (auto const& locale : i18n::availableCatalogLocales())
    {
      CAPTURE(locale.tag);
      auto const catalog = ao::test::messageCatalog(locale.tag);
      auto panel = NotificationCenterPanel{};
      auto const render = [&] { return renderElement(panel.render(catalog, state, 30), 30, 9); };
      auto const focused = render();
      INFO(focused.text);
      auto const optRow = findTextCells(focused.screen, "Target");
      REQUIRE(optRow);
      checkInteractiveSurface(focused.screen.PixelAt(optRow->x_min, optRow->y_min));
      auto const bodyRows = boxRows(panel.viewport());
      checkNotificationHints(focused.text, notificationHints(catalog, "detail"));

      panel.scroll(1);
      auto const scrolled = render();
      INFO(scrolled.text);
      CHECK_FALSE(scrolled.text.contains("Target"));
      CHECK_FALSE(scrolled.text.contains("x "));
      checkNotificationHints(scrolled.text, notificationHints(catalog, "offscreen"));
      CHECK(boxRows(panel.viewport()) == bodyRows);
    }
  }

  TEST_CASE("Render - notification focus skips pinned rows and updates the hide hint")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const state = uimodel::ActivityStatusViewState{
      .compact =
        uimodel::ActivityCompactState{
          .kind = uimodel::ActivityStatusKind::Error,
          .text = "Scan failed: " + std::string(60, 'a'),
          .dismissible = true,
          .hasDetails = true,
        },
      .detail =
        uimodel::ActivityDetailState{
          .items =
            {
              uimodel::ActivityDetailItem{.id = rt::NotificationId{8}, .message = "Scan in progress"},
              uimodel::ActivityDetailItem{
                .id = rt::NotificationId{9},
                .severity = rt::NotificationSeverity::Error,
                .message = "Permission denied",
                .dismissible = true,
              },
            },
        },
    };
    auto panel = NotificationCenterPanel{};
    auto const compact = renderElement(panel.render(textCatalog, state, 64), 64, 12);
    CHECK(compact.text.contains("Notifications"));
    CHECK(compact.text.contains("error Scan failed"));
    CHECK(compact.text.contains(" …"));
    CHECK(compact.text.contains("Scan in progress"));
    auto const compactHints = notificationHints(textCatalog, "compact");
    auto const detailHints = notificationHints(textCatalog, "detail");
    CHECK(compact.text.contains(compactHints));
    CHECK_FALSE(compact.text.contains(detailHints));
    auto const optCompact = findTextCells(compact.screen, "Scan failed");
    REQUIRE(optCompact);
    checkInteractiveSurface(compact.screen.PixelAt(optCompact->x_min, optCompact->y_min));

    panel.moveFocus(1);
    auto const detail = renderElement(panel.render(textCatalog, state, 64), 64, 12);
    CHECK(detail.text.contains(detailHints));
    CHECK_FALSE(detail.text.contains(compactHints));
    auto const optDetail = findTextCells(detail.screen, "Permission denied");
    REQUIRE(optDetail);
    checkInteractiveSurface(detail.screen.PixelAt(optDetail->x_min, optDetail->y_min));
    checkDefaultSurface(compact.screen.PixelAt(optDetail->x_min, optDetail->y_min));
    REQUIRE(detail.text.contains("error Permission denied"));
    CHECK(textColumn(detail.text, "error Permission denied") == textColumn(detail.text, "info Scan in progress"));

    panel.moveFocus(-1);
    CHECK(renderText(panel.render(textCatalog, state, 64), 64).contains(compactHints));
  }

  TEST_CASE("Render - notification center wraps a long message beside its row chrome")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const message = std::string{i18n::requiredText(textCatalog, i18n::TuiMessageId::ConfigNewerSettings)};
    auto const state = uimodel::ActivityStatusViewState{
      .detail =
        uimodel::ActivityDetailState{
          .items =
            {
              uimodel::ActivityDetailItem{
                .id = rt::NotificationId{3},
                .severity = rt::NotificationSeverity::Warning,
                .message = message,
                .dismissible = true,
              },
            },
        },
    };
    auto panel = NotificationCenterPanel{};
    auto const columns = GENERATE(std::int32_t{80}, std::int32_t{40});
    auto const panelColumns = notificationCenterPanelColumns(textCatalog, state, columns);
    auto const rendered = renderElement(panel.render(textCatalog, state, panelColumns), columns, 24);

    INFO(rendered.text);

    for (auto const word : std::views::split(std::string_view{message}, ' '))
    {
      CHECK(rendered.text.contains(std::string_view{word.begin(), word.end()}));
    }

    auto const startLine = lineIndexContaining(rendered.text, "Settings");
    REQUIRE(startLine >= 0);
    CHECK(startLine < lineIndexContaining(rendered.text, "them."));
  }

  TEST_CASE("Render - anchored notification popover keeps its body readable within the terminal")
  {
    auto panel = NotificationCenterPanel{};
    auto state = uimodel::ActivityStatusViewState{};
    auto regions = HitRegions{};
    auto const render = [&](std::int32_t columns, std::int32_t rows)
    {
      regions.activityStatusBox = {.x_min = 0, .x_max = columns - 1, .y_min = rows - 1, .y_max = rows - 1};
      auto overlayPtr =
        panel.renderPopover(ao::test::englishMessageCatalog(), state, regions, {.columns = columns, .rows = rows});
      return renderElement(std::move(overlayPtr), columns, rows);
    };

    SECTION("the summary takes one line and End reaches the final scan diagnostic")
    {
      auto const message =
        std::string{"Scan finished\na.cue: No matching audio\nb.cue: No matching audio\nc.cue: No matching audio"};
      state.compact = {
        .kind = uimodel::ActivityStatusKind::Warning,
        .text = message,
        .dismissible = true,
        .hasDetails = true,
      };
      state.detail.items = {
        {
          .id = rt::NotificationId{1},
          .severity = rt::NotificationSeverity::Warning,
          .message = message,
          .dismissible = true,
        },
      };
      auto const initial = render(70, 18);
      INFO(initial.text);
      REQUIRE(initial.text.contains("warn Scan finished"));
      CHECK(initial.text.contains("c.cue: No matching audio"));

      state.detail.items.insert(
        state.detail.items.begin(), {.id = rt::NotificationId{2}, .message = "One\nTwo\nThree\nFour"});
      REQUIRE_FALSE(render(70, 18).text.contains("c.cue:"));
      panel.scroll(std::numeric_limits<std::int32_t>::max());
      auto const last = render(70, 18);
      INFO(last.text);
      REQUIRE(last.text.contains("b.cue: No matching audio"));
      CHECK(lineIndexContaining(last.text, "c.cue: No matching audio") ==
            lineIndexContaining(last.text, "b.cue: No matching audio") + 1);
    }

    SECTION("library progress has one complete rail and single-line labels")
    {
      state.compact = {
        .kind = uimodel::ActivityStatusKind::Processing,
        .text = "Importing: Library",
        .optProgressFraction = 0.5,
      };
      state.detail.optLibraryTask =
        uimodel::ActivityTaskDetail{.message = "Importing: Library", .progressFraction = 0.5};
      auto const progress = render(100, 18);
      INFO(progress.text);
      CHECK(progress.text.contains("work Importing: Library"));
      CHECK(progress.text.contains("[=====-----]"));
      CHECK(progress.text.find('[') == progress.text.rfind('['));

      state.detail.optLibraryTask->message = "Importing: My\nLibrary";
      auto const multiline = render(100, 18);
      INFO(multiline.text);
      CHECK(multiline.text.contains("Importing: My Library"));
      CHECK(multiline.text.contains("[=====-----]"));
    }

    SECTION("a short terminal keeps the close hint and scrollable body")
    {
      state.detail.items = {
        {.id = rt::NotificationId{2}, .message = "First", .dismissible = true},
        {.id = rt::NotificationId{1}, .message = "Two\nThree\nFour\nLast"},
      };
      auto const initial = render(20, 8);
      INFO(initial.text);
      CHECK(initial.text.contains("First"));
      CHECK(initial.text.contains("Esc close"));
      panel.scroll(std::numeric_limits<std::int32_t>::max());
      auto const last = render(20, 8);
      INFO(last.text);
      CHECK(last.text.contains("Last"));
      CHECK(last.text.contains("Esc close"));
      CHECK_FALSE(last.text.contains("x hide"));
    }
  }

  TEST_CASE("Render - notification focus replacement respects pending navigation and manual scrolling")
  {
    auto state = uimodel::ActivityStatusViewState{};
    state.detail.items = {
      {.id = rt::NotificationId{4}, .message = "First", .dismissible = true},
      {.id = rt::NotificationId{3}, .message = "One\nTwo\nThree\nFour\nFive\nSix"},
      {.id = rt::NotificationId{2}, .message = "Pending", .dismissible = true},
      {.id = rt::NotificationId{1}, .message = "Next", .dismissible = true},
    };
    auto panel = NotificationCenterPanel{};
    auto const render = [&]
    { return renderElement(panel.render(ao::test::englishMessageCatalog(), state, 64), 64, 8); };
    REQUIRE_FALSE(render().text.contains("Pending"));
    panel.moveFocus(1);
    state.detail.items[2].dismissible = false;

    SECTION("a pending reveal follows the surviving neighbor")
    {
      auto const replaced = render();
      auto const optNext = findTextCells(replaced.screen, "Next");
      REQUIRE(optNext);
      checkInteractiveSurface(replaced.screen.PixelAt(optNext->x_min, optNext->y_min));
    }

    SECTION("explicit scrolling cancels the pending reveal")
    {
      panel.scroll(1);
      auto const scrolled = render();
      CHECK(scrolled.text.contains("One"));
      CHECK_FALSE(scrolled.text.contains("Next"));
      CHECK_FALSE(scrolled.text.contains("x hide"));
    }
  }

  TEST_CASE("Render - notification center scrolls wrapped lines and reveals the last focused row above the footer")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const message = "Start " + std::string(270, 'a') + " Middle " + std::string(270, 'b') + " End";
    auto const state = uimodel::ActivityStatusViewState{
      .detail =
        {
          .items =
            {
              {.id = rt::NotificationId{1}, .message = message, .dismissible = true},
              {.id = rt::NotificationId{2}, .message = "Last notification", .dismissible = true},
            },
        },
    };
    auto panel = NotificationCenterPanel{};
    auto const render = [&] { return renderElement(panel.render(textCatalog, state, 64), 64, 8); };
    auto const initial = render();
    REQUIRE(initial.text.contains("Start"));
    REQUIRE_FALSE(initial.text.contains("Middle"));
    REQUIRE_FALSE(initial.text.contains("Last notification"));
    CHECK(initial.text.contains("Esc close"));

    panel.scroll(4);
    auto const scrolled = render();
    CHECK_FALSE(scrolled.text.contains("Start"));
    CHECK(scrolled.text.contains("Middle"));
    CHECK_FALSE(scrolled.text.contains("End"));
    CHECK(scrolled.text.contains("Esc close"));

    panel.moveFocus(1);
    auto const last = render();
    auto const optLast = findTextCells(last.screen, "Last notification");
    REQUIRE(optLast);
    checkInteractiveSurface(last.screen.PixelAt(optLast->x_min, optLast->y_min));
    CHECK(last.text.contains("x hide row"));
    CHECK(lineIndexContaining(last.text, "Esc close") > optLast->y_min);
  }

  TEST_CASE("Render - notification focus follows surviving neighbors across multiple removals")
  {
    auto state = uimodel::ActivityStatusViewState{};
    auto& items = state.detail.items;

    for (std::uint64_t id = 8; id > 0; --id)
    {
      items.push_back({.id = rt::NotificationId{id}, .message = std::format("Notice {}", id), .dismissible = true});
    }

    auto panel = NotificationCenterPanel{};
    auto const checkFocus = [&](std::string_view message)
    {
      auto const rendered = renderElement(panel.render(ao::test::englishMessageCatalog(), state, 64), 64, 12);
      auto const optRow = findTextCells(rendered.screen, message);
      REQUIRE(optRow);
      checkInteractiveSurface(rendered.screen.PixelAt(optRow->x_min, optRow->y_min));
    };
    checkFocus("Notice 8");
    panel.moveFocus(1);
    checkFocus("Notice 7");
    items.erase(items.begin() + 1, items.begin() + 4);
    checkFocus("Notice 4");
    items.erase(items.begin() + 1, items.end());
    checkFocus("Notice 8");
  }

  TEST_CASE("Render - notification focus defaults to the first clearable replacement with or without an empty frame")
  {
    auto const emptyFrame = GENERATE(false, true);
    CAPTURE(emptyFrame);
    auto panel = NotificationCenterPanel{};
    auto state = uimodel::ActivityStatusViewState{};
    auto const render = [&]
    { return renderElement(panel.render(ao::test::englishMessageCatalog(), state, 64), 64, 12); };
    state.detail.items = {{.id = rt::NotificationId{1}, .message = "Original", .dismissible = true}};
    REQUIRE(render().text.contains("x hide row"));

    if (emptyFrame)
    {
      state.detail.items.clear();
      REQUIRE_FALSE(render().text.contains("x hide"));
    }

    state.detail.items = {
      {.id = rt::NotificationId{4}, .message = "Pinned"},
      {.id = rt::NotificationId{3}, .message = "Replacement", .dismissible = true},
      {.id = rt::NotificationId{2}, .message = "Other", .dismissible = true},
    };

    for (std::int32_t frame = 0; frame < 2; ++frame)
    {
      CAPTURE(frame);
      auto const rendered = render();
      auto const optRow = findTextCells(rendered.screen, "Replacement");
      REQUIRE(optRow);
      checkInteractiveSurface(rendered.screen.PixelAt(optRow->x_min, optRow->y_min));
      CHECK(rendered.text.contains("x hide row"));
    }
  }

  TEST_CASE("Render - scrolling past the last target keeps a pinned message anchored across insertions")
  {
    auto state = uimodel::ActivityStatusViewState{};
    state.detail.items = {
      {.id = rt::NotificationId{2}, .message = "Dismissible", .dismissible = true},
      {.id = rt::NotificationId{1}, .message = "First\nSecond\nThird\nFourth\nFifth\nSixth\nLast"},
    };
    auto panel = NotificationCenterPanel{};
    auto const render = [&]
    { return renderElement(panel.render(ao::test::englishMessageCatalog(), state, 64), 64, 8); };
    REQUIRE(render().text.contains("Dismissible"));
    panel.moveFocus(1);
    auto const first = render();
    CHECK_FALSE(first.text.contains("Dismissible"));
    CHECK(first.text.contains("j/k"));
    CHECK_FALSE(first.text.contains("x hide"));
    panel.moveFocus(1);
    auto const second = render();
    REQUIRE_FALSE(second.text.contains("First"));
    REQUIRE(second.text.contains("Second"));
    state.detail.items.insert(
      state.detail.items.begin(), {.id = rt::NotificationId{3}, .message = "Inserted", .dismissible = true});
    CHECK(render().text == second.text);
    panel.moveFocus(-1);
    CHECK(render().text.contains("Inserted"));
  }

  TEST_CASE("Render - notification center width includes complete row chrome")
  {
    auto const& textCatalog = ao::test::englishMessageCatalog();

    SECTION("library task progress rail")
    {
      auto const message = std::string(64, 't');
      auto const state = uimodel::ActivityStatusViewState{
        .detail =
          uimodel::ActivityDetailState{
            .optLibraryTask = uimodel::ActivityTaskDetail{.message = message, .progressFraction = 0.5},
          },
      };
      CHECK(notificationCenterPanelColumns(textCatalog, state, 0) == 81);
    }

    SECTION("dismissible notification severity and affordance")
    {
      auto const message = std::string(64, 'n');
      auto const state = uimodel::ActivityStatusViewState{
        .detail =
          uimodel::ActivityDetailState{
            .items =
              {
                uimodel::ActivityDetailItem{
                  .severity = rt::NotificationSeverity::Error,
                  .message = message,
                  .dismissible = true,
                },
              },
          },
      };
      CHECK(notificationCenterPanelColumns(textCatalog, state, 0) == 76);
    }
  }
} // namespace ao::tui::test
