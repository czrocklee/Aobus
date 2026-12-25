// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/test/support/TrackPropertiesEditorTestSupport.h"
#include "tui/track/edit/TrackPropertiesEditor.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/library/RecordingDate.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace ao::tui::test
{
  TEST_CASE("TrackPropertiesEditor - grants Apply intent only for an accepted edit")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959},
    });

    SECTION("Walking the whole form changes nothing")
    {
      for (std::int32_t step = 0; step < 40; ++step)
      {
        editor.tryHandleEvent(ftxui::Event::ArrowDown);
      }

      for (std::int32_t step = 0; step < 10; ++step)
      {
        editor.tryHandleEvent(ftxui::Event::ArrowUp);
        editor.tryHandleEvent(ftxui::Event::ArrowLeft);
        editor.tryHandleEvent(ftxui::Event::ArrowRight);
      }

      CHECK_FALSE(editor.isDirty());
      CHECK(frame(editor).contains("Album"));
    }

    SECTION("Typing into a field includes it")
    {
      focusRow(editor, "Album");
      typeText(editor, "!");

      CHECK(editor.isDirty());
      CHECK(frame(editor).contains("* Album"));
    }

    SECTION("A rejected paste is not an edit")
    {
      focusRow(editor, "Album");
      editor.tryHandleEvent(ftxui::Event::Character("\n"));

      CHECK_FALSE(editor.isDirty());
      CHECK_FALSE(frame(editor).contains("* Album"));
    }

    SECTION("Backspace with nothing behind the cursor is not an edit")
    {
      focusRow(editor, "Title");
      editor.tryHandleEvent(ftxui::Event::Backspace);

      // Title is mixed, so its input starts empty and Backspace has no text to
      // remove. Treating that as an edit would arm a clear the user never asked
      // for.
      CHECK_FALSE(editor.isDirty());
    }
  }

  TEST_CASE("TrackPropertiesEditor - Ctrl-D on a mixed field arms an explicit clear")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959},
    });

    focusRow(editor, "Title");
    editor.tryHandleEvent(clearEvent());

    auto const text = frame(editor);

    CHECK(editor.isDirty());
    CHECK(text.contains("* Title"));
    // The count is the whole point: an unlabelled empty row would read as a
    // reveal control rather than as a clear applied to every target.
    CHECK(text.contains("Clear for all 2 tracks"));

    SECTION("Typing replaces the clear rather than appending to a marker")
    {
      typeText(editor, "New");

      auto const typed = frame(editor);
      CHECK(typed.contains("New"));
      CHECK_FALSE(typed.contains("Clear for all 2 tracks"));
    }

    SECTION("Erasing a replacement does not reactivate the clear")
    {
      typeText(editor, "x");
      editor.tryHandleEvent(ftxui::Event::Backspace);

      CHECK_FALSE(editor.isDirty());
      CHECK_FALSE(editor.canApply());
      CHECK_FALSE(editor.buildPatch().metadata.optTitle);
      CHECK(frame(editor).contains("<Multiple Values>"));
    }

    SECTION("Restoring returns the row to the aggregate baseline")
    {
      typeText(editor, "New");
      editor.tryHandleEvent(restoreEvent());

      auto const reset = frame(editor);
      CHECK_FALSE(editor.isDirty());
      CHECK_FALSE(reset.contains("* Title"));
      CHECK_FALSE(reset.contains("New"));
      CHECK(reset.contains("<Multiple Values>"));
    }
  }

  TEST_CASE("TrackPropertiesEditor - Ctrl-D on a blank single-track title submits an empty title")
  {
    auto editor = makeEditor({TrackFixture{.title = "", .album = "Album"}});
    focusRow(editor, "Title");
    editor.tryHandleEvent(clearEvent());

    REQUIRE(editor.canApply());
    CHECK(editor.buildPatch().metadata.optTitle == "");

    SECTION("Applying submits the clear without a text change")
    {
      editor.tryHandleEvent(applyEvent());
      CHECK(editor.takeRequest() == TrackEditorRequest::Apply);
    }

    SECTION("Typing and backspacing withdraws the clear instead of reaffirming it")
    {
      typeText(editor, "X");
      REQUIRE(editor.buildPatch().metadata.optTitle == "X");
      editor.tryHandleEvent(ftxui::Event::Backspace);
      CHECK_FALSE(editor.buildPatch().metadata.optTitle);
      editor.tryHandleEvent(applyEvent());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
    }
  }

  TEST_CASE("TrackPropertiesEditor - Ctrl-D on a common field clears it, and Ctrl-G restores it")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959},
    });

    focusRow(editor, "Album");
    editor.tryHandleEvent(clearEvent());

    auto const text = frame(editor);

    CHECK(editor.isDirty());
    CHECK(text.contains("* Album"));
    CHECK(text.contains("Clear for all 2 tracks"));

    editor.tryHandleEvent(restoreEvent());
    auto const restored = frame(editor);
    CHECK_FALSE(editor.isDirty());
    CHECK_FALSE(restored.contains("* Album"));
    CHECK(restored.contains("Kind of Blue"));
  }

  TEST_CASE("TrackPropertiesEditor - the batch clear chip names and clears only the focused scalar")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue"},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue"},
    });
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const clearChip = [&](std::string_view const field)
    {
      return "Ctrl-D " + i18n::requiredFormat(textCatalog,
                                              i18n::SharedMessageId::TrackClearFieldForTracks,
                                              {{"field", field}, {"count", 2}});
    };

    focusRow(editor, "Title");
    CHECK(frame(editor).contains(clearChip("Title")));

    focusRow(editor, "Album");
    auto const rendered = renderEditor(editor);
    REQUIRE(rendered.text.contains(clearChip("Album")));
    auto const optChip = findTextCells(rendered.screen, "Ctrl-D");
    REQUIRE(optChip);
    CHECK_FALSE(rendered.text.contains(clearChip("Title")));

    editor.tryHandleEvent(ftxui::Event::Mouse("",
                                              ftxui::Mouse{
                                                .button = ftxui::Mouse::Left,
                                                .motion = ftxui::Mouse::Pressed,
                                                .x = optChip->x_min,
                                                .y = optChip->y_min,
                                              }));
    CHECK(editor.buildPatch().metadata.optAlbum == "");
    CHECK_FALSE(editor.buildPatch().metadata.optTitle);

    focusRow(editor, "Conductor");
    CHECK_FALSE(frame(editor).contains("Ctrl-D"));
  }

  TEST_CASE("TrackPropertiesEditor - reports an included number it cannot parse")
  {
    auto editor = makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}});

    focusRow(editor, "Year");
    editor.tryHandleEvent(ftxui::Event::End);
    editor.tryHandleEvent(ftxui::Event::Backspace);
    typeText(editor, "0x");

    auto const hint = i18n::requiredText(ao::test::englishMessageCatalog(), i18n::SharedMessageId::TrackNumberInvalid);
    CHECK(editor.isDirty());
    CHECK(frame(editor).contains(hint));

    SECTION("Removing the bad character clears the error and keeps the intent")
    {
      editor.tryHandleEvent(ftxui::Event::Backspace);

      CHECK(editor.isDirty());
      CHECK_FALSE(frame(editor).contains(hint));
    }
  }

  TEST_CASE("TrackPropertiesEditor - offers Apply only for a valid included draft")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959},
    });

    SECTION("An untouched draft has nothing to write")
    {
      CHECK_FALSE(editor.canApply());

      editor.tryHandleEvent(applyEvent());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
    }

    SECTION("An edited field can be applied")
    {
      focusRow(editor, "Album");
      typeText(editor, " 2");

      REQUIRE(editor.canApply());
      CHECK(editor.patchSummary() == TrackEditorPatchSummary{.fieldCount = 1, .clearCount = 0});

      editor.tryHandleEvent(applyEvent());
      CHECK(editor.takeRequest() == TrackEditorRequest::Apply);
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
    }

    SECTION("An invalid number blocks the whole draft")
    {
      focusRow(editor, "Year");
      editor.tryHandleEvent(ftxui::Event::End);
      typeText(editor, "x");

      REQUIRE(editor.isDirty());
      CHECK_FALSE(editor.canApply());

      editor.tryHandleEvent(applyEvent());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
    }

    SECTION("An explicit clear counts as a pending clear")
    {
      focusRow(editor, "Title");
      editor.tryHandleEvent(clearEvent());

      CHECK(editor.patchSummary() == TrackEditorPatchSummary{.fieldCount = 1, .clearCount = 1});
      CHECK(frame(editor).contains("1 clear"));
    }
  }

  TEST_CASE("TrackPropertiesEditor - builds a patch from edited fields only")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1961},
    });

    SECTION("An untouched draft writes nothing")
    {
      auto const patch = editor.buildPatch();

      CHECK_FALSE(patch.metadata.optTitle);
      CHECK_FALSE(patch.metadata.optAlbum);
      CHECK_FALSE(patch.metadata.optYear);
    }

    SECTION("A replaced common field is written and its neighbours are left alone")
    {
      focusRow(editor, "Album");
      editor.tryHandleEvent(ftxui::Event::End);
      typeText(editor, " (Legacy)");

      auto const patch = editor.buildPatch();

      REQUIRE(patch.metadata.optAlbum);
      CHECK(*patch.metadata.optAlbum == "Kind of Blue (Legacy)");
      CHECK_FALSE(patch.metadata.optTitle);
      CHECK_FALSE(patch.metadata.optYear);
    }

    SECTION("Typing the mixed marker is a literal replacement, even while another field is invalid")
    {
      focusRow(editor, "Title");
      typeText(editor, "<Multiple Values>");
      REQUIRE(editor.buildPatch().metadata.optTitle == "<Multiple Values>");

      focusRow(editor, "Year");
      typeText(editor, "065535");
      REQUIRE(editor.buildPatch().metadata.optYear == 65535);
      typeText(editor, "0");

      auto const patch = editor.buildPatch();
      CHECK_FALSE(patch.metadata.optYear);
      CHECK(patch.metadata.optTitle == "<Multiple Values>");
      CHECK(frame(editor).contains("0655350"));
      CHECK_FALSE(editor.canApply());

      editor.tryHandleEvent(ftxui::Event::Backspace);
      CHECK(editor.buildPatch().metadata.optYear == 65535);
      CHECK(editor.canApply());
    }

    SECTION("A cleared mixed number writes the codec's clear value")
    {
      focusRow(editor, "Year");
      editor.tryHandleEvent(clearEvent());

      auto const patch = editor.buildPatch();

      REQUIRE(patch.metadata.optYear);
      CHECK(*patch.metadata.optYear == 0);
      CHECK_FALSE(patch.metadata.optTitle);
    }
  }

  TEST_CASE("TrackPropertiesEditor - a recording date row edits and clears with its own precision")
  {
    auto editor = makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}});

    SECTION("A typed year keeps year precision as a typed date value")
    {
      focusRow(editor, "Recording Date");
      typeText(editor, "1981");

      auto const patch = editor.buildPatch();

      // The edit lands as the typed partial date, never as a string or the
      // scalar year.
      REQUIRE(patch.metadata.optRecordingDate);
      CHECK(*patch.metadata.optRecordingDate == library::RecordingDate{.year = 1981});
      CHECK(patch.metadata.optRecordingDate->month == 0);
      CHECK(patch.metadata.optRecordingDate->day == 0);
      CHECK_FALSE(patch.metadata.optYear);
    }

    SECTION("A typed month keeps month precision")
    {
      focusRow(editor, "Recording Date");
      typeText(editor, "1981-05");

      auto const patch = editor.buildPatch();

      REQUIRE(patch.metadata.optRecordingDate);
      CHECK(*patch.metadata.optRecordingDate == library::RecordingDate{.year = 1981, .month = 5});
      CHECK(patch.metadata.optRecordingDate->day == 0);
    }

    SECTION("A typed complete date keeps day precision")
    {
      focusRow(editor, "Recording Date");
      typeText(editor, "1981-05-12");

      auto const patch = editor.buildPatch();

      REQUIRE(patch.metadata.optRecordingDate);
      CHECK(*patch.metadata.optRecordingDate == library::RecordingDate{.year = 1981, .month = 5, .day = 12});
    }

    SECTION("An invalid date blocks the draft behind its own hint")
    {
      focusRow(editor, "Recording Date");
      typeText(editor, "1981-13");

      REQUIRE(editor.isDirty());
      CHECK_FALSE(editor.canApply());
      auto const text = frame(editor);
      CHECK(text.contains("YYYY-MM"));
      CHECK_FALSE(text.contains(
        i18n::requiredText(ao::test::englishMessageCatalog(), i18n::SharedMessageId::TrackNumberInvalid)));

      editor.tryHandleEvent(applyEvent());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);

      editor.tryHandleEvent(ftxui::Event::Backspace);
      editor.tryHandleEvent(ftxui::Event::Backspace);
      editor.tryHandleEvent(ftxui::Event::Backspace);

      REQUIRE(editor.canApply());
      auto const patch = editor.buildPatch();
      REQUIRE(patch.metadata.optRecordingDate);
      CHECK(*patch.metadata.optRecordingDate == library::RecordingDate{.year = 1981});
    }

    SECTION("An explicit clear writes the typed absence sentinel")
    {
      editor = makeEditor({
        TrackFixture{
          .title = "So What",
          .album = "Kind of Blue",
          .year = 1959,
          .recordingDate = {.year = 1981, .month = 5, .day = 12},
        },
      });
      focusRow(editor, "Recording Date");
      editor.tryHandleEvent(clearEvent());

      CHECK(editor.patchSummary() == TrackEditorPatchSummary{.fieldCount = 1, .clearCount = 1});

      auto const patch = editor.buildPatch();

      REQUIRE(patch.metadata.optRecordingDate);
      CHECK(*patch.metadata.optRecordingDate == library::RecordingDate{});
      CHECK(patch.metadata.optRecordingDate->year == 0);
      CHECK_FALSE(patch.metadata.optYear);
    }
  }

  TEST_CASE("TrackPropertiesEditor - a mixed recording date clears and restores without touching year")
  {
    auto editor = makeEditor({
      TrackFixture{
        .title = "So What",
        .album = "Kind of Blue",
        .year = 1959,
        .recordingDate = {.year = 1981, .month = 5, .day = 12},
      },
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959},
    });
    focusRow(editor, "Recording Date");
    auto const baseline = frame(editor);
    CHECK(baseline.contains("<Multiple Values>"));
    CHECK(baseline.contains("1959"));
    CHECK_FALSE(baseline.contains("1981"));
    CHECK_FALSE(editor.isDirty());
    CHECK_FALSE(editor.buildPatch().metadata.optRecordingDate);
    CHECK_FALSE(editor.buildPatch().metadata.optYear);

    SECTION("an explicit clear writes absence and restore returns the mixed marker")
    {
      editor.tryHandleEvent(clearEvent());

      CHECK(editor.isDirty());
      CHECK(editor.patchSummary() == TrackEditorPatchSummary{.fieldCount = 1, .clearCount = 1});
      CHECK(frame(editor).contains("Clear for all 2 tracks"));
      auto const cleared = editor.buildPatch();
      REQUIRE(cleared.metadata.optRecordingDate);
      CHECK(*cleared.metadata.optRecordingDate == library::RecordingDate{});
      CHECK_FALSE(cleared.metadata.optYear);

      editor.tryHandleEvent(restoreEvent());

      auto const restored = frame(editor);
      CHECK_FALSE(editor.isDirty());
      CHECK(restored.contains("<Multiple Values>"));
      CHECK(restored.contains("1959"));
      CHECK_FALSE(restored.contains("1981"));
      CHECK_FALSE(restored.contains("Clear for all 2 tracks"));
      CHECK_FALSE(editor.buildPatch().metadata.optRecordingDate);
      CHECK_FALSE(editor.buildPatch().metadata.optYear);
    }

    SECTION("a typed replacement converges the date and restore returns the mixed marker")
    {
      typeText(editor, "1955-06");

      auto const replaced = editor.buildPatch();
      REQUIRE(replaced.metadata.optRecordingDate);
      CHECK(*replaced.metadata.optRecordingDate == library::RecordingDate{.year = 1955, .month = 6});
      CHECK_FALSE(replaced.metadata.optYear);
      CHECK(frame(editor).contains("1955-06"));

      editor.tryHandleEvent(restoreEvent());

      CHECK_FALSE(editor.isDirty());
      CHECK(frame(editor).contains("<Multiple Values>"));
      CHECK_FALSE(frame(editor).contains("1955-06"));
      CHECK_FALSE(editor.buildPatch().metadata.optRecordingDate);
      CHECK_FALSE(editor.buildPatch().metadata.optYear);
    }
  }

  TEST_CASE("TrackPropertiesEditor - a stale recording-date draft survives reload confirmation")
  {
    auto editor = makeEditor({
      TrackFixture{
        .title = "So What",
        .album = "Kind of Blue",
        .year = 1959,
        .recordingDate = {.year = 1981, .month = 5, .day = 12},
      },
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959},
    });
    focusRow(editor, "Recording Date");
    editor.tryHandleEvent(clearEvent());
    editor.setStatus(TrackEditorStatus::Stale);

    REQUIRE(editor.status() == TrackEditorStatus::Stale);
    REQUIRE_FALSE(editor.canApply());
    REQUIRE(frame(editor).contains("library changed"));
    auto const cleared = editor.buildPatch();
    REQUIRE(cleared.metadata.optRecordingDate);
    REQUIRE(*cleared.metadata.optRecordingDate == library::RecordingDate{});
    REQUIRE_FALSE(cleared.metadata.optYear);

    SECTION("a declined reload keeps the clear and still blocks apply")
    {
      editor.tryHandleEvent(reloadEvent());
      REQUIRE(editor.isConfirmingReload());
      CHECK(frame(editor).contains("Reload and lose changes?"));
      typeText(editor, "1981");
      editor.tryHandleEvent(clearEvent());
      editor.tryHandleEvent(applyEvent());
      CHECK(editor.isConfirmingReload());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
      REQUIRE(editor.buildPatch().metadata.optRecordingDate);
      CHECK(*editor.buildPatch().metadata.optRecordingDate == library::RecordingDate{});

      editor.tryHandleEvent(ftxui::Event::Escape);

      CHECK_FALSE(editor.isConfirmingReload());
      CHECK(editor.status() == TrackEditorStatus::Stale);
      CHECK_FALSE(editor.canApply());
      editor.tryHandleEvent(applyEvent());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
      REQUIRE(editor.buildPatch().metadata.optRecordingDate);
      CHECK(*editor.buildPatch().metadata.optRecordingDate == library::RecordingDate{});
      CHECK_FALSE(editor.buildPatch().metadata.optYear);
    }

    SECTION("a confirmed reload requests reload and does not apply the clear")
    {
      editor.tryHandleEvent(reloadEvent());
      editor.tryHandleEvent(ftxui::Event::Return);

      CHECK(editor.takeRequest() == TrackEditorRequest::Reload);
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
      CHECK_FALSE(editor.isConfirmingReload());
      REQUIRE(editor.buildPatch().metadata.optRecordingDate);
      CHECK(*editor.buildPatch().metadata.optRecordingDate == library::RecordingDate{});
      CHECK_FALSE(editor.buildPatch().metadata.optYear);
    }

    SECTION("restore returns the mixed marker and stale still blocks a later date")
    {
      editor.tryHandleEvent(reloadEvent());
      REQUIRE(editor.isConfirmingReload());
      editor.tryHandleEvent(ftxui::Event::Escape);
      editor.tryHandleEvent(restoreEvent());

      CHECK_FALSE(editor.isDirty());
      CHECK(editor.status() == TrackEditorStatus::Stale);
      CHECK_FALSE(editor.canApply());
      auto const restored = frame(editor);
      CHECK(restored.contains("<Multiple Values>"));
      CHECK(restored.contains("1959"));
      CHECK_FALSE(restored.contains("1981"));
      CHECK_FALSE(editor.buildPatch().metadata.optRecordingDate);

      typeText(editor, "1981");

      CHECK(editor.isDirty());
      CHECK_FALSE(editor.canApply());
      editor.tryHandleEvent(applyEvent());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
      auto const typed = editor.buildPatch();
      REQUIRE(typed.metadata.optRecordingDate);
      CHECK(*typed.metadata.optRecordingDate == library::RecordingDate{.year = 1981});
      CHECK_FALSE(typed.metadata.optYear);
    }
  }

  TEST_CASE("TrackPropertiesEditor - line deletion preserves untouched mixed values")
  {
    auto editor = makeEditor(
      {TrackFixture{.title = "First", .album = "Common"}, TrackFixture{.title = "Second", .album = "Common"}});
    focusRow(editor, "Title");
    REQUIRE(editor.tryHandleEvent(ftxui::Event::CtrlU));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::CtrlK));
    CHECK_FALSE(editor.isDirty());
    CHECK(frame(editor).contains("<Multiple Values>"));
    focusRow(editor, "Album");
    REQUIRE(editor.tryHandleEvent(ftxui::Event::ArrowLeft));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::CtrlU));
    CHECK(editor.patchSummary() == TrackEditorPatchSummary{.fieldCount = 1, .clearCount = 0});
    CHECK_FALSE(frame(editor).contains("Common"));
    REQUIRE(editor.tryHandleEvent(ftxui::Event::CtrlG));
    CHECK_FALSE(editor.isDirty());
    CHECK(frame(editor).contains("Common"));
  }
} // namespace ao::tui::test
