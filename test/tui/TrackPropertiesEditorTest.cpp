// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/TrackPropertiesEditor.h"

#include "RenderTestSupport.h"
#include "TrackPropertiesEditorTestSupport.h"
#include "test/MessageCatalogTestSupport.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/library/RecordingDate.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    /// The rendered tab strip alone, so a page name is not confused with a row label.
    std::string tabStripLine(std::string const& text)
    {
      auto const index = lineIndexContaining(text, "Metadata");

      if (index < 0)
      {
        return {};
      }

      auto stream = std::istringstream{text};
      auto line = std::string{};

      for (auto remaining = index; remaining >= 0; --remaining)
      {
        std::getline(stream, line);
      }

      return line;
    }
  } // namespace

  TEST_CASE("TrackPropertiesEditor - opens a single target without mixed markers")
  {
    auto editor = makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}});

    CHECK(editor.targetCount() == 1);
    CHECK_FALSE(editor.isDirty());

    auto const text = frame(editor);

    CHECK(text.contains("Track Properties"));
    CHECK(text.contains("Kind of Blue"));
    // One target agrees with itself, so nothing is mixed and no batch language
    // belongs on the surface.
    CHECK_FALSE(text.contains("<Multiple Values>"));
    CHECK_FALSE(text.contains("Applies to all"));
    // A single target has nothing to review, so the page is not offered. The
    // strip is checked rather than the frame, because "Total Tracks" is an
    // ordinary metadata row label.
    auto const stripLine = tabStripLine(text);
    REQUIRE_FALSE(stripLine.empty());
    CHECK_FALSE(stripLine.contains("Tracks"));

    editor.tryHandleEvent(ftxui::Event::Tab);
    CHECK(editor.tab() == TrackEditorTab::Tags);
    editor.tryHandleEvent(ftxui::Event::Tab);
    CHECK(editor.tab() == TrackEditorTab::Properties);

    editor.tryHandleEvent(ftxui::Event::TabReverse);
    CHECK(editor.tab() == TrackEditorTab::Tags);
    editor.tryHandleEvent(ftxui::Event::TabReverse);
    CHECK(editor.tab() == TrackEditorTab::Metadata);
    editor.tryHandleEvent(ftxui::Event::TabReverse);
    CHECK(editor.tab() == TrackEditorTab::Properties);
  }

  TEST_CASE("TrackPropertiesEditor - shows a batch as counts, not the first target's values")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959},
      TrackFixture{.title = "Flamenco Sketches", .album = "Kind of Blue", .year = 1960},
    });

    auto const text = frame(editor);

    CHECK(editor.targetCount() == 3);
    CHECK(text.contains("Edit 3 tracks"));
    CHECK(text.contains("Changes apply to all 3 tracks"));
    // Album agrees across the batch, so it shows its real value; Title and Year
    // disagree, and neither may be shown as though it spoke for the selection.
    CHECK(text.contains("Kind of Blue"));
    CHECK_FALSE(text.contains("So What"));
    CHECK(text.contains("<Multiple Values>"));
  }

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
      return "Ctrl-D " + i18n::requiredFormat(
                           textCatalog, i18n::MessageId::TrackClearFieldForTracks, {{"field", field}, {"count", 2}});
    };

    focusRow(editor, "Title");
    CHECK(frame(editor).contains(clearChip("Title")));

    focusRow(editor, "Album");
    auto const rendered = renderElement(editor.render(), kTerminalColumns, kTerminalRows);
    REQUIRE(rendered.text.contains(clearChip("Album")));
    auto const optChip = findTextCells(rendered.screen, "Ctrl-D");
    REQUIRE(optChip);
    CHECK_FALSE(rendered.text.contains(clearChip("Title")));

    editor.tryHandleEvent(ftxui::Event::Mouse(
      "",
      ftxui::Mouse{
        .button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = optChip->x_min, .y = optChip->y_min}));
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

    auto const hint = i18n::requiredText(ao::test::englishMessageCatalog(), i18n::MessageId::TrackNumberInvalid);
    CHECK(editor.isDirty());
    CHECK(frame(editor).contains(hint));

    SECTION("Removing the bad character clears the error and keeps the intent")
    {
      editor.tryHandleEvent(ftxui::Event::Backspace);

      CHECK(editor.isDirty());
      CHECK_FALSE(frame(editor).contains(hint));
    }
  }

  TEST_CASE("TrackPropertiesEditor - activates a page as the tab strip moves")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959},
    });

    REQUIRE(editor.tab() == TrackEditorTab::Metadata);

    editor.tryHandleEvent(ftxui::Event::Tab);
    CHECK(editor.tab() == TrackEditorTab::Tags);

    editor.tryHandleEvent(ftxui::Event::Tab);
    CHECK(editor.tab() == TrackEditorTab::Properties);

    editor.tryHandleEvent(ftxui::Event::Tab);
    CHECK(editor.tab() == TrackEditorTab::Tracks);

    auto const text = frame(editor);
    // The Tracks page reviews the captured batch by name and path so the user
    // can see exactly what a save would reach.
    CHECK(text.contains("So What"));
    CHECK(text.contains("Blue in Green"));
    CHECK(text.contains("/music/So What.flac"));

    editor.tryHandleEvent(ftxui::Event::Tab);
    CHECK(editor.tab() == TrackEditorTab::Metadata);

    for (auto const tab :
         {TrackEditorTab::Tracks, TrackEditorTab::Properties, TrackEditorTab::Tags, TrackEditorTab::Metadata})
    {
      editor.tryHandleEvent(ftxui::Event::TabReverse);
      CHECK(editor.tab() == tab);
    }
  }

  TEST_CASE("TrackPropertiesEditor - aggregates read-only properties without offering intent")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959, .codec = "FLAC"},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959, .codec = "ALAC"},
    });

    selectTab(editor, TrackEditorTab::Properties);
    REQUIRE(editor.tab() == TrackEditorTab::Properties);

    auto const text = frame(editor);

    // Read-only rows follow the same aggregate policy as editable ones, so a
    // disagreeing codec is reported as mixed rather than as the first target's.
    CHECK(text.contains("Codec"));
    CHECK(text.contains("<Multiple Values>"));
    CHECK_FALSE(text.contains("FLAC"));

    editor.tryHandleEvent(ftxui::Event::Character(' '));
    CHECK_FALSE(editor.isDirty());
  }

  TEST_CASE("TrackPropertiesEditor - asks before dropping a draft")
  {
    auto editor = makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}});

    SECTION("A clean editor closes at once")
    {
      editor.tryHandleEvent(ftxui::Event::Escape);

      CHECK(editor.takeRequest() == TrackEditorRequest::Close);
      CHECK_FALSE(editor.isConfirmingDiscard());
    }

    SECTION("A dirty editor asks first and survives a declined discard")
    {
      focusRow(editor, "Album");
      typeText(editor, "!");
      REQUIRE(editor.isDirty());

      editor.tryHandleEvent(ftxui::Event::Escape);
      CHECK(editor.isConfirmingDiscard());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
      CHECK(frame(editor).contains("Discard changes?"));

      editor.tryHandleEvent(ftxui::Event::Escape);
      CHECK_FALSE(editor.isConfirmingDiscard());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
      CHECK(editor.isDirty());

      editor.tryHandleEvent(ftxui::Event::Escape);
      editor.tryHandleEvent(ftxui::Event::Return);
      CHECK(editor.takeRequest() == TrackEditorRequest::Close);
    }
  }

  TEST_CASE("TrackPropertiesEditor - a refused Credits baseline reports why instead of ignoring the key")
  {
    // This preparation captures no Credits sections, so the shared model refuses
    // every scope, as it does for any baseline it cannot validate.
    auto editor = makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}});
    REQUIRE_FALSE(frame(editor).contains("Credits baseline"));

    editor.tryHandleEvent(ftxui::Event::CtrlO);

    CHECK_FALSE(editor.isEditingCredits());
    CHECK(frame(editor).contains("Credits baseline"));
  }

  TEST_CASE("TrackPropertiesEditor - consumes every key it does not use")
  {
    auto editor = makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}});
    selectTab(editor, TrackEditorTab::Properties);

    // Nothing may fall through to workspace dispatch: the workspace is not on
    // screen, so a command run against it would be invisible.
    CHECK(editor.tryHandleEvent(ftxui::Event::Character('q')));
    CHECK(editor.tryHandleEvent(ftxui::Event::F5));
    CHECK(editor.tryHandleEvent(ftxui::Event::Custom));
    CHECK(editor.takeRequest() == TrackEditorRequest::None);
  }

  TEST_CASE("TrackPropertiesEditor - fits an 80x24 terminal")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959},
    });

    auto const rendered = renderElement(editor.render(), kTerminalColumns, kTerminalRows);

    CHECK(rendered.screen.dimx() == kTerminalColumns);
    CHECK(rendered.screen.dimy() == kTerminalRows);
    // The header, tab strip, footer, and Apply action all have to survive the
    // smallest supported terminal; a body that squeezed them out would hide the
    // only way to leave the editor.
    CHECK(rendered.text.contains("Edit 2 tracks"));
    CHECK(rendered.text.contains("Metadata"));
    CHECK(rendered.text.contains("Apply to 2 tracks"));
    CHECK(rendered.text.contains("Esc"));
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
      // The request is taken once; a second read must not resubmit it.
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
      CHECK_FALSE(
        text.contains(i18n::requiredText(ao::test::englishMessageCatalog(), i18n::MessageId::TrackNumberInvalid)));

      editor.tryHandleEvent(applyEvent());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);

      // Removing the bad month restores a valid year-precision draft.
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
      // Clear an existing date: clearing an already absent value is a no-op.
      editor = makeEditor({TrackFixture{.title = "So What",
                                        .album = "Kind of Blue",
                                        .year = 1959,
                                        .recordingDate = {.year = 1981, .month = 5, .day = 12}}});
      focusRow(editor, "Recording Date");
      editor.tryHandleEvent(clearEvent());

      CHECK(editor.patchSummary() == TrackEditorPatchSummary{.fieldCount = 1, .clearCount = 1});

      auto const patch = editor.buildPatch();

      // Clearing a date writes the typed all-zero absence, not empty text.
      REQUIRE(patch.metadata.optRecordingDate);
      CHECK(*patch.metadata.optRecordingDate == library::RecordingDate{});
      CHECK(patch.metadata.optRecordingDate->year == 0);
      CHECK_FALSE(patch.metadata.optYear);
    }
  }

  TEST_CASE("TrackPropertiesEditor - a mixed recording date clears and restores without touching year")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What",
                   .album = "Kind of Blue",
                   .year = 1959,
                   .recordingDate = {.year = 1981, .month = 5, .day = 12}},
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
      TrackFixture{.title = "So What",
                   .album = "Kind of Blue",
                   .year = 1959,
                   .recordingDate = {.year = 1981, .month = 5, .day = 12}},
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

  TEST_CASE("TrackPropertiesEditor - keeps the draft when a write cannot proceed")
  {
    auto editor = makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}});

    focusRow(editor, "Album");
    editor.tryHandleEvent(ftxui::Event::End);
    typeText(editor, "!");
    REQUIRE(editor.canApply());

    SECTION("A submission in flight consumes every key")
    {
      editor.setStatus(TrackEditorStatus::Submitting);

      CHECK(editor.tryHandleEvent(applyEvent()));
      CHECK(editor.tryHandleEvent(ftxui::Event::Escape));
      CHECK(editor.tryHandleEvent(reloadEvent()));
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
      CHECK(frame(editor).contains("Applying"));
    }

    SECTION("A stale session keeps the draft and offers reload or close")
    {
      editor.setStatus(TrackEditorStatus::Stale);

      CHECK_FALSE(editor.canApply());

      auto const text = frame(editor);
      CHECK(text.contains("library changed"));
      CHECK(text.contains("reload"));
      CHECK_FALSE(text.contains("Apply to"));

      editor.tryHandleEvent(applyEvent());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
    }

    SECTION("A failed submission shows its own diagnostic")
    {
      editor.setStatus(TrackEditorStatus::Failed, "Library is busy");

      CHECK_FALSE(editor.canApply());
      CHECK(frame(editor).contains("Library is busy"));
    }

    SECTION("A retryable warning clears when editing resumes")
    {
      editor.setStatus(TrackEditorStatus::Ready, "Library is busy");
      REQUIRE(frame(editor).contains("Library is busy"));

      editor.tryHandleEvent(ftxui::Event::ArrowLeft);

      CHECK_FALSE(frame(editor).contains("Library is busy"));
      CHECK(frame(editor).contains("Ctrl-D"));
      CHECK(frame(editor).contains("Ctrl-G"));
      CHECK(editor.canApply());
    }

    CHECK(editor.isDirty());
    CHECK(editor.buildPatch().metadata.optAlbum == "Kind of Blue!");
  }

  TEST_CASE("TrackPropertiesEditor - localized recovery shortcuts remain readable in short terminals")
  {
    for (auto const* const locale : {"de", "fr", "ja", "zh-Hans", "zh-Hant", "qps-ploc"})
    {
      auto editor = makeEditor({TrackFixture{.title = "Track", .album = "Blue"}}, {}, {}, {}, locale);
      editor.setStatus(TrackEditorStatus::Stale);

      auto const rendered = renderElement(editor.renderModal(80, 16), 80, 16);
      CHECK(rendered.text.contains("Ctrl-R"));
      CHECK(rendered.text.contains("Esc"));
    }
  }

  TEST_CASE("TrackPropertiesEditor - long confirmation prompts wrap without losing the final action")
  {
    auto editor = makeEditor({TrackFixture{.title = "Track", .album = "Blue"}}, {}, {}, {}, "de");
    typeText(editor, "!");
    editor.tryHandleEvent(reloadEvent());
    REQUIRE(editor.isConfirmingReload());

    auto const rendered = renderElement(editor.renderModal(80, 16), 80, 16);
    CHECK(rendered.text.contains("Eingabe"));
    CHECK(rendered.text.contains("Escape"));
    CHECK(rendered.text.contains("Weiterbearbeiten"));
  }

  TEST_CASE("TrackPropertiesEditor - treats reload as a destructive draft action")
  {
    auto editor = makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}});

    SECTION("A clean editor reloads without a question")
    {
      editor.tryHandleEvent(reloadEvent());

      CHECK_FALSE(editor.isConfirmingReload());
      CHECK(editor.takeRequest() == TrackEditorRequest::Reload);
    }

    SECTION("A dirty editor asks first and survives a declined reload")
    {
      focusRow(editor, "Album");
      typeText(editor, "!");
      REQUIRE(editor.isDirty());

      editor.tryHandleEvent(reloadEvent());
      CHECK(editor.isConfirmingReload());
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
      CHECK(frame(editor).contains("Reload and lose changes?"));

      auto const optBeforePrompt = editor.buildPatch().metadata.optAlbum;
      typeText(editor, "ignored");
      editor.tryHandleEvent(ftxui::Event::Tab);
      editor.tryHandleEvent(clearEvent());
      editor.tryHandleEvent(applyEvent());
      CHECK(editor.isConfirmingReload());
      CHECK(editor.tab() == TrackEditorTab::Metadata);
      CHECK(editor.takeRequest() == TrackEditorRequest::None);
      CHECK(editor.buildPatch().metadata.optAlbum == optBeforePrompt);

      editor.tryHandleEvent(ftxui::Event::Escape);
      CHECK_FALSE(editor.isConfirmingReload());
      CHECK(editor.isDirty());

      editor.tryHandleEvent(reloadEvent());
      editor.tryHandleEvent(ftxui::Event::Return);
      CHECK(editor.takeRequest() == TrackEditorRequest::Reload);
    }
  }

  TEST_CASE("TrackPropertiesEditor - a value wider than its cell scrolls under the caret")
  {
    auto editor = makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}});

    focusRow(editor, "Title");
    typeText(editor, std::string(90, 'x') + "END");

    auto const rendered = renderElement(editor.render(), kTerminalColumns, kTerminalRows);
    auto const titleLine = lineIndexContaining(rendered.text, "* Title");
    REQUIRE(titleLine >= 0);

    // The value is far wider than an 80-column row, so a cell that only clipped
    // it would show neither what was just typed nor the caret sitting after it.
    CHECK(rendered.text.contains("END"));
    CHECK(hasCaretOnLine(rendered.screen, titleLine));
  }

  TEST_CASE("TrackPropertiesEditor - an empty input still shows where typing would land")
  {
    auto editor = makeEditor({
      TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959},
      TrackFixture{.title = "Blue in Green", .album = "Kind of Blue", .year = 1959},
    });

    SECTION("A mixed field keeps its marker and takes a caret")
    {
      focusRow(editor, "Title");

      auto const rendered = renderElement(editor.render(), kTerminalColumns, kTerminalRows);
      auto const titleLine = lineIndexContaining(rendered.text, "Title");
      REQUIRE(titleLine >= 0);

      CHECK(rendered.text.contains("<Multiple Values>"));
      CHECK(hasCaretOnLine(rendered.screen, titleLine));
    }

    SECTION("An armed clear keeps its count and takes a caret")
    {
      focusRow(editor, "Title");
      editor.tryHandleEvent(clearEvent());

      auto const rendered = renderElement(editor.render(), kTerminalColumns, kTerminalRows);
      auto const titleLine = lineIndexContaining(rendered.text, "* Title");
      REQUIRE(titleLine >= 0);

      CHECK(rendered.text.contains("Clear for all 2 tracks"));
      CHECK(hasCaretOnLine(rendered.screen, titleLine));
    }
  }

  TEST_CASE("TrackPropertiesEditor - the Tracks page scrolls to its last target")
  {
    auto tracks = std::vector<TrackFixture>{};

    for (std::size_t index = 0; index < 30; ++index)
    {
      tracks.push_back(TrackFixture{.title = "Target " + std::to_string(index), .album = "Kind of Blue"});
    }

    auto editor = makeEditor(std::move(tracks));

    selectTab(editor, TrackEditorTab::Tracks);
    REQUIRE(editor.tab() == TrackEditorTab::Tracks);

    for (std::size_t step = 0; step < 40; ++step)
    {
      editor.tryHandleEvent(ftxui::Event::ArrowDown);
    }

    // Each target draws two lines, so a page that scrolled by target index
    // would run out of travel halfway down a capture this size.
    CHECK(frame(editor).contains("Target 29"));
  }

  TEST_CASE("TrackPropertiesEditor - centers the modal and fills a small terminal")
  {
    auto editor = makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue"}});

    SECTION("a wide terminal keeps the workspace visible around the box")
    {
      auto const rendered = renderElement(editor.renderModal(120, 40), 120, 40);
      auto const optTitleCells = findTextCells(rendered.screen, "Track Properties");

      REQUIRE(optTitleCells);
      // Inset on both axes: a full-surface panel would start at the first cell
      // of the first line inside its border.
      CHECK(optTitleCells->x_min > 1);
      CHECK(optTitleCells->x_max < 118);
      CHECK(lineIndexContaining(rendered.text, "Track Properties") > 1);
    }

    SECTION("80x24 gets the whole surface")
    {
      auto const rendered = renderElement(editor.renderModal(80, 24), 80, 24);
      auto const optTitleCells = findTextCells(rendered.screen, "Track Properties");

      REQUIRE(optTitleCells);
      CHECK(optTitleCells->x_min == 2);
      CHECK(lineIndexContaining(rendered.text, "Track Properties") == 1);
    }

    SECTION("the box does not resize as pages change")
    {
      auto const metadata = renderElement(editor.renderModal(120, 40), 120, 40);
      auto const optMetadataCells = findTextCells(metadata.screen, "Track Properties");
      auto const metadataLine = lineIndexContaining(metadata.text, "Track Properties");

      selectTab(editor, TrackEditorTab::Properties);

      auto const properties = renderElement(editor.renderModal(120, 40), 120, 40);
      auto const optPropertiesCells = findTextCells(properties.screen, "Track Properties");

      REQUIRE(optMetadataCells);
      REQUIRE(optPropertiesCells);
      CHECK(optPropertiesCells->x_min == optMetadataCells->x_min);
      CHECK(lineIndexContaining(properties.text, "Track Properties") == metadataLine);
    }
  }

  TEST_CASE("TrackPropertiesEditor - preserves both page drafts while retiring transient input")
  {
    auto editor = makeEditor(
      {TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}}, {}, {{"Jazz", 1}}, {"Acoustic"});

    focusRow(editor, "Album");
    typeText(editor, " Remastered");
    selectTab(editor, TrackEditorTab::Tags);
    typeText(editor, "Acoustic");
    editor.tryHandleEvent(ftxui::Event::Return);
    typeText(editor, "Unfinished query");
    editor.tryHandleEvent(ftxui::Event::Escape);

    CHECK_FALSE(editor.isConfirmingDiscard());
    CHECK(editor.takeRequest() == TrackEditorRequest::None);
    CHECK_FALSE(frame(editor).contains("Unfinished query"));

    selectTab(editor, TrackEditorTab::Metadata);
    CHECK(frame(editor).contains("Kind of Blue Remastered"));
    CHECK(editor.patchSummary() == TrackEditorPatchSummary{.fieldCount = 1, .tagAddCount = 1});

    auto movedEditor = std::move(editor);
    auto const patch = movedEditor.buildPatch();
    CHECK(patch.metadata.optAlbum == "Kind of Blue Remastered");
    CHECK(patch.tagsToAdd == std::vector<std::string>{"Acoustic"});
    CHECK(patch.tagsToRemove.empty());
    movedEditor.tryHandleEvent(applyEvent());
    CHECK(movedEditor.takeRequest() == TrackEditorRequest::Apply);
  }

  TEST_CASE("TrackPropertiesEditor - invalid metadata blocks tag submission until the field is restored")
  {
    auto editor =
      makeEditor({TrackFixture{.title = "So What", .album = "Kind of Blue", .year = 1959}}, {}, {{"Jazz", 1}});
    focusRow(editor, "Year");
    typeText(editor, "x");
    selectTab(editor, TrackEditorTab::Tags);
    editor.tryHandleEvent(ftxui::Event::Return);
    CHECK(editor.patchSummary().tagRemoveCount == 1);
    CHECK_FALSE(editor.canApply());
    editor.tryHandleEvent(applyEvent());
    CHECK(editor.takeRequest() == TrackEditorRequest::None);

    selectTab(editor, TrackEditorTab::Metadata);
    editor.tryHandleEvent(restoreEvent());
    REQUIRE(editor.canApply());
    CHECK(editor.patchSummary() == TrackEditorPatchSummary{.tagRemoveCount = 1});
    auto const patch = editor.buildPatch();
    CHECK_FALSE(patch.metadata.optYear);
    CHECK(patch.tagsToRemove == std::vector<std::string>{"Jazz"});
    editor.tryHandleEvent(applyEvent());
    CHECK(editor.takeRequest() == TrackEditorRequest::Apply);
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
