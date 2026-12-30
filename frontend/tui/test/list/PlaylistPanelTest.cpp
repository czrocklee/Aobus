// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/list/PlaylistPanel.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/list/SmartListEditor.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/ListMutation.h>
#include <ao/uimodel/library/track/ListMembershipChoices.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace ao::tui::test
{
  namespace
  {
    using ftxui::Event;
    using ftxui::Mouse;
    using i18n::requiredText;
    using i18n::SharedMessageId;
    using i18n::TuiMessageId;
    using uimodel::ListMembershipScope;

    PlaylistPanel scrollingPanel()
    {
      auto panel = PlaylistPanel{.trackCount = 1, .selectionLabel = "Song"};

      for (std::uint32_t id = 1; id <= 30; ++id)
      {
        panel.choices.push_back({
          .target = {.listId = ListId{id}, .name = std::format("Row{}", id), .tag = "live"},
          .scope = ListMembershipScope::Eligible,
        });
      }

      return panel;
    }

    Event pressAt(RenderedElement const& frame,
                  std::string_view const label,
                  decltype(Mouse::Left) const button = Mouse::Left)
    {
      auto const optBox = findTextCells(frame.screen, label);
      REQUIRE(optBox);
      return Event::Mouse("", {.button = button, .motion = Mouse::Pressed, .x = optBox->x_min, .y = optBox->y_min});
    }
  } // namespace

  TEST_CASE("PlaylistPanel - membership counts stay beside the right targets despite multiline and long names")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto panel = PlaylistPanel{.trackCount = 2, .selectionLabel = "Two\ntracks"};
    panel.choices = {
      {
        .target = {.listId = ListId{7}, .name = "Road\nTrip" + std::string(100, 'x'), .tag = "Road Trip"},
        .scope = ListMembershipScope::OutsideParent,
      },
      {
        .target = {.listId = ListId{8}, .name = "Jazz", .tag = "jazz"},
        .memberCount = 1,
        .scope = ListMembershipScope::Eligible,
      },
      {
        .target = {.listId = ListId{9}, .name = "Live", .tag = "live"},
        .memberCount = 2,
        .scope = ListMembershipScope::Eligible,
      },
    };
    auto const frame = renderElement(panel.render(catalog, 80, 24), 80, 24);
    INFO(frame.text);
    CHECK(frame.text.contains("Two tracks"));
    CHECK(frame.text.contains(std::format("[{}] #7 Road Trip", requiredText(catalog, TuiMessageId::PlaylistNone))));
    CHECK(frame.text.contains(R"(… · #"Road Trip")"));
    CHECK(frame.text.contains(std::format("[{}] #8 Jazz", requiredText(catalog, TuiMessageId::PlaylistPartial))));
    CHECK(frame.text.contains(std::format("[{}] #9 Live", requiredText(catalog, TuiMessageId::PlaylistAll))));
    CHECK(frame.text.contains(requiredText(catalog, SharedMessageId::PlaylistOutsideParent)));
    CHECK(panel.handle(Event::Character('j')) == PlaylistRequest::None);
    CHECK(panel.selected == 1);
    CHECK_FALSE(renderElement(panel.render(catalog, 80, 24), 80, 24)
                  .text.contains(requiredText(catalog, SharedMessageId::PlaylistOutsideParent)));
    CHECK(panel.handle(Event::Return) == PlaylistRequest::Choose);
    CHECK(panel.handle(Event::Character('N')) == PlaylistRequest::Create);
  }

  TEST_CASE("PlaylistPanel - a narrow row identifies its target but cannot add without the tag")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto panel = PlaylistPanel{.trackCount = 2, .selectionLabel = "Two tracks"};
    panel.choices = {
      {
        .target = {.listId = ListId{7}, .name = "Road" + std::string(100, 'x'), .tag = "trip"},
        .memberCount = 1,
        .scope = ListMembershipScope::Eligible,
      },
    };
    auto const narrow = renderElement(panel.render(catalog, 18, 24), 18, 24);
    INFO(narrow.text);
    CHECK(panel.handle(pressAt(narrow, "#7 Road")) == PlaylistRequest::None);
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    auto const wide = renderElement(panel.render(catalog, 80, 24), 80, 24);
    REQUIRE(wide.text.contains("[Partial] #7 Road"));
    REQUIRE(wide.text.contains("… · #trip"));
    CHECK(panel.handle(Event::Return) == PlaylistRequest::Choose);
  }

  TEST_CASE("PlaylistPanel - a clipped tag needs a graphic or a complete escape to identify it")
  {
    auto const [columns, tag, preview, needsConfirmation] =
      GENERATE(Catch::Generators::table<std::int32_t, std::string, std::string, bool>({
        {25, " \x01live", R"(#" \…)", true},
        {25, "\x01live", R"(#"\x…)", true},
        {26, "\x01live", R"(#"\x0…)", true},
        {27, "\x01live", R"(#"\x01…)", false},
        {25, "\tlive", R"(#"\t…)", false},
        {25, R"(\x01live)", R"(#"\\…)", false},
        {25, "A\x01live", R"(#"A\…)", false},
        {25, "\u034F   GOOD", "#\"\u034F  …", true},
        {25, "\uFE0F   GOOD", "#\"\uFE0F  …", true},
        {25, "\u3164\u3164GOOD", "#\"\u3164…", true},
        {26, "\u034F\x01live", "#\"\u034F\\x0…", true},
        {27, "\u034F\x01live", "#\"\u034F\\x01…", false},
        {27, "\u034F   GOOD", "#\"\u034F   G…", false},
      }));
    CAPTURE(columns, preview);
    auto panel = PlaylistPanel{.trackCount = 1, .selectionLabel = "Song"};
    panel.choices = {
      {.target = {.listId = ListId{1}, .name = "A", .tag = tag}, .scope = ListMembershipScope::Eligible},
    };
    auto const frame = renderElement(panel.render(ao::test::englishMessageCatalog(), columns, 24), columns, 24);
    REQUIRE(frame.text.contains(preview));
    REQUIRE(panel.handle(Event::Return) == PlaylistRequest::Choose);
    CHECK(std::ranges::contains(panel.listsWithoutTagPreview, ListId{1}) == needsConfirmation);
  }

  TEST_CASE("PlaylistPanel - a short chooser keeps navigation and creation available beside parent warnings")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto panel = PlaylistPanel{.trackCount = 1, .selectionLabel = "Song"};
    panel.choices = {
      {.target = {.listId = ListId{1}, .name = "Tour", .tag = "live"}, .scope = ListMembershipScope::Eligible},
      {.target = {.listId = ListId{2}, .name = "Limited", .tag = "road"}, .scope = ListMembershipScope::OutsideParent},
      {.target = {.listId = ListId{3}, .name = "Broken", .tag = "trip"}, .scope = ListMembershipScope::Unavailable},
    };
    auto const draw = [&] { return renderElement(panel.render(catalog, 34, 12), 34, 12); };
    REQUIRE(draw().text.contains("Tour"));
    REQUIRE(panel.handle(Event::ArrowDown) == PlaylistRequest::None);
    auto const blocked = draw();
    INFO(blocked.text);
    REQUIRE(blocked.text.contains("Limited"));
    REQUIRE(blocked.text.contains("Some tracks are outside"));
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);

    SECTION("keyboard and mouse can leave the blocked destination")
    {
      REQUIRE(panel.handle(Event::ArrowDown) == PlaylistRequest::None);
      REQUIRE(panel.selected == 2);
      auto const broken = draw();
      INFO(broken.text);
      CHECK(broken.text.contains(requiredText(catalog, SharedMessageId::SmartListInvalidFilter)));
      CHECK_FALSE(broken.text.contains("Some tracks are outside"));
      CHECK_FALSE(broken.text.contains("[None] #3"));
      CHECK(panel.handle(pressAt(broken, "Broken")) == PlaylistRequest::None);
      CHECK(panel.handle(pressAt(draw(), "Broken", Mouse::WheelUp)) == PlaylistRequest::None);
      CHECK(panel.selected == 1);
    }

    SECTION("creation remains available without resizing")
    {
      CHECK(panel.handle(Event::Character('N')) == PlaylistRequest::Create);
    }
  }

  TEST_CASE("PlaylistPanel - only destinations visible in the last frame accept buffered Enter")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto panel = scrollingPanel();
    auto const draw = [&] { return renderElement(panel.render(catalog, 34, 14), 34, 14); };
    auto const first = draw();
    REQUIRE(first.text.contains("Row2"));

    SECTION("fast navigation to a visible destination")
    {
      REQUIRE(panel.handle(Event::ArrowDown) == PlaylistRequest::None);
      CHECK(panel.handle(Event::Return) == PlaylistRequest::Choose);
      CHECK(panel.selected == 1);
    }

    SECTION("page down needs a new frame before adding")
    {
      REQUIRE(panel.handle(Event::PageDown) == PlaylistRequest::None);
      auto const& destination = panel.choices.at(panel.selected).target.name;
      REQUIRE_FALSE(first.text.contains(destination));
      CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
      REQUIRE(draw().text.contains(destination));
      CHECK(panel.handle(Event::Return) == PlaylistRequest::Choose);
    }
  }

  TEST_CASE("PlaylistPanel - removal waits for the complete impact warning even on a narrow terminal")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto panel = PlaylistPanel{
      .removing = true,
      .selectionLabel = "Song",
      .target = {.listId = ListId{7}, .name = "Trip", .tag = "live"},
    };
    panel.show(PlaylistPage::Confirm);
    auto const clipped = renderElement(panel.render(catalog, 18, 13), 18, 13);
    INFO(clipped.text);
    CHECK(panel.handle(pressAt(clipped, "Enter Remove")) == PlaylistRequest::None);
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    auto const full = renderElement(panel.render(catalog, 18, 24), 18, 24);
    INFO(full.text);
    CHECK(full.text.contains("positions"));
    CHECK(full.text.contains("Playlist?"));
    CHECK(panel.handle(Event::Return) == PlaylistRequest::Submit);
  }

  TEST_CASE("PlaylistPanel - a shared tag is visible in full even when the List name is shortened")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto panel = PlaylistPanel{
      .shared = true,
      .selectionLabel = "Song",
      .target = {.listId = ListId{7}, .name = std::string(100, 'x'), .tag = std::string(30, 'y') + "end"},
    };
    panel.show(PlaylistPage::Confirm);
    auto const frame = renderElement(panel.render(catalog, 34, 24), 34, 24);
    INFO(frame.text);
    CHECK(frame.text.contains("xxx…"));
    CHECK(frame.text.contains("yyyend"));
    CHECK(frame.text.contains("scope."));
    CHECK(panel.handle(Event::Return) == PlaylistRequest::Submit);
  }

  TEST_CASE("PlaylistPanel - long shared removal waits for the last tag page to be painted")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto panel = PlaylistPanel{
      .removing = true,
      .shared = true,
      .selectionLabel = "Song",
      .target = {.listId = ListId{7}, .name = "Trip", .tag = "head" + std::string(4088, 'x') + "tail"},
    };
    panel.show(PlaylistPage::Confirm);
    auto const draw = [&] { return renderElement(panel.render(catalog, 80, 24), 80, 24); };
    auto const first = draw();
    INFO(first.text);
    REQUIRE(first.text.contains("#head"));
    CHECK_FALSE(first.text.contains("tail"));
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    REQUIRE(draw().text.contains("#head"));
    CHECK(panel.handle(pressAt(first, "PgDn")) == PlaylistRequest::None);
    CHECK(panel.handle(Event::End) == PlaylistRequest::None);
    auto const second = draw();
    REQUIRE(second.text.contains("PgUp 2/"));
    CHECK(panel.handle(pressAt(second, "PgUp", Mouse::WheelUp)) == PlaylistRequest::None);
    REQUIRE(draw().text.contains("#head"));
    auto const stale = pressAt(first, "Enter Remove");
    REQUIRE(panel.handle(Event::End) == PlaylistRequest::None);
    CHECK(panel.handle(stale) == PlaylistRequest::None);
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    auto pendingPtr = panel.render(catalog, 80, 24);
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    auto const last = renderElement(std::move(pendingPtr), 80, 24);
    INFO(last.text);
    REQUIRE(last.text.contains("tail"));
    CHECK(last.text.contains("Song"));
    CHECK(last.text.contains("#7 Trip"));
    CHECK(last.text.contains("scope."));
    CHECK(last.text.contains(requiredText(catalog, SharedMessageId::PlaylistRemoveImpact)));
    CHECK(panel.handle(Event::Return) == PlaylistRequest::Submit);

    SECTION("resizing resets the decision even if the panel width stays capped")
    {
      REQUIRE(renderElement(panel.render(catalog, 100, 24), 100, 24).text.contains("#head"));
      REQUIRE(panel.handle(Event::End) == PlaylistRequest::None);
      REQUIRE(renderElement(panel.render(catalog, 100, 24), 100, 24).text.contains("tail"));
      CHECK(renderElement(panel.render(catalog, 101, 24), 101, 24).text.contains("#head"));
      CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    }

    SECTION("a new question starts over")
    {
      panel.show(PlaylistPage::Confirm);
      CHECK(draw().text.contains("#head"));
      CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    }
  }

  TEST_CASE("PlaylistPanel - every page exposes the literal tag even across spaces and a long joined sequence")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto tag = std::string{"start  "};

    for (std::int32_t index = 0; index < 60; ++index)
    {
      tag += "木\u200D";
    }

    tag += "林  middle  " + std::string(172, 'x') + "  end";
    auto panel = PlaylistPanel{.selectionLabel = "Song", .target = {.listId = ListId{7}, .name = "Mix", .tag = tag}};
    panel.show(PlaylistPage::Confirm);
    auto const draw = [&] { return renderElement(panel.render(catalog, 34, 12), 34, 12); };
    auto frame = draw();
    REQUIRE(frame.text.contains("start  木"));
    bool sawMiddle = false;

    for (std::int32_t page = 0; page < 10 && !frame.text.contains("end\""); ++page)
    {
      INFO(frame.text);
      REQUIRE(panel.handle(Event::Return) == PlaylistRequest::None);
      REQUIRE(panel.handle(Event::PageDown) == PlaylistRequest::None);
      frame = draw();
      sawMiddle = sawMiddle || frame.text.contains("middle");
    }

    CHECK(sawMiddle);
    REQUIRE(frame.text.contains("end\""));
    CHECK(panel.handle(Event::Return) == PlaylistRequest::Submit);
  }

  TEST_CASE("PlaylistPanel - a long retry diagnostic leaves room for tag paging and a terminal failure")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto panel = PlaylistPanel{
      .created = true,
      .selectionLabel = "Selection",
      .message = "Diagnostic " + std::string(4096, 'x'),
      .target = {.listId = ListId{8}, .name = "Road", .tag = std::string(59936, 'a') + std::string(64, 'z')},
    };
    panel.show(PlaylistPage::Retry);
    auto const draw = [&] { return renderElement(panel.render(catalog, 240, 90), 240, 90); };
    auto const first = draw();
    REQUIRE(first.text.contains("Diagnostic"));
    CHECK(first.text.contains("Created Road"));
    CHECK(panel.handle(pressAt(first, "Enter Retry")) == PlaylistRequest::None);
    REQUIRE(panel.handle(Event::PageDown) == PlaylistRequest::None);
    REQUIRE(draw().text.contains("PgUp 2/"));
    REQUIRE(panel.handle(Event::PageUp) == PlaylistRequest::None);
    REQUIRE(draw().text.contains("#aaaa"));
    REQUIRE(panel.handle(Event::End) == PlaylistRequest::None);
    auto const last = draw();
    REQUIRE(last.text.contains("zzzzz"));
    CHECK(panel.handle(pressAt(last, "Enter Retry")) == PlaylistRequest::Submit);
    panel.show(PlaylistPage::Failed);
    auto const failed = renderElement(panel.render(catalog, 80, 24), 80, 24);
    CHECK(failed.text.contains("Diagnostic"));
    CHECK(failed.text.contains("#8 Road"));
    CHECK_FALSE(failed.text.contains("PgDn"));
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
  }

  TEST_CASE("PlaylistPanel - the receipt only offers opening a reachable Playlist")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto panel = PlaylistPanel{
      .selectionLabel = "Selection",
      .message = "Changed: 1. Current: 0.",
      .target = {.listId = ListId{9}, .name = "Tour" + std::string(4096, 'x'), .tag = std::string(4096, 't')},
    };
    panel.show(PlaylistPage::Added);
    auto const draw = [&] { return renderElement(panel.render(catalog, 80, 24), 80, 24); };
    auto const receipt = draw();
    auto const open = requiredText(catalog, SharedMessageId::PlaylistOpen);
    CHECK(receipt.text.contains(panel.message));
    CHECK(receipt.text.contains("#9 Tour"));
    CHECK_FALSE(receipt.text.contains(open));
    CHECK(panel.handle(Event::Character('o')) == PlaylistRequest::None);
    CHECK(panel.handle(Event::Return) == PlaylistRequest::Cancel);
    CHECK(panel.handle(Event::Escape) == PlaylistRequest::Cancel);
    panel.canOpen = true;
    panel.show(PlaylistPage::Added);
    CHECK(panel.handle(Event::Character('o')) == PlaylistRequest::None);
    auto const reachable = draw();
    CHECK(panel.handle(pressAt(reachable, open)) == PlaylistRequest::Open);
    CHECK(panel.handle(Event::Character('o')) == PlaylistRequest::Open);
  }

  TEST_CASE("PlaylistPanel - scrolling invalidates old hits and a click chooses the visible row, not its screen offset")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto panel = scrollingPanel();
    auto const draw = [&] { return renderElement(panel.render(catalog, 34, 14), 34, 14); };
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    auto const first = draw();
    REQUIRE_FALSE(first.text.contains("Row30"));
    auto const wheel = pressAt(first, "Row1", Mouse::WheelDown);
    auto const stale = pressAt(first, "Row1");
    REQUIRE(panel.handle(wheel) == PlaylistRequest::None);
    CHECK(panel.selected == 1);
    CHECK(panel.handle(stale) == PlaylistRequest::None);
    REQUIRE(panel.handle(Event::End) == PlaylistRequest::None);
    CHECK(panel.handle(Event::Return) == PlaylistRequest::Create);
    REQUIRE(panel.handle(Event::Character('k')) == PlaylistRequest::None);
    auto const last = draw();
    INFO(last.text);
    REQUIRE(last.text.contains("Row30"));
    auto const click = pressAt(last, "Row29");
    CHECK(panel.handle(click) == PlaylistRequest::Choose);
    CHECK(panel.selected == 28);
    CHECK(panel.handle(click) == PlaylistRequest::None);
    CHECK(panel.handle(Event::Home) == PlaylistRequest::None);
    CHECK(panel.selected == 0);
    auto const create = pressAt(draw(), requiredText(catalog, SharedMessageId::PlaylistCreateAndAdd));
    CHECK(panel.handle(create) == PlaylistRequest::Create);
    auto const cancel = pressAt(draw(), std::format("Esc {}", requiredText(catalog, SharedMessageId::CommonCancel)));
    CHECK(panel.handle(cancel) == PlaylistRequest::Cancel);
  }

  TEST_CASE("PlaylistPanel - shared creation keeps the editor and confirmation shortcuts legible at 80 by 24")
  {
    auto const* locale = GENERATE("fr", "de", "es");
    CAPTURE(locale);
    auto const catalog = ao::test::messageCatalog(locale);
    auto editor = SmartListEditor{catalog, ListEditorMode::NewPlaylist, rt::ListDraft{}};
    editor.setPlaylistSelection("Song");
    REQUIRE(editor.tryHandleEvent(Event::Character("live")));
    auto const draft = renderElement(editor.renderModal(80, 24), 80, 24);
    CHECK(draft.text.contains(std::format("Ctrl-S {}", requiredText(catalog, SharedMessageId::CommonSave))));
    REQUIRE(editor.tryHandleEvent(Event::CtrlS));
    REQUIRE(editor.takeRequest() == ListEditorRequest::Submit);

    auto panel = PlaylistPanel{.shared = true, .selectionLabel = "Song", .target = {.name = "live", .tag = "live"}};
    panel.show(PlaylistPage::Confirm);
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    auto const narrow = renderElement(panel.render(catalog, 34, 24), 34, 24);
    CHECK(panel.handle(pressAt(narrow, "Enter")) == PlaylistRequest::None);
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    auto const confirm = renderElement(panel.render(catalog, 80, 24), 80, 24);
    INFO(confirm.text);
    auto const action = std::format("Enter {}", requiredText(catalog, SharedMessageId::PlaylistCreateAndAdd));
    CHECK(confirm.text.contains(std::format("Esc {}", requiredText(catalog, SharedMessageId::CommonCancel))));
    CHECK(confirm.text.contains("#live"));
    auto const click = pressAt(confirm, action);
    CHECK(panel.handle(click) == PlaylistRequest::Submit);
    auto const previous = renderElement(panel.render(catalog, 80, 24), 80, 24);
    auto const stale = pressAt(previous, action);
    panel.show(PlaylistPage::Retry);
    CHECK(panel.handle(stale) == PlaylistRequest::None);
    CHECK(panel.handle(Event::Return) == PlaylistRequest::None);
    auto const retry = renderElement(panel.render(catalog, 80, 24), 80, 24);
    CHECK(retry.text.contains(requiredText(catalog, SharedMessageId::PlaylistRetry)));
    CHECK(panel.handle(Event::Return) == PlaylistRequest::Submit);
    panel.show(PlaylistPage::Saving);
    CHECK(panel.handle(Event::Escape) == PlaylistRequest::None);
  }
} // namespace ao::tui::test
