// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/library/LibraryCommands.h>

#include "test/TestFixtureSupport.h"
#include "test/library/MusicLibraryTestSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/ListStore.h>
#include <ao/library/TrackStore.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibrarySnapshot.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  TEST_CASE("LibraryCommands - updateMetadata publishes TracksMutated")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Original Title");

    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};

    auto mutated = std::vector<TrackId>{};
    auto const sub = changes.onChanged([&](LibraryChangeSet const& event) noexcept { mutated = event.tracksMutated; });

    auto const targetIds = std::array{trackId};
    auto const res = commandsFixture.updateMetadata(targetIds, MetadataPatch{.optTitle = "New Title"});

    REQUIRE(res);
    CHECK_FALSE(res->changes.empty());
    REQUIRE(mutated.size() == 1);
    CHECK(mutated[0] == trackId);
  }

  TEST_CASE("LibraryCommands - observers see committed metadata")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Original Title");

    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};

    std::size_t observedMutationCount = 0;
    auto observedTrackId = TrackId{kInvalidTrackId};
    std::uint64_t observedRevision = 0;
    auto const sub = changes.onChanged(
      [&](LibraryChangeSet const& event) noexcept
      {
        observedMutationCount = event.tracksMutated.size();
        observedTrackId = event.tracksMutated.empty() ? kInvalidTrackId : event.tracksMutated.front();
        observedRevision = event.libraryRevision;
      });

    auto const targetIds = std::array{trackId};
    auto const res = commandsFixture.updateMetadata(targetIds, MetadataPatch{.optTitle = "Committed Title"});

    REQUIRE(res);
    CHECK_FALSE(res->changes.empty());
    REQUIRE(observedMutationCount == 1);
    CHECK(observedTrackId == trackId);

    auto const transaction = libraryFixture.library().readTransaction();
    CHECK(libraryFixture.library().libraryRevision(transaction) == observedRevision);
    auto const optView =
      libraryFixture.library().tracks().reader(transaction).get(trackId, library::TrackStore::Reader::LoadMode::Hot);
    REQUIRE(optView);
    CHECK(optView->metadata().title() == "Committed Title");
  }

  TEST_CASE("LibraryCommands - updateMetadata reports no mutation for identical values")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Original Title");

    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};

    auto mutated = std::vector<TrackId>{};
    auto const sub = changes.onChanged([&](LibraryChangeSet const& event) noexcept { mutated = event.tracksMutated; });

    auto const targetIds = std::array{trackId};
    auto const revisionBefore = commandsFixture.bind(targetIds).revision();
    auto const res = commandsFixture.updateMetadata(targetIds, MetadataPatch{.optTitle = "Original Title"});

    REQUIRE(res);
    CHECK(res->changes.empty());
    CHECK(commandsFixture.bind(targetIds).revision() == revisionBefore);
    CHECK(mutated.empty());
  }

  TEST_CASE("LibraryCommands - updateMetadata compares canonical Unicode identity")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Café");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto mutated = std::vector<TrackId>{};
    auto const sub = changes.onChanged([&](LibraryChangeSet const& event) noexcept { mutated = event.tracksMutated; });

    auto const targetIds = std::array{trackId};
    auto const revisionBefore = commandsFixture.bind(targetIds).revision();
    auto const res = commandsFixture.updateMetadata(targetIds, MetadataPatch{.optTitle = "Cafe\u0301"});

    REQUIRE(res);
    CHECK(res->changes.empty());
    CHECK(commandsFixture.bind(targetIds).revision() == revisionBefore);
    CHECK(mutated.empty());
  }

  TEST_CASE("LibraryCommands - omitted title preserves a clear until text replaces it")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const cleared = libraryFixture.addTrack("");
    auto const blank = libraryFixture.addTrack("");
    auto& storage = libraryFixture.library();
    auto changes = makeStateOnlyLibraryChanges(storage);
    auto commandsFixture = LibraryCommandsFixture{storage, changes};
    REQUIRE(commandsFixture.updateMetadata(std::array{cleared}, MetadataPatch{.optTitle = ""}));
    REQUIRE(commandsFixture.updateMetadata(std::array{cleared, blank}, MetadataPatch{.optArtist = "New artist"}));

    {
      auto const transaction = storage.readTransaction();
      auto const reader = storage.tracks().reader(transaction);
      auto const optCleared = reader.get(cleared, library::TrackStore::Reader::LoadMode::Hot);
      auto const optBlank = reader.get(blank, library::TrackStore::Reader::LoadMode::Hot);
      REQUIRE(optCleared);
      REQUIRE(optBlank);
      CHECK(optCleared->metadata().title().empty());
      CHECK(optCleared->metadata().isTitleExplicitlyCleared());
      CHECK(optBlank->metadata().title().empty());
      CHECK_FALSE(optBlank->metadata().isTitleExplicitlyCleared());
    }

    auto patch = MetadataPatch{};
    auto expectedTitle = std::string{};

    SECTION("Replacement text is NFC-normalized")
    {
      patch.optTitle = " Cafe\u0301 ";
      expectedTitle = " Café ";
    }

    SECTION("Whitespace alone is still a nonempty title")
    {
      patch.optTitle = "  ";
      expectedTitle = "  ";
    }

    auto const res = commandsFixture.updateMetadata(std::array{cleared}, patch);
    REQUIRE(res);
    auto const expected =
      TrackChangeRecord{.trackId = cleared, .fields = {{.field = "title", .oldValue = "", .newValue = expectedTitle}}};
    CHECK(res->changes == std::vector{expected});
    auto const transaction = storage.readTransaction();
    auto const optView = storage.tracks().reader(transaction).get(cleared, library::TrackStore::Reader::LoadMode::Hot);
    REQUIRE(optView);
    CHECK(optView->metadata().title() == expectedTitle);
    CHECK_FALSE(optView->metadata().isTitleExplicitlyCleared());
  }

  TEST_CASE("LibraryCommands - updateMetadata accepts complete metadata patches")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Original Title");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};

    auto const targetIds = std::array{trackId};
    auto const patch = MetadataPatch{.optTitle = "New Title",
                                     .optArtist = "Artist",
                                     .optAlbum = "Album",
                                     .optAlbumArtist = "Album Artist",
                                     .optGenre = "Rock",
                                     .optComposer = "Composer",
                                     .optWork = "Work",
                                     .optMovement = "Movement",
                                     .optYear = 2024,
                                     .optTrackNumber = 1,
                                     .optTrackTotal = 10,
                                     .optDiscNumber = 1,
                                     .optDiscTotal = 2,
                                     .optCredits = CreditReplacement{
                                       .kinds = std::bitset<library::kCreditKindCount>{0b1111},
                                       .entries = {{.name = "Conductor", .kind = library::CreditKind::Conductor},
                                                   {.name = "Ensemble", .kind = library::CreditKind::Ensemble},
                                                   {.name = "Soloist", .kind = library::CreditKind::Soloist}},
                                     }};

    auto const res = commandsFixture.updateMetadata(targetIds, patch);
    REQUIRE(res);
    CHECK_FALSE(res->changes.empty());

    auto const transaction = libraryFixture.library().readTransaction();
    auto const optView =
      libraryFixture.library().tracks().reader(transaction).get(trackId, library::TrackStore::Reader::LoadMode::Both);
    REQUIRE(optView);
    auto const& dictionary = libraryFixture.library().dictionary();
    CHECK(optView->metadata().title() == "New Title");
    CHECK(dictionary.get(optView->metadata().artistId()) == "Artist");
    CHECK(dictionary.get(optView->metadata().albumId()) == "Album");
    CHECK(dictionary.get(optView->metadata().albumArtistId()) == "Album Artist");
    CHECK(dictionary.get(optView->metadata().genreId()) == "Rock");
    CHECK(dictionary.get(optView->metadata().composerId()) == "Composer");
    auto const performance = optView->performance();
    REQUIRE(performance.credits(library::CreditKind::Conductor).size() == 1);
    REQUIRE(performance.credits(library::CreditKind::Ensemble).size() == 1);
    REQUIRE(performance.credits(library::CreditKind::Soloist).size() == 1);
    CHECK(performance.credits(library::CreditKind::Performer).empty());
    CHECK(dictionary.get(performance.credits(library::CreditKind::Conductor)[0].nameId) == "Conductor");
    CHECK(dictionary.get(performance.credits(library::CreditKind::Ensemble)[0].nameId) == "Ensemble");
    CHECK(dictionary.get(performance.credits(library::CreditKind::Soloist)[0].nameId) == "Soloist");
    CHECK(dictionary.get(optView->work().workId()) == "Work");
    CHECK(dictionary.get(optView->work().movementId()) == "Movement");
    CHECK(optView->metadata().year() == 2024);
    CHECK(optView->metadata().trackNumber() == 1);
    CHECK(optView->metadata().trackTotal() == 10);
    CHECK(optView->metadata().discNumber() == 1);
    CHECK(optView->metadata().discTotal() == 2);
  }

  TEST_CASE("LibraryCommands - batch cold-only and mixed metadata edits preserve each track after reopening")
  {
    auto const temp = ao::test::TempDir{};
    auto const databasePath = temp.path() / "db";
    auto const originals = std::array{
      library::test::TrackSpec{
        .title = "A longer curated title",
        .uri = "album/first.flac",
        .tags = {"favorite"},
        .customMetadata = {{"catalog", "An extended catalog note"}},
      },
      library::test::TrackSpec{
        .title = "Two",
        .artist = "Second artist",
        .uri = "next.flac",
        .tags = {"later"},
        .customMetadata = {{"shelf", "B2"}},
      },
    };
    auto patch = MetadataPatch{.optWork = "New work"};
    auto ids = std::array<TrackId, originals.size()>{};
    std::uint64_t expectedRevision = 0;

    {
      auto storage = library::test::makeTestMusicLibrary(temp.path(), databasePath);

      for (std::size_t index = 0; index < originals.size(); ++index)
      {
        ids[index] = library::test::addTrack(storage, originals[index]);
      }

      if (GENERATE(false, true))
      {
        patch.optArtist = "New artist";
        REQUIRE_FALSE(storage.dictionary().findId(*patch.optArtist));
      }

      REQUIRE_FALSE(storage.dictionary().findId("New work"));
      auto changes = makeStateOnlyLibraryChanges(storage);
      auto commandsFixture = LibraryCommandsFixture{storage, changes};
      expectedRevision = commandsFixture.bind(ids).revision() + 1;
      REQUIRE(commandsFixture.updateMetadata(ids, patch));
    }

    auto const reopened = library::test::makeTestMusicLibrary(temp.path(), databasePath);
    auto const read = reopened.readTransaction();
    auto const reader = reopened.tracks().reader(read);
    CHECK(reopened.libraryRevision(read) == expectedRevision);
    CHECK(reader.entryCount() == ids.size());

    for (std::size_t index = 0; index < ids.size(); ++index)
    {
      auto const optView = reader.get(ids[index], library::TrackStore::Reader::LoadMode::Both);
      REQUIRE(optView);
      auto const stored = library::test::trackSpecFromView(reopened, *optView);
      CHECK(stored.artist == patch.optArtist.value_or(originals[index].artist));
      CHECK(stored.work == "New work");
      CHECK(stored.title == originals[index].title);
      CHECK(stored.uri == originals[index].uri);
      CHECK(stored.tags == originals[index].tags);
      CHECK(stored.customMetadata == originals[index].customMetadata);
    }
  }

  TEST_CASE("LibraryCommands - updateMetadata applies and removes custom metadata")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Track");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};

    auto const targetIds = std::array{trackId};

    SECTION("Add/Update custom key")
    {
      auto patch = MetadataPatch{};
      patch.customUpdates["MyKey"] = "MyValue";
      REQUIRE(commandsFixture.updateMetadata(targetIds, patch));

      auto const transaction = libraryFixture.library().readTransaction();
      auto const optView =
        libraryFixture.library().tracks().reader(transaction).get(trackId, library::TrackStore::Reader::LoadMode::Both);
      REQUIRE(optView);
      auto const custom = optView->customMetadata();
      CHECK(std::ranges::distance(custom) == 1);
      auto const first = *custom.begin();
      CHECK(libraryFixture.library().dictionary().get(first.first) == "MyKey");
      CHECK(first.second == "MyValue");
    }

    SECTION("Remove custom key")
    {
      {
        auto patch = MetadataPatch{};
        patch.customUpdates["ToDelete"] = "Value";
        REQUIRE(commandsFixture.updateMetadata(targetIds, patch));
      }

      {
        auto patch = MetadataPatch{};
        patch.customUpdates["ToDelete"] = std::nullopt;
        REQUIRE(commandsFixture.updateMetadata(targetIds, patch));
      }

      auto const transaction = libraryFixture.library().readTransaction();
      auto const optView =
        libraryFixture.library().tracks().reader(transaction).get(trackId, library::TrackStore::Reader::LoadMode::Both);
      REQUIRE(optView);
      CHECK(std::ranges::distance(optView->customMetadata()) == 0);
    }
  }

  TEST_CASE("LibraryCommands - custom metadata uses canonical key and value identity")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Track");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto const targetIds = std::array{trackId};

    auto add = MetadataPatch{};
    add.customUpdates["Résumé"] = "Café";
    REQUIRE(commandsFixture.updateMetadata(targetIds, add));

    auto equivalent = MetadataPatch{};
    equivalent.customUpdates["Re\u0301sume\u0301"] = "Cafe\u0301";
    auto const equivalentRes = commandsFixture.updateMetadata(targetIds, equivalent);
    REQUIRE(equivalentRes);
    CHECK(equivalentRes->changes.empty());

    auto remove = MetadataPatch{};
    remove.customUpdates["Re\u0301sume\u0301"] = std::nullopt;
    REQUIRE(commandsFixture.updateMetadata(targetIds, remove));

    auto const transaction = libraryFixture.library().readTransaction();
    auto const optView =
      libraryFixture.library().tracks().reader(transaction).get(trackId, library::TrackStore::Reader::LoadMode::Both);
    REQUIRE(optView);
    CHECK(std::ranges::distance(optView->customMetadata()) == 0);
  }

  TEST_CASE("LibraryCommands - updateMetadata returns storage errors without committing")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Track");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto const revisionBefore = commandsFixture.bind(std::array{trackId}).revision();

    auto mutated = std::vector<TrackId>{};
    auto const sub = changes.onChanged([&](LibraryChangeSet const& event) noexcept { mutated = event.tracksMutated; });

    auto patch = MetadataPatch{};
    patch.customUpdates["oversized"] = std::string(70'000, 'x');

    auto const res = commandsFixture.updateMetadata(std::array{trackId}, patch);

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::ValueTooLarge);
    CHECK(res.error().message.contains("Failed to update track data"));
    CHECK(res.error().message.contains("Custom metadata would make the padded cold Track record exceed"));

    CHECK(mutated.empty());

    auto const transaction = libraryFixture.library().readTransaction();
    CHECK(libraryFixture.library().libraryRevision(transaction) == revisionBefore);
    auto const optView =
      libraryFixture.library().tracks().reader(transaction).get(trackId, library::TrackStore::Reader::LoadMode::Both);
    REQUIRE(optView);
    CHECK(std::ranges::distance(optView->customMetadata()) == 0);
  }

  TEST_CASE("LibraryCommands - createList persists its draft")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const draft = ListDraft{
      .name = "List",
      .description = "Created description",
      .expression = R"(#favorite)",
    };

    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(draft)));

    CHECK(listId != kInvalidListId);
    auto const optNode = commandsFixture.library().snapshot().listNode(listId);
    REQUIRE(optNode);
    CHECK(optNode->id == listId);
    CHECK(optNode->parentId == kInvalidListId);
    CHECK(optNode->name == "List");
    CHECK(optNode->description == "Created description");
    CHECK(optNode->expression == R"(#favorite)");
  }

  TEST_CASE("LibraryCommands - updateList persists its draft")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const listId = ao::test::requireValue(
      commandsFixture.runTask(commands.createListAsync(ListDraft{.name = "List", .expression = R"(#favorite)"})));
    auto const updateDraft = ListDraft{
      .listId = listId,
      .name = "Updated",
      .description = "Updated description",
      .expression = R"(#favorite or #recent)",
    };

    auto const updateRes = commandsFixture.runTask(commands.updateListAsync(updateDraft));

    REQUIRE(updateRes);
    CHECK(*updateRes ==
          UpdateListReply{
            .changed = true,
            .fieldChanges =
              {
                ListFieldChange{.field = "name", .oldValue = "List", .newValue = "Updated"},
                ListFieldChange{.field = "description", .oldValue = "", .newValue = "Updated description"},
                ListFieldChange{.field = "filter", .oldValue = R"(#favorite)", .newValue = R"(#favorite or #recent)"},
              },
          });
    auto const optNode = commandsFixture.library().snapshot().listNode(listId);
    REQUIRE(optNode);
    CHECK(optNode->id == listId);
    CHECK(optNode->parentId == kInvalidListId);
    CHECK(optNode->name == "Updated");
    CHECK(optNode->description == "Updated description");
    CHECK(optNode->expression == R"(#favorite or #recent)");
  }

  TEST_CASE("LibraryCommands - List display identity is NFC while filter bytes remain opaque")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const expression = std::string{"$title = 'Cafe\u0301'"};
    auto listIdRes = commandsFixture.runTask(
      commands.createListAsync(ListDraft{.name = "Café", .description = "Crème", .expression = expression}));
    REQUIRE(listIdRes);
    auto const listId = *listIdRes;

    auto updateRes = commandsFixture.runTask(commands.updateListAsync(ListDraft{
      .listId = listId,
      .name = "Cafe\u0301",
      .description = "Cre\u0300me",
      .expression = expression,
    }));

    REQUIRE(updateRes);
    CHECK_FALSE(updateRes->changed);
    auto const optNode = commandsFixture.library().snapshot().listNode(listId);
    REQUIRE(optNode);
    CHECK(optNode->name == "Café");
    CHECK(optNode->description == "Crème");
    CHECK(optNode->expression == expression);
  }

  TEST_CASE("LibraryCommands - updateList publishes ListsMutated")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();

    auto draft = ListDraft{};
    draft.name = "Original";
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(draft)));

    auto upserted = std::vector<ListId>{};
    auto const sub = changes.onChanged([&](LibraryChangeSet const& ev) noexcept { upserted = ev.listsUpserted; });

    auto updateDraft = ListDraft{};
    updateDraft.listId = listId;
    updateDraft.name = "Updated";
    auto const updateRes = commandsFixture.runTask(commands.updateListAsync(updateDraft));
    REQUIRE(updateRes);

    REQUIRE(upserted.size() == 1);
    CHECK(upserted[0] == listId);
  }

  TEST_CASE("LibraryCommands - createList rejects malformed expressions")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto draft = ListDraft{};
    draft.name = "Invalid";
    draft.expression = "(";

    auto const res = commandsFixture.runTask(commands.createListAsync(draft));

    REQUIRE(!res);
    CHECK(res.error().code == Error::Code::FormatRejected);
    CHECK(res.error().message.contains("invalid list filter"));
    CHECK(libraryFixture.library().lists().reader(libraryFixture.library().readTransaction()).begin() ==
          library::ListStore::Reader::Iterator{});
  }

  TEST_CASE("LibraryCommands - createList accepts an empty expression as the parent identity")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto draft = ListDraft{};
    draft.name = "Empty";

    auto const res = commandsFixture.runTask(commands.createListAsync(draft));

    REQUIRE(res);
    auto const optNode = commandsFixture.library().snapshot().listNode(*res);
    REQUIRE(optNode);
    CHECK(optNode->expression.empty());
  }

  TEST_CASE("LibraryCommands - createList rejects a missing parent")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto draft = ListDraft{};
    draft.name = "Child";
    draft.parentId = ListId{999};

    auto const res = commandsFixture.runTask(commands.createListAsync(draft));

    REQUIRE(!res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(res.error().message.contains("list parent not found"));
  }

  TEST_CASE("LibraryCommands - updateList rejects itself as parent")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto draft = ListDraft{};
    draft.name = "List";
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(draft)));
    draft.listId = listId;
    draft.parentId = listId;

    auto const res = commandsFixture.runTask(commands.updateListAsync(draft));

    REQUIRE(!res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(res.error().message.contains("list parent cannot be the list itself"));
  }

  TEST_CASE("LibraryCommands - updateList rejects a descendant as parent")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto parentDraft = ListDraft{};
    parentDraft.name = "Parent";
    auto const parentId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(parentDraft)));

    auto childDraft = ListDraft{};
    childDraft.name = "Child";
    childDraft.parentId = parentId;
    auto const childId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(childDraft)));

    auto grandchildDraft = ListDraft{};
    grandchildDraft.name = "Grandchild";
    grandchildDraft.parentId = childId;
    auto const grandchildId =
      ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(grandchildDraft)));

    parentDraft.listId = parentId;
    parentDraft.parentId = grandchildId;
    auto const res = commandsFixture.runTask(commands.updateListAsync(parentDraft));

    REQUIRE(!res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(res.error().message.contains("list parent cannot be a descendant of the list"));
  }

  TEST_CASE("LibraryCommands - updateList skips unchanged drafts")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();

    auto draft = ListDraft{};
    draft.name = "List";
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(draft)));
    draft.listId = listId;

    auto const revisionBefore = commandsFixture.library().snapshot().revision();
    auto upserted = std::vector<ListId>{};
    auto const sub = changes.onChanged([&](LibraryChangeSet const& ev) noexcept { upserted = ev.listsUpserted; });

    auto const updateRes = commandsFixture.runTask(commands.updateListAsync(draft));
    REQUIRE(updateRes);
    CHECK_FALSE(updateRes->changed);
    CHECK(commandsFixture.library().snapshot().revision() == revisionBefore);
    CHECK(upserted.empty());
  }

  TEST_CASE("LibraryCommands - updateList reports missing lists as NotFound")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const retainedId = ao::test::requireValue(commandsFixture.runTask(
      commands.createListAsync(ListDraft{.name = "Retained", .description = "Keep me", .expression = "#retained"})));
    auto const revisionBefore = commandsFixture.library().snapshot().revision();
    auto events = std::vector<LibraryChangeSet>{};
    auto const sub = changes.onChanged([&events](LibraryChangeSet const& event) noexcept { events.push_back(event); });
    auto draft = ListDraft{};
    draft.listId = ListId{999};
    draft.name = "Missing";

    auto const res = commandsFixture.runTask(commands.updateListAsync(draft));

    REQUIRE(!res);
    CHECK(res.error().code == Error::Code::NotFound);
    CHECK(res.error().message.contains("list not found: 999"));
    CHECK(events.empty());
    auto const snapshot = commandsFixture.library().snapshot();
    CHECK(snapshot.revision() == revisionBefore);
    auto const nodes = snapshot.lists();
    REQUIRE(nodes.size() == 1);
    CHECK(nodes[0].id == retainedId);
    CHECK(nodes[0].parentId == kInvalidListId);
    CHECK(nodes[0].name == "Retained");
    CHECK(nodes[0].description == "Keep me");
    CHECK(nodes[0].expression == "#retained");
    CHECK_FALSE(snapshot.listNode(ListId{999}));
  }

  TEST_CASE("LibraryCommands - deleteList publishes ListsMutated")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();

    auto draft = ListDraft{};
    draft.name = "ToDelete";
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(draft)));

    auto deleted = std::vector<ListId>{};
    auto const sub = changes.onChanged([&](LibraryChangeSet const& ev) noexcept { deleted = ev.listsDeleted; });

    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(listId)));

    REQUIRE(deleted.size() == 1);
    CHECK(deleted[0] == listId);
  }

  TEST_CASE("LibraryCommands - subtree delete previews and commits every descendant atomically")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const parentId =
      ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{.name = "Parent"})));
    auto const childId = ao::test::requireValue(
      commandsFixture.runTask(commands.createListAsync(ListDraft{.parentId = parentId, .name = "Child"})));
    auto const grandchildId = ao::test::requireValue(
      commandsFixture.runTask(commands.createListAsync(ListDraft{.parentId = childId, .name = "Grandchild"})));
    auto const unrelatedId =
      ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{.name = "Unrelated"})));

    auto const ordinaryDeleteRes = commandsFixture.runTask(commands.deleteListAsync(parentId));
    REQUIRE_FALSE(ordinaryDeleteRes);
    CHECK(ordinaryDeleteRes.error().code == Error::Code::Conflict);
    CHECK(ordinaryDeleteRes.error().message.contains("Child"));

    auto const revisionBefore = commandsFixture.library().snapshot().revision();
    auto events = std::vector<LibraryChangeSet>{};
    auto const sub = changes.onChanged([&events](LibraryChangeSet const& event) noexcept { events.push_back(event); });
    auto const previewRes = commandsFixture.runTask(commands.previewDeleteListAndDescendantsAsync(parentId));

    REQUIRE(previewRes);
    CHECK(previewRes->rootListId == parentId);
    REQUIRE(previewRes->deletedLists.size() == 3);
    CHECK(previewRes->deletedLists[0].listId == parentId);
    CHECK(previewRes->deletedLists[1].listId == childId);
    CHECK(previewRes->deletedLists[2].listId == grandchildId);
    CHECK(commandsFixture.library().snapshot().revision() == revisionBefore);
    CHECK(commandsFixture.library().snapshot().listNode(parentId).has_value());
    CHECK(commandsFixture.library().snapshot().listNode(childId).has_value());
    CHECK(commandsFixture.library().snapshot().listNode(grandchildId).has_value());
    CHECK(events.empty());

    auto const res = commandsFixture.runTask(commands.deleteListAndDescendantsAsync(parentId));

    REQUIRE(res);
    CHECK(*res == *previewRes);
    REQUIRE(events.size() == 1);
    CHECK(events.front() == LibraryChangeSet{
                              .libraryRevision = revisionBefore + 1,
                              .listsDeleted = {parentId, childId, grandchildId},
                            });
    CHECK_FALSE(commandsFixture.library().snapshot().listNode(parentId).has_value());
    CHECK_FALSE(commandsFixture.library().snapshot().listNode(childId).has_value());
    CHECK_FALSE(commandsFixture.library().snapshot().listNode(grandchildId).has_value());
    CHECK(commandsFixture.library().snapshot().listNode(unrelatedId).has_value());
  }
} // namespace ao::rt::test
