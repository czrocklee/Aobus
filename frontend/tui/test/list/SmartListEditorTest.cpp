// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/list/SmartListEditor.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/WritableTagList.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/uimodel/library/list/SmartListEditing.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    /// A completion that always offers two tag insertions replacing the whole text.
    SmartListEditor::CompletionProvider tagCompletionProvider()
    {
      return [](std::string_view const text, std::size_t const) -> std::optional<rt::CompletionResult>
      {
        return rt::CompletionResult{
          .replaceBegin = 0,
          .replaceEnd = text.size(),
          .items =
            {
              rt::CompletionItem{.displayText = "#rock", .insertText = "#rock"},
              rt::CompletionItem{.displayText = "#jazz", .insertText = "#jazz"},
            },
        };
      };
    }

    SmartListEditor makeEditor(ListEditorMode const mode = ListEditorMode::New,
                               rt::ListDraft baseline = rt::ListDraft{},
                               SmartListEditor::CompletionProvider completionProvider = tagCompletionProvider())
    {
      return SmartListEditor{
        ao::test::englishMessageCatalog(), mode, std::move(baseline), std::move(completionProvider)};
    }

    /// A preview state a valid draft would produce.
    uimodel::SmartListEditorViewState validPreviewState()
    {
      auto state = uimodel::SmartListEditorViewState{};
      state.previewStatusText = "Showing all matches: 2";
      state.membershipEditingText = "Computed membership — edit tags or the expression";
      state.expressionValid = true;
      state.canSubmit = true;
      return state;
    }

    void typeText(SmartListEditor& editor, std::string_view const text)
    {
      editor.tryHandleEvent(ftxui::Event::Character(text));
    }

    /// Moves the field focus by @p steps from the first field.
    void focusField(SmartListEditor& editor, std::size_t const steps)
    {
      for (std::size_t step = 0; step < 50; ++step)
      {
        editor.tryHandleEvent(ftxui::Event::ArrowUp);
      }

      for (std::size_t step = 0; step < steps; ++step)
      {
        editor.tryHandleEvent(ftxui::Event::ArrowDown);
      }
    }
  } // namespace

  TEST_CASE("SmartListEditor - starts from its baseline without pending intent")
  {
    auto const baseline = rt::ListDraft{
      .parentId = ListId{7},
      .listId = ListId{9},
      .name = "Roadsongs",
      .description = "Live only",
      .expression = "#live",
    };
    auto editor = makeEditor(ListEditorMode::Edit, baseline);

    CHECK(editor.mode() == ListEditorMode::Edit);
    CHECK(editor.parentListId() == ListId{7});
    CHECK(editor.editListId() == ListId{9});
    CHECK_FALSE(editor.isDirty());
    CHECK(editor.takeRequest() == ListEditorRequest::None);

    auto const draft = editor.draft();
    CHECK(draft.parentId == ListId{7});
    CHECK(draft.listId == ListId{9});
    CHECK(draft.name == "Roadsongs");
    CHECK(draft.description == "Live only");
    CHECK(draft.expression == "#live");
  }

  TEST_CASE("SmartListEditor - a clean editor closes while a dirty one asks first")
  {
    auto editor = makeEditor();
    editor.applyPreview(validPreviewState(), {});

    CHECK(editor.tryHandleEvent(ftxui::Event::Escape));
    CHECK(editor.takeRequest() == ListEditorRequest::Close);
    CHECK_FALSE(editor.isConfirmingDiscard());

    auto dirty = makeEditor();
    dirty.applyPreview(validPreviewState(), {});
    focusField(dirty, 0);
    typeText(dirty, "Roadsongs");

    CHECK(dirty.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(dirty.takeRequest() == ListEditorRequest::Close);
    REQUIRE(dirty.isConfirmingDiscard());

    CHECK(dirty.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(dirty.isConfirmingDiscard());
    CHECK(dirty.isDirty());

    CHECK(dirty.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(dirty.isConfirmingDiscard());
    CHECK(dirty.isDirty());

    CHECK(dirty.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(dirty.isConfirmingDiscard());
    CHECK(dirty.tryHandleEvent(ftxui::Event::Return));
    CHECK(dirty.takeRequest() == ListEditorRequest::Close);
  }

  TEST_CASE("SmartListEditor - Ctrl-S asks the owner to judge the draft it holds")
  {
    auto editor = makeEditor();
    editor.applyPreview(validPreviewState(), {});
    focusField(editor, 0);
    typeText(editor, "Roadsongs");

    REQUIRE(editor.isDirty());
    CHECK(editor.canSubmit());

    CHECK(editor.tryHandleEvent(ftxui::Event::CtrlS));
    CHECK(editor.takeRequest() == ListEditorRequest::Submit);

    // A rejected preview may describe text from before the last keystroke,
    // so the editor still asks; its owner recomputes and decides, and the
    // stale verdict only dims the Save chip.
    auto invalid = uimodel::SmartListEditorViewState{};
    invalid.expressionValid = false;
    invalid.errorVisible = true;
    invalid.errorText = "Invalid filter: unbalanced (";
    editor.applyPreview(std::move(invalid), {});
    CHECK_FALSE(editor.canSubmit());
    CHECK(editor.tryHandleEvent(ftxui::Event::CtrlS));
    CHECK(editor.takeRequest() == ListEditorRequest::Submit);
  }

  TEST_CASE("SmartListEditor - an empty name is not admissible even with a valid expression")
  {
    auto editor = makeEditor(ListEditorMode::Edit, rt::ListDraft{.listId = ListId{4}, .name = "Named"});
    editor.applyPreview(validPreviewState(), {});
    focusField(editor, 0);

    for (std::size_t step = 0; step < 32; ++step)
    {
      editor.tryHandleEvent(ftxui::Event::Backspace);
    }

    // Clearing the name is an edit like any other, and the owner's gate is
    // what refuses the nameless draft Ctrl-S hands it.
    CHECK(editor.takeRequest() == ListEditorRequest::PreviewChanged);
    CHECK_FALSE(editor.canSubmit());
    CHECK(editor.tryHandleEvent(ftxui::Event::CtrlS));
    CHECK(editor.takeRequest() == ListEditorRequest::Submit);
  }

  TEST_CASE("SmartListEditor - edits report the preview change they caused")
  {
    auto editor = makeEditor();
    editor.applyPreview(validPreviewState(), {});

    focusField(editor, 0);
    typeText(editor, "N");
    CHECK(editor.takeRequest() == ListEditorRequest::PreviewChanged);

    focusField(editor, 1);
    typeText(editor, "D");
    CHECK(editor.takeRequest() == ListEditorRequest::PreviewChanged);

    focusField(editor, 2);
    editor.tryHandleEvent(ftxui::Event::Backspace);
    CHECK(editor.takeRequest() == ListEditorRequest::None);

    focusField(editor, 2);
    typeText(editor, "#");
    CHECK(editor.takeRequest() == ListEditorRequest::PreviewChanged);
  }

  TEST_CASE("SmartListEditor - arrows move fields and Return walks the form")
  {
    auto editor = makeEditor();
    editor.applyPreview(validPreviewState(), {});

    editor.tryHandleEvent(ftxui::Event::ArrowDown);
    editor.tryHandleEvent(ftxui::Event::ArrowDown);
    typeText(editor, "#live");
    auto const draft = editor.draft();
    CHECK(draft.expression == "#live");
    CHECK(draft.name.empty());

    CHECK(editor.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(editor.hasCompletion());
    CHECK(editor.tryHandleEvent(ftxui::Event::Return));
    CHECK(editor.tryHandleEvent(ftxui::Event::ArrowLeft));
    CHECK(editor.takeRequest() == ListEditorRequest::PreviousParent);
    CHECK(editor.tryHandleEvent(ftxui::Event::Return));
    typeText(editor, "N");
    CHECK(editor.draft().name == "N");
  }

  TEST_CASE("SmartListEditor - only a completable expression advertises Ctrl-N")
  {
    auto editor = makeEditor();
    auto const showsShortcut = [](SmartListEditor const& form)
    { return renderElement(form.renderModal(80, 24), 80, 24).text.contains("Ctrl-N"); };

    CHECK_FALSE(showsShortcut(editor));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::ArrowDown));
    CHECK_FALSE(showsShortcut(editor));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::ArrowDown));
    CHECK(showsShortcut(editor));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::ArrowDown));
    CHECK_FALSE(showsShortcut(editor));

    auto withoutProvider = makeEditor(ListEditorMode::New, {}, {});
    focusField(withoutProvider, 2);
    CHECK_FALSE(showsShortcut(withoutProvider));
  }

  TEST_CASE("SmartListEditor - expression completion accepts candidates only for the expression")
  {
    auto editor = makeEditor();
    editor.applyPreview(validPreviewState(), {});

    focusField(editor, 0);
    typeText(editor, "Road");
    CHECK(editor.tryHandleEvent(ftxui::Event::CtrlN));
    CHECK_FALSE(editor.hasCompletion());

    focusField(editor, 2);
    typeText(editor, "#");
    CHECK(editor.tryHandleEvent(ftxui::Event::CtrlN));
    REQUIRE(editor.hasCompletion());

    CHECK(editor.tryHandleEvent(ftxui::Event::ArrowDown));
    CHECK(editor.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(editor.hasCompletion());
    CHECK(editor.draft().expression == "#jazz");
    CHECK(editor.takeRequest() == ListEditorRequest::PreviewChanged);

    typeText(editor, " more");
    CHECK(editor.tryHandleEvent(ftxui::Event::CtrlN));
    REQUIRE(editor.hasCompletion());
    CHECK(editor.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(editor.hasCompletion());
    CHECK(editor.isDirty());
  }

  TEST_CASE("SmartListEditor - a submitting editor consumes every event")
  {
    auto editor = makeEditor();
    editor.applyPreview(validPreviewState(), {});
    focusField(editor, 0);
    typeText(editor, "Roadsongs");
    editor.setStatus(ListEditorStatus::Submitting);

    CHECK(editor.status() == ListEditorStatus::Submitting);
    CHECK(editor.tryHandleEvent(ftxui::Event::Escape));
    CHECK(editor.tryHandleEvent(ftxui::Event::CtrlS));
    CHECK(editor.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(editor.status() == ListEditorStatus::Submitting);
    CHECK(editor.takeRequest() == ListEditorRequest::None);
    CHECK(editor.isDirty());

    editor.setStatus(ListEditorStatus::Ready, "Library is busy");
    CHECK(editor.status() == ListEditorStatus::Ready);
    CHECK(editor.diagnostic() == "Library is busy");
    CHECK(editor.canSubmit());
  }

  TEST_CASE("SmartListEditor - renders its fields, preview, and membership rows")
  {
    auto editor = makeEditor(ListEditorMode::Edit, rt::ListDraft{.listId = ListId{4}, .name = "Roadsongs"});
    auto state = validPreviewState();
    state.membershipEditingText = "Direct membership editing via #live";
    editor.applyPreview(state, {"First - Artist (Album)", "Second - Other"});

    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, "Edit List"));
    CHECK(findTextCells(rendered.screen, "Name"));
    CHECK(findTextCells(rendered.screen, "Description"));
    CHECK(findTextCells(rendered.screen, "Expression"));
    auto const& catalog = ao::test::englishMessageCatalog();
    CHECK(findTextCells(rendered.screen, i18n::requiredText(catalog, i18n::SharedMessageId::ListBasedOn)));
    CHECK(findTextCells(rendered.screen, i18n::requiredText(catalog, i18n::SharedMessageId::LibraryAllTracks)));
    CHECK(findTextCells(rendered.screen, "Roadsongs"));
    CHECK(findTextCells(rendered.screen, "Showing all matches: 2"));
    CHECK(findTextCells(rendered.screen, "First - Artist (Album)"));
    CHECK(findTextCells(rendered.screen, "Second - Other"));
    CHECK(findTextCells(rendered.screen, "Direct membership editing via #live"));
    CHECK(findTextCells(rendered.screen, "close · Ctrl-S Save"));
    CHECK_FALSE(findTextCells(rendered.screen, "Inherited"));
    CHECK_FALSE(findTextCells(rendered.screen, "Effective"));
  }

  TEST_CASE("SmartListEditor - labels follow the widest maintained locale without truncation")
  {
    auto const cases = std::array<std::pair<std::string_view, std::string_view>, 3>{
      std::pair{std::string_view{"en"}, std::string_view{"Expression"}},
      std::pair{std::string_view{"fr"}, std::string_view{"Expression de filtre"}},
      std::pair{std::string_view{"es"}, std::string_view{"Expresión de filtro"}},
    };

    for (auto const& [locale, expected] : cases)
    {
      auto const catalog = ao::test::messageCatalog(locale);
      auto const editor = SmartListEditor{catalog, ListEditorMode::New, rt::ListDraft{}, tagCompletionProvider()};
      auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
      CHECK(findTextCells(rendered.screen, expected));
    }
  }

  TEST_CASE("SmartListEditor - a Playlist suggests the name until the membership tag is edited")
  {
    auto editor = makeEditor(ListEditorMode::NewPlaylist);
    CHECK_FALSE(editor.isDirty());
    typeText(editor, "Road Trip");
    CHECK(editor.draft().expression == R"(#"Road Trip")");
    focusField(editor, 2);
    REQUIRE(editor.tryHandleEvent(ftxui::Event::Home));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::CtrlN));
    CHECK_FALSE(editor.hasCompletion());
    focusField(editor, 0);
    typeText(editor, "s");
    CHECK(editor.draft().expression == R"(#"Road Trips")");

    focusField(editor, 2);
    REQUIRE(editor.tryHandleEvent(ftxui::Event::CtrlU));
    auto const tag = std::string{R"(#夜 or #"A\B")"};
    typeText(editor, tag);
    CHECK_FALSE(editor.hasCompletion());
    focusField(editor, 0);
    typeText(editor, " 2026");
    auto const draft = editor.draft();
    CHECK(draft.name == "Road Trips 2026");
    auto const optTag = rt::writableTagForListExpression(draft.expression);
    REQUIRE(optTag);
    CHECK(*optTag == tag);

    focusField(editor, 2);
    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, "New Playlist"));
    CHECK(findTextCells(rendered.screen, "Membership Tag"));
    CHECK(findTextCells(rendered.screen, tag));
    CHECK_FALSE(rendered.text.contains("Ctrl-N"));
  }

  TEST_CASE("SmartListEditor - a missing Playlist tag keeps the full Spanish prompt at 80 columns")
  {
    auto editor = SmartListEditor{ao::test::messageCatalog("es"), ListEditorMode::NewPlaylist, {}};
    typeText(editor, "Viaje");
    focusField(editor, 2);
    REQUIRE(editor.tryHandleEvent(ftxui::Event::CtrlU));
    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    INFO(rendered.text);
    CHECK(rendered.text.contains("Etiqueta visible para pertenencia"));
    auto const prompt = rendered.text.find("Elige una etiqueta visible");
    REQUIRE(prompt != std::string::npos);
    CHECK(rendered.text.find("reproducción", prompt) != std::string::npos);
  }

  TEST_CASE("SmartListEditor - an unnamed saved parent retains its identity and a readable label")
  {
    auto editor = makeEditor(ListEditorMode::New, rt::ListDraft{.parentId = ListId{7}});
    editor.applyPreview(validPreviewState(), {});
    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, "[7] <Unnamed List>"));
  }

  TEST_CASE("SmartListEditor - a multiline parent keeps the label and arrow hit areas on one row")
  {
    auto editor = makeEditor(ListEditorMode::New, rt::ListDraft{.parentId = ListId{7}});
    editor.applyPreview(validPreviewState(), {}, {.name = "1970\nJazz", .expression = {}});

    for (auto const* arrow : {"←", "→"})
    {
      auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
      CHECK(findTextCells(rendered.screen, "← [7] 1970 Jazz →"));
      auto const optArrow = findTextCells(rendered.screen, arrow);
      REQUIRE(optArrow);
      auto const below = ftxui::Event::Mouse("",
                                             ftxui::Mouse{
                                               .button = ftxui::Mouse::Left,
                                               .motion = ftxui::Mouse::Pressed,
                                               .x = optArrow->x_min,
                                               .y = optArrow->y_min + 1,
                                             });
      REQUIRE(editor.tryHandleEvent(below));
      CHECK(editor.takeRequest() == ListEditorRequest::None);
    }
  }

  TEST_CASE("SmartListEditor - a filtered parent shows inherited and effective expressions")
  {
    auto baseline =
      rt::ListDraft{.parentId = ListId{7}, .listId = ListId{4}, .name = "Roadsongs", .expression = "#live"};
    auto editor = makeEditor(ListEditorMode::Edit, std::move(baseline));
    editor.applyPreview(validPreviewState(), {}, {.name = "Tours", .expression = "#tour"});

    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, "Inherited"));
    CHECK(findTextCells(rendered.screen, "#tour"));
    CHECK(findTextCells(rendered.screen, "Effective"));
    CHECK(findTextCells(rendered.screen, "(#tour) and (#live)"));

    auto const optNameLabel = findTextCells(rendered.screen, "Name");
    auto const optInheritedLabel = findTextCells(rendered.screen, "Inherited");
    auto const optNameValue = findTextCells(rendered.screen, "Roadsongs");
    auto const optInheritedValue = findTextCells(rendered.screen, "#tour");
    REQUIRE(optNameLabel);
    REQUIRE(optInheritedLabel);
    REQUIRE(optNameValue);
    REQUIRE(optInheritedValue);
    CHECK(optInheritedLabel->x_min == optNameLabel->x_min);
    CHECK(optInheritedValue->x_min == optNameValue->x_min);

    focusField(editor, 2);
    typeText(editor, " and #bootleg");
    auto const edited = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(findTextCells(edited.screen, "(#tour) and (#live and #bootleg)"));
  }

  TEST_CASE("SmartListEditor - renders the bounded preview its view state describes")
  {
    auto editor = makeEditor();
    auto state = uimodel::SmartListEditorViewState{};
    state.matchCount = 12;
    state.previewStatusText = "Preview: 3 of 12 matches";
    state.expressionValid = true;
    state.canSubmit = true;
    editor.applyPreview(state, {"Only", "Two", "Three"});

    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, state.previewStatusText));
    CHECK(findTextCells(rendered.screen, "Only"));

    auto invalid = uimodel::SmartListEditorViewState{};
    invalid.expressionValid = false;
    invalid.errorVisible = true;
    invalid.errorText = "Invalid filter";
    editor.applyPreview(std::move(invalid), {});
    auto const errorRendered = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(findTextCells(errorRendered.screen, "Invalid filter"));
    CHECK_FALSE(findTextCells(errorRendered.screen, "Only"));
  }

  TEST_CASE("SmartListEditor - mouse input focuses fields and closes through the header control")
  {
    auto editor = makeEditor();
    editor.applyPreview(validPreviewState(), {});

    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    auto const optExpressionBox = findTextCells(rendered.screen, "Expression");
    REQUIRE(optExpressionBox);

    auto const click = ftxui::Event::Mouse("",
                                           ftxui::Mouse{
                                             .button = ftxui::Mouse::Left,
                                             .motion = ftxui::Mouse::Pressed,
                                             .x = optExpressionBox->x_min,
                                             .y = optExpressionBox->y_min,
                                           });

    // A press no render has armed is consumed without acting on stale geometry.
    editor.tryHandleEvent(ftxui::Event::ArrowDown);
    REQUIRE(editor.tryHandleEvent(click));
    CHECK(editor.draft().expression.empty());

    [[maybe_unused]] auto const armed = renderElement(editor.renderModal(80, 24), 80, 24);
    REQUIRE(editor.tryHandleEvent(click));

    typeText(editor, "#live");
    CHECK(editor.draft().expression == "#live");
    CHECK(editor.draft().name.empty());

    // The header control follows the Escape protocol: it dismisses the active
    // completion first and only then asks a dirty editor to discard.
    CHECK(editor.hasCompletion());
    auto const dirtyRendered = renderElement(editor.renderModal(80, 24), 80, 24);
    auto const optCloseBox = findTextCells(dirtyRendered.screen, "×");
    REQUIRE(optCloseBox);
    auto const closeClick = ftxui::Event::Mouse("",
                                                ftxui::Mouse{
                                                  .button = ftxui::Mouse::Left,
                                                  .motion = ftxui::Mouse::Pressed,
                                                  .x = optCloseBox->x_min,
                                                  .y = optCloseBox->y_min,
                                                });
    REQUIRE(editor.tryHandleEvent(closeClick));
    CHECK_FALSE(editor.hasCompletion());
    CHECK_FALSE(editor.isConfirmingDiscard());

    [[maybe_unused]] auto const confirming = renderElement(editor.renderModal(80, 24), 80, 24);
    REQUIRE(editor.tryHandleEvent(closeClick));
    CHECK(editor.isConfirmingDiscard());
  }

  TEST_CASE("SmartListEditor - the painted parent arrows act on the parent even from a text field")
  {
    auto editor = makeEditor();
    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    auto const optArrow = findTextCells(rendered.screen, "→");
    REQUIRE(optArrow);
    auto const click = ftxui::Event::Mouse("",
                                           ftxui::Mouse{
                                             .button = ftxui::Mouse::Left,
                                             .motion = ftxui::Mouse::Pressed,
                                             .x = optArrow->x_min,
                                             .y = optArrow->y_min,
                                           });
    CHECK(editor.tryHandleEvent(click));
    CHECK(editor.takeRequest() == ListEditorRequest::NextParent);
    CHECK(editor.tryHandleEvent(click));
    CHECK(editor.takeRequest() == ListEditorRequest::None);
    CHECK(editor.tryHandleEvent(ftxui::Event::ArrowLeft));
    CHECK(editor.takeRequest() == ListEditorRequest::PreviousParent);
  }

  TEST_CASE("SmartListEditor - the completion popup opens under the value column")
  {
    auto editor = makeEditor(ListEditorMode::Edit, rt::ListDraft{.listId = ListId{4}, .name = "Roadsongs"});
    editor.applyPreview(validPreviewState(), {});
    focusField(editor, 2);
    typeText(editor, "#");
    REQUIRE(editor.hasCompletion());

    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    auto const optValue = findTextCells(rendered.screen, "Roadsongs");
    auto const optCandidate = findTextCells(rendered.screen, "#rock");
    REQUIRE(optValue);
    REQUIRE(optCandidate);

    // The popup border sits under the first value cell; its padding and the
    // selection marker then precede the candidate text.
    constexpr int kBorderPaddingAndMarkerColumns = 4;
    CHECK(optCandidate->x_min == optValue->x_min + kBorderPaddingAndMarkerColumns);
  }

  TEST_CASE("SmartListEditor - a sole candidate that spells its token closes the popup")
  {
    auto const lastTokenProvider = [](std::string_view const text,
                                      std::size_t const) -> std::optional<rt::CompletionResult>
    {
      auto const tokenBegin = text.rfind(' ') == std::string_view::npos ? 0 : text.rfind(' ') + 1;

      if (!std::string_view{"#rock"}.starts_with(text.substr(tokenBegin)))
      {
        return std::nullopt;
      }

      return rt::CompletionResult{
        .replaceBegin = tokenBegin,
        .replaceEnd = text.size(),
        .items = {rt::CompletionItem{.displayText = "#rock", .insertText = "#rock"}},
      };
    };
    auto editor = makeEditor(ListEditorMode::New, rt::ListDraft{}, lastTokenProvider);
    focusField(editor, 2);

    typeText(editor, "#live and #ro");
    CHECK(editor.hasCompletion());

    typeText(editor, "ck");
    CHECK_FALSE(editor.hasCompletion());
    CHECK(editor.draft().expression == "#live and #rock");
  }

  TEST_CASE("SmartListEditor - an empty expression shows how completion starts")
  {
    auto editor = makeEditor();
    auto const empty = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(findTextCells(empty.screen, "type $, @, #, or %"));

    focusField(editor, 2);
    typeText(editor, "#live");
    auto const typed = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK_FALSE(findTextCells(typed.screen, "type $, @, #, or %"));
  }

  TEST_CASE("SmartListEditor - a visible selection alone cannot authorize a hidden Membership Tag")
  {
    auto editor = makeEditor(ListEditorMode::NewPlaylist);
    editor.setPlaylistSelection("4 tracks");
    typeText(editor, "Live");
    editor.applyPreview(validPreviewState(), {});
    REQUIRE(editor.takeRequest() == ListEditorRequest::PreviewChanged);
    REQUIRE(editor.canSubmit());
    REQUIRE(renderElement(editor.renderModal(80, 24), 80, 24).text.contains("Membership Tag"));
    auto const shortFrame = renderElement(editor.renderModal(23, 8), 23, 8);
    INFO(shortFrame.text);
    REQUIRE(shortFrame.text.contains("4 tracks"));
    REQUIRE(shortFrame.text.contains("Name"));
    REQUIRE_FALSE(shortFrame.text.contains("Membership Tag"));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::CtrlS));
    CHECK(editor.takeRequest() == ListEditorRequest::None);
    REQUIRE(editor.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::ArrowDown));
    auto const narrow = renderElement(editor.renderModal(22, 24), 22, 24);
    REQUIRE(narrow.text.contains("Membership Tag"));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::CtrlS));
    CHECK(editor.takeRequest() == ListEditorRequest::None);
    REQUIRE(renderElement(editor.renderModal(80, 24), 80, 24).text.contains("Membership Tag"));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::CtrlS));
    CHECK(editor.takeRequest() == ListEditorRequest::Submit);
  }

  TEST_CASE("SmartListEditor - create and add counts only visible tracks and wraps Playlist guidance")
  {
    auto editor = makeEditor(ListEditorMode::NewPlaylist);
    editor.setPlaylistSelection("2 selected tracks");
    typeText(editor, "Live");
    auto const state = uimodel::makeSmartListEditorViewState(
      ao::test::englishMessageCatalog(),
      {.name = "Live", .localExpression = "#Live", .hasPreviewSource = true, .matchCount = 10, .optSampleCount = 10});
    auto tracks = std::vector<std::string>{};

    for (std::int32_t index = 1; index <= 10; ++index)
    {
      tracks.push_back(std::format("Song {:02d}", index));
    }

    editor.applyPreview(state, tracks);
    auto const standard = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(standard.text.contains("Preview: 8 of 10 matches"));
    CHECK(standard.text.contains("Song 08"));
    CHECK_FALSE(standard.text.contains("Song 09"));

    auto const narrow = renderElement(editor.renderModal(50, 24), 50, 24);
    INFO(narrow.text);
    CHECK(narrow.text.contains("Preview: 7 of 10 matches"));
    CHECK(narrow.text.contains("Song 07"));
    CHECK_FALSE(narrow.text.contains("Song 08"));
    CHECK(narrow.text.contains("Tracks in the parent List"));
    CHECK(narrow.text.contains("included automatically."));

    editor.selectParent(ListId{7});
    editor.applyPreview(state, std::move(tracks), {.name = "Tours", .expression = "#tour"});
    auto const inherited = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(inherited.text.contains("Preview: 6 of 10 matches"));
    CHECK(inherited.text.contains("Song 06"));
    CHECK_FALSE(inherited.text.contains("Song 07"));

    auto const roomy = renderElement(editor.renderModal(100, 40), 100, 40);
    CHECK(roomy.text.contains("Showing all matches: 10"));
    CHECK(roomy.text.contains("Song 10"));
  }

  TEST_CASE("SmartListEditor - long direct membership guidance leaves room for the sample and source errors")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const expression = rt::serializeTagExpression(std::string(2048, 'a'));
    auto editor = makeEditor(ListEditorMode::Edit, {.listId = ListId{4}, .name = "Tour", .expression = expression});
    auto state = uimodel::makeSmartListEditorViewState(
      catalog,
      {.name = "Tour", .localExpression = expression, .hasPreviewSource = true, .matchCount = 1, .optSampleCount = 1});
    REQUIRE(state.hasDirectMembershipEditing);
    editor.applyPreview(std::move(state), {"Song on tour"});
    auto const preview = renderElement(editor.renderModal(80, 24), 80, 24);
    INFO(preview.text);
    CHECK(preview.text.contains("Showing all matches: 1"));
    CHECK(preview.text.contains("Song on tour"));
    CHECK(preview.text.contains("Direct membership editing via #aaa"));
    CHECK(preview.text.contains("aaa…"));
    CHECK(preview.text.contains("Ctrl-S Save"));

    editor.applyPreview(uimodel::makeSmartListEditorViewState(
                          catalog, {.name = "Tour", .localExpression = expression, .errorMessage = "Missing parent"}),
                        {});
    auto const unavailable = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(unavailable.text.contains("Preview unavailable: Missing parent"));
  }

  TEST_CASE("SmartListEditor - a short terminal shortens the sample, never the rows below it")
  {
    auto editor =
      makeEditor(ListEditorMode::Edit,
                 rt::ListDraft{.parentId = ListId{7}, .listId = ListId{4}, .name = "Roadsongs", .expression = "#live"});
    auto state = validPreviewState();
    state.localExpression = "#live";
    state.matchCount = 40;
    state.previewStatusText = "Preview: 10 of 40 matches";
    auto tracks = std::vector<std::string>{};

    for (std::int32_t index = 0; index < 10; ++index)
    {
      tracks.push_back(std::format("Track {:02d}", index));
    }

    editor.applyPreview(state, std::move(tracks), {.name = "Tours", .expression = "#tour"});

    // Fields, inherited rows, status, ten samples, and the guidance line do
    // not fit 80x24 together, so the sample ends early in an ellipsis while
    // the guidance line and the footer stay visible.
    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(findTextCells(rendered.screen, "Preview: 7 of 40 matches"));
    CHECK(findTextCells(rendered.screen, "Track 00"));
    CHECK_FALSE(findTextCells(rendered.screen, "Track 09"));
    CHECK(findTextCells(rendered.screen, "\u2026"));
    CHECK(findTextCells(rendered.screen, "Computed membership"));
    CHECK(findTextCells(rendered.screen, "Ctrl-S Save"));

    auto const roomy = renderElement(editor.renderModal(100, 40), 100, 40);
    CHECK(findTextCells(roomy.screen, state.previewStatusText));
    CHECK(findTextCells(roomy.screen, "Track 09"));
    CHECK_FALSE(findTextCells(roomy.screen, "\u2026"));
  }

  TEST_CASE("SmartListEditor - long single-row values say they were shortened")
  {
    auto const longParent = std::string{"#tour and "} + std::string(120, 'x');
    auto editor =
      makeEditor(ListEditorMode::Edit,
                 rt::ListDraft{.parentId = ListId{7}, .listId = ListId{4}, .name = "Roadsongs", .expression = "#live"});
    editor.applyPreview(validPreviewState(),
                        {std::string{"A very long track label "} + std::string(120, 'y')},
                        {.name = "Tours", .expression = longParent});

    // The inherited and effective expressions and the sampled track each keep
    // one row, and each ends in an ellipsis inside the modal's border rather
    // than running under it.
    auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
    auto const ellipsisRows = std::ranges::count_if(std::views::split(std::string_view{rendered.text}, '\n'),
                                                    [](auto const row)
                                                    {
                                                      auto const line = std::string_view{row.begin(), row.end()};
                                                      return line.contains("xxx\u2026") || line.contains("yyy\u2026");
                                                    });
    CHECK(ellipsisRows == 3);
  }
} // namespace ao::tui::test
