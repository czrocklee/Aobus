// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/input/EventController.h"
#include "tui/library/LibraryController.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/rt/source/TrackSourceLease.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>

#include <array>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    ListId createList(EventControllerFixture const& fixture, rt::ListDraft draft)
    {
      return ao::test::requireValue(rt::test::runRuntimeTask(
        fixture.runtime, fixture.runtimeOwnerPtr->libraryCommands().createListAsync(std::move(draft))));
    }

    std::string renderPlaylist(EventControllerFixture const& fixture)
    {
      REQUIRE(fixture.listAuthoringPtr->isActive());
      return renderElement(fixture.listAuthoringPtr->activeModal(80, 24), 80, 24).text;
    }

    void submitMembership(EventControllerFixture const& fixture, EventController& controller)
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      REQUIRE(fixture.listAuthoringPtr->hasPendingSubmission());
      REQUIRE(fixture.executor->tryDrainUntil([&] { return !fixture.listAuthoringPtr->hasPendingSubmission(); }));
    }
  } // namespace

  TEST_CASE("EventController - playlist add takes the off-cursor mark and opens only on request")
  {
    auto fixture = EventControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Alpha", .tags = {"source"}});
    fixture.addTrack(library::test::TrackSpec{.title = "Bravo", .tags = {"source"}});
    fixture.addTrack(library::test::TrackSpec{.title = "Existing", .tags = {"mix"}});
    auto const destination = createList(fixture, {.name = "Tour", .expression = "#mix"});
    auto const source = createList(fixture, {.name = "Archive", .expression = "#source"});
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto const occurrence = currentPlayback(fixture).transport.occurrenceId;
    REQUIRE(occurrence.value != 0);
    auto controller = fixture.makeEvents(library);
    openList(library, source);
    REQUIRE(library.tracks().size() == 2);
    auto const marked = library.focusedTrackId();
    press(controller, 'm');
    press(controller, 'j');
    auto const cursor = library.focusedTrackId();
    REQUIRE(cursor != marked);
    fixture.shell.focusDetail();

    enterCommand(controller, "playlist add");
    auto const choices = renderPlaylist(fixture);
    REQUIRE(choices.contains("Tour"));
    CHECK(choices.find("Archive") < choices.find("Tour"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    submitMembership(fixture, controller);

    auto const receipt = renderPlaylist(fixture);
    REQUIRE(receipt.contains("Open Playlist"));
    CHECK(receipt.contains("Now in this Playlist: 1/1."));
    CHECK(receipt.contains("#mix"));
    CHECK(library.currentListId() == source);
    CHECK(library.focusedTrackId() == cursor);
    CHECK(library.markedIds() == std::unordered_set{marked});
    CHECK(currentPlayback(fixture).transport.occurrenceId == occurrence);
    REQUIRE(fixture.shell.isDetailFocused());
    press(controller, 'o');
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(fixture.shell.isTracksFocused());
    CHECK(currentPlayback(fixture).transport.occurrenceId == occurrence);
    CHECK(library.currentListId() == destination);
    CHECK(library.tracks().size() == 2);
    CHECK(library.focusedTrackId() == marked);
    CHECK(library.markedIds() == std::unordered_set{marked});
  }

  TEST_CASE("LibraryController - playlist open rejects a stale member before publication", "[concurrency]")
  {
    auto fixture = EventControllerFixture{};
    auto const id = fixture.addTrack(library::test::TrackSpec{.title = "Third", .tags = {"mix"}});
    auto const playlist = createList(fixture, {.name = "Tour", .expression = "#mix"});
    auto library = fixture.makeLibrary();
    auto const before = fixture.runtime.workspace().snapshot();
    auto const cached = ao::test::requireValue(fixture.runtime.sources().acquire(playlist));
    auto targets = ao::test::requireValue(fixture.runtime.library().bindTrackTargets(std::array{id}));

    rt::test::inspectBeforePublication(
      fixture.runtime,
      *fixture.executor,
      fixture.runtimeOwnerPtr->libraryCommands().removeTracksFromListAsync(playlist, std::move(targets)),
      [&]
      {
        REQUIRE(fixture.runtime.library().snapshot().selectionTags(std::array{id}).empty());
        REQUIRE(cached.source().indexOf(id));
        auto const res = library.openPlaylist(fixture.runtime.sources(), playlist, std::array{id});
        REQUIRE_FALSE(res);
        CHECK(res.error().code == Error::Code::ResourceBusy);
        CHECK(fixture.runtime.workspace().snapshot() == before);
        CHECK(library.activeViewId() == before.activeViewId);
        CHECK(library.markedIds().empty());
      });

    CHECK_FALSE(cached.source().indexOf(id));
  }

  TEST_CASE("EventController - playlist add asks before changing a shared tag on the focused track")
  {
    auto fixture = EventControllerFixture{};
    createList(fixture, {.name = "Concerts", .expression = "#live"});
    createList(fixture, {.name = "Shows", .expression = "#live"});
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const source = library.activeViewId();
    auto const other = library.focusedTrackId();
    press(controller, 'j');
    auto const focused = library.focusedTrackId();
    REQUIRE(focused != other);

    enterCommand(controller, "playlist add");
    REQUIRE(renderPlaylist(fixture).contains("Concerts"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE_FALSE(fixture.listAuthoringPtr->hasPendingSubmission());
    auto const warning = renderPlaylist(fixture);
    CHECK(warning.contains("#live"));
    CHECK(warning.contains("Other Lists use this tag"));

    SECTION("Escape cancels the change")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
      CHECK_FALSE(fixture.listAuthoringPtr->hasPendingSubmission());
      CHECK(fixture.runtime.library().snapshot().selectionTagCounts(std::array{focused, other}).empty());
    }

    SECTION("Enter confirms and Escape keeps browsing after success")
    {
      submitMembership(fixture, controller);
      REQUIRE(renderPlaylist(fixture).contains("Open Playlist"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
      auto const snapshot = fixture.runtime.library().snapshot();
      CHECK(snapshot.selectionTags(std::array{focused}) == std::vector<std::string>{"live"});
      CHECK(snapshot.selectionTags(std::array{other}).empty());
    }

    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(library.activeViewId() == source);
    CHECK(library.focusedTrackId() == focused);
  }

  TEST_CASE("EventController - playlist add distinguishes tag changes from members left in the parent")
  {
    auto fixture = EventControllerFixture{};
    auto const partial = GENERATE(false, true);
    auto const parent = createList(
      fixture, {.name = "Parent", .expression = partial ? R"(not #live or $title = "Second")" : "not #live"});
    auto const target = createList(fixture, {.parentId = parent, .name = "Shows", .expression = "#live"});
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const source = library.activeViewId();
    press(controller, 'A');
    auto const ids = library.selectedTrackIds();
    REQUIRE(ids.size() == 2);
    enterCommand(controller, "playlist add");
    REQUIRE(renderPlaylist(fixture).contains("Shows"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(renderPlaylist(fixture).contains("Other Lists use this tag"));
    submitMembership(fixture, controller);
    auto const receipt = renderPlaylist(fixture);
    CHECK(fixture.runtime.library().snapshot().selectionTags(ids) == std::vector<std::string>{"live"});
    CHECK(receipt.contains("Tagged 2 tracks."));
    CHECK(receipt.contains(partial ? "Now in this Playlist: 1/2." : "Now in this Playlist: 0/2."));
    CHECK_FALSE(receipt.contains("Retry"));
    CHECK(receipt.contains("Open Playlist") == partial);
    auto const notifications = notificationCount(fixture);
    press(controller, 'o');

    if (partial)
    {
      CHECK(library.currentListId() == target);
      CHECK(library.markedIds() == std::unordered_set{ids.back()});
      CHECK(library.focusedTrackId() == ids.back());
    }
    else
    {
      CHECK(fixture.listAuthoringPtr->isActive());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.activeViewId() == source);
      CHECK(library.selectedTrackIds() == ids);
      CHECK(notificationCount(fixture) == notifications);
    }

    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
  }

  TEST_CASE("EventController - playlist add keeps the visual range in the chooser after a parent rejection")
  {
    auto fixture = EventControllerFixture{};
    auto const parent = createList(fixture, {.name = "Parent", .expression = R"($title = "First")"});
    createList(fixture, {.parentId = parent, .name = "Limited", .expression = "#limited"});
    createList(fixture, {.name = "Weekend", .expression = "#weekend"});
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const source = library.activeViewId();
    press(controller, 'v');
    press(controller, 'j');
    REQUIRE(library.isVisualSelectionActive());
    auto const targets = library.selectedTrackIds();
    REQUIRE(targets.size() == 2);

    enterCommand(controller, "playlist add");
    CHECK_FALSE(library.isVisualSelectionActive());
    REQUIRE(renderPlaylist(fixture).contains("Limited"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE_FALSE(fixture.listAuthoringPtr->hasPendingSubmission());
    CHECK(renderPlaylist(fixture).contains("outside the parent List"));
    CHECK(fixture.runtime.library().snapshot().selectionTagCounts(targets).empty());

    press(controller, 'j');
    submitMembership(fixture, controller);
    CHECK(fixture.runtime.library().snapshot().selectionTags(targets) == std::vector<std::string>{"weekend"});
    REQUIRE(renderPlaylist(fixture).contains("Keep browsing"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(library.activeViewId() == source);
    CHECK(library.selectedTrackIds() == targets);
  }

  TEST_CASE("EventController - playlist remove waits for the warning and forgets only the marked track's rank")
  {
    auto fixture = EventControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Alpha", .tags = {"mix"}});
    fixture.addTrack(library::test::TrackSpec{.title = "Bravo", .tags = {"mix"}});
    auto const playlist = createList(fixture, {.name = "Tour", .expression = "#mix"});
    fixture.listPresentations.setPresentationIdForList(playlist, rt::BuiltinPreset::ListOrder);
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    openList(library, playlist);
    REQUIRE(library.tracks().size() == 2);
    auto const removed = library.tracks()[0].id;
    auto const kept = library.tracks()[1].id;
    enterCommand(controller, "order down");
    REQUIRE(fixture.executor->tryDrainUntil([&] { return notificationCount(fixture) == 1; }));
    REQUIRE(fixture.runtime.library().snapshot().listOrderTrackIds(playlist) == std::vector{kept, removed});
    press(controller, 'm');
    press(controller, 'k');
    REQUIRE(library.markedIds() == std::unordered_set{removed});
    REQUIRE(library.focusedTrackId() == kept);

    enterCommand(controller, "playlist remove");
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE_FALSE(fixture.listAuthoringPtr->hasPendingSubmission());
    auto const warning = renderPlaylist(fixture);
    CHECK(warning.contains("#mix"));
    CHECK(warning.contains("Remove the tag and forget saved positions"));
    submitMembership(fixture, controller);

    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(lastNotification(fixture) == "Removed #mix from 1 track and forgot 1 saved position in Tour.");
    auto const snapshot = fixture.runtime.library().snapshot();
    CHECK(snapshot.selectionTags(std::array{removed}).empty());
    CHECK(snapshot.listOrderTrackIds(playlist) == std::vector{kept});
    CHECK(library.currentListId() == playlist);
    REQUIRE(library.tracks().size() == 1);
    CHECK(library.focusedTrackId() == kept);
  }

  TEST_CASE("EventController - playlist remove explains why a source is not writable in the palette")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeFilterEvents(library, {});

    SECTION("All Tracks")
    {
    }

    SECTION("a saved List with a negated tag")
    {
      openList(library, createList(fixture, {.name = "Computed", .expression = "not #blocked"}));
    }

    REQUIRE(library.hasFocusedTrack());
    typeCommand(controller, "playlist remove");
    auto const reason = i18n::requiredText(library.textCatalog(), i18n::SharedMessageId::PlaylistRemoveUnavailable);
    CHECK(controller.commandHint() == reason);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK_FALSE(fixture.listAuthoringPtr->isActive());
    CHECK(lastNotification(fixture) == reason);
  }
} // namespace ao::tui::test
