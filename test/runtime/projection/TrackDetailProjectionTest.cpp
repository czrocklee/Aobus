// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/projection/TrackDetailProjection.h>

#include "test/TestFixtureSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/async/LoopExecutor.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackFieldValue.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/projection/TrackDetailSnapshot.h>
#include <ao/rt/source/TrackSourceCache.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    using F = TrackField;

    std::string aggregateString(AggregateValue<TrackFieldRawValue> const& agg)
    {
      if (!agg.optValue)
      {
        return {};
      }

      return std::get<std::string>(*agg.optValue);
    }

    struct TrackDetailProjectionFixture final
    {
      MusicLibraryFixture libraryFixture;
      async::LoopExecutor executor;
      LibraryChanges changes;
      LibraryCommandsFixture commandsFixture;
      TrackSourceCache sources;
      ViewService views;
      WorkspaceService workspace;

      TrackDetailProjectionFixture()
        : libraryFixture{}
        , changes{executor, 0, "test-library"}
        , commandsFixture{libraryFixture.library(), changes, executor}
        , sources{libraryFixture.library(), changes}
        , views{executor, libraryFixture.library(), sources, changes}
        , workspace{executor, views, libraryFixture.library(), changes}
      {
      }

      LibraryCommands& commands() { return commandsFixture.commands(); }

      TrackId addTrack(library::test::TrackSpec const& spec) { return commandsFixture.addTrack(spec); }

      TrackId addTrack(std::string_view const title)
      {
        return addTrack(library::test::TrackSpec{.title = std::string{title}});
      }
    };
  } // namespace

  TEST_CASE("TrackDetailProjection - refreshes selected fields after intersecting TracksMutated")
  {
    auto env = TrackDetailProjectionFixture{};

    auto const id1 = env.addTrack(library::test::TrackSpec{.title = "Before", .artist = "ArtistA", .album = "AlbumX"});

    auto const reply = ao::test::requireValue(env.workspace.navigate({.target = kAllTracksListId}));
    REQUIRE(env.views.setSelection(reply, {id1}));

    auto projPtr = env.workspace.detailProjection(ExplicitViewTarget{reply});

    auto snap = projPtr->snapshot();
    auto const expectedRevision = env.commandsFixture.library().snapshot().revision();
    CHECK(snap.selectionKind == SelectionKind::Single);
    CHECK(snap.libraryRevision == expectedRevision);
    auto const& titleAgg = snap.fields[static_cast<std::size_t>(F::Title)];
    REQUIRE(titleAgg.optValue);
    CHECK(aggregateString(titleAgg) == "Before");

    // Mutate the track in the library using the service
    {
      auto const patch = MetadataPatch{.optTitle = "After"};
      auto const targetIds = std::array{id1};
      REQUIRE(env.commandsFixture.updateMetadata(targetIds, patch));
    }

    // Mutation service already published the signal

    snap = projPtr->snapshot();
    CHECK(aggregateString(snap.fields[static_cast<std::size_t>(F::Title)]) == "After");
    CHECK(snap.libraryRevision == env.commandsFixture.library().snapshot().revision());
    CHECK(snap.libraryRevision > expectedRevision);
  }

  TEST_CASE("TrackDetailProjection - ignores non-intersecting TracksMutated")
  {
    auto env = TrackDetailProjectionFixture{};

    auto const id1 = env.addTrack("Selected");
    auto const id2 = env.addTrack("Other");

    auto const reply = ao::test::requireValue(env.workspace.navigate({.target = kAllTracksListId}));
    REQUIRE(env.views.setSelection(reply, {id1}));

    auto projPtr = env.workspace.detailProjection(ExplicitViewTarget{reply});
    std::int32_t publicationCount = 0;
    [[maybe_unused]] auto subscription =
      projPtr->subscribe([&](TrackDetailSnapshot const&) noexcept { ++publicationCount; });
    CHECK(publicationCount == 1);
    auto const capturedRevision = projPtr->snapshot().libraryRevision;

    // Mutate a track not in the selection
    auto const otherIds = std::array{id2};
    REQUIRE(env.commandsFixture.updateMetadata(otherIds, MetadataPatch{.optTitle = "Something Else"}));

    CHECK(publicationCount == 1);
    CHECK(projPtr->snapshot().trackIds == std::vector{id1});
    CHECK(aggregateString(projPtr->snapshot().fields[static_cast<std::size_t>(F::Title)]) == "Selected");
    CHECK(projPtr->snapshot().libraryRevision == capturedRevision);
    CHECK(env.commandsFixture.library().snapshot().revision() > capturedRevision);
  }

  TEST_CASE("TrackDetailProjection - a batch refreshes a multi-selection only when their ids intersect")
  {
    auto env = TrackDetailProjectionFixture{};
    auto selected = std::vector<TrackId>{};
    auto changed = std::vector<TrackId>{};

    for (std::size_t index = 0; index < 12; ++index)
    {
      selected.push_back(env.addTrack("Selected " + std::to_string(index)));
      changed.push_back(env.addTrack("Other " + std::to_string(index)));
    }

    auto projectionPtr = env.workspace.detailProjection(ExplicitSelectionTarget{selected});
    auto const initialRevision = projectionPtr->snapshot().libraryRevision;
    REQUIRE(env.commandsFixture.updateMetadata(changed, MetadataPatch{.optAlbum = "Other album"}));
    CHECK(projectionPtr->snapshot().libraryRevision == initialRevision);

    changed.push_back(selected.back());
    REQUIRE(env.commandsFixture.updateMetadata(changed, MetadataPatch{.optAlbum = "Shared album"}));
    auto const updated = projectionPtr->snapshot();
    CHECK(updated.libraryRevision == env.commandsFixture.library().snapshot().revision());
    CHECK(updated.trackIds == selected);
    CHECK(updated.fields[static_cast<std::size_t>(F::Album)].mixed);
  }

  TEST_CASE("TrackDetailProjection - the initial callback observes a selection change it triggers")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const first = env.addTrack("First");
    auto const second = env.addTrack("Second");
    auto const viewId = ao::test::requireValue(env.workspace.navigate({.target = kAllTracksListId}));
    REQUIRE(env.views.setSelection(viewId, {first}));
    auto projectionPtr = env.workspace.detailProjection(ExplicitViewTarget{viewId});
    auto selections = std::vector<std::vector<TrackId>>{};

    auto const subscription = projectionPtr->subscribe(
      [&](TrackDetailSnapshot const& snapshot)
      {
        selections.push_back(snapshot.trackIds);

        if (selections.size() == 1)
        {
          REQUIRE(env.views.setSelection(viewId, {second}));
          CHECK(snapshot.trackIds == std::vector{first});
        }
      });

    CHECK(selections == std::vector<std::vector<TrackId>>{{first}, {second}});
  }

  TEST_CASE("TrackDetailProjection - throwing from the initial callback leaves no subscription")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const selection = std::vector{env.addTrack("Selected")};
    auto const viewId = ao::test::requireValue(env.workspace.navigate({.target = kAllTracksListId}));
    auto projectionPtr = env.workspace.detailProjection(ExplicitViewTarget{viewId});
    std::size_t calls = 0;
    REQUIRE_THROWS_AS(projectionPtr->subscribe(
                        [&](TrackDetailSnapshot const&)
                        {
                          if (++calls == 1)
                          {
                            throw std::runtime_error{"initial observer"};
                          }
                        }),
                      std::runtime_error);

    REQUIRE(env.views.setSelection(viewId, selection));
    CHECK(projectionPtr->snapshot().trackIds == selection);
    CHECK(calls == 1);
  }

  TEST_CASE("TrackDetailProjection - the initial callback may release the projection and still read its snapshot")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const selection = std::vector{env.addTrack("Selected")};
    auto projectionPtr = env.workspace.detailProjection(ExplicitSelectionTarget{selection});
    auto argumentAfterDestruction = std::vector<TrackId>{};
    auto subscription = projectionPtr->subscribe(
      [&](TrackDetailSnapshot const& snapshot)
      {
        projectionPtr.reset();
        argumentAfterDestruction = snapshot.trackIds;
      });

    CHECK_FALSE(projectionPtr);
    CHECK(argumentAfterDestruction == selection);
    subscription.reset();
  }

  TEST_CASE("TrackDetailProjection - a nested selection preserves the current argument and supersedes delivery")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const outerSelection = std::vector{env.addTrack("Outer")};
    auto const nestedSelection = std::vector{env.addTrack("Nested")};
    auto const viewId = ao::test::requireValue(env.workspace.navigate({.target = kAllTracksListId}));
    auto const projectionPtr = env.workspace.detailProjection(ExplicitViewTarget{viewId});
    auto const laterProjectionPtr = env.workspace.detailProjection(ExplicitViewTarget{viewId});
    auto firstSelections = std::vector<std::vector<TrackId>>{};
    auto laterSelections = std::vector<std::vector<TrackId>>{};
    auto outerArgumentAfterNested = std::vector<TrackId>{};
    std::size_t laterCountAfterNested = 0;
    bool nestedSelectionSucceeded = false;

    auto const firstSub = projectionPtr->subscribe(
      [&](TrackDetailSnapshot const& snapshot)
      {
        firstSelections.push_back(snapshot.trackIds);

        if (snapshot.trackIds == outerSelection)
        {
          nestedSelectionSucceeded = env.views.setSelection(viewId, nestedSelection).has_value();
          laterCountAfterNested = laterSelections.size();
          outerArgumentAfterNested = snapshot.trackIds;
        }
      });
    auto const laterSub = projectionPtr->subscribe([&](TrackDetailSnapshot const& snapshot)
                                                   { laterSelections.push_back(snapshot.trackIds); });

    REQUIRE(env.views.setSelection(viewId, outerSelection));

    CHECK(nestedSelectionSucceeded);
    CHECK(outerArgumentAfterNested == outerSelection);
    CHECK(firstSelections == std::vector<std::vector<TrackId>>{{}, outerSelection, nestedSelection});
    CHECK(laterSelections == std::vector<std::vector<TrackId>>{{}, nestedSelection});
    CHECK(laterCountAfterNested == 2);
    CHECK(env.views.trackListState(viewId).selection == nestedSelection);
    CHECK(projectionPtr->snapshot().trackIds == nestedSelection);
    CHECK(laterProjectionPtr->snapshot().trackIds == nestedSelection);
  }

  TEST_CASE("TrackDetailProjection - destruction during a callback preserves its argument and stops delivery")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const selection = std::vector{env.addTrack("Selected")};
    auto const viewId = ao::test::requireValue(env.workspace.navigate({.target = kAllTracksListId}));
    auto projectionPtr = env.workspace.detailProjection(ExplicitViewTarget{viewId});
    auto argumentAfterDestruction = std::vector<TrackId>{};
    auto laterSelections = std::vector<std::vector<TrackId>>{};

    auto const firstSub = projectionPtr->subscribe(
      [&](TrackDetailSnapshot const& snapshot)
      {
        if (snapshot.trackIds == selection)
        {
          projectionPtr.reset();
          // The callback's argument must remain valid until it returns.
          argumentAfterDestruction = snapshot.trackIds;
        }
      });
    auto const laterSub = projectionPtr->subscribe([&](TrackDetailSnapshot const& snapshot)
                                                   { laterSelections.push_back(snapshot.trackIds); });

    REQUIRE(env.views.setSelection(viewId, selection));

    CHECK_FALSE(projectionPtr);
    CHECK(argumentAfterDestruction == selection);
    REQUIRE(laterSelections.size() == 1);
    CHECK(laterSelections.front().empty());
  }

  TEST_CASE("TrackDetailProjection - outstanding subscription is safe after projection destruction")
  {
    auto env = TrackDetailProjectionFixture{};
    auto subscription = async::Subscription{};
    std::int32_t publicationCount = 0;

    {
      auto projectionPtr = env.workspace.detailProjection(ExplicitSelectionTarget{std::vector<TrackId>{}});
      auto const emptySnapshot = projectionPtr->snapshot();
      CHECK(emptySnapshot.libraryRevision == env.commandsFixture.library().snapshot().revision());
      subscription = projectionPtr->subscribe([&](TrackDetailSnapshot const&) noexcept { ++publicationCount; });
      CHECK(publicationCount == 1);
    }

    subscription.reset();
    CHECK(publicationCount == 1);
  }

  TEST_CASE("TrackDetailProjection - aggregates common and mixed metadata for multi-select")
  {
    auto env = TrackDetailProjectionFixture{};

    auto const id1 = env.addTrack(library::test::TrackSpec{.title = "Song A", .artist = "Same", .album = "AlbumX"});
    auto const id2 = env.addTrack(library::test::TrackSpec{.title = "Song B", .artist = "Same", .album = "AlbumY"});

    auto const reply = ao::test::requireValue(env.workspace.navigate({.target = kAllTracksListId}));
    REQUIRE(env.views.setSelection(reply, {id1, id2}));

    auto const projPtr = env.workspace.detailProjection(ExplicitViewTarget{reply});
    auto const snap = projPtr->snapshot();

    CHECK(snap.selectionKind == SelectionKind::Multiple);

    // Titles differ
    CHECK(snap.fields[static_cast<std::size_t>(F::Title)].mixed);

    // Artists are the same
    auto const& artistAgg = snap.fields[static_cast<std::size_t>(F::Artist)];
    CHECK_FALSE(artistAgg.mixed);
    REQUIRE(artistAgg.optValue);
    CHECK(aggregateString(artistAgg) == "Same");

    // Albums differ
    CHECK(snap.fields[static_cast<std::size_t>(F::Album)].mixed);
  }

  TEST_CASE("TrackDetailProjection - mixed field remains mixed when a later value matches the first")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const id1 = env.addTrack(library::test::TrackSpec{.title = "Repeated", .artist = "Same"});
    auto const id2 = env.addTrack(library::test::TrackSpec{.title = "Different", .artist = "Same"});
    auto const id3 = env.addTrack(library::test::TrackSpec{.title = "Repeated", .artist = "Same"});

    auto const projPtr = env.workspace.detailProjection(ExplicitSelectionTarget{std::vector{id1, id2, id3}});
    auto const snap = projPtr->snapshot();
    auto const& title = snap.fields[static_cast<std::size_t>(F::Title)];
    auto const& artist = snap.fields[static_cast<std::size_t>(F::Artist)];

    CHECK(title.mixed);
    CHECK_FALSE(title.optValue);
    CHECK_FALSE(artist.mixed);
    REQUIRE(artist.optValue);
    CHECK(aggregateString(artist) == "Same");
  }

  TEST_CASE("TrackDetailProjection - explicit selection target snapshots provided track ids")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const id1 = env.addTrack(library::test::TrackSpec{.title = "Song A"});
    auto const projPtr = env.workspace.detailProjection(ExplicitSelectionTarget{std::vector{id1}});
    auto const snap = projPtr->snapshot();
    CHECK(snap.selectionKind == SelectionKind::Single);
    CHECK(aggregateString(snap.fields[static_cast<std::size_t>(F::Title)]) == "Song A");
  }

  TEST_CASE("TrackDetailProjection - explicit view target is empty when its view is already gone")
  {
    auto env = TrackDetailProjectionFixture{};
    [[maybe_unused]] auto const committedTrackId = env.addTrack("Committed");
    auto const committedRevision = env.commandsFixture.library().snapshot().revision();
    REQUIRE(committedRevision > 0);
    auto const viewId = ao::test::requireValue(env.workspace.navigate({.target = kAllTracksListId}));
    REQUIRE(env.workspace.closeView(viewId));

    auto const projPtr = env.workspace.detailProjection(ExplicitViewTarget{viewId});

    CHECK(projPtr->snapshot().selectionKind == SelectionKind::None);
    CHECK(projPtr->snapshot().trackIds.empty());
    CHECK(projPtr->snapshot().libraryRevision == 0);
  }

  TEST_CASE("TrackDetailProjection - explicit view target clears when its view closes")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const trackId = env.addTrack("Selected");
    auto const committedRevision = env.commandsFixture.library().snapshot().revision();
    REQUIRE(committedRevision > 0);
    auto const viewId = ao::test::requireValue(env.workspace.navigate({.target = kAllTracksListId}));
    REQUIRE(env.views.setSelection(viewId, {trackId}));
    auto const projPtr = env.workspace.detailProjection(ExplicitViewTarget{viewId});
    auto snapshots = std::vector<TrackDetailSnapshot>{};
    auto const subscription =
      projPtr->subscribe([&snapshots](TrackDetailSnapshot const& snapshot) { snapshots.push_back(snapshot); });
    REQUIRE(snapshots.size() == 1);

    REQUIRE(env.workspace.closeView(viewId));

    REQUIRE(snapshots.size() == 2);
    CHECK(snapshots.back().selectionKind == SelectionKind::None);
    CHECK(snapshots.back().trackIds.empty());
    CHECK(snapshots.back().libraryRevision == committedRevision);
    CHECK(projPtr->snapshot().selectionKind == SelectionKind::None);
    CHECK(projPtr->snapshot().libraryRevision == committedRevision);
  }

  TEST_CASE("TrackDetailProjection - focused view target follows focused view selection")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const id1 = env.addTrack(library::test::TrackSpec{.title = "Song A"});
    auto const id2 = env.addTrack(library::test::TrackSpec{.title = "Song B"});

    auto const projPtr = env.workspace.detailProjection(FocusedViewTarget{});

    // Subscribe to verify notifications
    std::int32_t callCount = 0;
    auto sub = projPtr->subscribe([&](TrackDetailSnapshot const&) noexcept { callCount++; });
    CHECK(callCount == 1); // Called immediately

    auto const reply1 = ao::test::requireValue(env.workspace.navigate({.target = kAllTracksListId}));

    while (env.executor.tryRunReadyTurn())
    {
    }

    REQUIRE(env.views.setSelection(reply1, {id1}));

    while (env.executor.tryRunReadyTurn())
    {
    }

    REQUIRE(env.workspace.navigate({.target = GlobalViewKind::AllTracks}));

    while (env.executor.tryRunReadyTurn())
    {
    }

    CHECK(callCount >= 2);
    CHECK(aggregateString(projPtr->snapshot().fields[static_cast<std::size_t>(F::Title)]) == "Song A");

    // Change selection in the focused view
    REQUIRE(env.views.setSelection(reply1, {id2}));

    while (env.executor.tryRunReadyTurn())
    {
    }

    CHECK(aggregateString(projPtr->snapshot().fields[static_cast<std::size_t>(F::Title)]) == "Song B");

    auto const secondView = ao::test::requireValue(env.workspace.navigate(
      {.target = FilteredListTarget{.listId = kAllTracksListId, .filterExpression = "$title = \"Song B\""}}));
    REQUIRE(secondView != reply1);
    REQUIRE(env.views.setSelection(secondView, {id2}));

    while (env.executor.tryRunReadyTurn())
    {
    }

    REQUIRE(aggregateString(projPtr->snapshot().fields[static_cast<std::size_t>(F::Title)]) == "Song B");
    auto const countBeforeOldSelection = callCount;
    REQUIRE(env.views.setSelection(reply1, {id1}));

    while (env.executor.tryRunReadyTurn())
    {
    }

    CHECK(callCount == countBeforeOldSelection);
    CHECK(aggregateString(projPtr->snapshot().fields[static_cast<std::size_t>(F::Title)]) == "Song B");

    REQUIRE(env.workspace.closeView(reply1));
    REQUIRE(env.workspace.closeView(secondView));

    while (env.executor.tryRunReadyTurn())
    {
    }

    CHECK(projPtr->snapshot().selectionKind == SelectionKind::None);
    sub = {};

    // A closed view is rejected by ViewService, independently of projection focus.
    auto const removedSelectionRes = env.views.setSelection(reply1, {id1});
    REQUIRE_FALSE(removedSelectionRes);
    CHECK(removedSelectionRes.error().code == Error::Code::NotFound);
    CHECK(projPtr->snapshot().selectionKind == SelectionKind::None);
  }

  TEST_CASE("TrackDetailProjection - focused view target initializes from active selection")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const id1 = env.addTrack(library::test::TrackSpec{.title = "Already Selected"});

    auto const viewId = ao::test::requireValue(env.workspace.navigate({.target = GlobalViewKind::AllTracks}));
    REQUIRE(env.views.setSelection(viewId, {id1}));

    auto const projPtr = env.workspace.detailProjection(FocusedViewTarget{});
    auto const snap = projPtr->snapshot();

    CHECK(snap.selectionKind == SelectionKind::Single);
    auto const& titleAgg = snap.fields[static_cast<std::size_t>(F::Title)];
    REQUIRE(titleAgg.optValue);
    CHECK(aggregateString(titleAgg) == "Already Selected");
  }

  TEST_CASE("TrackDetailProjection - missing tracks produce empty field values")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const projPtr = env.workspace.detailProjection(ExplicitSelectionTarget{std::vector{TrackId{9999}}});
    auto const snap = projPtr->snapshot();
    CHECK(snap.selectionKind == SelectionKind::Single);
    CHECK_FALSE(snap.fields[static_cast<std::size_t>(F::Title)].optValue);
  }

  TEST_CASE("TrackDetailProjection - tag aggregation exposes common tag ids")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const id1 = env.addTrack(library::test::TrackSpec{.title = "Song A"});

    // Add tag
    auto const targetIds = std::vector{id1};
    auto const tagsToAdd = std::vector<std::string>{"MyTag"};
    REQUIRE(env.commandsFixture.editTags(targetIds, tagsToAdd, {}));

    auto const projPtr = env.workspace.detailProjection(ExplicitSelectionTarget{std::vector{id1}});
    auto const snap = projPtr->snapshot();
    CHECK(snap.selectionKind == SelectionKind::Single);
    REQUIRE(snap.commonTagIds.size() == 1);
    CHECK(env.commandsFixture.library().snapshot().resolve(snap.commonTagIds.front()) == "MyTag");
  }

  TEST_CASE("TrackDetailProjection - custom metadata aggregation marks partial shared and mixed values")
  {
    auto env = TrackDetailProjectionFixture{};

    auto const id1 = env.addTrack("Song 1");
    auto const id2 = env.addTrack("Song 2");

    // Add custom metadata to id1
    {
      auto patch = MetadataPatch{};
      patch.customUpdates["Key1"] = "Value1";
      patch.customUpdates["Shared"] = "Same";
      patch.customUpdates["Mixed"] = "One";
      REQUIRE(env.commandsFixture.updateMetadata(std::vector{id1}, patch));
    }

    // Add custom metadata to id2
    {
      auto patch = MetadataPatch{};
      patch.customUpdates["Key2"] = "Value2";
      patch.customUpdates["Shared"] = "Same";
      patch.customUpdates["Mixed"] = "Two";
      REQUIRE(env.commandsFixture.updateMetadata(std::vector{id2}, patch));
    }

    auto const projPtr = env.workspace.detailProjection(ExplicitSelectionTarget{std::vector{id1, id2}});
    auto const snap = projPtr->snapshot();

    CHECK(snap.customMetadata.size() == 4); // Key1, Key2, Shared, Mixed (sorted by key)

    auto const findCustom = [&](std::string_view key) -> CustomMetadataItem const*
    {
      for (auto const& item : snap.customMetadata)
      {
        if (item.key == key)
        {
          return &item;
        }
      }

      return nullptr;
    };

    SECTION("Key1 is partial")
    {
      auto const* item = findCustom("Key1");
      REQUIRE(item);
      CHECK(item->presentOnAny);
      CHECK_FALSE(item->presentOnAll);
      CHECK_FALSE(item->value.mixed);
      REQUIRE(item->value.optValue);
      CHECK(*item->value.optValue == "Value1");
    }

    SECTION("Shared is present on all and not mixed")
    {
      auto const* item = findCustom("Shared");
      REQUIRE(item);
      CHECK(item->presentOnAny);
      CHECK(item->presentOnAll);
      CHECK_FALSE(item->value.mixed);
      REQUIRE(item->value.optValue);
      CHECK(*item->value.optValue == "Same");
    }

    SECTION("Mixed is present on all and mixed")
    {
      auto const* item = findCustom("Mixed");
      REQUIRE(item);
      CHECK(item->presentOnAny);
      CHECK(item->presentOnAll);
      CHECK(item->value.mixed);
      CHECK_FALSE(item->value.optValue);
    }
  }

  TEST_CASE("TrackDetailProjection - single selection projects custom metadata without mixed state")
  {
    auto env = TrackDetailProjectionFixture{};
    auto const seedTrackId = env.addTrack("Seed");
    auto const trackId = env.addTrack("Song");
    auto seedPatch = MetadataPatch{};
    seedPatch.customUpdates["Zulu"] = "Seed Value";
    REQUIRE(env.commandsFixture.updateMetadata(std::vector{seedTrackId}, seedPatch));
    auto patch = MetadataPatch{};
    patch.customUpdates["Alpha"] = "First";
    patch.customUpdates["Zulu"] = "Last";
    REQUIRE(env.commandsFixture.updateMetadata(std::vector{trackId}, patch));

    auto const projPtr = env.workspace.detailProjection(ExplicitSelectionTarget{std::vector{trackId}});
    auto const snapshot = projPtr->snapshot();

    REQUIRE(snapshot.customMetadata.size() == 2);
    CHECK(snapshot.customMetadata.front().key == "Alpha");
    CHECK(snapshot.customMetadata.back().key == "Zulu");
    CHECK(snapshot.customMetadata.front().presentOnAll);
    CHECK(snapshot.customMetadata.front().presentOnAny);
    CHECK_FALSE(snapshot.customMetadata.front().value.mixed);
    REQUIRE(snapshot.customMetadata.front().value.optValue);
    CHECK(*snapshot.customMetadata.front().value.optValue == "First");
    CHECK(snapshot.customMetadata.back().presentOnAll);
    CHECK(snapshot.customMetadata.back().presentOnAny);
    CHECK_FALSE(snapshot.customMetadata.back().value.mixed);
    REQUIRE(snapshot.customMetadata.back().value.optValue);
    CHECK(*snapshot.customMetadata.back().value.optValue == "Last");
  }
} // namespace ao::rt::test
