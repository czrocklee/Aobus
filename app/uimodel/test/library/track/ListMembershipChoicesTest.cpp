// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/uimodel/library/track/ListMembershipChoices.h>

#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/LoopExecutor.h>
#include <ao/i18n/IcuTextOrdering.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListStore.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

namespace ao::uimodel::test
{
  namespace
  {
    ListId seedList(rt::test::MusicLibraryFixture& storage,
                    std::string_view const name,
                    std::string_view const filter,
                    ListId const parentId = kInvalidListId)
    {
      auto transaction = library::test::writeTransaction(storage.library());
      auto builder = library::ListBuilder::makeEmpty().name(name).filter(filter).parentId(parentId);
      auto const id = ao::test::requireValue(
        transaction.apply([&builder](library::LibraryWrite& write) { return write.lists().create(builder); }));
      REQUIRE(transaction.commit());
      return id;
    }
  } // namespace

  TEST_CASE("ListMembershipChoices - counts only selected members inside each effective parent scope")
  {
    auto storage = rt::test::MusicLibraryFixture{};
    auto const newer =
      storage.addTrack(library::test::TrackSpec{.tags = {"both"}, .customMetadata = {{"catalog", "DG"}}, .year = 2024});
    auto const older = storage.addTrack(library::test::TrackSpec{.tags = {"both", "old"}, .year = 2010});
    storage.addTrack(library::test::TrackSpec{.tags = {"old"}, .year = 2024});
    auto const ids = std::array{older, newer};
    auto const root = seedList(storage, "Both", "#both");
    auto const partial = seedList(storage, "Old", "#old", root);
    auto const absent = seedList(storage, "Empty", "#absent", root);
    auto const recent = seedList(storage, "Recent", "$year >= 2020");
    auto const folder = seedList(storage, "Folder", "", recent);
    auto const subfolder = seedList(storage, "Subfolder", "", folder);
    auto const nested = seedList(storage, "Both", "#both", subfolder);
    auto const outside = seedList(storage, "Old", "#old", recent);
    auto const broken = seedList(storage, "Invalid", "(");
    auto const blocked = seedList(storage, "Blocked", "#both", broken);
    auto const nonBoolean = seedList(storage, "Non-boolean", "$artist");
    auto const rejected = seedList(storage, "Rejected", "#both", nonBoolean);
    auto const catalog = seedList(storage, "Catalog", "%catalog?");
    auto const cold = seedList(storage, "Cold", "#both", catalog);
    auto changes = rt::test::makeStateOnlyLibraryChanges(storage.library());
    auto commands = rt::test::LibraryCommandsFixture{storage.library(), changes};
    auto const snapshot = commands.library().snapshot();
    auto const choices = ao::test::requireValue(listMembershipChoices(snapshot, ids, nullptr));

    REQUIRE(choices.size() == 8);
    auto const checkChoice = [&choices](ListId const id, std::size_t const members, ListMembershipScope const scope)
    {
      auto const choice = std::ranges::find(choices, id, [](auto const& item) { return item.target.listId; });
      REQUIRE(choice != choices.end());
      CHECK(choice->memberCount == members);
      CHECK(choice->scope == scope);
    };
    checkChoice(root, 2, ListMembershipScope::Eligible);
    checkChoice(partial, 1, ListMembershipScope::Eligible);
    checkChoice(absent, 0, ListMembershipScope::Eligible);
    checkChoice(nested, 1, ListMembershipScope::OutsideParent);
    checkChoice(outside, 0, ListMembershipScope::OutsideParent);
    checkChoice(cold, 1, ListMembershipScope::OutsideParent);
    checkChoice(blocked, 0, ListMembershipScope::Unavailable);
    checkChoice(rejected, 0, ListMembershipScope::Unavailable);
    CHECK(isSelectionInListScope(snapshot, kInvalidListId, ids));
    CHECK(isSelectionInListScope(snapshot, rt::kAllTracksListId, ids));
    CHECK(isSelectionInListScope(snapshot, subfolder, std::array{newer}));
    CHECK_FALSE(isSelectionInListScope(snapshot, subfolder, ids));
    CHECK_FALSE(isSelectionInListScope(snapshot, broken, ids));
  }

