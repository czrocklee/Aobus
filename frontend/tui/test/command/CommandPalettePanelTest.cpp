// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/CommandPalettePanel.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/command/CommandCompletion.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/input/Keymap.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/shell/ShellText.h"
#include "tui/status/StatusBar.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace ao::tui::test
{
  namespace
  {
    ftxui::Element commandPalettePanel(ShellInteractionModel const& shell, std::int32_t const columns = 0)
    {
      return ao::tui::commandPalettePanel(ao::test::englishMessageCatalog(), shell, defaultKeymapPlan(), columns);
    }

    ftxui::Element quickFilterCompletionPanel(ShellInteractionModel const& shell,
                                              std::int32_t const columns = 0,
                                              std::string_view const filterError = {})
    {
      return ao::tui::quickFilterCompletionPanel(ao::test::englishMessageCatalog(),
                                                 shell,
                                                 defaultKeymapPlan(),
                                                 {.canSubmit = true, .filterError = filterError},
                                                 columns);
    }
  } // namespace

  TEST_CASE("Render - command palette keeps ratio-sized dimensions stable across completion content")
  {
    auto const wideColumns = commandPalettePanelColumns(180);
    CHECK(commandPalettePanelColumns(0) == 72);
    CHECK(wideColumns == 72);
    CHECK(commandPalettePanelColumns(100) == 56);
    CHECK(commandPalettePanelColumns(40) == 40);
    CHECK(commandPalettePanelRows(0) == 18);
    CHECK(commandPalettePanelRows(30) == 12);
    CHECK(commandPalettePanelRows(50) == 18);
    CHECK(commandPalettePanelRows(80) == 20);
    CHECK(commandPalettePanelRows(8) == 8);

    auto emptyBox = ftxui::Box{};
    auto const emptyShell = ShellInteractionModel{};
    std::ignore = renderBesideWorkspace(commandPalettePanel(emptyShell, wideColumns), emptyBox, 180);

    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "a"});
    auto result = CommandCompletionResult{.replaceEnd = 1};
    result.items.push_back({
      .completion =
        {
          .displayText = "a very long completion label that should not resize the panel",
          .insertText = "a very long completion label that should not resize the panel",
          .detail =
            rt::CompletionDetail::makeResolvedText("a long detail that should also stay inside the fixed ratio frame"),
        },
    });
    shell.updateCommandCompletion({.optResult = std::move(result)});

    auto populatedBox = ftxui::Box{};
    auto const rendered = renderBesideWorkspace(commandPalettePanel(shell, wideColumns), populatedBox, 180);

    CHECK(boxColumns(emptyBox) == wideColumns);
    CHECK(boxColumns(populatedBox) == wideColumns);
    CHECK(rendered.text.contains("a very long completion label"));
  }

  TEST_CASE("Render - command palette keeps selected completion visible in constrained height")
  {
    auto shell = ShellInteractionModel{};
    auto result = CommandCompletionResult{.replaceEnd = 1};

    for (std::int32_t index = 0; index < 8; ++index)
    {
      auto const value = std::format("Option {}", index);
      result.items.push_back({
        .completion =
          {
            .displayText = value,
            .insertText = value,
            .detail = rt::CompletionDetail::makeResolvedText("item"),
          },
      });
    }

    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "o"});
    shell.updateCommandCompletion({.optResult = std::move(result)});

    for (std::int32_t index = 0; index < 7; ++index)
    {
      REQUIRE(shell.tryMoveCommandCompletion(1));
    }

    auto const rendered =
      renderElement(commandPalettePanel(shell, 48) | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, 12), 48, 12);

    CHECK(rendered.text.contains("Option 7"));
    CHECK(rendered.text.contains("Tab complete"));
  }

  TEST_CASE("Render - Quick Filter moves input to the status bar and keeps completions in its popup")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::QuickFilter);
    REQUIRE(shell.tryEditInput(ftxui::Event::Character("A")));
    auto result = CommandCompletionResult{.replaceEnd = 1};
    result.items.push_back({
      .completion =
        {
          .displayText = "Aimer",
          .insertText = "Aimer",
          .detail = rt::CompletionDetail::makeResolvedText("artist"),
        },
    });
    shell.updateCommandCompletion({.optResult = std::move(result), .source = CommandCompletionSource::Quick});

    auto const status = renderText(statusBar(StatusBarViewState{.shell = &shell}));
    auto const popup = renderText(quickFilterCompletionPanel(shell));

    CHECK(status.contains("/ A "));
    CHECK_FALSE(status.contains("/ Filter"));
    CHECK_FALSE(status.contains(": command"));
    CHECK(popup.contains("Quick Filter"));
    CHECK(popup.contains("Aimer"));
    CHECK(popup.contains("Enter accept"));
    CHECK(popup.contains("Esc keep typed"));
  }

  TEST_CASE("Render - an incomplete empty Quick result never claims a definitive miss")
  {
    auto shell = ShellInteractionModel{};
    auto response = CommandCompletionResponse{.source = CommandCompletionSource::Quick};

    SECTION("Pending preparation")
    {
      response.status = rt::CompletionStatus::pending();
    }

    SECTION("Alias preparation failed")
    {
      response.status = rt::CompletionStatus::aliasFailed(Error::Code::InitFailed);
    }

    shell.beginInput(ShellInputMode::QuickFilter);
    REQUIRE(shell.tryEditInput(ftxui::Event::Character("zhou")));
    shell.updateCommandCompletion(response);
    auto const popup = renderText(quickFilterCompletionPanel(shell));
    CHECK_FALSE(popup.contains("No suggestions"));
    CHECK(popup.contains("Enter apply text"));

    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "filter zhou"});
    shell.updateCommandCompletion(response);
    auto const palette = renderText(commandPalettePanel(shell));
    CHECK_FALSE(palette.contains("No matches"));
    CHECK(palette.contains(":filter zhou"));
  }

  TEST_CASE("Render - Quick Filter popup shows the current expression error")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::QuickFilter);
    REQUIRE(shell.tryEditInput(ftxui::Event::Character("$artist =")));

    auto const rendered = renderText(quickFilterCompletionPanel(shell, 56, "Filter error: expected value"));

    CHECK(rendered.contains(
      i18n::requiredText(ao::test::englishMessageCatalog(), i18n::SharedMessageId::ShellQuickFilterExpressionTitle)));
    CHECK(rendered.contains("Filter error: expected value"));
    CHECK(rendered.contains("Esc keep text"));
  }

  TEST_CASE("Render - Quick Filter announces clearing only when the edited text has no terms")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const cleared = i18n::requiredFormat(
      catalog, i18n::TuiMessageId::QuickFilterClearedFooter, {{"acceptKey", "Enter"}, {"keepKey", "Esc"}});
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::QuickFilter);
    auto const* const draft = GENERATE("   ", "''", "\"\"", " '' \"\" ");
    CAPTURE(draft);
    REQUIRE(shell.tryEditInput(ftxui::Event::Character(draft)));
    CHECK(renderText(quickFilterCompletionPanel(shell)).contains(cleared));
    REQUIRE(shell.tryEditInput(ftxui::Event::Character("Bach")));
    CHECK_FALSE(renderText(quickFilterCompletionPanel(shell)).contains(cleared));
  }

  TEST_CASE("Render - Quick Filter popup height follows results and leaves the status row visible")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::QuickFilter, ShellInputDraft{.text = "a"});
    auto result = CommandCompletionResult{
      .replaceEnd = 1,
      .items =
        {
          {.completion = {.displayText = "Aimer", .insertText = "Aimer"}},
          {.completion = {.displayText = "Adele", .insertText = "Adele"}},
        },
    };
    shell.updateCommandCompletion({.optResult = std::move(result), .source = CommandCompletionSource::Quick});

    auto const error = QuickFilterPanelState{.canSubmit = true, .filterError = "Filter error: expected value"};
    CHECK(quickFilterPanelRows(shell, {.canSubmit = true}, 24) == 7);
    CHECK(quickFilterPanelRows(shell, error, 24) == 9);
    CHECK(quickFilterPanelRows(shell, error, 5) == 4);

    shell.clearCommandCompletion();
    auto const stale = QuickFilterPanelState{.canSubmit = false};
    CHECK(quickFilterPanelRows(shell, stale, 24) == 5);
    CHECK(quickFilterPanelRows(shell, stale, 5) == 4);
  }

  TEST_CASE("Render - command palette shows no matches only for a final empty response")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "view albums"});
    shell.updateCommandCompletion({});
    auto const rendered = renderText(commandPalettePanel(shell));
    CHECK(rendered.contains(":view albums"));
    CHECK(rendered.contains("No matches"));
    CHECK(rendered.contains("Enter run"));

    shell.clearCommandCompletion();
    CHECK_FALSE(renderText(commandPalettePanel(shell)).contains("No matches"));
  }

  TEST_CASE("Render - command palette keeps empty input separate from suggestions")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command);
    shell.updateCommandCompletion(
      completeCommandDraft(ao::test::englishMessageCatalog(), shell.inputDraft(), shell.inputField().cursor(), {}, 1));

    auto const rendered = renderText(commandPalettePanel(shell));

    auto const inputLine = lineIndexContaining(rendered, "> : ");
    REQUIRE(inputLine >= 0);
    CHECK(lineIndexContaining(rendered, "quick filter") > inputLine);
    CHECK(rendered.contains("Tab complete"));
  }

  TEST_CASE("Render - minimum width command palette shortens the description before the command")
  {
    auto const columns = commandPalettePanelColumns(80);
    REQUIRE(columns == 56);
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "list "});
    shell.updateCommandCompletion(
      completeCommandDraft(ao::test::englishMessageCatalog(), shell.inputDraft(), shell.inputField().cursor(), {}));

    auto const rendered = renderElement(commandPalettePanel(shell, columns), columns, commandPalettePanelRows(24));
    auto const label = rendered.text.find("Create List");
    auto const command = rendered.text.find(":list from-filter");
    REQUIRE(label != std::string::npos);
    REQUIRE(command != std::string::npos);
    CHECK(rendered.text.find("…", label) < command);
    CHECK(rendered.text.find('\n', label) > command);
  }

  TEST_CASE("Render - command palette shows the rebound shortcut on the canonical presentation row")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.shell.togglePresentationChooser", {"F7"}}});
    auto const keymapPlan = KeymapPlan{model};
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "preset"});
    shell.updateCommandCompletion(completeCommandDraft(catalog, shell.inputDraft(), shell.inputField().cursor(), {}));
    auto const& optCompletion = shell.commandCompletion();
    REQUIRE(optCompletion);
    REQUIRE(optCompletion->items.size() == 1);
    CHECK(optCompletion->items.front().completion.insertText == "presentation ");

    auto const rendered = renderElement(commandPalettePanel(catalog, shell, keymapPlan, 72), 72, 9);
    auto const optRow = findTextCells(rendered.screen, "track view");
    auto const optShortcut = findTextCells(rendered.screen, "F7");
    REQUIRE(optRow);
    REQUIRE(optShortcut);
    CHECK(optRow->y_min == optShortcut->y_min);
    CHECK(optRow->x_max < optShortcut->x_min);
    CHECK_FALSE(rendered.text.contains(":presentation"));
  }

  TEST_CASE("Render - command palette shows the Go to path for an alias without a direct shortcut")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.navigation.openGoTo", {"Z"}}});
    auto shell = ShellInteractionModel{};
    auto const [alias, path] = GENERATE(Catch::Generators::table<std::string, std::string>({
      {"artist", "z a"},
      {"album", "z b"},
      {"composer", "z c"},
      {"work", "z w"},
      {"focused artist", "z A"},
      {"focused album", "z B"},
      {"focused composer", "z C"},
      {"focused work", "z W"},
    }));
    CAPTURE(alias);
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = alias});
    shell.updateCommandCompletion(completeCommandDraft(catalog, shell.inputDraft(), shell.inputField().cursor(), {}));
    REQUIRE(shell.commandCompletion());
    auto const& first = shell.commandCompletion()->items.front().completion;
    REQUIRE(first.insertText == alias);

    auto const rendered = renderText(commandPalettePanel(catalog, shell, KeymapPlan{model}, 72), 72);
    REQUIRE(rendered.contains(path));
    CHECK(lineIndexContaining(rendered, first.displayText) == lineIndexContaining(rendered, path));
  }

  TEST_CASE("Render - narrow command palette distinguishes Go to targets without a prefix binding")
  {
    auto const columns = GENERATE(37, 40);
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.navigation.openGoTo", {}}});
    auto const render = [&](i18n::MessageCatalog const& catalog, std::string draft)
    {
      auto shell = ShellInteractionModel{};
      shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = std::move(draft)});
      shell.updateCommandCompletion(completeCommandDraft(catalog, shell.inputDraft(), shell.inputField().cursor(), {}));
      return renderText(commandPalettePanel(catalog, shell, KeymapPlan{model}, columns), columns);
    };

    SECTION("Focused actions name each field in menu order")
    {
      auto const* locale = GENERATE("en", "de");
      auto const catalog = ao::test::messageCatalog(locale);
      auto const rendered = render(catalog, "focused");
      INFO(rendered);
      using enum i18n::SharedMessageId;
      std::int32_t previous = -1;

      for (auto const field : {TrackFieldArtist, TrackFieldAlbum, TrackFieldComposer, TrackFieldWork})
      {
        auto const row = lineIndexContaining(rendered, i18n::requiredText(catalog, field));
        REQUIRE(row > previous);
        previous = row;
      }
    }

    SECTION("A mixed search distinguishes the playing and focused composer")
    {
      auto const rendered = render(ao::test::messageCatalog("zh-Hans"), "composer");
      INFO(rendered);
      CHECK(rendered.contains("播放  作曲家"));
      CHECK(rendered.contains("曲目  作曲家"));
    }
  }

  TEST_CASE("Render - command palette keeps fallback details on the selected non-command row")
  {
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command);
    auto result = CommandCompletionResult{};
    result.items.push_back({
      .completion =
        {
          .displayText = "Aimer",
          .insertText = "Aimer",
          .detail = rt::CompletionDetail::makeResolvedText("artist"),
        },
    });
    shell.updateCommandCompletion({.optResult = std::move(result)});

    auto const rendered = renderElement(commandPalettePanel(shell, 48), 48, 9);

    CHECK(rendered.text.contains("Command Palette"));
    CHECK(rendered.text.contains("Aimer"));
    CHECK(rendered.text.contains("artist"));
    auto const optSelected = findTextCells(rendered.screen, "Aimer");
    REQUIRE(optSelected);
    CHECK_FALSE(rendered.screen.PixelAt(optSelected->x_min, optSelected->y_min).inverted);
    checkInteractiveSurface(rendered.screen.PixelAt(optSelected->x_min, optSelected->y_min));
    checkDefaultSurface(rendered.screen.PixelAt(1, optSelected->y_min));
    checkInteractiveSurface(rendered.screen.PixelAt(2, optSelected->y_min));
    checkInteractiveSurface(rendered.screen.PixelAt(45, optSelected->y_min));
    checkDefaultSurface(rendered.screen.PixelAt(46, optSelected->y_min));
  }

  TEST_CASE("Render - command palette does not infer metadata for non-command items")
  {
    auto const catalog = ao::test::messageCatalog("de-AT");
    auto const label = chromeText(catalog, i18n::TuiMessageId::ShellDetailChooseList);
    auto const category = chromeText(catalog, i18n::TuiMessageId::ShellCategoryLibrary);
    auto const genericDetail = std::string{"filter value"};
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.shell.toggleListChooser", {"F2"}}});
    auto const keymapPlan = KeymapPlan{model};
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, ShellInputDraft{.text = "lists"});

    shell.updateCommandCompletion(
      completeCommandDraft(catalog, shell.inputDraft(), shell.inputField().cursor(), {}, 1));
    auto const& optCompletion = shell.commandCompletion();
    REQUIRE(optCompletion);
    REQUIRE(optCompletion->items.size() == 1);
    REQUIRE(optCompletion->items.front().completion.insertText == "lists");
    REQUIRE(optCompletion->items.front().completion.displayText == label);
    auto const replaceBegin = optCompletion->replaceBegin;
    auto const replaceEnd = optCompletion->replaceEnd;

    auto const command = renderElement(commandPalettePanel(catalog, shell, keymapPlan, 72), 72, 9);
    auto const optCommandLabel = findTextCells(command.screen, label);
    auto const optCategory = findTextCells(command.screen, category);
    auto const optShortcut = findTextCells(command.screen, "F2");
    REQUIRE(optCommandLabel);
    REQUIRE(optCategory);
    REQUIRE(optShortcut);
    CHECK(optCategory->y_min == optCommandLabel->y_min);
    CHECK(optShortcut->y_min == optCommandLabel->y_min);

    auto result = CommandCompletionResult{.replaceBegin = replaceBegin, .replaceEnd = replaceEnd};
    result.items.push_back({
      .completion =
        {
          .displayText = label,
          .insertText = "lists",
          .detail = rt::CompletionDetail::makeResolvedText(genericDetail),
        },
    });
    shell.updateCommandCompletion({.optResult = std::move(result)});

    auto const generic = renderElement(commandPalettePanel(catalog, shell, keymapPlan, 72), 72, 9);
    auto const optGenericLabel = findTextCells(generic.screen, label);
    auto const optDetail = findTextCells(generic.screen, genericDetail);
    REQUIRE(optGenericLabel);
    REQUIRE(optDetail);
    CHECK(optDetail->y_min == optGenericLabel->y_min);
    CHECK(optGenericLabel->x_max < optDetail->x_min);
    CHECK_FALSE(generic.text.contains(category));
    CHECK_FALSE(generic.text.contains("F2"));
  }
} // namespace ao::tui::test
