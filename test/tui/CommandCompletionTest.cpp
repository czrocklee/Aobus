// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/CommandCompletion.h"

#include "test/MessageCatalogTestSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "tui/CommandCompletionResult.h"
#include "tui/ShellInteractionModel.h"
#include <ao/Error.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    std::optional<CommandCompletionResult> completeDraft(i18n::MessageCatalog const& catalog,
                                                         std::string_view draft,
                                                         CommandCompletionContext const& context,
                                                         std::size_t limit = kInputCompletionResultLimit)
    {
      return completeCommandDraft(catalog, draft, draft.size(), context, limit).optResult;
    }

    std::vector<std::string> insertTexts(CommandCompletionResult const& result)
    {
      auto values = std::vector<std::string>{};
      values.reserve(result.items.size());

      for (auto const& item : result.items)
      {
        values.push_back(item.completion.insertText);
      }

      return values;
    }
  } // namespace

  TEST_CASE("CommandCompletion - completes command names from shell command specs")
  {
    auto const response = completeCommandDraft(ao::test::englishMessageCatalog(), "ou", 2, {});

    CHECK(response.source == CommandCompletionSource::Command);
    CHECK(response.status.isDefinitive());
    CHECK_FALSE(response.status.aliasError());
    auto const& optResult = response.optResult;
    REQUIRE(optResult);
    CHECK(optResult->replaceBegin == 0);
    CHECK(optResult->replaceEnd == 2);
    CHECK(insertTexts(*optResult) == std::vector<std::string>{"output", "previous", "back"});
    CHECK(optResult->items[0].completion.displayText == "output device");
    CHECK(uimodel::completionDetail(ao::test::englishMessageCatalog(), optResult->items[0].completion.detail) ==
          ":output");

    // Completing an already-canonical command from within its name must not
    // duplicate the text after the caret.
    auto const interior = completeCommandDraft(ao::test::englishMessageCatalog(), "output", 2, {});
    auto const& optInterior = interior.optResult;
    REQUIRE(optInterior);
    CHECK(optInterior->replaceBegin == 0);
    CHECK(optInterior->replaceEnd == 6);
    REQUIRE_FALSE(optInterior->items.empty());
    CHECK(optInterior->items.front().completion.insertText == "output");
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, "output");
    REQUIRE(shell.tryMoveInputCursor(2));
    CHECK(shell.inputField().cursor() == 2);
    shell.updateCommandCompletion(interior);
    REQUIRE(shell.tryApplyCommandCompletion());
    CHECK(shell.inputDraft() == "output");
    CHECK(shell.inputField().cursor() == 6);
  }

  TEST_CASE("CommandCompletion - discovers sort and inserts stable ids for localized column names")
  {
    auto const catalog = ao::test::messageCatalog("de-DE");
    auto const columns = std::array{rt::TrackField::Title, rt::TrackField::Artist};
    auto const context = CommandCompletionContext{.sortableColumns = columns};

    auto const optCommand = completeDraft(catalog, "sort", context);
    REQUIRE(optCommand);
    CHECK(optCommand->items.front().completion.insertText == "sort ");

    auto const optArguments = completeDraft(catalog, "sort ", context);
    REQUIRE(optArguments);
    CHECK(insertTexts(*optArguments) == std::vector<std::string>{"title", "artist"});

    auto const optTitle = completeDraft(catalog, "sort Tite", context);
    REQUIRE(optTitle);
    CHECK(optTitle->replaceBegin == 5);
    CHECK(optTitle->replaceEnd == 9);
    CHECK(insertTexts(*optTitle) == std::vector<std::string>{"title"});
    CHECK(optTitle->items.front().completion.displayText == "Titel");
  }

  TEST_CASE("CommandCompletion - a space after the caret does not start view argument completion")
  {
    auto const response = completeCommandDraft(ao::test::englishMessageCatalog(), "view ", 4, {});
    REQUIRE(response.optResult);
    CHECK(response.optResult->replaceBegin == 0);
    CHECK(insertTexts(*response.optResult) == std::vector<std::string>{"presentation "});
  }

  TEST_CASE("CommandCompletion - completes presentation ids after view commands")
  {
    auto const optResult =
      completeDraft(ao::test::englishMessageCatalog(),
                    "view al",
                    CommandCompletionContext{.builtinPresentations = rt::builtinTrackPresentationPresets()});

    REQUIRE(optResult);
    CHECK(optResult->replaceBegin == 5);
    CHECK(optResult->replaceEnd == 7);
    CHECK(optResult->items[0].completion.insertText == "albums");
    CHECK(uimodel::completionDetail(ao::test::englishMessageCatalog(), optResult->items[0].completion.detail) ==
          "Albums");

    // The current preset id is one complete token even with the caret inside it.
    auto const interior =
      completeCommandDraft(ao::test::englishMessageCatalog(),
                           "view artists",
                           7,
                           CommandCompletionContext{.builtinPresentations = rt::builtinTrackPresentationPresets()});
    auto const& optInterior = interior.optResult;
    REQUIRE(optInterior);
    CHECK(optInterior->replaceBegin == 5);
    CHECK(optInterior->replaceEnd == 12);
    REQUIRE_FALSE(optInterior->items.empty());
    CHECK(optInterior->items.front().completion.insertText == "artists");
    auto shell = ShellInteractionModel{};
    shell.beginInput(ShellInputMode::Command, "view artists");
    REQUIRE(shell.tryMoveInputCursor(7));
    CHECK(shell.inputField().cursor() == 7);
    shell.updateCommandCompletion(interior);
    REQUIRE(shell.tryApplyCommandCompletion());
    CHECK(shell.inputDraft() == "view artists");
    CHECK(shell.inputField().cursor() == 12);
  }

  TEST_CASE("CommandCompletion - returns no filter result without a filter completion provider")
  {
    constexpr auto kDraft = std::string_view{"filter Road Trips"};
    auto const response = completeCommandDraft(ao::test::englishMessageCatalog(), kDraft, kDraft.size(), {});
    CHECK(response.source == CommandCompletionSource::Quick);
    CHECK(response.status.isDefinitive());
    CHECK_FALSE(response.status.aliasError());
    CHECK_FALSE(response.optResult);
  }

  TEST_CASE("CommandCompletion - returns no result for unmatched command and presentation prefixes")
  {
    auto const miss = completeCommandDraft(ao::test::englishMessageCatalog(), "zzz", 3, {});
    CHECK(miss.source == CommandCompletionSource::Command);
    CHECK(miss.status.isDefinitive());
    CHECK_FALSE(miss.optResult);
    CHECK_FALSE(completeDraft(ao::test::englishMessageCatalog(), "zzzzzz", CommandCompletionContext{}));
    CHECK_FALSE(completeDraft(ao::test::englishMessageCatalog(),
                              "view zzz",
                              CommandCompletionContext{.builtinPresentations = rt::builtinTrackPresentationPresets()}));
  }

  TEST_CASE("CommandCompletion - offers multi-word exact aliases from a prefix")
  {
    auto const optScan = completeDraft(ao::test::englishMessageCatalog(), "scan", CommandCompletionContext{});

    REQUIRE(optScan);
    CHECK(optScan->replaceBegin == 0);
    CHECK(optScan->replaceEnd == 4);
    CHECK(insertTexts(*optScan) == std::vector<std::string>{"scan", "scan cancel"});

    auto const optTrailingSpace = completeDraft(ao::test::englishMessageCatalog(), "scan ", CommandCompletionContext{});

    REQUIRE(optTrailingSpace);
    CHECK(optTrailingSpace->replaceBegin == 0);
    CHECK(optTrailingSpace->replaceEnd == 5);
    CHECK(insertTexts(*optTrailingSpace) == std::vector<std::string>{"scan", "scan cancel"});

    auto const optPartial = completeDraft(ao::test::englishMessageCatalog(), "scan c", CommandCompletionContext{});

    REQUIRE(optPartial);
    CHECK(insertTexts(*optPartial) == std::vector<std::string>{"scan cancel"});

    auto const optSelect = completeDraft(ao::test::englishMessageCatalog(), "select", CommandCompletionContext{});
    REQUIRE(optSelect);
    CHECK(insertTexts(*optSelect) ==
          std::vector<std::string>{"select toggle", "select visual", "select all", "select clear"});
  }

  TEST_CASE("CommandCompletion - offers every manual order alias with its movement label")
  {
    auto const optOrder = completeDraft(ao::test::englishMessageCatalog(), "order", CommandCompletionContext{});

    REQUIRE(optOrder);
    CHECK(optOrder->replaceBegin == 0);
    CHECK(optOrder->replaceEnd == 5);
    CHECK(insertTexts(*optOrder) ==
          std::vector<std::string>{"order up", "order down", "order top", "order bottom", "order reset"});
    CHECK(optOrder->items.front().completion.displayText == "Move Up");
    CHECK(uimodel::completionDetail(ao::test::englishMessageCatalog(), optOrder->items.front().completion.detail) ==
          ":order up");

    auto const optUp = completeDraft(ao::test::englishMessageCatalog(), "order up", CommandCompletionContext{});
    REQUIRE(optUp);
    CHECK(insertTexts(*optUp) == std::vector<std::string>{"order up"});
    CHECK(optUp->items.front().completion.displayText == "Move Up");

    auto const optReset = completeDraft(ao::test::englishMessageCatalog(), "order re", CommandCompletionContext{});
    REQUIRE(optReset);
    CHECK(insertTexts(*optReset) == std::vector<std::string>{"order reset"});
    CHECK(optReset->items.front().completion.displayText == "Reset Order");
  }

  TEST_CASE("CommandCompletion - offers every List authoring alias with its action label")
  {
    auto const optList = completeDraft(ao::test::englishMessageCatalog(), "list ", CommandCompletionContext{});

    REQUIRE(optList);
    CHECK(insertTexts(*optList) == std::vector<std::string>{"list new", "list edit", "list delete"});
    CHECK(uimodel::completionDetail(ao::test::englishMessageCatalog(), optList->items.front().completion.detail) ==
          ":list new");

    auto const optEdit = completeDraft(ao::test::englishMessageCatalog(), "list e", CommandCompletionContext{});
    REQUIRE(optEdit);
    CHECK(insertTexts(*optEdit) == std::vector<std::string>{"list edit"});
  }

  TEST_CASE("CommandCompletion - finds quick tags by command prefix")
  {
    auto const optResult = completeDraft(ao::test::englishMessageCatalog(), "tag", CommandCompletionContext{});
    REQUIRE(optResult);
    CHECK(insertTexts(*optResult) == std::vector<std::string>{"tags"});
  }

  TEST_CASE("CommandCompletion - limits command candidates")
  {
    auto const optResult = completeDraft(ao::test::englishMessageCatalog(), "ou", CommandCompletionContext{}, 1);

    REQUIRE(optResult);
    CHECK(insertTexts(*optResult) == std::vector<std::string>{"output"});
  }

  TEST_CASE("CommandCompletion - delegates explicit filter arguments to the shared filter completer")
  {
    auto libraryFixture = rt::test::MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(libraryFixture.library(),
                                                library::test::TrackSpec{
                                                  .title = "Expression Track",
                                                  .artist = "Aimer",
                                                  .uri = "tui-expression-completion.flac",
                                                  .duration = std::chrono::seconds{120},
                                                });
    auto const changes = rt::test::makeStateOnlyLibraryChanges(libraryFixture.library());
    auto service = rt::CompletionService{libraryFixture.library(), changes};
    auto completer = uimodel::TrackFilterCompleter{service};
    auto const context = CommandCompletionContext{
      .filterCompleter = [&completer](std::string_view text, std::size_t cursor, std::size_t limit)
      { return completer.query(text, cursor, limit); },
    };
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const field = completeCommandDraft(catalog, "filter $ar", 10, context);

    CHECK(field.source == CommandCompletionSource::Expression);
    CHECK(field.status.isDefinitive());
    CHECK_FALSE(field.status.aliasError());
    REQUIRE(field.optResult);
    CHECK(field.optResult->replaceBegin == 7);
    CHECK(field.optResult->replaceEnd == 10);
    REQUIRE(insertTexts(*field.optResult) == std::vector<std::string>{"$artist"});
    CHECK(uimodel::completionDetail(catalog, field.optResult->items.front().completion.detail) == "field");

    auto const value = completeCommandDraft(catalog, "filter $artist = Ai", 19, context);

    CHECK(value.source == CommandCompletionSource::Expression);
    CHECK(value.status.isDefinitive());
    REQUIRE(value.optResult);
    CHECK(value.optResult->replaceBegin == 17);
    CHECK(value.optResult->replaceEnd == 19);
    REQUIRE(value.optResult->items.size() == 1);
    CHECK(value.optResult->items.front().completion.displayText == "Aimer");
    CHECK(value.optResult->items.front().completion.insertText == "\"Aimer\"");
  }

  TEST_CASE("CommandCompletion - translates partial Quick rows from interior UTF-8 byte ranges")
  {
    auto const context = CommandCompletionContext{
      .filterCompleter =
        [](std::string_view text, std::size_t cursor, std::size_t limit)
      {
        CHECK(text == "夜 livex later");
        CHECK(cursor == 7);
        CHECK(limit == kInputCompletionResultLimit);
        return rt::CompletionResponse{
          .optResult =
            rt::CompletionResult{
              .replaceBegin = 4,
              .replaceEnd = 9,
              .items = {rt::CompletionItem{.displayText = "Live Set", .insertText = "\"Live Set\""}},
            },
          .status = rt::CompletionStatus::pending(),
        };
      },
    };

    auto const response = completeCommandDraft(ao::test::englishMessageCatalog(), "filter 夜 livex later", 14, context);

    CHECK(response.source == CommandCompletionSource::Quick);
    CHECK(response.status.isPending());
    CHECK_FALSE(response.status.aliasError());
    REQUIRE(response.optResult);
    CHECK(response.optResult->replaceBegin == 11);
    CHECK(response.optResult->replaceEnd == 16);
    REQUIRE(response.optResult->items.size() == 1);
    CHECK(response.optResult->items.front().completion.displayText == "Live Set");
    CHECK(response.optResult->items.front().completion.insertText == "\"Live Set\"");
  }

  TEST_CASE("CommandCompletion - direct Quick queries retain final alias failure with or without literal rows")
  {
    bool const hasLiteral = GENERATE(false, true);
    auto const query = FilterQuery{[hasLiteral](std::string_view text, std::size_t cursor, std::size_t limit)
                                   {
                                     CHECK(text == "zhou");
                                     CHECK(cursor == 4);
                                     CHECK(limit == kInputCompletionResultLimit);
                                     auto response = rt::CompletionResponse{
                                       .optResult = std::nullopt,
                                       .status = rt::CompletionStatus::aliasFailed(Error::Code::ResourceExhausted),
                                     };

                                     if (hasLiteral)
                                     {
                                       response.optResult = rt::CompletionResult{
                                         .replaceBegin = 0,
                                         .replaceEnd = 4,
                                         .items = {rt::CompletionItem{.displayText = "Zhou", .insertText = "\"Zhou\""}},
                                       };
                                     }

                                     return response;
                                   }};

    auto const response = queryFilterDraft("zhou", 4, query);

    CHECK(response.source == CommandCompletionSource::Quick);
    CHECK_FALSE(response.status.isPending());
    CHECK_FALSE(response.status.isDefinitive());
    CHECK(response.status.aliasError() == Error::Code::ResourceExhausted);

    if (hasLiteral)
    {
      REQUIRE(response.optResult);
      CHECK(response.optResult->replaceBegin == 0);
      CHECK(response.optResult->replaceEnd == 4);
      CHECK(insertTexts(*response.optResult) == std::vector<std::string>{"\"Zhou\""});
    }
    else
    {
      CHECK_FALSE(response.optResult);
    }
  }

  TEST_CASE("CommandCompletion - action search deduplicates aliases and accepts localized names")
  {
    auto const catalog = ao::test::messageCatalog("zh-Hans");
    auto const optByName = completeDraft(catalog, "设置", {});
    REQUIRE(optByName);
    REQUIRE(optByName->items.size() == 1);
    CHECK(optByName->replaceBegin == 0);
    CHECK(optByName->replaceEnd == std::string{"设置"}.size());
    CHECK(optByName->items.front().completion.displayText == "设置");
    CHECK(optByName->items.front().completion.insertText == "settings");
    auto const optByAlias = completeDraft(catalog, "device", {});
    REQUIRE(optByAlias);
    REQUIRE(optByAlias->items.size() == 1);
    CHECK(optByAlias->replaceBegin == 0);
    CHECK(optByAlias->replaceEnd == 6);
    CHECK(optByAlias->items.front().completion.insertText == "output");
    auto const optAbbreviated = completeDraft(catalog, "stgs", {});
    REQUIRE(optAbbreviated);
    REQUIRE(optAbbreviated->items.size() == 1);
    CHECK(optAbbreviated->replaceBegin == 0);
    CHECK(optAbbreviated->replaceEnd == 4);
    CHECK(optAbbreviated->items.front().completion.insertText == "settings");
  }

  TEST_CASE("CommandCompletion - custom presentation uses its id and label")
  {
    auto const custom = std::vector<rt::CustomTrackPresentationPreset>{
      {.label = "My listening view", .spec = {.presetId = rt::CustomPresetId{0xabcdef}}},
    };
    auto const optResult = completeDraft(
      ao::test::englishMessageCatalog(), "view 0000", CommandCompletionContext{.customPresentations = custom});
    REQUIRE(optResult);
    CHECK(optResult->replaceBegin == 5);
    CHECK(optResult->replaceEnd == 9);
    REQUIRE(optResult->items.size() == 1);
    CHECK(optResult->items.front().completion.displayText == "0000000000abcdef");
    CHECK(optResult->items.front().completion.insertText == "0000000000abcdef");
    CHECK(uimodel::completionDetail(ao::test::englishMessageCatalog(), optResult->items.front().completion.detail) ==
          "My listening view");
  }

  TEST_CASE("CommandCompletion - zero limit and invalid caret refuse candidates without forwarding")
  {
    std::size_t calls = 0;
    auto const context = CommandCompletionContext{
      .builtinPresentations = rt::builtinTrackPresentationPresets(),
      .filterCompleter =
        [&calls](std::string_view, std::size_t, std::size_t)
      {
        ++calls;
        return rt::CompletionResponse{};
      },
    };
    auto const& catalog = ao::test::englishMessageCatalog();
    CHECK_FALSE(completeCommandDraft(catalog, "filter A", 9, context).optResult);
    CHECK_FALSE(completeCommandDraft(catalog, "filter A", 8, context, 0).optResult);
    CHECK_FALSE(completeCommandDraft(catalog, "ou", 3, context).optResult);
    CHECK_FALSE(completeCommandDraft(catalog, "ou", 2, context, 0).optResult);
    CHECK_FALSE(completeCommandDraft(catalog, "view al", 7, context, 0).optResult);
    CHECK_FALSE(queryFilterDraft("A", 2, context.filterCompleter).optResult);
    CHECK_FALSE(queryFilterDraft("A", 1, context.filterCompleter, 0).optResult);
    CHECK(calls == 0);
  }

  TEST_CASE("CommandCompletion - a pending filter without rows retains its source and forwards the cursor and limit")
  {
    std::size_t calls = 0;
    auto const context = CommandCompletionContext{
      .filterCompleter =
        [&calls](std::string_view text, std::size_t cursor, std::size_t limit)
      {
        ++calls;
        CHECK(text == "two  words");
        CHECK(cursor == 4);
        CHECK(limit == 3);
        return rt::CompletionResponse{.optResult = std::nullopt, .status = rt::CompletionStatus::pending()};
      },
    };

    auto const response = completeCommandDraft(ao::test::englishMessageCatalog(), "filter two  words", 11, context, 3);

    CHECK(calls == 1);
    CHECK(response.source == CommandCompletionSource::Quick);
    CHECK(response.status.isPending());
    CHECK_FALSE(response.status.aliasError());
    CHECK_FALSE(response.optResult);
  }
} // namespace ao::tui::test