  TEST_CASE("ListMembershipChoices - NFC tag identity covers membership and other Lists' compound references")
  {
    auto storage = rt::test::MusicLibraryFixture{};
    auto const id = storage.addTrack(library::test::TrackSpec{.tags = {"café"}});
    auto const playlist = seedList(storage, "Coffee", "#\"cafe\u0301\"");
    auto const computed = seedList(storage, "Other", R"(#tea and not #"café")");
    auto changes = rt::test::makeStateOnlyLibraryChanges(storage.library());
    auto commands = rt::test::LibraryCommandsFixture{storage.library(), changes};
    auto const snapshot = commands.library().snapshot();

    auto const choices = ao::test::requireValue(listMembershipChoices(snapshot, std::array{id}, nullptr));

    REQUIRE(choices.size() == 1);
    CHECK(choices.front().target.listId == playlist);
    CHECK(choices.front().memberCount == 1);
    CHECK(choices.front().scope == ListMembershipScope::Eligible);
    CHECK(isSharedMembershipTag(snapshot, playlist, "cafe\u0301"));
    CHECK_FALSE(isSharedMembershipTag(snapshot, playlist, "Café"));
    CHECK_FALSE(isSharedMembershipTag(snapshot, computed, "tea"));
    CHECK(isSharedMembershipTag(snapshot, kInvalidListId, "tea"));
  }

  TEST_CASE("ListMembershipChoices - ordering follows the current locale without reopening the library")
  {
    auto storage = rt::test::MusicLibraryFixture{};
    auto const ids = std::array{storage.addTrack("Song")};
    auto const zulu = seedList(storage, "Zulu", "#z");
    auto const aether = seedList(storage, "Äther", "#a");
    auto changes = rt::test::makeStateOnlyLibraryChanges(storage.library());
    auto commands = rt::test::LibraryCommandsFixture{storage.library(), changes};
    auto const snapshot = commands.library().snapshot();
    auto const germanPtr = ao::test::requireValue(i18n::createIcuTextOrderingPolicy("de-DE"));
    auto const swedishPtr = ao::test::requireValue(i18n::createIcuTextOrderingPolicy("sv-SE"));

    auto const first = ao::test::requireValue(listMembershipChoices(snapshot, ids, germanPtr.get()));
    auto const second = ao::test::requireValue(listMembershipChoices(snapshot, ids, swedishPtr.get()));
    REQUIRE(first.size() == 2);
    REQUIRE(second.size() == 2);
    CHECK(first.front().target.listId == aether);
    CHECK(second.front().target.listId == zulu);
  }

  TEST_CASE("ListMembershipChoices - an old chooser snapshot cannot silently bind to a later revision")
  {
    auto storage = rt::test::MusicLibraryFixture{};
    auto const ids = std::array{storage.addTrack("Song")};
    auto const playlist = seedList(storage, "Road", "#road");
    auto executor = async::LoopExecutor{};
    auto changes = rt::test::makeLibraryChanges(executor, storage.library());
    auto commands = rt::test::LibraryCommandsFixture{storage.library(), changes, executor};
    auto const editing = LibraryEditing{commands.commands()};
    auto const snapshot = commands.library().snapshot();
    auto sessionRes = ListMembershipAuthoringSession::begin(editing, ids, snapshot);
    REQUIRE(sessionRes);
    auto const addedRes = commands.runTask(sessionRes->addToListAsync(playlist));
    REQUIRE(addedRes);
    REQUIRE(addedRes->status == rt::AuthoringStatus::Applied);

    auto const staleRes = ListMembershipAuthoringSession::begin(editing, ids, snapshot);

    REQUIRE_FALSE(staleRes);
    CHECK(staleRes.error().code == Error::Code::InvalidState);
    CHECK(ListMembershipAuthoringSession::begin(editing, ids, commands.library().snapshot()));
  }
} // namespace ao::uimodel::test
