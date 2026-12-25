// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "tui/common/TextCell.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/list/NavigationGeometry.h"
#include "tui/shell/Render.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/StatusBar.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/edit/TrackEditController.h"
#include "tui/track/edit/TrackPropertiesEditor.h"
#include <ao/AudioCodec.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/library/Credits.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackRow.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/library/detail/TrackCredits.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ao::tui::test
{
  TEST_CASE("DetailSections - empty credits expose focused all-kind and locked category editors")
  {
    using namespace ftxui;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    REQUIRE(events.tryHandleEvent(Event::Character('D')));
    auto const* track = library.selectedTrackRow();
    REQUIRE(track != nullptr);
    auto const focusedId = track->id;
    auto const frame = renderElement(detailPane(ao::test::englishMessageCatalog(),
                                                track,
                                                {},
                                                40,
                                                nullptr,
                                                0,
                                                {.sections = fixture.shell.detailSections(), .focused = true}),
                                     40,
                                     30)
                         .text;
    CHECK(frame.contains("Credits [Ctrl-K]"));
    CHECK(frame.contains("Performer [4]"));
    // An empty kind after Performer keeps its digit but stays out of the legend.
    CHECK_FALSE(frame.contains("Lyricist [5]"));

    for (auto const& event : {
           Event::CtrlK,
           Event::Character('1'),
           Event::Character('2'),
           Event::Character('3'),
           Event::Character('4'),
           Event::Character('5'),
           Event::Character('9'),
         })
    {
      REQUIRE(events.tryHandleEvent(event));
      REQUIRE(fixture.trackEditPtr->isActive());
      auto const* editor = fixture.trackEditPtr->activeEditor();
      REQUIRE(editor->isEditingCredits());
      REQUIRE(editor->targets().size() == 1);
      CHECK(editor->targets()[0].id == focusedId);
      CHECK_FALSE(editor->canApply());
      REQUIRE(events.tryHandleEvent(Event::Escape));
      CHECK_FALSE(fixture.trackEditPtr->activeEditor()->isEditingCredits());
      CHECK_FALSE(fixture.trackEditPtr->activeEditor()->isDirty());
      REQUIRE(events.tryHandleEvent(Event::Escape));
      CHECK_FALSE(fixture.trackEditPtr->isActive());
    }
  }

  TEST_CASE("DetailSections - Properties and quick tags relabel the same focused track when marked")
  {
    using namespace ftxui;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const& catalog = library.textCatalog();
    auto events = fixture.makeEvents(library);
    REQUIRE(events.tryHandleEvent(Event::Character('j')));
    REQUIRE(events.tryHandleEvent(Event::Character('D')));
    REQUIRE(fixture.shell.isDetailFocused());
    auto const focused = library.tracks()[1].id;
    auto const& title = library.tracks()[1].title;
    auto const focusedLabel = i18n::requiredFormat(catalog, i18n::TuiMessageId::EditorFocusedTrack, {{"title", title}});
    auto const markedLabel = i18n::requiredFormat(catalog, i18n::TuiMessageId::EditorMarkedTrack, {{"title", title}});
    auto const checkEditor = [&](char const key, bool const marked)
    {
      CAPTURE(key, marked);
      REQUIRE(events.tryHandleEvent(Event::Character(key)));
      auto const* editor = fixture.trackEditPtr->activeEditor();
      REQUIRE(editor != nullptr);
      CHECK(editor->mode() == (key == 'e' ? TrackEditorMode::Properties : TrackEditorMode::Tags));
      REQUIRE(editor->targets().size() == 1);
      CHECK(editor->targets().front().id == focused);
      auto const frame = renderElement(editor->renderModal(80, 24), 80, 24).text;
      INFO(frame);
      CHECK(frame.contains(focusedLabel) == !marked);
      CHECK(frame.contains(markedLabel) == marked);
      CHECK_FALSE(frame.contains(i18n::requiredText(catalog, i18n::TuiMessageId::EditorFocusExcluded)));
      REQUIRE(events.tryHandleEvent(Event::Escape));
      CHECK_FALSE(fixture.trackEditPtr->isActive());
      CHECK(fixture.shell.isDetailFocused());
      CHECK(library.selectedTrack() == 1);
    };

    checkEditor('e', false);
    checkEditor('t', false);
    library.toggleFocusedMark();
    checkEditor('e', true);
    checkEditor('t', true);
  }

  TEST_CASE("DetailSections - remapped edits and fixed Credits keys identify the single off-cursor mark")
  {
    using namespace ftxui;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    keymap.applyOverrides({{"tui.library.editProperties", {"F2"}}, {"tui.library.editTags", {"1", "F3"}}});
    auto const plan = KeymapPlan{keymap};
    REQUIRE(plan.actionFor(Event::Character('1')) == KeyAction::EditTags);
    auto events = fixture.makeEvents(library, plan);
    REQUIRE(events.tryHandleEvent(Event::Character('m')));
    REQUIRE(events.tryHandleEvent(Event::Character('j')));
    REQUIRE(events.tryHandleEvent(Event::Character('D')));
    REQUIRE(library.selectedTrack() == 1);
    auto const marked = library.tracks()[0].id;
    auto const label = i18n::requiredFormat(
      library.textCatalog(), i18n::TuiMessageId::EditorMarkedTrack, {{"title", library.tracks()[0].title}});

    for (auto const& event : {Event::F2, Event::F3, Event::CtrlK, Event::Character('1')})
    {
      REQUIRE(events.tryHandleEvent(event));
      auto const* editor = fixture.trackEditPtr->activeEditor();
      REQUIRE(editor != nullptr);
      auto const credits = event == Event::CtrlK || event == Event::Character('1');
      CHECK(editor->isEditingCredits() == credits);
      CHECK(editor->mode() == (event == Event::F3 ? TrackEditorMode::Tags : TrackEditorMode::Properties));
      REQUIRE(editor->targets().size() == 1);
      CHECK(editor->targets().front().id == marked);
      auto const frame = renderElement(editor->renderModal(80, 24), 80, 24).text;
      INFO(frame);
      CHECK(frame.contains(label));
      CHECK(frame.contains(i18n::requiredText(library.textCatalog(), i18n::TuiMessageId::EditorFocusExcluded)));

      if (credits)
      {
        REQUIRE(events.tryHandleEvent(Event::Escape));
      }

      REQUIRE(events.tryHandleEvent(Event::Escape));
      CHECK_FALSE(fixture.trackEditPtr->isActive());
      CHECK(fixture.shell.isDetailFocused());
    }
  }

  TEST_CASE("DetailSections - editors warn only when the focused track is outside the captured batch")
  {
    using namespace ftxui;
    auto fixture = EventControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Third"});
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    library.toggleFocusedMark();
    library.moveTrackSelection(1);
    library.toggleFocusedMark();
    auto const warning = i18n::requiredText(library.textCatalog(), i18n::TuiMessageId::EditorFocusExcluded);
    auto const marked = i18n::requiredText(library.textCatalog(), i18n::TuiMessageId::EditorMarkedTracks);
    REQUIRE(events.tryHandleEvent(Event::Character('D')));

    for (bool const outside : {false, true})
    {
      library.setSelectedTrackIndex(outside ? 2 : 1);

      for (auto const& event : {Event::Character('e'), Event::Character('t'), Event::CtrlK})
      {
        REQUIRE(events.tryHandleEvent(event));
        auto const* editor = fixture.trackEditPtr->activeEditor();
        REQUIRE(editor != nullptr);
        REQUIRE(editor->targets().size() == 2);
        CHECK(editor->targets()[0].id == library.tracks()[0].id);
        CHECK(editor->targets()[1].id == library.tracks()[1].id);
        auto const frame = renderElement(editor->renderModal(80, 24), 80, 24).text;
        CAPTURE(outside, frame);
        CHECK(frame.contains(marked));
        CHECK(frame.contains(warning) == outside);

        if (event == Event::CtrlK)
        {
          REQUIRE(events.tryHandleEvent(Event::Escape));
        }
        else if (outside)
        {
          auto const narrow = renderElement(editor->renderModal(36, 16), 36, 16).text;
          INFO(narrow);
          CHECK(narrow.contains(warning));
        }

        REQUIRE(events.tryHandleEvent(Event::Escape));
        REQUIRE_FALSE(fixture.trackEditPtr->isActive());
      }
    }
  }

  TEST_CASE("DetailSections - focused credits carry their shortcut on a single heading")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    REQUIRE(events.tryHandleEvent(ftxui::Event::Character('D')));
    auto const* track = library.selectedTrackRow();
    REQUIRE(track != nullptr);
    auto credits = uimodel::TrackCreditSections{};

    for (auto& section : credits)
    {
      section.optValue.emplace();
    }

    credits[0].optValue->push_back({"Bernstein", library::CreditKind::Conductor, ""});
    credits[4].optValue->push_back({"Lee", library::CreditKind::Lyricist, ""});
    credits[9].optValue->push_back({"Max", library::CreditKind::Mixer, ""});

    for (bool const focused : {false, true})
    {
      CAPTURE(focused);
      auto const frame =
        renderElement(detailPane(ao::test::englishMessageCatalog(),
                                 track,
                                 {},
                                 40,
                                 nullptr,
                                 0,
                                 {.sections = fixture.shell.detailSections(), .credits = &credits, .focused = focused}),
                      40,
                      40)
          .text;
      std::size_t headings = 0;

      for (auto position = frame.find("Credits"); position != std::string::npos;
           position = frame.find("Credits", position + 1))
      {
        ++headings;
      }

      CHECK(headings == 1);
      CHECK(frame.contains("Bernstein"));
      CHECK(frame.contains("Credits [Ctrl-K]") == focused);
      CHECK(frame.contains("Performer [4]") == focused);
      CHECK(frame.contains("Lyricist [5]") == focused);
      CHECK_FALSE(frame.contains("Writer [7]"));
      // The tenth kind has no digit; its credit still lists.
      CHECK(frame.contains("Max"));
      CHECK_FALSE(frame.contains("Mixer ["));
    }
  }

  TEST_CASE("DetailSections - explicit focus stays outside the normal panel cycle")
  {
    using namespace ftxui;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.hitRegions.navigationLayout = navigationGeometry(140, 0, true);
    REQUIRE(events.tryHandleEvent(Event::Character('d')));
    CHECK(fixture.shell.isDetailVisible());
    CHECK_FALSE(fixture.shell.isDetailFocused());
    REQUIRE(events.tryHandleEvent(Event::Tab));
    CHECK(fixture.shell.isNavigationFocused());
    REQUIRE(events.tryHandleEvent(Event::Tab));
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    CHECK_FALSE(fixture.shell.isDetailFocused());
    REQUIRE(events.tryHandleEvent(Event::Character('D')));
    CHECK(fixture.shell.isDetailFocused());
    REQUIRE(events.tryHandleEvent(Event::Character('j')));
    CHECK(fixture.shell.detailSections().selected == 1);
    CHECK(library.selectedTrack() == 0);
    REQUIRE(events.tryHandleEvent(Event::Return));
    CHECK(fixture.shell.detailSections().expanded[1]);
    REQUIRE(events.tryHandleEvent(Event::ArrowLeft));
    CHECK_FALSE(fixture.shell.detailSections().expanded[1]);
    REQUIRE(events.tryHandleEvent(Event::ArrowRight));
    CHECK(fixture.shell.detailSections().expanded[1]);
    REQUIRE(events.tryHandleEvent(Event::Escape));
    CHECK_FALSE(fixture.shell.isDetailFocused());
    CHECK(fixture.shell.isDetailVisible());
    REQUIRE(events.tryHandleEvent(Event::Character('j')));
    CHECK(library.selectedTrack() == 1);
    REQUIRE(events.tryHandleEvent(Event::Character('D')));
    REQUIRE(events.tryHandleEvent(Event::TabReverse));
    CHECK_FALSE(fixture.shell.isDetailFocused());
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    REQUIRE(events.tryHandleEvent(Event::Character('D')));
    REQUIRE(events.tryHandleEvent(Event::Character('d')));
    CHECK_FALSE(fixture.shell.isDetailFocused());
    CHECK_FALSE(fixture.shell.isDetailVisible());
    REQUIRE(events.tryHandleEvent(Event::Character('D')));
    CHECK(fixture.shell.isDetailVisible());
    CHECK(fixture.shell.detailSections().expanded[1]);
    fixture.shell.setNavigationPinned(false);
    fixture.shell.reconcileNavigationLayout(false);
    CHECK(fixture.shell.isDetailFocused());
  }

  TEST_CASE("DetailSections - playback remains available while section keys leave track selection alone")
  {
    using namespace ftxui;
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    REQUIRE(events.tryHandleEvent(Event::Character('D')));
    REQUIRE(events.tryHandleEvent(Event::Character('j')));
    REQUIRE(events.tryHandleEvent(Event::Character(' ')));
    REQUIRE(fixture.tryWaitForPlayback(library.tracks().front().id));
    CHECK(library.selectedTrack() == 0);
    CHECK(fixture.shell.isDetailFocused());
    CHECK(fixture.shell.detailSections().selected == 1);
  }

  TEST_CASE("DetailSections - input and modals own keys before detail and focus can be rebound")
  {
    using namespace ftxui;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    keymap.applyOverrides({{"tui.detail.focus", {"F2"}}});
    auto const plan = KeymapPlan{keymap};
    auto events = fixture.makeEvents(library, plan);
    REQUIRE(events.tryHandleEvent(Event::F2));
    CHECK(fixture.shell.isDetailFocused());
    fixture.shell.openOverlay(Overlay::Help);
    REQUIRE(events.tryHandleEvent(Event::Escape));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(fixture.shell.isDetailFocused());
    fixture.shell.beginInput(ShellInputMode::QuickFilter);
    REQUIRE(events.tryHandleEvent(Event::Character('D')));
    CHECK(fixture.shell.inputDraft() == "D");
    fixture.shell.closeInput();
    REQUIRE(events.tryHandleEvent(Event::Escape));
    CHECK_FALSE(fixture.shell.isDetailFocused());
  }

  TEST_CASE("DetailSections - visible header clicks fold without taking focus and reject stale tracks")
  {
    using namespace ftxui;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.shell.toggleDetail();
    fixture.shell.focusNavigation();
    fixture.hitRegions.navigationLayout = navigationGeometry(140, 0, true);
    auto const* track = library.selectedTrackRow();
    REQUIRE(track != nullptr);
    fixture.hitRegions.detailTrack = track->id;
    renderElement(
      detailPane(ao::test::englishMessageCatalog(),
                 track,
                 {},
                 40,
                 &fixture.hitRegions.detailPanel,
                 0,
                 {.sections = fixture.shell.detailSections(), .headerBoxes = &fixture.hitRegions.detailSectionBoxes}),
      40,
      20);
    auto const box = fixture.hitRegions.detailSectionBoxes[0];
    auto const click = clickBox(box);
    REQUIRE(events.tryHandleEvent(click));
    CHECK_FALSE(fixture.shell.detailSections().expanded[0]);
    CHECK(fixture.shell.isNavigationFocused());
    CHECK_FALSE(fixture.shell.isDetailFocused());
    library.moveTrackSelection(1);
    REQUIRE(events.tryHandleEvent(click));
    CHECK_FALSE(fixture.shell.detailSections().expanded[0]);
    CHECK(fixture.shell.isNavigationFocused());
  }

  TEST_CASE("DetailSections - focused status preserves live activity and replaces stale hit regions")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.runtime.notifications().post(
      rt::NotificationSeverity::Warning, "Partial import", rt::NotificationLifetime::pinned());
    fixture.shell.focusDetail();
    fixture.hitRegions.activityStatusBox = {.x_min = 120, .x_max = 139, .y_min = 5, .y_max = 5};
    auto const render = [&]
    {
      return renderElement(statusBar(ao::test::englishMessageCatalog(),
                                     {
                                       .activityStatus = &fixture.activityStatusViewModel.viewState(),
                                       .terminalColumns = 80,
                                       .shell = &fixture.shell,
                                       .activityStatusBox = &fixture.hitRegions.activityStatusBox,
                                     },
                                     defaultKeymapPlan()),
                           80,
                           1);
    };
    auto const shown = render();
    CHECK(shown.text.contains("Partial import"));
    CHECK(shown.text.contains("Esc tracks"));
    auto const french = renderElement(statusBar(ao::test::messageCatalog("fr-FR"),
                                                {
                                                  .activityStatus = &fixture.activityStatusViewModel.viewState(),
                                                  .terminalColumns = 100,
                                                  .shell = &fixture.shell,
                                                },
                                                defaultKeymapPlan()),
                                      100,
                                      1);
    CHECK(french.text.contains("Esc morceaux"));
    CHECK(french.text.contains("Partial import"));
    auto const optWarning = findTextCells(shown.screen, "Partial import");
    REQUIRE(optWarning);
    CHECK(contains(fixture.hitRegions.activityStatusBox, optWarning->x_min, optWarning->y_min));
    CHECK_FALSE(contains(fixture.hitRegions.activityStatusBox, 120, 5));
    REQUIRE(events.tryHandleEvent(ftxui::Event::Mouse("",
                                                      {.button = ftxui::Mouse::Left,
                                                       .motion = ftxui::Mouse::Pressed,
                                                       .x = optWarning->x_min,
                                                       .y = optWarning->y_min})));
    CHECK(fixture.shell.overlay() == Overlay::Notifications);
    REQUIRE(events.tryHandleEvent(ftxui::Event::Escape));
    CHECK(fixture.shell.isDetailFocused());
    fixture.activityStatusViewModel.dismissCompact();
    render();
    CHECK(fixture.hitRegions.activityStatusBox.IsEmpty());
  }

  TEST_CASE("DetailSections - edit hints use only executable shortcuts and retire their click targets")
  {
    using namespace ftxui;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    keymap.applyOverrides({
      {"tui.library.playSelection", {}},
      {"tui.library.editProperties", {"Ctrl+M", "Ctrl+K", "F2"}},
      {"tui.library.editTags", {"1", "F3"}},
    });
    auto const plan = KeymapPlan{keymap};
    REQUIRE(plan.actionFor(Event::Return) == KeyAction::EditProperties);
    auto events = fixture.makeEvents(library, plan);
    fixture.shell.focusDetail();
    auto const render = [&](KeymapPlan const& bindings, bool const hasSelection)
    {
      return renderElement(statusBar(library.textCatalog(),
                                     {
                                       .terminalColumns = 80,
                                       .hasTrackSelection = hasSelection,
                                       .shell = &fixture.shell,
                                       .actionHitRegions = &fixture.hitRegions.statusActions,
                                     },
                                     bindings),
                           80,
                           1);
    };

    auto const defaults = render(defaultKeymapPlan(), true);
    CHECK(defaults.text.contains("e Properties"));
    CHECK(defaults.text.contains("t Tags"));

    auto const remapped = render(plan, true);
    INFO(remapped.text);
    CHECK(remapped.text.contains("F2 Properties"));
    CHECK(remapped.text.contains("Esc tracks"));
    auto const optTags = findTextCells(remapped.screen, "F3 Tags");
    REQUIRE(optTags);
    REQUIRE(events.tryHandleEvent(clickBox(*optTags)));
    REQUIRE(fixture.trackEditPtr->isActive());
    CHECK(fixture.trackEditPtr->activeEditor()->mode() == TrackEditorMode::Tags);
    REQUIRE(events.tryHandleEvent(Event::Escape));

    REQUIRE(fixture.shell.detailSections().expanded[0]);
    REQUIRE(events.tryHandleEvent(Event::Return));
    CHECK_FALSE(fixture.shell.detailSections().expanded[0]);
    REQUIRE_FALSE(fixture.trackEditPtr->isActive());
    REQUIRE(events.tryHandleEvent(Event::F2));
    REQUIRE(fixture.trackEditPtr->isActive());
    CHECK(fixture.trackEditPtr->activeEditor()->mode() == TrackEditorMode::Properties);
    REQUIRE(events.tryHandleEvent(Event::Escape));

    CHECK_FALSE(render(plan, false).text.contains("F2"));
    CHECK(fixture.hitRegions.statusActions.empty());
    keymap.applyOverrides({{"tui.library.editProperties", {}}, {"tui.library.editTags", {"9"}}});
    auto const unavailable = render(KeymapPlan{keymap}, true);
    CHECK_FALSE(unavailable.text.contains("Properties"));
    CHECK_FALSE(unavailable.text.contains("Tags"));
    CHECK(fixture.hitRegions.statusActions.empty());
  }

  TEST_CASE("DetailSections - localized edit hints leave room for activity and compact navigation")
  {
    auto fixture = EventControllerFixture{};
    fixture.runtime.notifications().post(
      rt::NotificationSeverity::Warning, "Partial import", rt::NotificationLifetime::pinned());
    fixture.shell.focusDetail();

    for (auto const* locale : {"en", "de", "es", "fr", "ja", "zh-Hans", "zh-Hant"})
    {
      CAPTURE(locale);
      auto const catalog = ao::test::messageCatalog(locale);
      auto const compact = i18n::requiredText(catalog, i18n::TuiMessageId::DetailKeysCompact);
      auto const render = [&](std::int32_t const columns)
      {
        return renderElement(statusBar(catalog,
                                       {
                                         .activityStatus = &fixture.activityStatusViewModel.viewState(),
                                         .terminalColumns = columns,
                                         .hasTrackSelection = true,
                                         .shell = &fixture.shell,
                                         .actionHitRegions = &fixture.hitRegions.statusActions,
                                       },
                                       defaultKeymapPlan()),
                             columns,
                             1)
          .text;
      };
      auto const wide = render(108);
      INFO(wide);
      CHECK(wide.contains("Partial import"));
      CHECK(wide.contains(i18n::requiredText(catalog, i18n::SharedMessageId::TrackPropertiesTitle)));
      CHECK(wide.contains(i18n::requiredText(catalog, i18n::SharedMessageId::TrackFieldTags)));
      CHECK(fixture.hitRegions.statusActions.size() == 2);
      auto const narrow = render(24 + cellWidth(compact));
      CHECK(narrow.contains("Partial import"));
      CHECK(narrow.contains(compact));
      CHECK(fixture.hitRegions.statusActions.empty());
    }
  }

  TEST_CASE("DetailSections - full hints reserve the standard activity width at the boundary")
  {
    auto fixture = EventControllerFixture{};
    fixture.runtime.notifications().post(
      rt::NotificationSeverity::Warning, "Partial import", rt::NotificationLifetime::pinned());
    fixture.shell.focusDetail();

    for (auto const* locale : {"en", "zh-Hant", "fr", "es"})
    {
      auto const catalog = ao::test::messageCatalog(locale);
      auto const full = i18n::requiredText(catalog, i18n::TuiMessageId::DetailKeys);
      auto const compact = i18n::requiredText(catalog, i18n::TuiMessageId::DetailKeysCompact);

      for (auto const activityColumns : {23, 24})
      {
        auto const columns = cellWidth(full) + activityColumns;
        auto const rendered = renderElement(statusBar(catalog,
                                                      {
                                                        .activityStatus = &fixture.activityStatusViewModel.viewState(),
                                                        .terminalColumns = columns,
                                                        .shell = &fixture.shell,
                                                      },
                                                      defaultKeymapPlan()),
                                            columns,
                                            1);
        auto const expectedHint = activityColumns == 24 ? full : compact;
        auto const optHintBox = findTextCells(rendered.screen, expectedHint);
        auto const optActivityBox = findTextCells(rendered.screen, "Partial import");
        REQUIRE(optHintBox);
        REQUIRE(optActivityBox);
        CHECK(optActivityBox->x_max < optHintBox->x_min);
        CHECK(optHintBox->x_min + cellWidth(expectedHint) == columns);

        if (activityColumns == 23)
        {
          CHECK_FALSE(rendered.text.contains(full));
        }
      }
    }
  }

  TEST_CASE("DetailSections - tags belong to Metadata independently of Audio Properties")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const track = rt::TrackRow{.title = "Title", .tags = {"favourite"}, .codec = AudioCodec::Flac};

    for (bool const metadataExpanded : {false, true})
    {
      for (bool const audioExpanded : {false, true})
      {
        auto headers = std::array<ftxui::Box, 2>{};
        auto const rendered = renderElement(
          detailPane(catalog,
                     &track,
                     {},
                     40,
                     nullptr,
                     0,
                     {.sections = {.expanded = {metadataExpanded, audioExpanded}}, .headerBoxes = &headers}),
          40,
          20);
        auto const optTags = findTextCells(rendered.screen, "favourite");
        CHECK(optTags.has_value() == metadataExpanded);

        if (metadataExpanded)
        {
          REQUIRE(optTags);
          CHECK(optTags->y_min > headers[0].y_max);
          CHECK(optTags->y_max < headers[1].y_min);
        }
      }
    }
  }

  TEST_CASE("DetailSections - selecting an offscreen header reveals it and folding preserves identity")
  {
    auto const track = rt::TrackRow{
      .title = "Title",
      .artist = "Artist",
      .composer = std::string(400, 'x'),
      .tags = {"favourite"},
      .sampleRate = 44100,
      .channels = 2,
      .bitDepth = 16,
      .codec = AudioCodec::Flac,
    };
    auto regions = PanelMouseRegions{};
    auto headers = std::array<ftxui::Box, 2>{};
    auto options = DetailPaneOptions{.headerBoxes = &headers, .focused = true};
    auto const render = [&]
    {
      return renderElement(detailPane(ao::test::englishMessageCatalog(), &track, {}, 40, &regions, 0, options), 40, 10);
    };
    auto const top = render();
    CHECK(top.text.contains("Metadata"));
    CHECK(headers[1].y_min > regions.navigationBox.y_max);
    options.sections.selected = 1;
    options.sections.revealSelected = true;
    auto const audio = render();
    CHECK(headers[1].y_min >= regions.navigationBox.y_min);
    CHECK(headers[1].y_max <= regions.navigationBox.y_max);
    CHECK(audio.text.contains("FLAC"));
    checkInteractiveSurface(audio.screen.PixelAt(headers[1].x_min, headers[1].y_min));
    options.sections.selected = headers.size();
    auto const invalidSelection = render();
    CHECK(invalidSelection.text.contains("Metadata"));
    CHECK(headers[1].y_min > regions.navigationBox.y_max);
    options.sections.selected = 1;
    options.sections.expanded = {false, true};
    auto const folded = render();
    CHECK(folded.text.contains("Title — Artist"));
    CHECK(folded.text.contains("Audio Properties"));
    CHECK(folded.text.contains("44100 Hz"));
    CHECK_FALSE(folded.text.contains("xxxx"));
  }
} // namespace ao::tui::test
