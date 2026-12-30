// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/list/SmartListEditor.h"
#include "tui/test/support/ListAuthoringControllerTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/TrackSelection.h"
#include <ao/CoreIds.h>
#include <ao/async/Runtime.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>
#include <ao/utility/Path.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    using ftxui::Event;
    using uimodel::ListMembershipOperation;

    std::string renderMembership(ListAuthoringController const& controller)
    {
      REQUIRE(controller.isActive());
      return renderElement(controller.activeModal(80, 24), 80, 24).text;
    }

    void startPlaylistDraft(ListAuthoringController& controller, TrackId const id, std::string_view const name)
    {
      REQUIRE(
        controller.tryOpenMembership(ListMembershipOperation::Add, rt::kAllTracksListId, TrackSelection{.ids = {id}}));
      REQUIRE(renderMembership(controller).contains("New Playlist and add"));
      REQUIRE(controller.tryHandleEvent(Event::Character('N')));
      REQUIRE(controller.activeEditor() != nullptr);
      REQUIRE(renderMembership(controller).contains("New Playlist and add"));
      REQUIRE(controller.tryHandleEvent(Event::Character(name)));
    }

    void commitBeforeMembershipResumes(AuthoringFixture const& fixture,
                                       ListAuthoringController const& controller,
                                       auto startWrite)
    {
      auto& queue = *fixture.executor;
      auto const& library = fixture.runtime.library();
      // Publication precedes release of the write lane. Hold the sole continuation
      // queued after the first write returns until storage advances again.
      REQUIRE(controller.hasPendingSubmission());
      REQUIRE(queue.tryWaitUntilQueued());
      REQUIRE(queue.queuedCount() == 1);
      auto const revision = library.changes().appliedRevision();
      REQUIRE(library.snapshot().revision() == revision);
      auto const completedPtr = std::make_shared<std::atomic_bool>(false);
      auto competing = fixture.runtime.async().spawn(
        rt::test::flagCompletionAsync(completedPtr, startWrite(fixture.runtimeOwnerPtr->libraryCommands())));

      for (auto queued = queue.queuedCount(); library.snapshot().revision() == revision; queued = queue.queuedCount())
      {
        REQUIRE(queue.tryWaitUntilQueuedCount(queued + 1));
      }

      REQUIRE(library.snapshot().revision() == revision + 1);
      REQUIRE(library.changes().appliedRevision() == revision);
      REQUIRE(queue.tryDrainUntil([&] { return !controller.hasPendingSubmission() && completedPtr->load(); }));
      REQUIRE(competing.get());
    }
  } // namespace

  TEST_CASE("Playlist membership - create and add settles once and pins the new List even on normal exit",
            "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Selected", .uri = "one.flac"});
    auto const other = fixture.addTrack({.title = "Other", .uri = "two.flac"});
    auto controller = fixture.makeController();
    startPlaylistDraft(controller, track, "Cafe\u0301 Trip");
    auto const retire = GENERATE(false, true);
    CAPTURE(retire);
    REQUIRE(controller.tryHandleEvent(Event::CtrlS));
    REQUIRE(controller.hasPendingSubmission());
    CHECK(fixture.listPresentations.snapshot().empty());

    if (retire)
    {
      controller.retire();
      CHECK_FALSE(controller.isActive());
      REQUIRE(controller.hasPendingSubmission());
    }

    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK(fixture.settledCount == 1);
    CHECK(fixture.openedLists.empty());
    auto const snapshot = fixture.runtime.library().snapshot();
    auto const lists = snapshot.lists();
    REQUIRE(lists.size() == 1);
    CHECK(lists.front().name == "Café Trip");
    CHECK(lists.front().expression == "#\"Cafe\u0301 Trip\"");
    CHECK(snapshot.selectionTags(std::array{track}) == std::vector<std::string>{"Café Trip"});
    CHECK(snapshot.selectionTags(std::array{other}).empty());
    auto const optPin = fixture.listPresentations.presentationIdForList(lists.front().id);
    REQUIRE(optPin);
    CHECK(*optPin == rt::TrackPresetId{rt::BuiltinPreset::ListOrder});
    CHECK(controller.isActive() == !retire);

    if (!retire)
    {
      CHECK(renderMembership(controller).contains("Open Playlist"));
    }
  }

  TEST_CASE("Playlist membership - existing tags count as members but not as edits")
  {
    auto fixture = AuthoringFixture{};
    auto const tagged = fixture.addTrack({.title = "Tagged", .uri = "one.flac", .tags = {"live"}});
    auto const other = fixture.addTrack({.title = "Other", .uri = "two.flac"});
    fixture.addList("Mix", "#live");
    auto controller = fixture.makeController();
    auto const allTagged = GENERATE(false, true);
    auto const ids = allTagged ? std::vector{tagged} : std::vector{tagged, other};
    REQUIRE(controller.tryOpenMembership(ListMembershipOperation::Add, rt::kAllTracksListId, {.ids = ids}));
    REQUIRE(renderMembership(controller).contains("Mix"));
    REQUIRE(controller.tryHandleEvent(Event::Return));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    auto const receipt = renderMembership(controller);
    CHECK(receipt.contains(allTagged ? "All selected tracks already had the tag." : "Tagged 1 track."));
    CHECK(receipt.contains(allTagged ? "Now in this Playlist: 1/1." : "Now in this Playlist: 2/2."));
    CHECK(receipt.contains("Open Playlist"));
    auto const narrow = renderElement(controller.activeModal(26, 24), 26, 24);
    CHECK(narrow.text.contains(allTagged ? "1/1." : "2/2."));
    CHECK(fixture.runtime.library().snapshot().selectionTags(ids) == std::vector<std::string>{"live"});
  }

  TEST_CASE("Playlist membership - a changed destination cannot claim members for a completed tag write",
            "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Selected"});
    auto const target = fixture.addList("Mix", "#live");
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenMembership(ListMembershipOperation::Add, rt::kAllTracksListId, {.ids = {track}}));
    REQUIRE(renderMembership(controller).contains("Mix"));
    auto const& library = fixture.runtime.library();
    auto const before = library.changes().appliedRevision();
    REQUIRE(controller.tryHandleEvent(Event::Return));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return library.changes().appliedRevision() > before; }));
    REQUIRE(library.changes().appliedRevision() == before + 1);
    commitBeforeMembershipResumes(
      fixture,
      controller,
      [target](rt::LibraryCommands& commands)
      { return commands.updateListAsync(rt::ListDraft{.listId = target, .name = "Mix", .expression = "#other"}); });
    auto const receipt = renderMembership(controller);
    CHECK(receipt.contains("Tagged 1 track."));
    CHECK(receipt.contains("Current Playlist membership unavailable."));
    CHECK_FALSE(receipt.contains("Open Playlist"));
    CHECK_FALSE(receipt.contains("Retry"));
    REQUIRE(controller.tryHandleEvent(Event::Character('o')));
    CHECK(controller.isActive());
    CHECK(library.snapshot().selectionTags(std::array{track}) == std::vector<std::string>{"live"});
  }

  TEST_CASE("Playlist membership - creating under a negative parent can tag a track without retaining it")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Selected"});
    auto const parent = fixture.addList("Parent", "not #live");
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenMembership(ListMembershipOperation::Add, parent, {.ids = {track}}));
    REQUIRE(renderMembership(controller).contains("New Playlist and add"));
    REQUIRE(controller.tryHandleEvent(Event::Character('N')));
    REQUIRE(renderMembership(controller).contains("Parent"));
    REQUIRE(controller.tryHandleEvent(Event::Character("live")));
    REQUIRE(controller.tryHandleEvent(Event::CtrlS));
    REQUIRE(renderMembership(controller).contains("Other Lists use this tag"));
    REQUIRE(controller.tryHandleEvent(Event::Return));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    auto const receipt = renderMembership(controller);
    CHECK(receipt.contains("Tagged 1 track."));
    CHECK(receipt.contains("Now in this Playlist: 0/1."));
    CHECK_FALSE(receipt.contains("Open Playlist"));
    CHECK_FALSE(receipt.contains("Retry"));
    CHECK(fixture.runtime.library().snapshot().lists().size() == 2);
    CHECK(fixture.runtime.library().snapshot().selectionTags(std::array{track}) == std::vector<std::string>{"live"});
  }

  TEST_CASE("Playlist membership - a shared new tag needs a visible decision before either write")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Selected"});
    fixture.addList("More", "#live");
    auto controller = fixture.makeController();
    startPlaylistDraft(controller, track, "live");
    REQUIRE(controller.tryHandleEvent(Event::CtrlS));
    REQUIRE(controller.tryHandleEvent(Event::Return));
    CHECK_FALSE(controller.hasPendingSubmission());
    auto const question = renderMembership(controller);
    CHECK(question.contains("Other Lists use this tag"));
    CHECK(question.contains("#live"));
    REQUIRE(controller.tryHandleEvent(Event::Escape));
    REQUIRE(controller.activeEditor() != nullptr);
    CHECK(controller.activeEditor()->draft().name == "live");
    CHECK(fixture.runtime.library().snapshot().lists().size() == 1);
    CHECK(fixture.runtime.library().snapshot().selectionTags(std::array{track}).empty());
  }

  TEST_CASE("Playlist membership - creation rejects a parent outside the captured selection before saving")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Selected"});
    auto const parent = fixture.addList("Parent", "#other");
    auto controller = fixture.makeController();
    startPlaylistDraft(controller, track, "Travel");
    REQUIRE(controller.tryHandleEvent(Event::ArrowDown));
    REQUIRE(controller.tryHandleEvent(Event::ArrowDown));
    REQUIRE(controller.tryHandleEvent(Event::ArrowDown));
    REQUIRE(controller.tryHandleEvent(Event::ArrowRight));
    REQUIRE(controller.activeEditor()->parentListId() == parent);
    REQUIRE(controller.tryHandleEvent(Event::CtrlS));
    CHECK_FALSE(controller.hasPendingSubmission());
    CHECK(renderMembership(controller).contains("outside the parent List"));
    CHECK(fixture.runtime.library().snapshot().lists().size() == 1);
    CHECK(fixture.listPresentations.snapshot().empty());
  }

  TEST_CASE("Playlist membership - a stale destination cannot silently change the tag on retry")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Selected"});
    auto const target = fixture.addList("Tour", "#live");
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenMembership(ListMembershipOperation::Add, rt::kAllTracksListId, {.ids = {track}}));
    REQUIRE(renderMembership(controller).contains("#live"));
    auto update = fixture.runtimeOwnerPtr->libraryCommands().updateListAsync(
      rt::ListDraft{.listId = target, .name = "Tour", .expression = "#other"});
    auto const updateRes = rt::test::runRuntimeTask(fixture.runtime, std::move(update));
    REQUIRE(updateRes);
    REQUIRE(controller.tryHandleEvent(Event::Return));
    REQUIRE_FALSE(controller.hasPendingSubmission());
    auto const failed = renderMembership(controller);
    CHECK(failed.contains("Close and start again"));
    CHECK_FALSE(failed.contains("Retry"));
    REQUIRE(controller.tryHandleEvent(Event::Return));
    CHECK_FALSE(controller.hasPendingSubmission());
    CHECK(fixture.runtime.library().snapshot().selectionTags(std::array{track}).empty());
  }

  TEST_CASE("Playlist membership - the marked untitled track is identifiable on removal and retry")
  {
    auto fixture = AuthoringFixture{};
    auto const marked = fixture.addTrack({.title = "", .artist = "", .tags = {"live"}});
    auto const optRow = fixture.runtime.library().snapshot().trackRow(marked);
    REQUIRE(optRow);
    REQUIRE(optRow->optUriPath);
    auto const expected = "Marked: " + utility::pathToUtf8(optRow->optUriPath->filename());
    auto const target = fixture.addList("Mix", "#live");
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenMembership(
      ListMembershipOperation::Remove, target, {.ids = {marked}, .scope = TrackSelectionScope::MarkedWithoutFocus}));
    auto const prompt = renderMembership(controller);
    CHECK(prompt.contains(expected));
    CHECK(prompt.contains("Focused track excluded"));
    fixture.addList("Another");
    REQUIRE(controller.tryHandleEvent(Event::Return));
    auto const retry = renderMembership(controller);
    REQUIRE(retry.contains("Retry"));
    CHECK(retry.contains(expected));
  }

  TEST_CASE("Playlist membership - retry updates the captured label and new shared-tag warning")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Old title", .tags = {"live"}});
    auto const target = fixture.addList("Tour", "#live");
    auto controller = fixture.makeController();
    REQUIRE(controller.tryOpenMembership(ListMembershipOperation::Remove, target, {.ids = {track}}));
    REQUIRE(renderMembership(controller).contains("Old title"));
    auto const ids = std::array{track};
    auto const bindingRes = fixture.runtime.library().bindTrackTargets(ids);
    REQUIRE(bindingRes);
    auto update = fixture.runtimeOwnerPtr->libraryCommands().updateMetadataAsync(
      *bindingRes, rt::MetadataPatch{.optTitle = "New title"});
    auto const updateRes = rt::test::runRuntimeTask(fixture.runtime, std::move(update));
    REQUIRE(updateRes);
    REQUIRE(updateRes->status == rt::AuthoringStatus::Applied);
    fixture.addList("Concerts", "#live and $title?");
    REQUIRE(controller.tryHandleEvent(Event::Return));
    REQUIRE_FALSE(controller.hasPendingSubmission());
    REQUIRE(controller.tryHandleEvent(Event::Return));
    REQUIRE_FALSE(controller.hasPendingSubmission());
    auto const retry = renderMembership(controller);
    CHECK(retry.contains("New title"));
    CHECK_FALSE(retry.contains("Old title"));
    CHECK(retry.contains("Other Lists use this tag"));
    CHECK(retry.contains("Retry"));
    CHECK(fixture.runtime.library().snapshot().selectionTags(ids) == std::vector<std::string>{"live"});
    REQUIRE(controller.tryHandleEvent(Event::Return));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK(fixture.runtime.library().snapshot().selectionTags(ids).empty());
  }

  TEST_CASE("Playlist membership - a buffered save cannot accept a new revision before the draft redraws")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "First"});
    auto controller = fixture.makeController();
    startPlaylistDraft(controller, track, "Travel");
    fixture.addList("Another");
    REQUIRE(controller.tryHandleEvent(Event::CtrlS));
    REQUIRE(controller.tryHandleEvent(Event::CtrlS));
    REQUIRE_FALSE(controller.hasPendingSubmission());
    CHECK(renderMembership(controller).contains("library changed"));
    REQUIRE(controller.tryHandleEvent(Event::CtrlS));
    REQUIRE(controller.hasPendingSubmission());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    CHECK(fixture.runtime.library().snapshot().selectionTags(std::array{track}) == std::vector<std::string>{"Travel"});
  }

  TEST_CASE("Playlist membership - a rejected tag write leaves one pinned Playlist across retries")
  {
    auto directory = ao::test::TempDir{};
    auto spec = library::test::TrackSpec{.title = "Full"};
    constexpr std::size_t kMaximumTags = 16'383;

    for (std::size_t i = 0; i < kMaximumTags; ++i)
    {
      spec.tags.push_back("tag" + std::to_string(i));
    }

    // Interactive tag edits would search the growing tag list for every addition.
    auto const track = [&]
    {
      auto storage =
        library::test::makeTestMusicLibrary(directory.path(), rt::LibraryPaths{directory.path()}.databasePath());
      return library::test::addTrack(storage, spec);
    }();
    auto fixture = AuthoringFixture{std::move(directory)};
    auto controller = fixture.makeController();
    startPlaylistDraft(controller, track, "Travel");
    REQUIRE(controller.tryHandleEvent(Event::CtrlS));

    for (std::size_t attempt = 1; attempt <= 2; ++attempt)
    {
      CAPTURE(attempt);
      REQUIRE(controller.hasPendingSubmission());
      REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
      CHECK(fixture.settledCount == attempt);
      REQUIRE(controller.activeEditor() == nullptr);
      auto const retry = renderMembership(controller);
      INFO(retry);
      CHECK(retry.contains("Created Travel"));
      CHECK(retry.contains("Hot tag payload length"));
      CHECK(retry.contains("Retry"));
      auto const snapshot = fixture.runtime.library().snapshot();
      auto const lists = snapshot.lists();
      REQUIRE(lists.size() == 1);
      auto const optPin = fixture.listPresentations.presentationIdForList(lists.front().id);
      REQUIRE(optPin);
      CHECK(*optPin == rt::TrackPresetId{rt::BuiltinPreset::ListOrder});
      CHECK(snapshot.selectionTags(std::array{track}).size() == kMaximumTags);
      REQUIRE(controller.tryHandleEvent(attempt == 1 ? Event::Return : Event::Escape));
    }
  }

  TEST_CASE("Playlist membership - destruction suppresses notifications without dropping the submitted add",
            "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Selected"});
    auto const& changes = fixture.runtime.library().changes();
    auto const revision = changes.appliedRevision();
    {
      auto controller = fixture.makeController();
      startPlaylistDraft(controller, track, "Travel");
      REQUIRE(controller.tryHandleEvent(Event::CtrlS));
      REQUIRE(controller.hasPendingSubmission());
    }

    REQUIRE(fixture.executor->tryDrainUntil([&] { return changes.appliedRevision() == revision + 2; }));
    REQUIRE(fixture.executor->tryWaitUntilQueued());
    fixture.executor->drain();
    CHECK(fixture.openedLists.empty());
    CHECK(fixture.listPresentations.snapshot().empty());
    CHECK(fixture.settledCount == 0);
    CHECK(fixture.runtime.library().snapshot().selectionTags(std::array{track}) == std::vector<std::string>{"Travel"});
  }

  TEST_CASE("Playlist membership - a commit between creation and add retries only the original targets",
            "[concurrency]")
  {
    auto fixture = AuthoringFixture{};
    auto const track = fixture.addTrack({.title = "Selected", .uri = "one.flac"});
    auto const other = fixture.addTrack({.title = "Other", .uri = "two.flac"});
    auto controller = fixture.makeController();
    startPlaylistDraft(controller, track, "Travel");
    auto const& library = fixture.runtime.library();
    auto const before = library.changes().appliedRevision();
    REQUIRE(controller.tryHandleEvent(Event::CtrlS));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return library.changes().appliedRevision() > before; }));
    auto const created = library.snapshot().lists();
    REQUIRE(created.size() == 1);
    commitBeforeMembershipResumes(
      fixture,
      controller,
      [](rt::LibraryCommands& commands)
      { return commands.createListAsync(rt::ListDraft{.name = "Another", .expression = {}}); });
    REQUIRE(library.snapshot().selectionTags(std::array{track}).empty());
    auto const failed = renderMembership(controller);
    INFO(failed);
    CHECK(failed.contains("Created Travel"));
    CHECK(failed.contains("Retry"));
    auto const optPin = fixture.listPresentations.presentationIdForList(created.front().id);
    REQUIRE(optPin);
    CHECK(*optPin == rt::TrackPresetId{rt::BuiltinPreset::ListOrder});
    REQUIRE(controller.tryHandleEvent(Event::Return));
    REQUIRE(controller.hasPendingSubmission());
    REQUIRE(fixture.executor->tryDrainUntil([&] { return !controller.hasPendingSubmission(); }));
    auto const snapshot = library.snapshot();
    REQUIRE(snapshot.lists().size() == 2);
    CHECK(snapshot.selectionTags(std::array{track}) == std::vector<std::string>{"Travel"});
    CHECK(snapshot.selectionTags(std::array{other}).empty());
    CHECK(fixture.listPresentations.snapshot().size() == 1);
    CHECK(fixture.listPresentations.presentationIdForList(created.front().id).has_value());
    CHECK(renderMembership(controller).contains("Open Playlist"));
  }
} // namespace ao::tui::test
