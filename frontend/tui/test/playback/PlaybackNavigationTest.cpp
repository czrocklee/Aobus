// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "tui/command/Command.h"
#include "tui/command/GoToMenu.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/playback/PlaybackMetadataHitRegions.h"
#include "tui/playback/PlaybackPanel.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/edit/TrackEditController.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackEvents.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/screen/box.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <variant>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    void submitNavigation(EventController& events, std::string_view const command)
    {
      REQUIRE(events.tryHandleEvent(ftxui::Event::Character(":")));

      for (char const character : command)
      {
        REQUIRE(events.tryHandleEvent(ftxui::Event::Character(std::string{character})));
      }

      REQUIRE(events.tryHandleEvent(ftxui::Event::Return));
    }

    RenderedElement renderPlaybackMetadata(rt::PlaybackTransportSnapshot const& state,
                                           PlaybackMetadataHitRegions& hit,
                                           std::int32_t const columns,
                                           std::array<bool, 3> const& hovered = {})
    {
      return renderElement(playbackBar(ao::test::englishMessageCatalog(),
                                       {
                                         .playbackState = &state,
                                         .metadataHitRegions = &hit,
                                         .titleHovered = hovered[0],
                                         .artistHovered = hovered[1],
                                         .albumHovered = hovered[2],
                                         .terminalColumns = columns,
                                       }),
                           columns,
                           1);
    }
  } // namespace

  TEST_CASE("LibraryController - artist links escape literal metadata and preserve filtered history")
  {
    auto fixture = EventControllerFixture{};
    auto const artist = std::string{R"(A "quoted" artist\with slash; B)"};
    auto const target = fixture.addTrack(library::test::TrackSpec{.title = "Target", .artist = artist});
    fixture.addTrack(library::test::TrackSpec{.title = "Other", .artist = "Someone else"});
    auto library = fixture.makeLibrary();
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Songs));
    library.setFilterDraft({.text = "First"});
    REQUIRE(library.applyFilter());
    library.toggleVisualSelection();
    auto const previousView = library.activeViewId();
    auto const previousFilter = fixture.runtime.views().trackListState(previousView).filterExpression;

    REQUIRE(library.navigateToArtist(artist));

    CHECK(library.currentListId() == rt::kAllTracksListId);
    REQUIRE(library.tracks().size() == 1);
    CHECK(library.tracks().front().id == target);
    CHECK_FALSE(library.isVisualSelectionActive());
    CHECK(library.markedIds().empty());
    CHECK(fixture.runtime.views().trackListState(previousView).filterExpression == previousFilter);
    REQUIRE(library.navigateHistory(false));
    CHECK(library.activeViewId() == previousView);
    CHECK(library.filterDraft() == "First");
    CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Songs));
    REQUIRE(library.tracks().size() == 1);
    CHECK(library.tracks().front().title == "First");
    REQUIRE(library.navigateHistory(true));
    REQUIRE(library.tracks().size() == 1);
    CHECK(library.tracks().front().id == target);
  }

  TEST_CASE("LibraryController - album links reveal the subject in album groups and restore the previous view")
  {
    auto fixture = EventControllerFixture{};
    auto const target = fixture.addTrack(library::test::TrackSpec{.title = "Target", .album = "Another album"});
    auto library = fixture.makeLibrary();
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Songs));
    library.setFilterDraft({.text = "First"});
    REQUIRE(library.applyFilter());
    auto const previousView = library.activeViewId();
    auto const previousFilter = fixture.runtime.views().trackListState(previousView).filterExpression;

    REQUIRE(library.revealTrackGroup(target, rt::BuiltinPreset::Albums));

    CHECK(library.currentListId() == rt::kAllTracksListId);
    CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    CHECK(library.filterDraft().empty());
    CHECK(library.tracks().size() == 3);
    REQUIRE(library.selectedTrackRow() != nullptr);
    CHECK(library.selectedTrackRow()->id == target);
    CHECK(library.sections().size() == 2);
    REQUIRE(library.navigateHistory(false));
    CHECK(library.activeViewId() == previousView);
    CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Songs));
    CHECK(library.filterDraft() == "First");
    CHECK(fixture.runtime.views().trackListState(previousView).filterExpression == previousFilter);
  }

  TEST_CASE("LibraryController - absent metadata targets leave navigation and marks untouched")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    library.toggleVisualSelection();
    auto const workspace = fixture.runtime.workspace().snapshot();
    auto const marks = library.markedIds();

    CHECK_FALSE(library.navigateToArtist(""));
    CHECK_FALSE(library.revealTrackGroup(kInvalidTrackId, rt::BuiltinPreset::Albums));
    CHECK_FALSE(library.revealTrackGroup(TrackId{999999}, rt::BuiltinPreset::Albums));

    CHECK(fixture.runtime.workspace().snapshot() == workspace);
    CHECK(library.isVisualSelectionActive());
    CHECK(library.markedIds() == marks);
  }

  TEST_CASE("PlaybackPanel - metadata links follow painted text at normal and constrained widths")
  {
    auto state = rt::PlaybackTransportSnapshot{
      .nowPlaying = {.trackId = TrackId{42}, .title = "曲目 Title", .artist = "藝人 Artist", .album = "專輯 Album"},
    };
    auto hit = PlaybackMetadataHitRegions{};

    struct WidthCase final
    {
      std::int32_t columns{};
      std::array<std::string_view, 3> paintedFields;
    };
    auto const cases = std::array{
      WidthCase{140, {"曲目 Title", "藝人 Artist", "專輯 Album"}},
      WidthCase{80, {"曲目 Title", "藝人 Arti…", "專…"}},
      WidthCase{48, {"曲目…", "藝…", ""}},
      WidthCase{24, {"", "", ""}},
    };

    for (auto const& widthCase : cases)
    {
      auto const columns = widthCase.columns;
      CAPTURE(columns);
      auto const rendered = renderPlaybackMetadata(state, hit, columns);
      INFO(rendered.text);
      CHECK(hit.nowPlaying == state.nowPlaying);
      auto const boxes = std::array{hit.title, hit.artist, hit.album};

      for (std::size_t field = 0; field < boxes.size(); ++field)
      {
        auto const& box = boxes[field];
        REQUIRE(box.IsEmpty() == widthCase.paintedFields[field].empty());

        if (box.IsEmpty())
        {
          continue;
        }

        auto const optPainted = findTextCells(rendered.screen, widthCase.paintedFields[field]);
        REQUIRE(optPainted);
        CHECK(box.x_min == optPainted->x_min);
        CHECK(box.x_max == optPainted->x_max);
        CHECK(box.y_min == optPainted->y_min);
        CHECK(box.y_max == optPainted->y_max);
        REQUIRE(box.x_min >= 0);
        REQUIRE(box.x_max < columns);
        REQUIRE(box.y_min == 0);
        REQUIRE(box.y_max == 0);
        CHECK_FALSE(rendered.screen.PixelAt(box.x_min, box.y_min).underlined);
      }

      if (columns >= 80)
      {
        REQUIRE_FALSE(hit.title.IsEmpty());
        REQUIRE_FALSE(hit.artist.IsEmpty());
        REQUIRE_FALSE(hit.album.IsEmpty());
        CHECK(hit.title.x_max < hit.artist.x_min);
        CHECK(hit.artist.x_max < hit.album.x_min);
        CHECK(rendered.screen.PixelAt(hit.title.x_min, 0).bold);
        CHECK_FALSE(rendered.screen.PixelAt(hit.artist.x_min, 0).bold);
        checkSecondaryText(rendered.screen.PixelAt(hit.artist.x_min, 0));
        checkSecondaryText(rendered.screen.PixelAt(hit.album.x_min, 0));
        CHECK_FALSE(rendered.screen.PixelAt(hit.album.x_min, 0).bold);
        CHECK(rendered.text.contains(" · "));
        CHECK(rendered.text.contains(" / "));
      }
    }

    state.nowPlaying = {};
    auto const idle = renderPlaybackMetadata(state, hit, 140);
    CHECK_FALSE(idle.text.empty());
    CHECK(hit.title.IsEmpty());
    CHECK(hit.artist.IsEmpty());
    CHECK(hit.album.IsEmpty());
    state.nowPlaying = {.trackId = TrackId{43}, .title = "Title only"};
    auto const sparse = renderPlaybackMetadata(state, hit, 140);
    CHECK(sparse.text.contains("Title only"));
    CHECK_FALSE(hit.title.IsEmpty());
    CHECK(hit.artist.IsEmpty());
    CHECK(hit.album.IsEmpty());
  }

  TEST_CASE("PlaybackPanel - separators distinguish artist-only and album-only links with the same name")
  {
    auto regions = HitRegions{};
    auto& hit = regions.playbackMetadata;

    for (auto const columns : {80, 140})
    {
      auto state = rt::PlaybackTransportSnapshot{
        .nowPlaying = {.trackId = TrackId{42}, .title = "Title", .artist = "Echo"},
      };
      auto const artist = renderPlaybackMetadata(state, hit, columns);
      REQUIRE(artist.text.contains("Title · Echo"));
      REQUIRE_FALSE(hit.title.IsEmpty());
      REQUIRE_FALSE(hit.artist.IsEmpty());
      CHECK(hit.album.IsEmpty());
      auto const linkColumn = hit.artist.x_min;
      REQUIRE(linkColumn == hit.title.x_max + 4);
      CHECK(regions.hitTestButton(linkColumn, 0).hoveredButton == HoveredButton::PlaybackArtist);
      checkSecondaryText(artist.screen.PixelAt(linkColumn - 2, 0));

      state.nowPlaying = {.trackId = TrackId{42}, .title = "Title", .album = "Echo"};
      auto const album = renderPlaybackMetadata(state, hit, columns);
      REQUIRE(album.text.contains("Title / Echo"));
      REQUIRE_FALSE(hit.title.IsEmpty());
      REQUIRE_FALSE(hit.album.IsEmpty());
      CHECK(hit.artist.IsEmpty());
      CHECK(hit.album.x_min == linkColumn);
      CHECK(regions.hitTestButton(linkColumn, 0).hoveredButton == HoveredButton::PlaybackAlbum);
      checkSecondaryText(album.screen.PixelAt(linkColumn - 2, 0));
    }
  }

  TEST_CASE("PlaybackPanel - long artist and album values yield space to the track title")
  {
    auto const state = rt::PlaybackTransportSnapshot{
      .nowPlaying =
        {
          .trackId = TrackId{42},
          .title = "A distinctive track title that should stay readable",
          .artist = std::string(200, 'A'),
          .album = std::string(200, 'B'),
        },
    };
    auto hit = PlaybackMetadataHitRegions{};
    auto const rendered = renderPlaybackMetadata(state, hit, 180);
    INFO(rendered.text);
    CHECK(rendered.text.contains(state.nowPlaying.title));
    CHECK_FALSE(rendered.text.contains(state.nowPlaying.artist));
    CHECK_FALSE(rendered.text.contains(state.nowPlaying.album));
    REQUIRE_FALSE(hit.artist.IsEmpty());
    REQUIRE_FALSE(hit.album.IsEmpty());
    CHECK(hit.title.x_max < hit.artist.x_min);
    CHECK(hit.artist.x_max < hit.album.x_min);
  }

  TEST_CASE("PlaybackPanel - hover highlights only its painted metadata target")
  {
    auto const state = rt::PlaybackTransportSnapshot{
      .nowPlaying = {.trackId = TrackId{42}, .title = "Title", .artist = "Artist", .album = "Album"},
    };
    auto regions = HitRegions{};
    auto const normal = renderPlaybackMetadata(state, regions.playbackMetadata, 140);
    auto const targets =
      std::array{HoveredButton::PlaybackTitle, HoveredButton::PlaybackArtist, HoveredButton::PlaybackAlbum};

    for (std::size_t index = 0; index < targets.size(); ++index)
    {
      auto hovered = std::array<bool, 3>{};
      hovered[index] = true;
      auto const rendered = renderPlaybackMetadata(state, regions.playbackMetadata, 140, hovered);
      auto const boxes =
        std::array{regions.playbackMetadata.title, regions.playbackMetadata.artist, regions.playbackMetadata.album};
      CHECK(rendered.text == normal.text);
      CHECK(regions.hitTestButton(boxes[index].x_min, 0).hoveredButton == targets[index]);
      CHECK(regions.hitTestButton(boxes[index].x_min, 0, {.isOverlayActive = true}).hoveredButton ==
            HoveredButton::None);
      CHECK(regions.hitTestButton(boxes[index].x_min, 0, {.isTextInputActive = true}).hoveredButton ==
            HoveredButton::None);

      for (std::size_t field = 0; field < boxes.size(); ++field)
      {
        auto const& pixel = rendered.screen.PixelAt(boxes[field].x_min, 0);

        checkInteractiveSurface(pixel, field == index);
      }

      CHECK(regions.hitTestButton(boxes[0].x_max + 1, 0).hoveredButton == HoveredButton::None);
    }

    regions.clearFrameLocalRows();
    CHECK(regions.hitTestButton(5, 0).hoveredButton == HoveredButton::None);
  }

  TEST_CASE("EventController - playback metadata mouse and command navigation agree")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.addReadyAudioProvider();
    auto& playback = fixture.runtime.playback();
    auto const target = library.tracks().front().id;
    REQUIRE(playback.commands().startFromView(library.activeViewId(), target));
    REQUIRE(fixture.tryWaitForPlayback(target));
    library.setFilterDraft({.text = "Second"});
    REQUIRE(library.applyFilter());
    auto const previousView = library.activeViewId();
    auto const previousFilter = fixture.runtime.views().trackListState(previousView).filterExpression;
    auto const rendered =
      renderPlaybackMetadata(playback.snapshot().transport, fixture.hitRegions.playbackMetadata, 140);
    INFO(rendered.text);

    SECTION("Title click reveals the playback subject")
    {
      REQUIRE(events.tryHandleEvent(clickBox(fixture.hitRegions.playbackMetadata.title)));
      fixture.executor->drain();
      REQUIRE(library.selectedTrackRow() != nullptr);
      CHECK(library.selectedTrackRow()->id == target);
    }

    SECTION("Artist click navigates all tracks")
    {
      REQUIRE(events.tryHandleEvent(clickBox(fixture.hitRegions.playbackMetadata.artist)));
      CHECK(library.filterDraft() == "$artist = \"Artist\"");
      CHECK(library.tracks().size() == 2);
    }

    SECTION("Artist command navigates all tracks")
    {
      submitNavigation(events, "artist");
      CHECK(library.filterDraft() == "$artist = \"Artist\"");
      CHECK(library.tracks().size() == 2);
    }

    SECTION("Album click reveals the album group")
    {
      REQUIRE(events.tryHandleEvent(clickBox(fixture.hitRegions.playbackMetadata.album)));
      CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Albums));
      REQUIRE(library.selectedTrackRow() != nullptr);
      CHECK(library.selectedTrackRow()->id == target);
    }

    SECTION("Album command reveals the album group")
    {
      submitNavigation(events, "album");
      CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Albums));
      REQUIRE(library.selectedTrackRow() != nullptr);
      CHECK(library.selectedTrackRow()->id == target);
    }

    CHECK(playback.snapshot().transport.nowPlaying.trackId == target);
    REQUIRE(library.navigateHistory(false));
    CHECK(library.activeViewId() == previousView);
    CHECK(library.filterDraft() == "Second");
    CHECK(fixture.runtime.views().trackListState(previousView).filterExpression == previousFilter);
  }

  TEST_CASE("EventController - queued g t reveals the playback source after pause but not after stop")
  {
    auto const stopFirst = GENERATE(false, true);
    auto fixture = EventControllerFixture{};
    auto const source = fixture.addList("Source");
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    openList(library, source);
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    auto const occurrence = playback.snapshot().transport.occurrenceId;
    auto const target = playback.snapshot().transport.nowPlaying.trackId;
    REQUIRE(occurrence.value != 0);
    openList(library, rt::kAllTracksListId);
    auto reveals = std::vector<rt::PlaybackRevealTrackRequest>{};
    auto const revealSub = playback.events().onRevealTrackRequested(
      [&reveals](rt::PlaybackRevealTrackRequest const& request) { reveals.push_back(request); });

    REQUIRE(events.tryHandleEvent(ftxui::Event::Character('g')));
    {
      auto const snapshotSub = playback.events().onSnapshot(
        [&](rt::PlaybackSnapshot const&)
        {
          if (stopFirst)
          {
            playback.commands().stop();
          }
          else
          {
            playback.commands().pause();
          }
        });
      playback.commands().setVolume(0.5F);
    }
    REQUIRE(playback.snapshot().transport.occurrenceId == occurrence);
    REQUIRE(events.tryHandleEvent(ftxui::Event::Character('t')));
    REQUIRE(fixture.shell.overlay() == Overlay::None);
    REQUIRE(reveals.empty());
    fixture.executor->drain();

    if (stopFirst)
    {
      REQUIRE(playback.snapshot().transport.nowPlaying.trackId == kInvalidTrackId);
      CHECK(reveals.empty());
      CHECK(library.currentListId() == rt::kAllTracksListId);
    }
    else
    {
      REQUIRE(reveals.size() == 1);
      CHECK(reveals.front().fromPlaybackSource);
      CHECK(reveals.front().trackId == target);
      CHECK(reveals.front().preferredListId == source);
      CHECK(library.currentListId() == source);
    }
  }

  TEST_CASE("EventController - a playing track can be revealed after a rename but not after deletion")
  {
    auto fixture = EventControllerFixture{};
    auto const forward = fixture.addList("Forward");
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    prepareSeekablePlayback(fixture, library);
    auto& runtime = fixture.runtime;
    auto const target = currentPlayback(fixture).transport.nowPlaying.trackId;
    enterQuickFilter(events, "Second");
    openList(library, forward);
    REQUIRE(library.navigateHistory(false));
    REQUIRE(library.canNavigateForward());
    REQUIRE(library.filterDraft() == "Second");
    auto const browsing = library.focusedTrackId();
    REQUIRE(browsing != kInvalidTrackId);
    REQUIRE(browsing != target);
    library.toggleVisualSelection();
    press(events, 'g');
    REQUIRE(canActivateGoTo(events.goToMenuState(), CommandAction::RevealCurrentTrack));

    SECTION("The playing track's title is not its identity")
    {
      rt::test::updateRuntimeTrack(
        *fixture.runtimeOwnerPtr,
        target,
        [](library::test::TrackSpec& spec) { spec.title = "Renamed"; },
        [&] { fixture.executor->drain(); });
      press(events, 't');
      CHECK(fixture.shell.overlay() == Overlay::None);
      CHECK(library.focusedTrackId() == target);
      CHECK(lastNotification(fixture) == "Revealed Renamed");
    }

    SECTION("A menu opened before deletion cannot reveal the track after publication")
    {
      REQUIRE(rt::test::runRuntimeTask(runtime, fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(target)));
      fixture.executor->drain();
      REQUIRE(currentPlayback(fixture).transport.nowPlaying.trackId == target);
      press(events, 't');
      CHECK(fixture.shell.overlay() == Overlay::GoTo);
      CHECK_FALSE(canActivateGoTo(events.goToMenuState(), CommandAction::RevealCurrentTrack));
    }

    SECTION("A committed deletion precedes projection refresh")
    {
      auto const menu = GENERATE(true, false);
      CAPTURE(menu);
      library.setFilterDraft({.text = "unfinished"});
      auto const before = runtime.workspace().snapshot();
      std::int32_t reveals = 0;
      auto const sub =
        runtime.playback().events().onRevealTrackRequested([&](rt::PlaybackRevealTrackRequest const&) { ++reveals; });
      rt::test::inspectBeforePublication(
        runtime,
        *fixture.executor,
        fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(target),
        [&]
        {
          REQUIRE_FALSE(runtime.library().snapshot().containsTrack(target));
          REQUIRE(currentPlayback(fixture).transport.nowPlaying.trackId == target);

          if (menu)
          {
            press(events, 't');
            CHECK(fixture.shell.overlay() == Overlay::GoTo);
            CHECK_FALSE(canActivateGoTo(events.goToMenuState(), CommandAction::RevealCurrentTrack));
          }
          else
          {
            REQUIRE(events.tryHandleEvent(ftxui::Event::Escape));
            enterCommand(events, "current");
            CHECK(lastNotification(fixture) == "Could not locate the current track in the library");
          }

          CHECK(runtime.workspace().snapshot() == before);
          CHECK(library.isVisualSelectionActive());
          CHECK(library.markedIds() == std::unordered_set{browsing});
          CHECK(library.filterDraft() == "unfinished");
        });
      CHECK(reveals == (menu ? 0 : 1));
      REQUIRE(library.navigateHistory(true));
      CHECK(library.currentListId() == forward);
    }
  }

  TEST_CASE("EventController - current returns to the playback list even when the track is visible elsewhere")
  {
    auto fixture = EventControllerFixture{};
    auto const source = fixture.addList("Source");
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.addReadyAudioProvider();
    REQUIRE(library.openList(source));
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Albums));
    REQUIRE(library.tracks().size() == 2);
    auto const target = library.tracks().back().id;
    auto const sourceView = library.activeViewId();
    auto& playback = fixture.runtime.playback();
    REQUIRE(playback.commands().startFromView(sourceView, target));
    REQUIRE(fixture.tryWaitForPlayback(target));
    REQUIRE(library.openList(rt::kAllTracksListId));
    library.setFilterDraft({.text = "Second"});
    REQUIRE(library.applyFilter());
    REQUIRE(library.tracks().size() == 1);
    REQUIRE(library.tracks().front().id == target);
    auto const browsingView = library.activeViewId();
    auto const filter = fixture.runtime.views().trackListState(browsingView).filterExpression;

    auto const revealCurrent = [&]
    {
      submitNavigation(events, "current");
      fixture.executor->drain();
    };

    SECTION("Reuse the open source view")
    {
      revealCurrent();
      CHECK(library.activeViewId() == sourceView);
    }

    SECTION("Reopen a closed source with its saved presentation")
    {
      REQUIRE(fixture.runtime.workspace().closeView(sourceView));
      revealCurrent();
      CHECK(library.activeViewId() != sourceView);
    }

    CHECK(library.currentListId() == source);
    CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    REQUIRE_FALSE(library.sections().empty());
    CHECK(library.tracks()[library.selectedTrack()].id == target);

    // An in-place reveal should neither replace an unfinished filter draft nor
    // put another copy of the source on Back.
    library.setFilterDraft({.text = "unfinished"});
    revealCurrent();
    CHECK(library.filterDraft() == "unfinished");
    REQUIRE(library.navigateHistory(false));
    CHECK(library.activeViewId() == browsingView);
    CHECK(library.filterDraft() == "Second");
    CHECK(fixture.runtime.views().trackListState(browsingView).filterExpression == filter);
  }

  TEST_CASE("EventController - revealing a source deleted before publication keeps the browsing view and pane focus")
  {
    auto fixture = EventControllerFixture{};
    auto const source = fixture.addList("Source");
    auto const browsing = fixture.addList("Browsing");
    auto library = fixture.makeLibrary();
    auto const events = fixture.makeEvents(library);
    fixture.addReadyAudioProvider();
    auto& runtime = fixture.runtime;
    REQUIRE(library.openList(source));
    REQUIRE(library.tracks().size() == 2);
    auto const target = library.tracks().back().id;
    auto const sourceView = library.activeViewId();
    REQUIRE(runtime.playback().commands().startFromView(sourceView, target));
    REQUIRE(fixture.tryWaitForPlayback(target));
    REQUIRE(library.openList(browsing));
    auto const browsingView = library.activeViewId();
    library.toggleFocusedMark();
    auto const marked = library.tracks().front().id;
    library.moveTrackSelection(1);
    REQUIRE(library.selectedTrackRow() != nullptr);
    REQUIRE(library.selectedTrackRow()->id == target);
    library.setFilterDraft({.text = "unfinished"});
    fixture.shell.focusNavigation();

    rt::test::inspectBeforePublication(
      fixture.runtime,
      *fixture.executor,
      fixture.runtimeOwnerPtr->libraryCommands().deleteListAsync(source),
      [&]
      {
        REQUIRE_FALSE(runtime.library().snapshot().listNode(source));
        auto const projectionRes = runtime.views().findTrackListProjection(sourceView);
        REQUIRE(projectionRes);
        REQUIRE((*projectionRes)->indexOf(target));
        runtime.playback().commands().revealPlayingTrack();

        auto const feed = runtime.notifications().feed();
        REQUIRE_FALSE(feed.entries.empty());
        CHECK(feed.entries.back().severity == rt::NotificationSeverity::Warning);
        auto const* message = std::get_if<std::string>(&feed.entries.back().message);
        REQUIRE(message != nullptr);
        CHECK(message->contains("unavailable library list"));
        CHECK(fixture.shell.isNavigationFocused());
        CHECK(runtime.workspace().snapshot().activeViewId == browsingView);
        CHECK(library.activeViewId() == browsingView);
        CHECK(library.filterDraft() == "unfinished");
        REQUIRE(library.selectedTrackRow() != nullptr);
        CHECK(library.selectedTrackRow()->id == target);
        CHECK(library.markedIds() == std::unordered_set{marked});
        CHECK(runtime.views().trackListState(browsingView).selection == std::vector{marked});
      });

    CHECK(runtime.workspace().snapshot().activeViewId == browsingView);
    CHECK(library.activeViewId() == browsingView);
    CHECK(library.filterDraft() == "unfinished");
    CHECK(library.selectedTrackIds() == std::vector{marked});
  }

  TEST_CASE("LibraryController - explicit reveal to a deleted preferred view preserves Forward before publication")
  {
    auto fixture = EventControllerFixture{};
    auto const preferredList = fixture.addList("Preferred");
    auto const forwardList = fixture.addList("Forward destination");
    auto library = fixture.makeLibrary();
    auto& runtime = fixture.runtime;
    REQUIRE(library.openList(preferredList));
    auto const preferredView = library.activeViewId();
    REQUIRE(library.tracks().size() == 2);
    auto const target = library.tracks().back().id;

    REQUIRE(library.openList(rt::kAllTracksListId));
    library.setFilterDraft({.text = "First"});
    REQUIRE(library.applyFilter());
    auto const browsingView = library.activeViewId();
    REQUIRE(library.openList(forwardList));
    auto const forwardView = library.activeViewId();
    REQUIRE(library.navigateHistory(false));
    REQUIRE(library.activeViewId() == browsingView);
    REQUIRE(library.canNavigateForward());
    REQUIRE(library.tracks().size() == 1);
    auto const retained = library.tracks().front().id;
    REQUIRE(retained != target);
    auto const filter = runtime.views().trackListState(browsingView).filterExpression;
    library.setFilterDraft({.text = "unfinished"});
    auto const before = runtime.workspace().snapshot();

    rt::test::inspectBeforePublication(fixture.runtime,
                                       *fixture.executor,
                                       fixture.runtimeOwnerPtr->libraryCommands().deleteListAsync(preferredList),
                                       [&]
                                       {
                                         auto const snapshot = runtime.library().snapshot();
                                         REQUIRE_FALSE(snapshot.listNode(preferredList));
                                         REQUIRE(snapshot.containsTrack(target));
                                         auto const projectionRes =
                                           runtime.views().findTrackListProjection(preferredView);
                                         REQUIRE(projectionRes);
                                         REQUIRE((*projectionRes)->indexOf(target));

                                         auto const res = library.revealTrack(target, preferredView, preferredList);
                                         REQUIRE_FALSE(res);
                                         CHECK(res.error().code == Error::Code::NotFound);
                                         CHECK(runtime.workspace().snapshot() == before);
                                         CHECK(library.activeViewId() == browsingView);
                                         CHECK(library.filterDraft() == "unfinished");
                                         CHECK(library.selectedTrackIds() == std::vector{retained});
                                         auto const state = runtime.views().trackListState(browsingView);
                                         CHECK(state.filterExpression == filter);
                                         CHECK(state.selection == std::vector{retained});
                                         CHECK(library.canNavigateForward());
                                       });

    REQUIRE(library.navigateHistory(true));
    CHECK(library.activeViewId() == forwardView);
    CHECK(library.currentListId() == forwardList);
    CHECK_FALSE(library.canNavigateForward());
  }

  TEST_CASE("LibraryController - a vanished reveal row publishes the actual cursor and selection immediately")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& runtime = fixture.runtime;
    auto const view = library.activeViewId();
    REQUIRE(library.tracks().size() == 2);
    auto const first = library.tracks().front().id;
    auto const target = library.tracks().back().id;
    library.moveTrackSelection(1);
    library.toggleFocusedMark();
    REQUIRE(runtime.views().trackListState(view).selection == std::vector{target});
    auto remaining = std::vector<TrackId>{};

    SECTION("Empty projection after materialization")
    {
      REQUIRE(runtime.views().setFilter(view, R"($title = "Second")"));
    }

    SECTION("The installed projection still contains the deleted row")
    {
      remaining.push_back(first);
    }

    SECTION("A surviving row replaces the out-of-bounds cursor")
    {
      REQUIRE(runtime.views().setFilter(view, R"($title != "Absent")"));
      remaining.push_back(first);
    }

    auto available = std::vector<bool>{};
    auto const sub = library.signalTrackCursorAvailable().connect([&](bool value) { available.push_back(value); });
    rt::test::inspectBeforePublication(
      fixture.runtime,
      *fixture.executor,
      fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(target),
      [&]
      {
        REQUIRE_FALSE(runtime.library().snapshot().containsTrack(target));
        auto const res = library.revealPlayingTrack(target, rt::kAllTracksListId);
        REQUIRE_FALSE(res);
        CHECK(res.error().message == "Could not locate the current track in the library");
        CHECK(library.activeViewId() == view);
        CHECK(library.markedIds().empty());
        CHECK(library.selectedTrackIds() == remaining);
        CHECK(runtime.views().trackListState(view).selection == remaining);

        if (remaining.empty())
        {
          CHECK(library.selectedTrackRow() == nullptr);
          CHECK(available == std::vector<bool>{false});
        }
        else
        {
          REQUIRE(library.selectedTrackRow() != nullptr);
          CHECK(library.selectedTrackRow()->id == first);
          CHECK(available.empty());
        }
      });
  }

  TEST_CASE("LibraryController - a controller attached before a deletion is published leaves the track out")
  {
    auto fixture = EventControllerFixture{};
    auto const fixtureIds = [&fixture]
    {
      auto const library = fixture.makeLibrary();
      return std::vector<TrackId>{library.tracks().ids().begin(), library.tracks().ids().end()};
    }();

    // The deleted track's album sorts before the others', so its section leads
    // the view and every kept track's projection index is ahead of its
    // installed position.
    for (auto const id : fixtureIds)
    {
      rt::test::updateRuntimeTrack(
        *fixture.runtimeOwnerPtr,
        id,
        [](library::test::TrackSpec& spec) { spec.album = "Zeta"; },
        [&fixture] { fixture.executor->drain(); });
    }

    auto const deleted =
      fixture.addTrack(library::test::TrackSpec{.title = "Third", .album = "Solo", .uri = "third.flac"});
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Albums);
    auto const library = fixture.makeLibrary();
    REQUIRE(library.tracks().size() == 3);
    REQUIRE(library.sections().size() == 2);
    REQUIRE(library.tracks().indexOf(deleted) == std::size_t{0});
    auto kept = std::vector<TrackId>{library.tracks().ids().begin(), library.tracks().ids().end()};
    std::erase(kept, deleted);

    rt::test::inspectBeforePublication(fixture.runtime,
                                       *fixture.executor,
                                       fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(deleted),
                                       [&]
                                       {
                                         REQUIRE_FALSE(fixture.runtime.library().snapshot().containsTrack(deleted));
                                         auto attached = fixture.makeLibrary();
                                         CHECK(std::ranges::equal(attached.tracks().ids(), kept));
                                         REQUIRE(attached.sections().size() == 1);
                                         CHECK(attached.sections().front().rowBegin == 0);
                                         CHECK(attached.sections().front().rowCount == kept.size());

                                         // Focus and range lookups resolve installed positions, not the
                                         // projection's indices that still count the deleted track.
                                         REQUIRE(attached.revealTrack(kept.back()));
                                         CHECK(attached.selectedTrack() == static_cast<std::int32_t>(kept.size() - 1));
                                         attached.setSelectedTrackIndex(0);
                                         attached.toggleVisualSelection();
                                         attached.moveTrackSelection(1);
                                         CHECK(attached.selectedTrackIds() == kept);
                                       });
  }

  TEST_CASE("LibraryController - rows read on either side of an unpublished edit converge when it is published")
  {
    auto fixture = EventControllerFixture{};
    auto const library = fixture.makeLibrary();
    auto const& rows = library.tracks();
    REQUIRE(rows.size() == 2);
    auto const order = std::vector<TrackId>{rows.ids().begin(), rows.ids().end()};
    rows.prepareRows(0, 1);
    auto const cachedTitle = rows[0].title;
    REQUIRE(cachedTitle != "Edited");
    auto const bindingRes = fixture.runtime.library().bindTrackTargets(order);
    REQUIRE(bindingRes);

    rt::test::inspectBeforePublication(fixture.runtime,
                                       *fixture.executor,
                                       fixture.runtimeOwnerPtr->libraryCommands().updateMetadataAsync(
                                         *bindingRes, rt::MetadataPatch{.optTitle = "Edited"}),
                                       [&]
                                       {
                                         // The cached row and the order keep the revision before the
                                         // commit, while a row first read after it shows the commit.
                                         CHECK(rows[0].title == cachedTitle);
                                         rows.prepareRows(1, 2);
                                         CHECK(rows[1].title == "Edited");
                                         CHECK(std::ranges::equal(rows.ids(), order));
                                       });

    CHECK(rows[0].title == "Edited");
    CHECK(rows[1].title == "Edited");
  }

  TEST_CASE("EventController - a deleted focused row is not an empty selection before publication")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeFilterEvents(library, {});
    auto const target = library.focusedTrackId();
    rt::test::inspectBeforePublication(fixture.runtime,
                                       *fixture.executor,
                                       fixture.runtimeOwnerPtr->libraryCommands().deleteTrackAsync(target),
                                       [&]
                                       {
                                         REQUIRE(library.focusedTrackId() == target);
                                         press(events, 'g');
                                         auto const menu = renderText(
                                           goToMenu(library.textCatalog(), events.goToMenuState(), "g", 0, 60), 60);
                                         CHECK(menu.contains("Focused track · Track not in library"));
                                         press(events, 'B');
                                         REQUIRE(fixture.shell.overlay() == Overlay::GoTo);
                                         REQUIRE(events.tryHandleEvent(ftxui::Event::Escape));
                                         typeCommand(events, "focused album");
                                         CHECK(events.commandNavigationHint() == "Track not in library");
                                         REQUIRE(events.tryHandleEvent(ftxui::Event::Return));
                                         CHECK(lastNotification(fixture) == "Track not in library");
                                         CHECK_FALSE(library.canNavigateBack());
                                       });
  }

  TEST_CASE("EventController - playing metadata navigation respects the displayed values across edits and deletion")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.addReadyAudioProvider();
    auto& playback = fixture.runtime.playback();
    auto const target = library.tracks().front().id;
    REQUIRE(playback.commands().startFromView(library.activeViewId(), target));
    REQUIRE(fixture.tryWaitForPlayback(target));
    auto& hit = fixture.hitRegions.playbackMetadata;
    auto& commands = fixture.runtimeOwnerPtr->libraryCommands();

    SECTION("An unpublished edit cannot redirect a click to an artist or album that has not been painted")
    {
      enterQuickFilter(events, "Second");
      auto const rendered = renderPlaybackMetadata(playback.snapshot().transport, hit, 140);
      REQUIRE(rendered.text.contains("Artist"));
      REQUIRE(rendered.text.contains("Album"));
      auto const bindingRes = fixture.runtime.library().bindTrackTargets(std::array{target});
      REQUIRE(bindingRes);
      auto const before = fixture.runtime.workspace().snapshot();
      rt::test::inspectBeforePublication(
        fixture.runtime,
        *fixture.executor,
        commands.updateMetadataAsync(
          *bindingRes, rt::MetadataPatch{.optArtist = "Replacement", .optAlbum = "New Album"}),
        [&]
        {
          auto const optRow = fixture.runtime.library().snapshot().trackRow(target);
          REQUIRE(optRow);
          REQUIRE(optRow->artist == "Replacement");
          REQUIRE(optRow->album == "New Album");
          REQUIRE(playback.snapshot().transport.nowPlaying == hit.nowPlaying);

          for (auto const& box : {hit.artist, hit.album})
          {
            REQUIRE_FALSE(box.IsEmpty());
            REQUIRE(events.tryHandleEvent(clickBox(box)));
            CHECK(fixture.runtime.workspace().snapshot() == before);
          }
        });

      CHECK(library.filterDraft() == "Second");
      REQUIRE(renderPlaybackMetadata(playback.snapshot().transport, hit, 140).text.contains("Replacement"));
      REQUIRE(events.tryHandleEvent(clickBox(hit.artist)));
      CHECK(library.filterDraft() == "$artist = \"Replacement\"");
      REQUIRE(library.tracks().size() == 1);
      CHECK(library.tracks().front().id == target);
    }

    SECTION("An artist command uses the latest library value without waiting for a playback repaint")
    {
      auto const bindingRes = fixture.runtime.library().bindTrackTargets(std::array{target});
      REQUIRE(bindingRes);
      rt::test::inspectBeforePublication(
        fixture.runtime,
        *fixture.executor,
        commands.updateMetadataAsync(*bindingRes, rt::MetadataPatch{.optArtist = "Replacement"}),
        [&]
        {
          REQUIRE(playback.snapshot().transport.nowPlaying.artist == "Artist");
          submitNavigation(events, "artist");
          CHECK(library.filterDraft() == "$artist = \"Replacement\"");
        });
      REQUIRE(library.tracks().size() == 1);
      CHECK(library.tracks().front().id == target);
    }

    SECTION("A deleted playing track can still lead to other recordings by its artist")
    {
      auto const remaining = library.tracks().back().id;
      enterQuickFilter(events, "First");
      REQUIRE(rt::test::runRuntimeTask(fixture.runtime, commands.deleteTrackAsync(target)));
      fixture.executor->drain();
      REQUIRE_FALSE(fixture.runtime.library().snapshot().containsTrack(target));
      REQUIRE(library.tracks().empty());
      REQUIRE(playback.snapshot().transport.nowPlaying.trackId == target);
      REQUIRE(playback.snapshot().transport.nowPlaying.artist == "Artist");

      SECTION("Go to menu")
      {
        REQUIRE(events.tryHandleEvent(ftxui::Event::Character('g')));
        REQUIRE(events.tryHandleEvent(ftxui::Event::Character('t')));
        REQUIRE(fixture.shell.overlay() == Overlay::GoTo);
        REQUIRE(events.tryHandleEvent(ftxui::Event::Character('b')));
        REQUIRE(fixture.shell.overlay() == Overlay::GoTo);
        REQUIRE(events.tryHandleEvent(ftxui::Event::Character('a')));
      }

      SECTION("Command palette")
      {
        submitNavigation(events, "artist");
      }

      SECTION("Playback bar")
      {
        REQUIRE(renderPlaybackMetadata(playback.snapshot().transport, hit, 140).text.contains("Artist"));
        REQUIRE(events.tryHandleEvent(clickBox(hit.artist)));
      }

      CHECK(fixture.shell.overlay() == Overlay::None);
      CHECK(library.filterDraft() == "$artist = \"Artist\"");
      REQUIRE(library.tracks().size() == 1);
      CHECK(library.tracks().front().id == remaining);
    }
  }

  TEST_CASE("EventController - stale playback identity or metadata cannot navigate")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.addReadyAudioProvider();
    auto& playback = fixture.runtime.playback();
    auto const target = library.tracks().front().id;
    REQUIRE(playback.commands().startFromView(library.activeViewId(), target));
    REQUIRE(fixture.tryWaitForPlayback(target));
    auto const rendered =
      renderPlaybackMetadata(playback.snapshot().transport, fixture.hitRegions.playbackMetadata, 140);
    INFO(rendered.text);
    auto const before = fixture.runtime.workspace().snapshot();

    SECTION("A new playback subject invalidates all old links")
    {
      auto const next = library.tracks().back().id;
      REQUIRE(playback.commands().startFromView(library.activeViewId(), next));
      REQUIRE(fixture.tryWaitForPlayback(next));
    }

    SECTION("A metadata update invalidates the old text target")
    {
      fixture.hitRegions.playbackMetadata.nowPlaying.artist = "Old artist";
    }

    for (auto const& box : {
           fixture.hitRegions.playbackMetadata.title,
           fixture.hitRegions.playbackMetadata.artist,
           fixture.hitRegions.playbackMetadata.album,
         })
    {
      REQUIRE_FALSE(box.IsEmpty());
      CHECK(events.tryHandleEvent(clickBox(box)));
      fixture.executor->drain();
      CHECK(fixture.runtime.workspace().snapshot() == before);
    }
  }

  TEST_CASE("EventController - modal input blocks playback metadata navigation")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.addReadyAudioProvider();
    auto& playback = fixture.runtime.playback();
    auto const target = library.tracks().front().id;
    REQUIRE(playback.commands().startFromView(library.activeViewId(), target));
    REQUIRE(fixture.tryWaitForPlayback(target));
    auto const rendered =
      renderPlaybackMetadata(playback.snapshot().transport, fixture.hitRegions.playbackMetadata, 140);
    INFO(rendered.text);
    auto const before = fixture.runtime.workspace().snapshot();
    bool consumesPointer = false;

    SECTION("Quick Filter owns pointer input")
    {
      fixture.shell.beginInput(ShellInputMode::QuickFilter, ShellInputDraft{.text = "draft"});
    }

    SECTION("Track Properties owns pointer input")
    {
      REQUIRE(events.tryHandleEvent(ftxui::Event::Character("e")));
      REQUIRE(fixture.trackEditPtr->isActive());
      consumesPointer = true;
    }

    for (auto const& box : {
           fixture.hitRegions.playbackMetadata.title,
           fixture.hitRegions.playbackMetadata.artist,
           fixture.hitRegions.playbackMetadata.album,
         })
    {
      REQUIRE_FALSE(box.IsEmpty());
      CHECK(events.tryHandleEvent(clickBox(box)) == consumesPointer);
      fixture.executor->drain();
      CHECK(fixture.runtime.workspace().snapshot() == before);
    }
  }
} // namespace ao::tui::test
