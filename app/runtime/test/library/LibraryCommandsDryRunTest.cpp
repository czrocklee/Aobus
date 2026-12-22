// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/testing/AudioFixtureDirectory.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Subscription.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListStore.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackStore.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    struct ChangeRecorder final
    {
      explicit ChangeRecorder(LibraryChanges& changes)
        : tracksSub{changes.onChanged([this](LibraryChangeSet const& event) noexcept
                                      { tracksMutated += !event.tracksMutated.empty(); }),}
        , collectionSub{changes.onChanged(
            [this](LibraryChangeSet const& event) noexcept
            { collectionChanged += !event.tracksInserted.empty() || !event.tracksDeleted.empty(); }),}
        , listsSub{changes.onChanged([this](LibraryChangeSet const& event) noexcept
                                     { listsMutated += !event.listsUpserted.empty() || !event.listsDeleted.empty(); }),}
      {
      }

      std::int32_t tracksMutated = 0;
      std::int32_t collectionChanged = 0;
      std::int32_t listsMutated = 0;

      async::Subscription tracksSub;
      async::Subscription collectionSub;
      async::Subscription listsSub;
    };

    bool hasTrack(MusicLibraryFixture& libraryFixture, TrackId trackId)
    {
      auto const transaction = libraryFixture.library().readTransaction();
      return libraryFixture.library()
        .tracks()
        .reader(transaction)
        .get(trackId, library::TrackStore::Reader::LoadMode::Both)
        .has_value();
    }

    std::size_t trackCount(MusicLibraryFixture& libraryFixture)
    {
      std::size_t count = 0;
      auto const transaction = libraryFixture.library().readTransaction();

      for ([[maybe_unused]] auto const& item : libraryFixture.library().tracks().reader(transaction))
      {
        ++count;
      }

      return count;
    }

    std::string trackTitle(MusicLibraryFixture& libraryFixture, TrackId trackId)
    {
      auto const transaction = libraryFixture.library().readTransaction();
      auto const optView =
        libraryFixture.library().tracks().reader(transaction).get(trackId, library::TrackStore::Reader::LoadMode::Hot);
      REQUIRE(optView);
      return std::string{optView->metadata().title()};
    }

    bool hasTrackTag(MusicLibraryFixture& libraryFixture, TrackId trackId, std::string_view tag)
    {
      auto const transaction = libraryFixture.library().readTransaction();
      auto const optView =
        libraryFixture.library().tracks().reader(transaction).get(trackId, library::TrackStore::Reader::LoadMode::Hot);
      REQUIRE(optView);
      auto const builder = ao::test::requireValue(
        library::TrackBuilder::fromCommittedHotView(*optView, libraryFixture.library().dictionary()));
      return std::ranges::contains(builder.tags().names(), tag);
    }

    bool hasList(MusicLibraryFixture& libraryFixture, ListId listId)
    {
      auto const transaction = libraryFixture.library().readTransaction();
      return libraryFixture.library().lists().reader(transaction).get(listId).has_value();
    }

    std::size_t listCount(MusicLibraryFixture& libraryFixture)
    {
      std::size_t count = 0;
      auto const transaction = libraryFixture.library().readTransaction();

      for ([[maybe_unused]] auto const& item : libraryFixture.library().lists().reader(transaction))
      {
        ++count;
      }

      return count;
    }

    std::string listName(MusicLibraryFixture& libraryFixture, ListId listId)
    {
      auto const transaction = libraryFixture.library().readTransaction();
      auto const optView = libraryFixture.library().lists().reader(transaction).get(listId);
      REQUIRE(optView);
      return std::string{optView->name()};
    }

    bool containsListOrderTrack(MusicLibraryFixture& libraryFixture, ListId listId, TrackId trackId)
    {
      auto const transaction = libraryFixture.library().readTransaction();
      auto const optView = libraryFixture.library().lists().reader(transaction).get(listId);
      REQUIRE(optView);
      return std::ranges::contains(optView->orderTrackIds(), trackId);
    }

    ListId createListWithOrder(MusicLibraryFixture& libraryFixture,
                               std::string_view name,
                               std::vector<TrackId> trackIds = {})
    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto builder = library::ListBuilder::makeEmpty().name(name);

      for (auto const trackId : trackIds)
      {
        builder.orderTrackIds().add(trackId);
      }

      auto const createRes =
        transaction.apply([&builder](library::LibraryWrite& write) { return write.lists().create(builder); });
      REQUIRE(createRes);
      REQUIRE(transaction.commit());
      return *createRes;
    }

    std::filesystem::path copyFixtureAudio(MusicLibraryFixture const& libraryFixture, std::string const& name)
    {
      auto const source = audio::test::audioFixtureDirectory() / "empty.flac";

      INFO("Required audio fixture: " << source);
      REQUIRE(std::filesystem::is_regular_file(source));

      auto const destination = libraryFixture.root() / name;
      std::filesystem::create_directories(destination.parent_path());
      std::filesystem::copy_file(source, destination, std::filesystem::copy_options::overwrite_existing);
      return destination;
    }
  } // namespace

  TEST_CASE("LibraryCommands - dry-run previews metadata updates without committing")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Before");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const recorder = ChangeRecorder{changes};
    auto const patch = MetadataPatch{.optTitle = "After"};

    auto const dryRunRes = commandsFixture.runTask(commands.previewUpdateMetadataAsync(std::vector{trackId}, patch));

    REQUIRE(dryRunRes);
    REQUIRE(dryRunRes->changes.size() == 1);
    REQUIRE(dryRunRes->changes[0].fields.size() == 1);
    CHECK(dryRunRes->changes[0].fields[0] ==
          TrackFieldChange{.field = "title", .oldValue = "Before", .newValue = "After"});
    CHECK(trackTitle(libraryFixture, trackId) == "Before");
    CHECK(recorder.tracksMutated == 0);

    auto const commitRes = commandsFixture.updateMetadata(std::array{trackId}, patch);
    REQUIRE(commitRes);
    CHECK(*commitRes == *dryRunRes);
    CHECK(trackTitle(libraryFixture, trackId) == "After");
    CHECK(recorder.tracksMutated == 1);
  }

  TEST_CASE("LibraryCommands - dry-run and commit agree on explicit title clears in a mixed batch")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const titled = libraryFixture.addTrack("Before");
    auto const blank = libraryFixture.addTrack("");
    auto const cleared = libraryFixture.addTrack("");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const patch = MetadataPatch{.optTitle = ""};
    REQUIRE(commandsFixture.updateMetadata(std::array{cleared}, patch));
    auto publications = std::vector<LibraryChangeSet>{};
    [[maybe_unused]] auto const subscription =
      changes.onChanged([&publications](LibraryChangeSet const& event) noexcept { publications.push_back(event); });
    auto const selection = std::array{titled, blank, blank, cleared};
    auto const targets = commandsFixture.bind(selection);
    auto const revisionBefore = targets.revision();
    auto const expected = std::vector<TrackChangeRecord>{
      {.trackId = titled, .fields = {{.field = "title", .oldValue = "Before", .newValue = ""}}},
      {
        .trackId = blank,
        .fields =
          {
            {
              .field = "title",
              .oldValue = "",
              .newValue = "",
              .optReason = TrackFieldChangeReason::ExplicitClearRecorded,
            },
          },
      },
    };

    auto const previewRes = commandsFixture.runTask(
      commands.previewUpdateMetadataAsync(std::vector<TrackId>{selection.begin(), selection.end()}, patch));
    REQUIRE(previewRes);
    CHECK(previewRes->changes == expected);
    CHECK(publications.empty());
    CHECK(commandsFixture.bind(selection).revision() == revisionBefore);
    {
      auto const transaction = libraryFixture.library().readTransaction();
      auto const optBlank =
        libraryFixture.library().tracks().reader(transaction).get(blank, library::TrackStore::Reader::LoadMode::Hot);
      REQUIRE(optBlank);
      CHECK_FALSE(optBlank->metadata().isTitleExplicitlyCleared());
    }

    auto const commitRes = commandsFixture.runTask(commands.updateMetadataAsync(targets, patch));
    REQUIRE(commitRes);
    CHECK(commitRes->status == AuthoringStatus::Applied);
    CHECK(commitRes->reply == *previewRes);
    REQUIRE(commitRes->optNextTargets);
    CHECK(commitRes->optNextTargets->revision() == revisionBefore + 1);
    CHECK(std::ranges::equal(commitRes->optNextTargets->trackIds(), selection));

    auto const staleRes =
      commandsFixture.runTask(commands.updateMetadataAsync(targets, MetadataPatch{.optTitle = "Stale"}));
    REQUIRE(staleRes);
    CHECK(staleRes->status == AuthoringStatus::Stale);
    CHECK(staleRes->reply.changes.empty());

    auto const repeatRes = commandsFixture.runTask(commands.updateMetadataAsync(*commitRes->optNextTargets, patch));
    REQUIRE(repeatRes);
    CHECK(repeatRes->status == AuthoringStatus::NoOp);
    CHECK(repeatRes->reply.changes.empty());
    CHECK(commandsFixture.bind(selection).revision() == revisionBefore + 1);
    REQUIRE(publications.size() == 1);
    CHECK(publications[0].tracksMutated == std::vector<TrackId>{titled, blank});
    CHECK(publications[0].libraryRevision == revisionBefore + 1);
    auto const transaction = libraryFixture.library().readTransaction();
    auto const reader = libraryFixture.library().tracks().reader(transaction);

    for (auto const trackId : std::array{titled, blank, cleared})
    {
      auto const optView = reader.get(trackId, library::TrackStore::Reader::LoadMode::Hot);
      REQUIRE(optView);
      CHECK(optView->metadata().title().empty());
      CHECK(optView->metadata().isTitleExplicitlyCleared());
    }
  }

  TEST_CASE("LibraryCommands - numeric metadata preview and commit report only changed fields in target order")
  {
    auto fixture = MusicLibraryFixture{};
    auto& storage = fixture.library();
    auto const first = fixture.addTrack(library::test::TrackSpec{.title = "First", .trackTotal = 12});
    auto const second = fixture.addTrack(
      library::test::TrackSpec{.title = "Second", .year = 2024, .discNumber = 2, .discTotal = 3, .trackNumber = 3});
    auto const unchanged = fixture.addTrack(library::test::TrackSpec{
      .title = "Unchanged",
      .year = 2024,
      .discNumber = 2,
      .trackNumber = 3,
      .trackTotal = 12,
    });
    auto changes = makeStateOnlyLibraryChanges(storage);
    auto commandsFixture = LibraryCommandsFixture{storage, changes};
    auto& commands = commandsFixture.commands();
    auto publications = std::vector<LibraryChangeSet>{};
    auto const subscription =
      changes.onChanged([&publications](LibraryChangeSet const& event) noexcept { publications.push_back(event); });
    auto const selection = std::array{second, unchanged, first};
    auto const targets = commandsFixture.bind(selection);
    auto const revision = targets.revision();
    auto const patch =
      MetadataPatch{.optYear = 2024, .optTrackNumber = 3, .optTrackTotal = 12, .optDiscNumber = 2, .optDiscTotal = 0};
    auto const expected = std::vector<TrackChangeRecord>{
      {
        .trackId = second,
        .fields =
          {
            {.field = "trackTotal", .oldValue = "0", .newValue = "12"},
            {.field = "discTotal", .oldValue = "3", .newValue = "0"},
          },
      },
      {
        .trackId = first,
        .fields =
          {
            {.field = "year", .oldValue = "2020", .newValue = "2024"},
            {.field = "trackNumber", .oldValue = "1", .newValue = "3"},
            {.field = "discNumber", .oldValue = "1", .newValue = "2"},
          },
      },
    };
    auto const readNumbers = [&storage](TrackId id)
    {
      auto const transaction = storage.readTransaction();
      auto const optTrack = storage.tracks().reader(transaction).get(id);
      REQUIRE(optTrack);
      auto const metadata = optTrack->metadata();
      return std::to_array<std::uint16_t>(
        {metadata.year(), metadata.trackNumber(), metadata.trackTotal(), metadata.discNumber(), metadata.discTotal()});
    };

    auto const previewRes =
      commandsFixture.runTask(commands.previewUpdateMetadataAsync({selection.begin(), selection.end()}, patch));
    REQUIRE(previewRes);
    CHECK(previewRes->changes == expected);
    CHECK(publications.empty());
    CHECK(commandsFixture.bind(selection).revision() == revision);
    CHECK(readNumbers(first) == std::array<std::uint16_t, 5>{2020, 1, 12, 1, 0});
    CHECK(readNumbers(second) == std::array<std::uint16_t, 5>{2024, 3, 0, 2, 3});

    auto const commitRes = commandsFixture.runTask(commands.updateMetadataAsync(targets, patch));
    REQUIRE(commitRes);
    CHECK(commitRes->status == AuthoringStatus::Applied);
    CHECK(commitRes->reply.changes == expected);
    REQUIRE(commitRes->optNextTargets);
    CHECK(commitRes->optNextTargets->revision() == revision + 1);
    CHECK(std::ranges::equal(commitRes->optNextTargets->trackIds(), selection));

    auto const staleRes = commandsFixture.runTask(commands.updateMetadataAsync(targets, patch));
    REQUIRE(staleRes);
    CHECK(staleRes->status == AuthoringStatus::Stale);
    CHECK(staleRes->reply.changes.empty());

    auto const repeatRes = commandsFixture.runTask(commands.updateMetadataAsync(*commitRes->optNextTargets, patch));
    REQUIRE(repeatRes);
    CHECK(repeatRes->status == AuthoringStatus::NoOp);
    CHECK(repeatRes->reply.changes.empty());
    CHECK(commandsFixture.bind(selection).revision() == revision + 1);
    REQUIRE(publications.size() == 1);
    CHECK(publications.front().libraryRevision == revision + 1);
    CHECK(publications.front().tracksMutated == std::vector{second, first});

    for (auto const id : selection)
    {
      CHECK(readNumbers(id) == std::array<std::uint16_t, 5>{2024, 3, 12, 2, 0});
    }
  }

  TEST_CASE("LibraryCommands - metadata preview does not publish dictionary symbols")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Track");
    auto const& dictionary = libraryFixture.library().dictionary();
    auto const initialSize = dictionary.size();
    auto const initialGeneration = dictionary.generation();
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    bool callbackSawDictionary = false;
    [[maybe_unused]] auto const subscription = changes.onChanged(
      [&](LibraryChangeSet const&) noexcept
      { callbackSawDictionary = dictionary.findId("Preview Artist") && dictionary.findId("Preview Key"); });
    auto patch = MetadataPatch{.optArtist = "Preview Artist"};
    patch.customUpdates.emplace("Preview Key", "Preview Value");

    auto const previewRes = commandsFixture.runTask(commands.previewUpdateMetadataAsync(std::vector{trackId}, patch));

    REQUIRE(previewRes);
    CHECK(dictionary.size() == initialSize);
    CHECK(dictionary.generation() == initialGeneration);
    CHECK_FALSE(dictionary.findId("Preview Artist"));
    CHECK_FALSE(dictionary.findId("Preview Key"));
    CHECK_FALSE(callbackSawDictionary);

    auto const commitRes = commandsFixture.updateMetadata(std::array{trackId}, patch);

    REQUIRE(commitRes);
    CHECK(*commitRes == *previewRes);
    CHECK(dictionary.size() == initialSize + 2);
    CHECK(dictionary.generation() == initialGeneration + 1);
    CHECK(callbackSawDictionary);
  }

  TEST_CASE("LibraryCommands - dry-run previews tag edits without committing")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Track");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const recorder = ChangeRecorder{changes};
    auto const tags = std::array{std::string{"Favorite"}};
    auto const& dictionary = libraryFixture.library().dictionary();
    auto const initialSize = dictionary.size();
    auto const initialGeneration = dictionary.generation();

    auto const dryRunRes =
      commandsFixture.runTask(commands.previewEditTagsAsync(std::vector{trackId}, {tags.begin(), tags.end()}, {}));

    REQUIRE(dryRunRes);
    REQUIRE(dryRunRes->changes.size() == 1);
    CHECK(dryRunRes->changes[0].addedTags == std::vector<std::string>{"Favorite"});
    CHECK_FALSE(hasTrackTag(libraryFixture, trackId, "Favorite"));
    CHECK_FALSE(dictionary.findId("Favorite"));
    CHECK(dictionary.size() == initialSize);
    CHECK(dictionary.generation() == initialGeneration);
    CHECK(recorder.tracksMutated == 0);

    auto const commitRes = commandsFixture.editTags(std::array{trackId}, tags, {});
    REQUIRE(commitRes);
    CHECK(*commitRes == *dryRunRes);
    CHECK(hasTrackTag(libraryFixture, trackId, "Favorite"));
    CHECK(dictionary.findId("Favorite"));
    CHECK(dictionary.size() == initialSize + 1);
    CHECK(dictionary.generation() == initialGeneration + 1);
    CHECK(recorder.tracksMutated == 1);
  }

  TEST_CASE("LibraryCommands - dry-run previews list creation without committing")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const recorder = ChangeRecorder{changes};
    auto const draft = ListDraft{.name = "Draft"};

    auto const dryRunRes = commandsFixture.runTask(commands.previewCreateListAsync(draft));

    REQUIRE(dryRunRes);
    CHECK(listCount(libraryFixture) == 0);
    CHECK(recorder.listsMutated == 0);

    auto const commitRes = commandsFixture.runTask(commands.createListAsync(draft));
    REQUIRE(commitRes);
    auto const transaction = libraryFixture.library().readTransaction();
    auto const optList = libraryFixture.library().lists().reader(transaction).get(*commitRes);
    REQUIRE(optList);
    CHECK(optList->name() == "Draft");
    CHECK(optList->filter().empty());
    CHECK(recorder.listsMutated == 1);
  }

  TEST_CASE("LibraryCommands - list creation preview rejects an invalid draft without committing")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const recorder = ChangeRecorder{changes};
    auto const revisionBefore = libraryFixture.library().libraryRevision(libraryFixture.library().readTransaction());
    auto const draft = ListDraft{.name = "Invalid", .expression = "("};

    auto const previewRes = commandsFixture.runTask(commands.previewCreateListAsync(draft));

    REQUIRE_FALSE(previewRes);
    CHECK(previewRes.error().code == Error::Code::FormatRejected);
    CHECK(previewRes.error().message.contains("invalid list filter"));
    CHECK(listCount(libraryFixture) == 0);
    CHECK(libraryFixture.library().libraryRevision(libraryFixture.library().readTransaction()) == revisionBefore);
    CHECK(recorder.listsMutated == 0);
  }

  TEST_CASE("LibraryCommands - dry-run previews list updates without committing")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Track");
    auto const listId = createListWithOrder(libraryFixture, "Before", {trackId});
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const recorder = ChangeRecorder{changes};
    auto const draft = ListDraft{.listId = listId, .name = "After"};

    auto const dryRunRes = commandsFixture.runTask(commands.previewUpdateListAsync(draft));

    REQUIRE(dryRunRes);
    CHECK(dryRunRes->changed);
    REQUIRE(dryRunRes->fieldChanges.size() == 1);
    CHECK(dryRunRes->fieldChanges[0] == ListFieldChange{.field = "name", .oldValue = "Before", .newValue = "After"});
    CHECK(listName(libraryFixture, listId) == "Before");
    CHECK(containsListOrderTrack(libraryFixture, listId, trackId));
    CHECK(recorder.listsMutated == 0);

    auto const commitRes = commandsFixture.runTask(commands.updateListAsync(draft));
    REQUIRE(commitRes);
    CHECK(*commitRes == *dryRunRes);
    CHECK(listName(libraryFixture, listId) == "After");
    CHECK(containsListOrderTrack(libraryFixture, listId, trackId));
    CHECK(recorder.listsMutated == 1);
  }

  TEST_CASE("LibraryCommands - dry-run previews list deletion without committing")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Track");
    auto const listId = createListWithOrder(libraryFixture, "Delete Me", {trackId});
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const recorder = ChangeRecorder{changes};

    auto const dryRunRes = commandsFixture.runTask(commands.previewDeleteListAsync(listId));

    REQUIRE(dryRunRes);
    CHECK(dryRunRes->name == "Delete Me");
    CHECK(dryRunRes->orderTrackIdCount == 1);
    CHECK(hasList(libraryFixture, listId));
    CHECK(recorder.listsMutated == 0);

    auto const commitRes = commandsFixture.runTask(commands.deleteListAsync(listId));
    REQUIRE(commitRes);
    CHECK(*commitRes == *dryRunRes);
    CHECK_FALSE(hasList(libraryFixture, listId));
    CHECK(recorder.listsMutated == 1);
  }

  TEST_CASE("LibraryCommands - dry-run previews track deletion without committing")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Delete Track");
    auto const listId = createListWithOrder(libraryFixture, "Ordered", {trackId});
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const recorder = ChangeRecorder{changes};

    auto const dryRunRes = commandsFixture.runTask(commands.previewDeleteTrackAsync(trackId));

    REQUIRE(dryRunRes);
    CHECK(dryRunRes->trackId == trackId);
    CHECK(dryRunRes->title == "Delete Track");
    CHECK(dryRunRes->removedFromListIds == std::vector<ListId>{listId});
    CHECK(hasTrack(libraryFixture, trackId));
    CHECK(containsListOrderTrack(libraryFixture, listId, trackId));
    CHECK(recorder.tracksMutated == 0);
    CHECK(recorder.collectionChanged == 0);
    CHECK(recorder.listsMutated == 0);

    auto const commitRes = commandsFixture.runTask(commands.deleteTrackAsync(trackId));
    REQUIRE(commitRes);
    CHECK(*commitRes == *dryRunRes);
    CHECK_FALSE(hasTrack(libraryFixture, trackId));
    CHECK_FALSE(containsListOrderTrack(libraryFixture, listId, trackId));
    CHECK(recorder.tracksMutated == 0);
    CHECK(recorder.collectionChanged == 1);
    CHECK(recorder.listsMutated == 1);
  }

  TEST_CASE("LibraryCommands - dry-run previews track creation without committing")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const recorder = ChangeRecorder{changes};
    auto const absValidFile = copyFixtureAudio(libraryFixture, "music/song.flac");

    REQUIRE(std::filesystem::is_regular_file(absValidFile));

    auto const dryRunRes = commandsFixture.runTask(commands.previewCreateTrackFromFileAsync(absValidFile));

    REQUIRE(dryRunRes);
    CHECK(dryRunRes->uri == "music/song.flac");
    CHECK(trackCount(libraryFixture) == 0);
    CHECK_FALSE(
      libraryFixture.library().manifest().reader(libraryFixture.library().readTransaction()).get("music/song.flac"));
    CHECK(recorder.tracksMutated == 0);
    CHECK(recorder.collectionChanged == 0);

    auto const commitRes = commandsFixture.runTask(commands.createTrackFromFileAsync(absValidFile));
    REQUIRE(commitRes);
    CHECK(commitRes->uri == dryRunRes->uri);
    CHECK(commitRes->title == dryRunRes->title);
    CHECK(commitRes->artist == dryRunRes->artist);
    CHECK(hasTrack(libraryFixture, commitRes->trackId));
    CHECK(
      libraryFixture.library().manifest().reader(libraryFixture.library().readTransaction()).get("music/song.flac"));
    CHECK(recorder.tracksMutated == 0);
    CHECK(recorder.collectionChanged == 1);
  }
} // namespace ao::rt::test
