// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/library/LibrarySnapshot.h>

#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/ResourceStoreTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/library/LibraryOwner.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/AudioCodec.h>
#include <ao/AudioScalars.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/FileTimestamp.h>
#include <ao/PictureType.h>
#include <ao/async/Runtime.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/FileStatus.h>
#include <ao/library/LibraryUri.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/ResourceStore.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackStore.h>
#include <ao/library/WritableMusicLibrary.h>
#include <ao/query/FormatExpression.h>
#include <ao/query/Parser.h>
#include <ao/rt/CoreRuntime.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryPaths.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt::test
{
  using namespace ao::test;
  using namespace std::chrono_literals;

  namespace
  {
    constexpr auto kTrackUri = "music/song.flac";
    constexpr auto kCoverBytes = std::array{std::byte{0x01}, std::byte{0x23}, std::byte{0x45}, std::byte{0x67}};
    constexpr auto kCredits = std::array{
      library::CreditView{.name = "Conductor", .kind = library::CreditKind::Conductor},
      library::CreditView{.name = "Ensemble", .kind = library::CreditKind::Ensemble},
      library::CreditView{.name = "Soloist", .kind = library::CreditKind::Soloist},
    };

    struct SeededReadModelLibrary final
    {
      TrackId trackId{};
      TrackId otherTrackId{};
      ResourceId resourceId{};
      DictionaryId artistId{};
      DictionaryId albumId{};
      ListId orderedListId{};
      ListId filteredListId{};
    };

    std::unique_ptr<CoreRuntime> makeCoreRuntime(ao::test::TempDir const& tempDir)
    {
      return std::make_unique<CoreRuntime>(
        ao::test::requireValue(CoreRuntime::create(std::make_unique<InlineExecutor>(),
                                                   tempDir.path(),
                                                   LibraryPaths{tempDir.path()}.databasePath(),
                                                   tempDir.path() / "cache",
                                                   library::test::kTestMusicLibraryMapBytes)));
    }

    SeededReadModelLibrary seedLibrary(ao::test::TempDir const& tempDir)
    {
      auto musicLibrary =
        library::test::makeTestMusicLibrary(tempDir.path(), LibraryPaths{tempDir.path()}.databasePath());
      auto transaction = library::test::writeTransaction(musicLibrary);

      auto resourceWriter = library::test::physicalWriter(musicLibrary.resources(), transaction);
      auto resourceIdRes = resourceWriter.create(kCoverBytes);
      REQUIRE(resourceIdRes);
      auto const resourceId = *resourceIdRes;

      auto trackBuilder = library::TrackBuilder::makeEmpty();
      trackBuilder.metadata()
        .title("A Song")
        .artist("An Artist")
        .album("The Album")
        .albumArtist("Album Artist")
        .genre("Rock")
        .composer("Composer")
        .credits(kCredits)
        .work("Work")
        .movement("Movement")
        .year(2026)
        .discNumber(2)
        .discTotal(3)
        .trackNumber(4)
        .trackTotal(12)
        .movementNumber(1)
        .movementTotal(2);
      trackBuilder.property()
        .uri(kTrackUri)
        // <chrono> owns this literal; include-cleaner cannot map the using-directive provider.
        .duration(245s) // NOLINT(misc-include-cleaner)
        .bitrate(Bitrate{960000})
        .sampleRate(SampleRate{48000})
        .channels(Channels{2})
        .bitDepth(BitDepth{24})
        .codec(AudioCodec::Flac);
      trackBuilder.customMetadata().add("catalog", "Archiv 123");
      trackBuilder.tags().add("Favorite").add("Live");
      trackBuilder.coverArt().add(PictureType::FrontCover, resourceId);

      auto manifestBuilder = library::FileManifestBuilder::makeEmpty();
      manifestBuilder.fileSize(123456789)
        .mtime(FileTimestamp{.seconds = 987654321, .nanoseconds = 500000000})
        .status(library::FileStatus::Missing);
      auto otherTrackBuilder = library::TrackBuilder::makeEmpty();
      otherTrackBuilder.metadata().title("Another Song");
      otherTrackBuilder.property().uri("other.flac");
      otherTrackBuilder.tags().add("Favorite").add("acoustic").add("Acoustic");
      auto orderedListBuilder = library::ListBuilder::makeEmpty();
      auto filteredListBuilder = library::ListBuilder::makeEmpty();
      auto trackId = kInvalidTrackId;
      auto otherTrackId = kInvalidTrackId;
      auto orderedListId = kInvalidListId;
      auto filteredListId = kInvalidListId;
      REQUIRE(transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          auto trackWriter = write.tracks();
          trackId = ao::test::requireValue(trackWriter.create(trackBuilder, manifestBuilder));
          otherTrackId =
            ao::test::requireValue(trackWriter.create(otherTrackBuilder, library::FileManifestBuilder::makeEmpty()));

          orderedListBuilder.name("Ordered List").description("Pinned songs").orderTrackIds().add(trackId);
          auto listWriter = write.lists();
          orderedListId = ao::test::requireValue(listWriter.create(orderedListBuilder));
          filteredListBuilder.name("Filtered List").parentId(orderedListId).filter("$artist = \"An Artist\"");
          filteredListId = ao::test::requireValue(listWriter.create(filteredListBuilder));
          return {};
        }));

      REQUIRE(transaction.commit());
      auto const optArtistId = musicLibrary.dictionary().findId("An Artist");
      auto const optAlbumId = musicLibrary.dictionary().findId("The Album");
      REQUIRE(optArtistId);
      REQUIRE(optAlbumId);

      return SeededReadModelLibrary{
        .trackId = trackId,
        .otherTrackId = otherTrackId,
        .resourceId = resourceId,
        .artistId = *optArtistId,
        .albumId = *optAlbumId,
        .orderedListId = orderedListId,
        .filteredListId = filteredListId,
      };
    }
  } // namespace

  TEST_CASE("LibrarySnapshot - evaluates a scalar format against one track including custom fields")
  {
    auto const temp = ao::test::TempDir{};
    auto const seeded = seedLibrary(temp);
    auto runtimePtr = makeCoreRuntime(temp);
    auto const parsedRes = query::parse(R"($artist " - " $title " / " %catalog " / " @codec)");
    REQUIRE(parsedRes);
    auto const planRes = query::compileFormat(*parsedRes);
    REQUIRE(planRes);
    auto const snapshot = runtimePtr->library().snapshot();
    CHECK(snapshot.formatTrack(seeded.trackId, *planRes) == "An Artist - A Song / Archiv 123 / FLAC");
    CHECK_FALSE(snapshot.formatTrack(kInvalidTrackId, *planRes));
    CHECK_FALSE(snapshot.formatTrack(TrackId{999999}, *planRes));
    auto const customParsedRes = query::parse("%catalog");
    REQUIRE(customParsedRes);
    auto const customPlanRes = query::compileFormat(*customParsedRes);
    REQUIRE(customPlanRes);
    CHECK(snapshot.formatTrack(seeded.otherTrackId, *customPlanRes) == "");
  }

  TEST_CASE("LibrarySnapshot - reads track rows and dictionary values")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const seeded = seedLibrary(tempDir);
    auto runtimePtr = makeCoreRuntime(tempDir);
    auto const& reads = runtimePtr->library();

    auto const scope = reads.snapshot();

    auto const optRow = scope.trackRow(seeded.trackId);
    REQUIRE(optRow);

    auto const& row = *optRow;
    CHECK(row.id == seeded.trackId);
    CHECK(row.coverArtId == seeded.resourceId);
    REQUIRE(row.optUriPath);
    CHECK(*row.optUriPath == (std::filesystem::path{tempDir.path()} / kTrackUri).lexically_normal());
    CHECK(row.title == "A Song");
    CHECK(row.artist == "An Artist");
    CHECK(row.album == "The Album");
    CHECK(row.albumArtist == "Album Artist");
    CHECK(row.genre == "Rock");
    CHECK(row.composer == "Composer");
    CHECK(row.conductor == "Conductor");
    CHECK(row.ensemble == "Ensemble");
    CHECK(row.work == "Work");
    CHECK(row.movement == "Movement");
    CHECK(row.soloist == "Soloist");
    CHECK(row.tags == std::vector<std::string>{"Favorite", "Live"});
    CHECK(row.duration == 245s);
    CHECK(row.year == 2026);
    CHECK(row.discNumber == 2);
    CHECK(row.discTotal == 3);
    CHECK(row.trackNumber == 4);
    CHECK(row.trackTotal == 12);
    CHECK(row.movementNumber == 1);
    CHECK(row.movementTotal == 2);
    CHECK(row.sampleRate == 48000);
    CHECK(row.channels == 2);
    CHECK(row.bitDepth == 24);
    CHECK(row.codec == AudioCodec::Flac);
    CHECK(row.bitrate == 960000);
    CHECK(row.fileSize == 123456789);
    REQUIRE(row.optModifiedTime);
    CHECK(*row.optModifiedTime == FileTimestamp{.seconds = 987654321, .nanoseconds = 500000000});
    CHECK(row.status == library::FileStatus::Missing);

    auto const optResolved = scope.trackRow(seeded.trackId, TrackRowPathMode::Resolve);
    REQUIRE(optResolved);
    CHECK(optResolved->optUriPath == row.optUriPath);

    for (auto const mode : {TrackRowPathMode::Omit, TrackRowPathMode::IfUntitled})
    {
      auto const optProjected = scope.trackRow(seeded.trackId, mode);
      REQUIRE(optProjected);
      CHECK_FALSE(optProjected->optUriPath);
      CHECK(optProjected->id == row.id);
      CHECK(optProjected->title == row.title);
      CHECK(optProjected->tags == row.tags);
      CHECK(optProjected->coverArtId == row.coverArtId);
      CHECK(optProjected->fileSize == row.fileSize);
      CHECK(optProjected->optModifiedTime == row.optModifiedTime);
      CHECK(optProjected->status == row.status);
    }

    // The other track's empty manifest records no modification time: absence,
    // not the epoch-zero instant.
    auto const optOtherRow = scope.trackRow(seeded.otherTrackId);
    REQUIRE(optOtherRow);
    CHECK_FALSE(optOtherRow->optModifiedTime);

    CHECK(scope.trackCoverArtId(seeded.trackId) == seeded.resourceId);

    auto const title = scope.trackField(seeded.trackId, TrackField::Title);
    REQUIRE(std::holds_alternative<std::string>(title));
    CHECK(std::get<std::string>(title) == "A Song");

    auto const conductor = scope.trackField(seeded.trackId, TrackField::Conductor);
    REQUIRE(std::holds_alternative<std::string>(conductor));
    CHECK(std::get<std::string>(conductor) == "Conductor");

    auto const fileSize = scope.trackField(seeded.trackId, TrackField::FileSize);
    REQUIRE(std::holds_alternative<std::uint64_t>(fileSize));
    CHECK(std::get<std::uint64_t>(fileSize) == 123456789);

    auto const modifiedTime = scope.trackField(seeded.trackId, TrackField::ModifiedTime);
    REQUIRE(std::holds_alternative<FileTimestamp>(modifiedTime));
    CHECK(std::get<FileTimestamp>(modifiedTime) == FileTimestamp{.seconds = 987654321, .nanoseconds = 500000000});

    auto const absentModifiedTime = scope.trackField(seeded.otherTrackId, TrackField::ModifiedTime);
    CHECK(std::holds_alternative<std::monostate>(absentModifiedTime));

    auto const missingField = scope.trackField(TrackId{999999}, TrackField::Title);
    CHECK(std::holds_alternative<std::monostate>(missingField));
    CHECK_FALSE(scope.trackRow(TrackId{999999}).has_value());
    CHECK_FALSE(scope.trackRow(TrackId{999999}, TrackRowPathMode::Omit));
    CHECK(scope.trackCoverArtId(TrackId{999999}) == kInvalidResourceId);

    CHECK(scope.resolve(seeded.artistId) == "An Artist");
    CHECK(scope.resolve(seeded.albumId) == "The Album");
  }

  TEST_CASE("LibrarySnapshot - looks up a track's URI and whether any track holds a URI")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const seeded = seedLibrary(tempDir);
    auto runtimePtr = makeCoreRuntime(tempDir);
    auto const snapshot = runtimePtr->library().snapshot();

    SECTION("trackUri reads a live track and reports a missing one as absent")
    {
      CHECK(snapshot.trackUri(seeded.trackId) == kTrackUri);
      CHECK(snapshot.trackUri(seeded.otherTrackId) == "other.flac");
      CHECK_FALSE(snapshot.trackUri(TrackId{999'999}));
      CHECK_FALSE(snapshot.trackUri(kInvalidTrackId));
    }

    SECTION("containsTrackUri matches only the canonical URI of a live track")
    {
      CHECK(snapshot.containsTrackUri(kTrackUri));
      CHECK(snapshot.containsTrackUri("other.flac"));
      CHECK_FALSE(snapshot.containsTrackUri("music/missing.flac"));
      CHECK_FALSE(snapshot.containsTrackUri(""));
      CHECK_FALSE(snapshot.containsTrackUri("music\\song.flac"));
      CHECK_FALSE(snapshot.containsTrackUri("/music/song.flac"));
      CHECK_FALSE(snapshot.containsTrackUri(std::string(library::LibraryUri::kMaxLength + 1, 'a')));
    }
  }

  TEST_CASE("Library - published facade identity is nonmovable")
  {
    STATIC_CHECK_FALSE(std::is_move_constructible_v<Library>);
    STATIC_CHECK_FALSE(std::is_move_assignable_v<Library>);
  }

  TEST_CASE("LibrarySnapshot - untitled rows resolve only admitted display paths")
  {
    auto const temp = ao::test::TempDir{};
    auto const musicRoot = temp.path() / "music";
    auto const alias = musicRoot / "alias.flac";
    std::filesystem::create_directories(musicRoot);
    auto ml = library::test::makeTestMusicLibrary(musicRoot, temp.path() / "db");
    auto const trackId = library::test::addTrack(ml, library::test::makeEmptyTrackSpec("alias.flac"));

    auto executor = InlineExecutor{};
    auto asyncRuntime = async::Runtime{executor};
    auto changes = makeStateOnlyLibraryChanges(ml);
    auto const owner =
      LibraryOwner{asyncRuntime, ao::test::requireValue(library::WritableMusicLibrary::acquire(ml)), changes};
    auto const reader = owner.library().snapshot();

    SECTION("An in-root alias yields the physical filename within the same snapshot")
    {
      auto const optBefore = reader.trackRow(trackId, TrackRowPathMode::IfUntitled);
      REQUIRE(optBefore);
      CHECK(optBefore->optUriPath == alias);

      auto const target = musicRoot / "target.flac";
      REQUIRE(std::ofstream{target}.good());
      auto const symlink = ao::test::SymlinkFixture{target, alias, ao::test::SymlinkType::File};

      auto const optOmitted = reader.trackRow(trackId, TrackRowPathMode::Omit);
      REQUIRE(optOmitted);
      CHECK_FALSE(optOmitted->optUriPath);
      CHECK(optOmitted->title.empty());

      auto const optResolved = reader.trackRow(trackId, TrackRowPathMode::IfUntitled);
      REQUIRE(optResolved);
      CHECK(optResolved->optUriPath == target);
      CHECK(optResolved->title.empty());
      CHECK(reader.trackUri(trackId) == "alias.flac");
    }

    SECTION("An escaping alias leaves the row present without a path")
    {
      auto const target = temp.path() / "outside.flac";
      REQUIRE(std::ofstream{target}.good());
      auto const symlink = ao::test::SymlinkFixture{target, alias, ao::test::SymlinkType::File};

      for (auto const mode : {TrackRowPathMode::IfUntitled, TrackRowPathMode::Resolve})
      {
        auto const optRow = reader.trackRow(trackId, mode);
        REQUIRE(optRow);
        CHECK_FALSE(optRow->optUriPath);
      }
    }

    SECTION("A dangling alias leaves the row present without a path")
    {
      auto const symlink = ao::test::SymlinkFixture{musicRoot / "missing.flac", alias, ao::test::SymlinkType::File};

      for (auto const mode : {TrackRowPathMode::IfUntitled, TrackRowPathMode::Resolve})
      {
        auto const optRow = reader.trackRow(trackId, mode);
        REQUIRE(optRow);
        CHECK_FALSE(optRow->optUriPath);
      }
    }
  }

  TEST_CASE("LibrarySnapshot - snapshots list tree DTOs")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const seeded = seedLibrary(tempDir);
    auto runtimePtr = makeCoreRuntime(tempDir);

    auto const scope = runtimePtr->library().snapshot();
    auto const nodes = scope.lists();

    auto const orderedIt =
      std::ranges::find_if(nodes, [&](ListNode const& node) { return node.id == seeded.orderedListId; });
    REQUIRE(orderedIt != nodes.end());
    CHECK(orderedIt->parentId == kInvalidListId);
    CHECK(orderedIt->name == "Ordered List");
    CHECK(orderedIt->description == "Pinned songs");
    CHECK(orderedIt->expression.empty());

    auto const optOrderedNode = scope.listNode(seeded.orderedListId);
    REQUIRE(optOrderedNode);
    CHECK(optOrderedNode->name == "Ordered List");
    CHECK(optOrderedNode->description == "Pinned songs");

    auto const filteredIt =
      std::ranges::find_if(nodes, [&](ListNode const& node) { return node.id == seeded.filteredListId; });
    REQUIRE(filteredIt != nodes.end());
    CHECK(filteredIt->parentId != kInvalidListId);
    CHECK(filteredIt->parentId == seeded.orderedListId);
    CHECK(filteredIt->name == "Filtered List");
    CHECK(filteredIt->expression == "$artist = \"An Artist\"");

    auto const optMissingNode = scope.listNode(ListId{999999});
    CHECK_FALSE(optMissingNode);
  }

  TEST_CASE("LibrarySnapshot - reads stored List order")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const seeded = seedLibrary(tempDir);
    auto runtimePtr = makeCoreRuntime(tempDir);

    auto const scope = runtimePtr->library().snapshot();

    CHECK(scope.listOrderTrackIds(seeded.orderedListId) == std::vector<TrackId>{seeded.trackId});
    CHECK(scope.listOrderTrackIds(seeded.filteredListId).empty());
    CHECK(scope.listOrderTrackIds(ListId{999999}).empty());
  }

  TEST_CASE("LibrarySnapshot - List counts use one revision and keep request order across missing Lists")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const seeded = seedLibrary(tempDir);
    auto storage = library::test::makeTestMusicLibrary(tempDir.path(), LibraryPaths{tempDir.path()}.databasePath());
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, storage);
    auto commands = LibraryCommandsFixture{storage, changes, executor};
    auto const& library = commands.library();
    auto const before = library.snapshot();
    auto const tracks = std::array{seeded.trackId, seeded.otherTrackId, kInvalidTrackId};
    auto const lists = std::array{
      seeded.filteredListId,
      ListId{999999},
      seeded.orderedListId,
      seeded.filteredListId,
      kInvalidListId,
      kAllTracksListId,
    };
    REQUIRE(commands.updateMetadata(std::array{seeded.trackId}, MetadataPatch{.optArtist = "Changed"}));

    auto const saved = before.selectionListCounts(tracks, lists);
    REQUIRE(saved.size() == lists.size());
    REQUIRE(saved[0]);
    CHECK(saved[0]->inParent == 2);
    CHECK(saved[0]->members == 1);
    CHECK_FALSE(saved[1]);
    REQUIRE(saved[2]);
    CHECK(saved[2]->members == 2);
    REQUIRE(saved[3]);
    CHECK(saved[3]->members == 1);
    CHECK_FALSE(saved[4]);
    CHECK_FALSE(saved[5]);
    auto const fresh = library.snapshot().selectionListCounts(tracks, lists);
    REQUIRE(fresh.front());
    CHECK(fresh.front()->inParent == 2);
    CHECK(fresh.front()->members == 0);
  }

  TEST_CASE("LibrarySnapshot - caches the committed revision observed at construction")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const seeded = seedLibrary(tempDir);
    auto storage = library::test::makeTestMusicLibrary(tempDir.path(), LibraryPaths{tempDir.path()}.databasePath());
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, storage);
    auto commands = LibraryCommandsFixture{storage, changes, executor};
    auto const& library = commands.library();

    auto const snapshot = library.snapshot();
    auto const revision = snapshot.revision();
    CHECK(revision == library.authoringAvailability().libraryRevision);
    auto const boundRes = library.bindTrackTargets(std::array{seeded.trackId});
    REQUIRE(boundRes);
    CHECK(boundRes->revision() == revision);
    auto const optBefore = snapshot.trackRow(seeded.trackId);
    REQUIRE(optBefore);
    CHECK(optBefore->title == "A Song");

    REQUIRE(commands.updateMetadata(std::array{seeded.trackId}, MetadataPatch{.optTitle = "Changed Song"}));

    CHECK(snapshot.revision() == revision);
    auto const optRetained = snapshot.trackRow(seeded.trackId);
    REQUIRE(optRetained);
    CHECK(optRetained->title == "A Song");
    auto const fresh = library.snapshot();
    CHECK(fresh.revision() == revision + 1);
    CHECK(fresh.revision() == library.authoringAvailability().libraryRevision);
    auto const optUpdated = fresh.trackRow(seeded.trackId);
    REQUIRE(optUpdated);
    CHECK(optUpdated->title == "Changed Song");
    auto const freshBoundRes = library.bindTrackTargets(std::array{seeded.trackId});
    REQUIRE(freshBoundRes);
    CHECK(freshBoundRes->revision() == fresh.revision());
  }

  TEST_CASE("LibrarySnapshot - counts repeated selections and orders global tags by frequency then name")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const seeded = seedLibrary(tempDir);
    auto runtimePtr = makeCoreRuntime(tempDir);
    auto const& reads = runtimePtr->library();

    auto const scope = reads.snapshot();
    auto const selectedIds = std::array{seeded.trackId, seeded.otherTrackId, seeded.trackId};

    CHECK(scope.selectionTags(selectedIds) == std::vector<std::string>{"Favorite"});

    auto const tagCounts = scope.selectionTagCounts(selectedIds);
    CHECK(tagCounts == std::vector<std::pair<std::string, std::size_t>>{
                         {"Acoustic", 1}, {"Favorite", 3}, {"Live", 2}, {"acoustic", 1}});

    auto const byFrequency = scope.allTagsByFrequency();
    CHECK(byFrequency == std::vector<std::pair<std::string, std::size_t>>{
                           {"Favorite", 2}, {"Acoustic", 1}, {"Live", 1}, {"acoustic", 1}});

    // A stale id in the selection contributes no tags, collapsing the intersection.
    auto const selectionWithMissing = std::array{seeded.trackId, TrackId{999999}};
    CHECK(scope.selectionTags(selectionWithMissing).empty());
    auto const remainingCounts = scope.selectionTagCounts(selectionWithMissing);
    CHECK(remainingCounts == std::vector<std::pair<std::string, std::size_t>>{{"Favorite", 1}, {"Live", 1}});

    CHECK(scope.selectionTags(std::span<TrackId const>{}).empty());
    CHECK(scope.selectionTagCounts(std::span<TrackId const>{}).empty());
  }

  TEST_CASE("LibrarySnapshot - preserves raw row tag names in stored order")
  {
    auto storage = MusicLibraryFixture{};
    auto const embeddedNull = std::string{"#\"a\0b", 5};
    auto const emptyOnly = storage.addTrack(library::test::TrackSpec{.tags = {""}});
    auto const mixed = storage.addTrack(library::test::TrackSpec{.tags = {"Road Trip", ""}});
    auto const untagged = storage.addTrack("Untagged");
    auto const literal = storage.addTrack(library::test::TrackSpec{.tags = {"Jazz, Live", R"(#"")", embeddedNull}});
    auto changes = makeStateOnlyLibraryChanges(storage.library());
    auto commands = LibraryCommandsFixture{storage.library(), changes};
    auto const scope = commands.library().snapshot();

    auto const selected = std::array{emptyOnly, mixed};
    CHECK(scope.selectionTags(selected) == std::vector<std::string>{""});
    CHECK(scope.selectionTagCounts(selected) ==
          std::vector<std::pair<std::string, std::size_t>>{{"", 2}, {"Road Trip", 1}});
    CHECK(scope.selectionTags(std::array{emptyOnly, untagged}).empty());
    CHECK(scope.selectionTagCounts(std::array{untagged}).empty());
    CHECK(scope.allTagsByFrequency() ==
          std::vector<std::pair<std::string, std::size_t>>{
            {"", 2}, {R"(#"")", 1}, {embeddedNull, 1}, {"Jazz, Live", 1}, {"Road Trip", 1}});

    auto const optEmptyRow = scope.trackRow(emptyOnly);
    auto const optMixedRow = scope.trackRow(mixed);
    auto const optUntaggedRow = scope.trackRow(untagged);
    auto const optLiteralRow = scope.trackRow(literal);
    REQUIRE(optEmptyRow);
    REQUIRE(optMixedRow);
    REQUIRE(optUntaggedRow);
    REQUIRE(optLiteralRow);
    CHECK(optEmptyRow->tags == std::vector<std::string>{""});
    CHECK(optMixedRow->tags == std::vector<std::string>{"Road Trip", ""});
    CHECK(optUntaggedRow->tags.empty());
    CHECK(optLiteralRow->tags == std::vector<std::string>{"Jazz, Live", R"(#"")", embeddedNull});
  }
} // namespace ao::rt::test
