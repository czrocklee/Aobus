// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/library/LibraryController.h"
#include "tui/list/ListChooserRows.h"
#include "tui/list/ListNavigationModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/LibraryControllerTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/async/TaskFuture.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/ordering/TextOrderingPolicy.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    ListId createPlaylist(rt::AppRuntimeOwner& owner)
    {
      return ao::test::requireValue(rt::test::runRuntimeTask(
        owner.runtime(), owner.libraryCommands().createListAsync(rt::ListDraft{.name = "Mix", .expression = "#mix"})));
    }

    enum class Change : std::uint8_t
    {
      DeleteTrack,
      RemoveTag,
      MakeComputed,
    };

    async::Task<bool> changePlaylistAsync(rt::LibraryCommands* const commands,
                                          ListId const playlist,
                                          TrackId const track,
                                          Change const change)
    {
      if (change == Change::DeleteTrack)
      {
        co_return (co_await commands->deleteTrackAsync(track)).has_value();
      }

      if (change == Change::MakeComputed)
      {
        auto draft = rt::ListDraft{.listId = playlist, .name = "Mix", .expression = "true"};
        auto const res = co_await commands->updateListAsync(std::move(draft));
        co_return res && res->changed;
      }

      auto targetsRes = commands->library().bindTrackTargets(std::array{track});

      if (!targetsRes)
      {
        co_return false;
      }

      auto const res = co_await commands->removeTracksFromListAsync(playlist, std::move(*targetsRes));
      co_return res && res->status == rt::AuthoringStatus::Applied;
    }

    struct PlaylistOrdering final : rt::TextOrderingPolicy
    {
      std::function<void()> onFirstKey{};
      mutable std::once_flag once{};

      Result<> makeSortKeyInto(std::string& output, std::string_view const text) const override
      {
        if (onFirstKey)
        {
          std::call_once(once, onFirstKey);
        }

        output = text;
        return {};
      }
    };
  } // namespace

  TEST_CASE("LibraryController - opening a Playlist reveals the first survivor and publishes all marks once")
  {
    auto fixture = LibraryControllerFixture{};
    auto const alpha = fixture.addTrack({.title = "Alpha", .tags = {"mix"}});
    auto const bravo = fixture.addTrack({.title = "Bravo", .tags = {"mix"}});
    auto const charlie = fixture.addTrack({.title = "Charlie", .tags = {"mix"}});
    auto const outside = fixture.addTrack("Outside");
    auto const playlist = createPlaylist(*fixture.runtimeOwnerPtr);
    fixture.listPresentations.setPresentationIdForList(playlist, rt::BuiltinPreset::Songs);
    auto controller = fixture.makeController();

    SECTION("From All Tracks")
    {
      REQUIRE(controller.currentListId() == rt::kAllTracksListId);
    }

    SECTION("From the same Playlist")
    {
      REQUIRE(controller.openList(playlist));
    }

    controller.setFilterDraft({.text = "Bravo"});
    REQUIRE(controller.applyFilter());
    REQUIRE(controller.focusedTrackId() == bravo);
    auto const filteredView = controller.activeViewId();
    auto& views = fixture.runtime().views();
    auto const source = views.trackListState(filteredView);
    REQUIRE_FALSE(source.filterExpression.empty());
    REQUIRE(controller.navigation().trySearchEvent(ftxui::Event::Character("/")));
    REQUIRE(controller.navigation().trySearchEvent(ftxui::Event::Character("missing")));
    REQUIRE_FALSE(controller.navigation().activationTarget());

    auto changes = std::vector<rt::ViewService::SelectionChanged>{};
    auto const sub = views.onSelectionChanged([&changes](rt::ViewService::SelectionChanged const& change)
                                              { changes.push_back(change); });
    auto const targets = std::array{TrackId{999999}, outside, charlie, alpha};
    REQUIRE(controller.openPlaylist(fixture.runtime().sources(), playlist, targets));
    auto const destination = controller.activeViewId();
    CHECK(destination != filteredView);
    CHECK(fixture.runtime().workspace().snapshot().activeViewId == destination);
    CHECK(controller.currentListId() == playlist);
    CHECK(controller.activePresentation().isPreset(rt::BuiltinPreset::Songs));
    CHECK(controller.navigation().activationTarget() == playlist);
    CHECK(controller.chooserRows().entries().at(controller.selectedList()).id == playlist);
    CHECK(controller.filterDraft().empty());
    CHECK(views.trackListState(destination).filterExpression.empty());
    CHECK(controller.focusedTrackId() == charlie);
    CHECK(controller.selectedTrack() == 2);
    CHECK(controller.markedIds() == std::unordered_set{charlie, alpha});
    REQUIRE(changes.size() == 1);
    CHECK(changes.front().viewId == destination);
    CHECK(changes.front().selection == std::vector{alpha, charlie});
    CHECK(views.trackListState(filteredView).selection == source.selection);

    REQUIRE(controller.navigateHistory(false));
    CHECK(controller.activeViewId() == filteredView);
    CHECK(controller.filterDraft() == "Bravo");
    CHECK(controller.focusedTrackId() == bravo);
    REQUIRE(controller.navigateHistory(true));
    CHECK(controller.activeViewId() == destination);
  }

  TEST_CASE("LibraryController - reopening a plain Playlist preserves its live presentation")
  {
    auto fixture = LibraryControllerFixture{};
    auto const first = fixture.addTrack({.title = "First", .tags = {"mix"}});
    auto const second = fixture.addTrack({.title = "Second", .tags = {"mix"}});
    auto const outside = fixture.addTrack("Outside");
    auto const playlist = createPlaylist(*fixture.runtimeOwnerPtr);
    fixture.listPresentations.setPresentationIdForList(playlist, rt::BuiltinPreset::ListOrder);
    auto controller = fixture.makeController();
    REQUIRE(controller.openList(playlist));
    auto const plainView = controller.activeViewId();
    REQUIRE(controller.sortByColumn("title"));
    auto const before = controller.activePresentation();
    REQUIRE(before.isPreset(rt::BuiltinPreset::ListOrder));
    REQUIRE(before.optColumnSort);
    REQUIRE(controller.focusedTrackId() == first);
    controller.toggleVisualSelection();
    REQUIRE(controller.markedIds() == std::unordered_set{first});

    SECTION("A surviving track replaces the visual range with a single mark")
    {
      REQUIRE(controller.openPlaylist(fixture.runtime().sources(), playlist, std::array{second}));
      CHECK_FALSE(controller.isVisualSelectionActive());
      CHECK(controller.focusedTrackId() == second);
      CHECK(controller.markedIds() == std::unordered_set{second});
      CHECK(fixture.runtime().views().trackListState(plainView).selection == std::vector{second});
    }

    SECTION("An inactive plain view keeps its sort and preset even when its pin has changed")
    {
      REQUIRE(controller.openList(rt::kAllTracksListId));
      auto const source = controller.activeViewId();
      REQUIRE(source != plainView);
      fixture.listPresentations.setPresentationIdForList(playlist, rt::BuiltinPreset::Songs);
      REQUIRE(controller.openPlaylist(fixture.runtime().sources(), playlist, std::array{second, first}));
      CHECK(controller.activeViewId() == plainView);
      CHECK(controller.activePresentation() == before);
      CHECK(controller.focusedTrackId() == second);
      CHECK(controller.markedIds() == std::unordered_set{first, second});
      REQUIRE(controller.navigateHistory(false));
      CHECK(controller.activeViewId() == source);
      REQUIRE(controller.navigateHistory(true));
    }

    SECTION("A track outside this Playlist leaves the same view's live sort and range intact")
    {
      auto const res = controller.openPlaylist(fixture.runtime().sources(), playlist, std::array{outside});
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotFound);
      CHECK(controller.isVisualSelectionActive());
      CHECK(controller.focusedTrackId() == first);
      CHECK(controller.markedIds() == std::unordered_set{first});
    }

    CHECK(controller.activeViewId() == plainView);
    CHECK(controller.activePresentation() == before);
  }

  TEST_CASE("LibraryController - a write during Playlist preparation only navigates with a surviving target",
            "[concurrency]")
  {
    auto fixture = EventControllerFixture{};
    auto& runtime = fixture.runtime;
    auto const removed = fixture.addTrack(library::test::TrackSpec{.title = "Third", .tags = {"mix"}});
    auto const kept = fixture.addTrack(library::test::TrackSpec{.title = "Zulu", .tags = {"mix"}});
    auto const playlist = createPlaylist(*fixture.runtimeOwnerPtr);
    auto const later = fixture.addList("Later");
    auto const orderingPtr = std::make_shared<PlaylistOrdering>();
    runtime.views().setTextOrderingPolicy(orderingPtr);
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Songs);
    fixture.listPresentations.setPresentationIdForList(playlist, rt::BuiltinPreset::Songs);
    auto controller = fixture.makeLibrary();
    REQUIRE(controller.openList(later));
    auto const laterView = controller.activeViewId();
    REQUIRE(controller.navigateHistory(false));
    REQUIRE(controller.canNavigateForward());
    auto const marked = controller.focusedTrackId();
    controller.toggleFocusedMark();
    controller.moveTrackSelection(1);
    auto const focused = controller.focusedTrackId();
    REQUIRE(focused != marked);
    REQUIRE(controller.markedIds() == std::unordered_set{marked});
    fixture.executor->drain();
    auto const before = runtime.workspace().snapshot();
    auto const revision = runtime.library().changes().appliedRevision();
    REQUIRE(runtime.library().snapshot().containsTrack(removed));
    auto const [change, captureBoth] = GENERATE(Catch::Generators::table<Change, bool>({
      {Change::DeleteTrack, false},
      {Change::DeleteTrack, true},
      {Change::RemoveTag, false},
      {Change::RemoveTag, true},
      {Change::MakeComputed, false},
    }));
    CAPTURE(change, captureBoth);
    auto const targets = captureBoth ? std::vector{removed, kept} : std::vector{removed};
    auto const opensDuringSort = change == Change::DeleteTrack && captureBoth;

    // The new projection has opened its reader, but the TUI has not materialized its rows.
    // Wait for storage to change without pumping the publication back into the projection.
    auto const completedPtr = std::make_shared<std::atomic_bool>(false);
    auto optWrite = std::optional<async::TaskFuture<bool>>{};
    bool committedDuringSort = false;
    orderingPtr->onFirstKey = [&]
    {
      optWrite.emplace(runtime.async().spawn(rt::test::flagCompletionAsync(
        completedPtr, changePlaylistAsync(&fixture.runtimeOwnerPtr->libraryCommands(), playlist, removed, change))));
      auto const& queue = *fixture.executor;

      for (auto queued = queue.queuedCount(); runtime.library().snapshot().revision() == revision;
           queued = queue.queuedCount())
      {
        if (!queue.tryWaitUntilQueuedCount(queued + 1))
        {
          return;
        }
      }

      committedDuringSort = true;
    };

    auto const res = controller.openPlaylist(runtime.sources(), playlist, targets);
    orderingPtr->onFirstKey = {};
    REQUIRE(optWrite);
    REQUIRE(committedDuringSort);
    REQUIRE(runtime.library().changes().appliedRevision() == revision);

    if (opensDuringSort)
    {
      CHECK(res);
      CHECK(controller.currentListId() == playlist);
      CHECK(controller.focusedTrackId() == kept);
      CHECK(controller.markedIds() == std::unordered_set{kept});
      CHECK_FALSE(controller.canNavigateForward());
    }
    else
    {
      CHECK_FALSE(res);

      if (!res && change != Change::DeleteTrack)
      {
        CHECK(res.error().code == Error::Code::ResourceBusy);
      }

      CHECK(runtime.workspace().snapshot() == before);
      CHECK(controller.canNavigateForward());
      CHECK(controller.activeViewId() == before.activeViewId);
      CHECK(controller.focusedTrackId() == focused);
      CHECK(controller.markedIds() == std::unordered_set{marked});
      CHECK(runtime.views().trackListState(before.activeViewId).selection == std::vector{marked});
    }

    REQUIRE(fixture.executor->tryDrainUntil([&] { return completedPtr->load(); }));
    REQUIRE(optWrite->get());

    if (opensDuringSort)
    {
      CHECK(controller.focusedTrackId() == kept);
      CHECK(controller.markedIds() == std::unordered_set{kept});
      REQUIRE(controller.navigateHistory(false));
      CHECK(controller.activeViewId() == before.activeViewId);
    }
    else
    {
      CHECK(controller.focusedTrackId() == focused);
      CHECK(controller.markedIds() == std::unordered_set{marked});
      REQUIRE(controller.navigateHistory(true));
      CHECK(controller.activeViewId() == laterView);

      if (change == Change::RemoveTag && captureBoth)
      {
        REQUIRE(runtime.library().snapshot().containsTrack(removed));
        REQUIRE(controller.openPlaylist(runtime.sources(), playlist, targets));
        CHECK(controller.currentListId() == playlist);
        CHECK(controller.focusedTrackId() == kept);
        CHECK(controller.markedIds() == std::unordered_set{kept});
      }
    }
  }

  TEST_CASE("LibraryController - an unavailable Playlist or selection does not retarget an unrelated row")
  {
    auto fixture = LibraryControllerFixture{};
    fixture.addTrack({.title = "Unrelated", .tags = {"mix"}});
    auto const outside = fixture.addTrack("Outside");
    auto const playlist = createPlaylist(*fixture.runtimeOwnerPtr);
    auto const laterList = fixture.addList("Later");
    auto controller = fixture.makeController();
    auto const source = controller.activeViewId();
    REQUIRE(controller.openList(laterList));
    auto const laterView = controller.activeViewId();
    REQUIRE(controller.navigateHistory(false));
    REQUIRE(controller.activeViewId() == source);
    REQUIRE(controller.canNavigateForward());
    controller.toggleFocusedMark();
    auto const marks = controller.markedIds();

    auto const checkMissing = [&controller, &fixture](ListId const id, TrackId const trackId)
    {
      auto const res = controller.openPlaylist(fixture.runtime().sources(), id, std::array{trackId});
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotFound);
    };

    SECTION("The List is missing")
    {
      checkMissing(ListId{999999}, outside);
    }

    SECTION("The captured track is missing")
    {
      checkMissing(playlist, TrackId{999999});
    }

    SECTION("The captured track still exists outside the Playlist")
    {
      checkMissing(playlist, outside);
    }

    CHECK(controller.activeViewId() == source);
    CHECK(fixture.runtime().workspace().snapshot().activeViewId == source);
    CHECK(controller.currentListId() == rt::kAllTracksListId);
    CHECK(controller.markedIds() == marks);
    CHECK_FALSE(controller.canNavigateBack());
    REQUIRE(controller.navigateHistory(true));
    CHECK(controller.activeViewId() == laterView);
    CHECK(controller.currentListId() == laterList);
  }
} // namespace ao::tui::test
