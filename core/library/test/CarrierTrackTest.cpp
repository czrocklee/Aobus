// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/FileManifestValidation.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackStoreTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "lmdb/testing/LmdbTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/AudioScalars.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/PictureType.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/FileManifestLayout.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/FileStatus.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListStore.h>
#include <ao/library/ListWriter.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/ResourceStore.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackWriter.h>
#include <ao/lmdb/Database.h>
#include <ao/lmdb/Environment.h>
#include <ao/lmdb/Transaction.h>
#include <ao/utility/ByteView.h>

#include <catch2/catch_test_macros.hpp>
#include <lmdb.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace ao::library::test
{
  namespace
  {
    TrackBuilder segmentTrack(std::uint16_t ordinal, std::uint64_t start, std::uint64_t count)
    {
      auto builder = TrackBuilder::makeEmpty();
      builder.metadata().title("Segment");
      builder.property()
        .uri("disc.flac")
        .sampleRate(SampleRate{44100})
        .segment(TrackSegment{.startFrame = start, .frameCount = count, .ordinal = ordinal});
      return builder;
    }

    std::vector<TrackId> createCarrier(MusicLibrary& library)
    {
      // Input order differs from the manifest's ordinal order; the gap is legal.
      auto tracks = std::array{segmentTrack(9, 1000, 588), segmentTrack(2, 0, 588)};
      tracks[0].property().duration(std::chrono::hours{24});
      auto transaction = writeTransaction(library);
      auto idsRes = transaction.apply(
        [&](LibraryWrite& write)
        { return write.tracks().createCarrier(tracks, FileManifestBuilder::makeEmpty().fileSize(12345), 2000); });
      REQUIRE(idsRes);
      REQUIRE(idsRes->size() == tracks.size());
      REQUIRE(transaction.commit());
      return *idsRes;
    }

    template<typename Function>
    void changeManifest(std::filesystem::path const& path, Function function)
    {
      auto environment = lmdb::test::openEnvironment(path, {.flags = MDB_NOTLS, .maxDatabases = 8});
      auto transaction = lmdb::test::beginWriteTransaction(environment);
      auto const database = lmdb::test::openByteKeyDatabase(transaction, "file_manifest");
      auto writer = database.writer(transaction);
      auto const key = detail::PaddedFileManifestKey{"disc.flac"};
      auto const optBytes = writer.get(key.bytes());
      REQUIRE(optBytes);
      auto bytes = std::vector<std::byte>{optBytes->begin(), optBytes->end()};
      function(bytes);
      REQUIRE(writer.update(key.bytes(), bytes));
      REQUIRE(transaction.commit());
    }

    template<typename Function>
    void changeTrack(std::filesystem::path const& path, std::string_view databaseName, TrackId id, Function function)
    {
      auto environment = lmdb::test::openEnvironment(path, {.flags = MDB_NOTLS, .maxDatabases = 8});
      auto transaction = lmdb::test::beginWriteTransaction(environment);
      auto const database = lmdb::test::openIntegerKeyDatabase(transaction, std::string{databaseName});
      auto writer = database.writer(transaction);
      auto const optBytes = writer.get(id.raw());
      REQUIRE(optBytes);
      auto bytes = std::vector<std::byte>{optBytes->begin(), optBytes->end()};
      function(bytes);
      REQUIRE(writer.update(id.raw(), bytes));
      REQUIRE(transaction.commit());
    }

    TrackSegmentBlock& segmentBlock(std::vector<std::byte>& bytes)
    {
      auto const* header = utility::layout::view<TrackColdHeader>(bytes);
      return *utility::layout::viewMutable<TrackSegmentBlock>(
        std::span{bytes}.subspan(header->blockOffsets[trackColdBlockSlotIndex(TrackColdBlockSlot::Segment)]));
    }
  } // namespace

  TEST_CASE("Carrier Track - sparse members derive duration and preserve identity through append relink and deletion")
  {
    auto const temp = ao::test::TempDir{};
    auto ids = std::vector<TrackId>{};
    auto listId = kInvalidListId;

    {
      auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
      ids = createCarrier(library);
      REQUIRE(ids == std::vector{TrackId{1}, TrackId{2}});
      auto transaction = writeTransaction(library);
      REQUIRE(transaction.apply(
        [&](LibraryWrite& write) -> Result<>
        {
          auto writer = write.tracks();
          auto const manifest = *writer.manifest("disc.flac");
          CHECK(manifest.trackId() == kInvalidTrackId);
          CHECK(manifest.segmentCount() == 2);
          CHECK(manifest.totalFrames() == 2000);
          CHECK(std::ranges::equal(manifest.segmentTrackIds(), std::array{ids[1], ids[0]}));
          auto const view = *writer.get(ids[0]);
          CHECK(view.property().segment() == TrackSegment{.startFrame = 1000, .frameCount = 588, .ordinal = 9});
          CHECK(view.property().duration() == std::chrono::milliseconds{13});
          auto optBuilder = writer.loadForEdit(ids[0]);
          REQUIRE(optBuilder);
          auto& builder = *optBuilder;
          builder.metadata().title("Refreshed");
          builder.property().bitrate(Bitrate{1000}).duration(std::chrono::seconds{123});
          auto const coverBytes = std::array{std::byte{1}, std::byte{2}, std::byte{3}};
          builder.coverArt().add(PictureType::FrontCover, std::span<std::byte const>{coverBytes});
          REQUIRE(writer.update(ids[0], builder));
          auto append = std::array{segmentTrack(5, 600, 300)};
          auto appendedRes = writer.addCarrierMembers("disc.flac", append);
          REQUIRE(appendedRes);
          ids.push_back(appendedRes->front());
          auto list = ListBuilder::makeEmpty();
          list.name("Carrier order");
          list.orderTrackIds().add(ids[0]).add(ids[1]).add(ids[2]);
          auto listRes = write.lists().create(list);
          REQUIRE(listRes);
          listId = *listRes;
          REQUIRE(writer.relinkCarrier("disc.flac", "moved.flac", FileManifestBuilder::makeEmpty().fileSize(54321)));
          REQUIRE(writer.remove(ids[1]));
          return {};
        }));
      REQUIRE(transaction.commit());
    }

    {
      auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
      auto transaction = writeTransaction(library);
      REQUIRE(transaction.apply(
        [&](LibraryWrite& write) -> Result<>
        {
          auto writer = write.tracks();
          CHECK_FALSE(writer.manifest("disc.flac"));
          auto const manifest = *writer.manifest("moved.flac");
          CHECK(manifest.totalFrames() == 2000);
          CHECK(manifest.fileSize() == 54321);
          CHECK(std::ranges::equal(manifest.segmentTrackIds(), std::array{ids[2], ids[0]}));
          auto const view = *writer.get(ids[0]);
          CHECK(view.property().uri() == "moved.flac");
          CHECK(view.metadata().title() == "Refreshed");
          REQUIRE(view.coverArt().primary());
          CHECK(view.coverArt().primary()->type == PictureType::FrontCover);
          CHECK(view.property().sampleRate() == SampleRate{44100});
          CHECK(view.property().duration() == std::chrono::milliseconds{13});
          CHECK(view.property().segment()->ordinal == 9);
          // List order belongs to runtime commands, which publish its change.
          CHECK(std::ranges::equal(write.lists().get(listId)->orderTrackIds(), std::array{ids[0], ids[1], ids[2]}));
          REQUIRE(writer.remove(ids[2]));
          CHECK(writer.manifest("moved.flac")->segmentCount() == 1);
          REQUIRE(writer.updateManifest("moved.flac", FileManifestBuilder::makeEmpty().status(FileStatus::Missing)));
          CHECK(writer.manifest("moved.flac")->status() == FileStatus::Missing);
          REQUIRE(writer.remove(ids[0]));
          CHECK_FALSE(writer.manifest("moved.flac"));
          return {};
        }));
      REQUIRE(transaction.commit());
    }

    auto const library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const read = library.readTransaction();
    CHECK(library.tracks().reader(read).entryCount() == 0);
  }

  TEST_CASE("Carrier Track - empty creation is invalid but empty append preserves the existing carrier")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const ids = createCarrier(library);
    auto transaction = writeTransaction(library);
    REQUIRE(transaction.apply(
      [&](LibraryWrite& write) -> Result<>
      {
        auto writer = write.tracks();
        auto const createRes = writer.createCarrier({}, FileManifestBuilder::makeEmpty(), 2000);
        REQUIRE_FALSE(createRes);
        CHECK(createRes.error().code == Error::Code::InvalidInput);
        auto const missingRes = writer.addCarrierMembers("missing.flac", {});
        REQUIRE_FALSE(missingRes);
        CHECK(missingRes.error().code == Error::Code::NotFound);
        auto const appendRes = writer.addCarrierMembers("disc.flac", {});
        REQUIRE(appendRes);
        CHECK(appendRes->empty());
        return {};
      }));
    REQUIRE(transaction.commit());
    auto const read = library.readTransaction();
    CHECK(library.tracks().reader(read).entryCount() == 2);
    auto const optManifest = library.manifest().reader(read).get("disc.flac");
    REQUIRE(optManifest);
    CHECK(optManifest->fileSize() == 12345);
    CHECK(optManifest->totalFrames() == 2000);
    CHECK(std::ranges::equal(optManifest->segmentTrackIds(), std::array{ids[1], ids[0]}));
  }

  TEST_CASE("Carrier Track - aggregate preflight rejects invalid final layouts without writing")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto tracks = std::array{segmentTrack(2, 0, 588), segmentTrack(9, 1000, 588)};

    SECTION("overlap")
    {
      tracks[1].property().segment(TrackSegment{.startFrame = 587, .frameCount = 588, .ordinal = 9});
    }

    SECTION("backwards ordinal ranges")
    {
      tracks[1].property().segment(TrackSegment{.startFrame = 1000, .frameCount = 588, .ordinal = 1});
    }

    SECTION("duplicate ordinal")
    {
      tracks[1].property().segment(TrackSegment{.startFrame = 1000, .frameCount = 588, .ordinal = 2});
    }

    SECTION("zero ordinal")
    {
      tracks[1].property().segment(TrackSegment{.startFrame = 1000, .frameCount = 588, .ordinal = 0});
    }

    SECTION("ordinal beyond CUE range")
    {
      tracks[1].property().segment(TrackSegment{.startFrame = 1000, .frameCount = 588, .ordinal = 100});
    }

    SECTION("empty range")
    {
      tracks[1].property().segment(TrackSegment{.startFrame = 1000, .frameCount = 0, .ordinal = 9});
    }

    SECTION("overflowing range")
    {
      tracks[1].property().segment(TrackSegment{.startFrame = UINT64_MAX, .frameCount = 588, .ordinal = 9});
    }

    SECTION("extent exceeded")
    {
      tracks[1].property().segment(TrackSegment{.startFrame = 1600, .frameCount = 588, .ordinal = 9});
    }

    SECTION("different URI")
    {
      tracks[1].property().uri("another.flac");
    }

    SECTION("different sample rate")
    {
      tracks[1].property().sampleRate(SampleRate{48000});
    }

    SECTION("zero sample rate")
    {
      tracks[1].property().sampleRate(SampleRate{});
    }

    SECTION("whole member")
    {
      tracks[1].property().segment(std::nullopt);
    }

    auto transaction = writeTransaction(library);
    auto res = transaction.apply(
      [&](LibraryWrite& write) -> Result<>
      {
        auto writer = write.tracks();
        auto rejectedRes = writer.createCarrier(tracks, FileManifestBuilder::makeEmpty(), 2000);
        REQUIRE_FALSE(rejectedRes);
        CHECK(rejectedRes.error().code == Error::Code::InvalidInput);
        // A preflight rejection has staged nothing, even if its caller handles it.
        CHECK_FALSE(writer.manifest("disc.flac"));
        auto valid = std::array{segmentTrack(3, 0, 588)};
        auto validRes = writer.createCarrier(valid, FileManifestBuilder::makeEmpty(), 2000);
        REQUIRE(validRes);
        CHECK(validRes->front() == TrackId{1});
        return {};
      });
    REQUIRE(res);
    REQUIRE(transaction.commit());
    auto const read = library.readTransaction();
    CHECK(library.tracks().reader(read).entryCount() == 1);
    CHECK(library.manifest().reader(read).get("disc.flac")->segmentCount() == 1);
  }

  TEST_CASE("Carrier Track - every ordinary mutation rejects segment structure bypasses")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const ids = createCarrier(library);
    auto transaction = writeTransaction(library);
    auto res = transaction.apply(
      [&](LibraryWrite& write) -> Result<>
      {
        auto writer = write.tracks();
        auto optBuilder = writer.loadForEdit(ids[0]);
        REQUIRE(optBuilder);
        auto& builder = *optBuilder;

        SECTION("complete update removes segment")
        {
          builder.property().segment(std::nullopt);
          return writer.update(ids[0], builder);
        }

        SECTION("cold update changes ordinal")
        {
          builder.property().segment(TrackSegment{.startFrame = 1000, .frameCount = 588, .ordinal = 10});
          return writer.updateCold(ids[0], builder);
        }

        SECTION("cold update changes rate")
        {
          builder.property().sampleRate(SampleRate{48000});
          return writer.updateCold(ids[0], builder);
        }

        SECTION("hot update changes rate")
        {
          builder.property().sampleRate(SampleRate{48000});
          return writer.updateHot(ids[0], builder);
        }

        SECTION("hot-only update changes rate")
        {
          auto optHot = writer.loadForEdit(ids[0], TrackWriter::EditTier::Hot);
          REQUIRE(optHot);
          optHot->property().sampleRate(SampleRate{48000});
          return writer.updateHot(ids[0], *optHot);
        }

        SECTION("replace converts segment to whole")
        {
          builder.property().segment(std::nullopt);
          return writer.replace(ids[0], builder, FileManifestBuilder::makeEmpty());
        }

        SECTION("replace changes URI")
        {
          builder.property().uri("other.flac");
          return writer.replace(ids[0], builder, FileManifestBuilder::makeEmpty());
        }

        SECTION("single relink to the same URI")
        {
          return writer.relink(ids[0], builder, FileManifestBuilder::makeEmpty());
        }

        SECTION("single relink")
        {
          builder.property().uri("other.flac");
          return writer.relink(ids[0], builder, FileManifestBuilder::makeEmpty());
        }

        SECTION("single create")
        {
          auto createRes = writer.create(builder, FileManifestBuilder::makeEmpty());
          REQUIRE_FALSE(createRes);
          return std::unexpected{createRes.error()};
        }

        return {}; // A missing scenario must not satisfy the expected rejection.
      });
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    auto const read = library.readTransaction();
    auto const view = *library.tracks().reader(read).get(ids[0]);
    CHECK(view.property().segment() == TrackSegment{.startFrame = 1000, .frameCount = 588, .ordinal = 9});
    CHECK(view.property().sampleRate() == SampleRate{44100});
    CHECK(view.property().duration() == std::chrono::milliseconds{13});
    CHECK(view.property().uri() == "disc.flac");
    CHECK(library.manifest().reader(read).get("disc.flac")->segmentCount() == 2);
  }

  TEST_CASE("Carrier Track - nonstructural updates preserve the aggregate across every entry point")
  {
    auto const temp = ao::test::TempDir{};
    auto ids = std::vector<TrackId>{};
    {
      auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
      ids = createCarrier(library);
      auto transaction = writeTransaction(library);
      REQUIRE(transaction.apply(
        [&](LibraryWrite& write) -> Result<>
        {
          auto writer = write.tracks();
          auto optHot = writer.loadForEdit(ids[0], TrackWriter::EditTier::Hot);
          REQUIRE(optHot);
          optHot->metadata().title("Hot refresh");
          REQUIRE(writer.updateHot(ids[0], *optHot));
          auto optComplete = writer.loadForEdit(ids[0]);
          REQUIRE(optComplete);
          CHECK(optComplete->metadata().title() == "Hot refresh");
          optComplete->property().bitrate(Bitrate{2345});
          REQUIRE(writer.updateCold(ids[0], *optComplete));
          // Rebuild after each mutation: builders borrow mapped URI/metadata bytes.
          optComplete = writer.loadForEdit(ids[0]);
          REQUIRE(optComplete);
          optComplete->metadata().title("Replacement");
          REQUIRE(writer.replace(ids[0], *optComplete, FileManifestBuilder::makeEmpty().fileSize(9876)));
          auto const optUpdatedManifest = writer.manifest("disc.flac");
          REQUIRE(optUpdatedManifest);
          CHECK(optUpdatedManifest->fileSize() == 9876);
          REQUIRE(writer.updateManifest(ids[1], FileManifestBuilder::makeEmpty().status(FileStatus::Missing)));
          return {};
        }));
      REQUIRE(transaction.commit());
    }
    auto const library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const read = library.readTransaction();
    auto const view = *library.tracks().reader(read).get(ids[0]);
    CHECK(view.metadata().title() == "Replacement");
    CHECK(view.property().bitrate() == Bitrate{2345});
    CHECK(view.property().duration() == std::chrono::milliseconds{13});
    CHECK(view.property().segment() == TrackSegment{.startFrame = 1000, .frameCount = 588, .ordinal = 9});
    auto const manifest = *library.manifest().reader(read).get("disc.flac");
    CHECK(manifest.status() == FileStatus::Missing);
    CHECK(manifest.totalFrames() == 2000);
    CHECK(std::ranges::equal(manifest.segmentTrackIds(), std::array{ids[1], ids[0]}));
  }

  TEST_CASE("Carrier Track - same-URI relink updates file facts without rebinding members")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const ids = createCarrier(library);
    auto transaction = writeTransaction(library);
    REQUIRE(transaction.apply(
      [](LibraryWrite& write)
      {
        auto manifest = FileManifestBuilder::makeEmpty();
        manifest.trackId(TrackId{999}).fileSize(54321).status(FileStatus::Missing);
        return write.tracks().relinkCarrier("disc.flac", "disc.flac", manifest);
      }));
    REQUIRE(transaction.commit());

    auto const read = library.readTransaction();
    auto const optManifest = library.manifest().reader(read).get("disc.flac");
    REQUIRE(optManifest);
    CHECK(optManifest->fileSize() == 54321);
    CHECK(optManifest->status() == FileStatus::Missing);
    CHECK(optManifest->trackId() == kInvalidTrackId);
    CHECK(optManifest->totalFrames() == 2000);
    CHECK(std::ranges::equal(optManifest->segmentTrackIds(), std::array{ids[1], ids[0]}));

    auto const tracks = library.tracks().reader(read);
    auto const optFirst = tracks.get(ids[1]);
    auto const optLast = tracks.get(ids[0]);
    REQUIRE(optFirst);
    REQUIRE(optLast);
    CHECK(optFirst->property().uri() == "disc.flac");
    CHECK(optLast->property().uri() == "disc.flac");
    CHECK(optFirst->property().segment() == TrackSegment{.startFrame = 0, .frameCount = 588, .ordinal = 2});
    CHECK(optLast->property().segment() == TrackSegment{.startFrame = 1000, .frameCount = 588, .ordinal = 9});
  }

  TEST_CASE("Carrier Track - manifest updates check the target before rejecting invalid file facts")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const ids = createCarrier(library);
    auto transaction = writeTransaction(library);
    REQUIRE(transaction.apply(
      [&](LibraryWrite& write) -> Result<>
      {
        auto writer = write.tracks();
        auto invalid = FileManifestBuilder::makeEmpty();
        invalid.audioPayloadLength(1);
        auto const missingIdRes = writer.updateManifest(TrackId{999}, invalid);
        REQUIRE_FALSE(missingIdRes);
        CHECK(missingIdRes.error().code == Error::Code::NotFound);
        auto const missingUriRes = writer.updateManifest("missing.flac", invalid);
        REQUIRE_FALSE(missingUriRes);
        CHECK(missingUriRes.error().code == Error::Code::NotFound);
        auto const rejectedRes = writer.updateManifest(ids[0], invalid);
        REQUIRE_FALSE(rejectedRes);
        CHECK(rejectedRes.error().code == Error::Code::CorruptData);
        return {};
      }));
    REQUIRE(transaction.commit());

    auto const read = library.readTransaction();
    auto const manifests = library.manifest().reader(read);
    CHECK_FALSE(manifests.get("missing.flac"));
    auto const optManifest = manifests.get("disc.flac");
    REQUIRE(optManifest);
    CHECK(optManifest->fileSize() == 12345);
    CHECK(optManifest->audioPayloadLength() == 0);
    CHECK(std::ranges::equal(optManifest->segmentTrackIds(), std::array{ids[1], ids[0]}));
  }

  TEST_CASE("Carrier Track - whole file conflicts and conversions cannot bypass aggregate creation")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto transaction = writeTransaction(library);
    REQUIRE(transaction.apply(
      [&](LibraryWrite& write) -> Result<>
      {
        auto writer = write.tracks();
        auto whole = TrackBuilder::makeEmpty();
        whole.property().uri("disc.flac").sampleRate(SampleRate{44100});
        auto createdRes = writer.create(whole, FileManifestBuilder::makeEmpty());
        REQUIRE(createdRes);
        auto const id = *createdRes;
        auto tracks = std::array{segmentTrack(1, 0, 588)};
        CHECK_FALSE(writer.createCarrier(tracks, FileManifestBuilder::makeEmpty(), 2000));
        CHECK_FALSE(writer.addCarrierMembers("disc.flac", tracks));
        CHECK_FALSE(writer.update(id, tracks[0]));
        CHECK_FALSE(writer.updateCold(id, tracks[0]));
        CHECK_FALSE(writer.updateHot(id, tracks[0]));
        CHECK_FALSE(writer.replace(id, tracks[0], FileManifestBuilder::makeEmpty()));
        CHECK_FALSE(writer.relink(id, tracks[0], FileManifestBuilder::makeEmpty()));
        CHECK_FALSE(writer.relinkCarrier("disc.flac", "other.flac", FileManifestBuilder::makeEmpty()));
        auto const sameUriRes = writer.relinkCarrier("disc.flac", "disc.flac", FileManifestBuilder::makeEmpty());
        REQUIRE_FALSE(sameUriRes);
        CHECK(sameUriRes.error().code == Error::Code::InvalidInput);
        CHECK_FALSE(writer.get(id)->property().segment());
        CHECK(writer.manifest("disc.flac")->trackId() == id);
        return {};
      }));
    REQUIRE(transaction.commit());
    auto const read = library.readTransaction();
    CHECK(library.tracks().reader(read).entryCount() == 1);
    CHECK(library.manifest().reader(read).get("disc.flac")->segmentCount() == 0);
  }

  TEST_CASE("Carrier Track - relink retries with a borrowed URI after a conflict and noncanonical input")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const ids = createCarrier(library);
    auto transaction = writeTransaction(library);
    REQUIRE(transaction.apply(
      [&](LibraryWrite& write) -> Result<>
      {
        auto writer = write.tracks();
        auto whole = TrackBuilder::makeEmpty();
        whole.property().uri("taken.flac").sampleRate(SampleRate{44100});
        REQUIRE(writer.create(whole, FileManifestBuilder::makeEmpty()));
        auto const conflictRes = writer.relinkCarrier("disc.flac", "taken.flac", FileManifestBuilder::makeEmpty());
        REQUIRE_FALSE(conflictRes);
        CHECK(conflictRes.error().code == Error::Code::Conflict);
        auto members = std::array{segmentTrack(2, 0, 588), segmentTrack(9, 1000, 588)};
        for (auto& member : members)
        {
          member.property().uri("taken.flac");
        }

        auto const moveRes =
          writer.relinkCarrierWithMembers("disc.flac", "taken.flac", FileManifestBuilder::makeEmpty(), members);
        REQUIRE_FALSE(moveRes);
        CHECK(moveRes.error().code == Error::Code::Conflict);

        // Manifest lookup treats such text as a broken precondition, so each
        // carrier entry point must reject it before looking anything up.
        auto const append = std::array{segmentTrack(5, 600, 300)};

        for (auto const uri : std::to_array<std::string_view>({"./disc.flac", "disc.flac/", "sub\\disc.flac"}))
        {
          auto const addRes = writer.addCarrierMembers(uri, append);
          REQUIRE_FALSE(addRes);
          CHECK(addRes.error().code == Error::Code::InvalidInput);
          auto const relinkRes = writer.relinkCarrier(uri, "moved.flac", FileManifestBuilder::makeEmpty());
          REQUIRE_FALSE(relinkRes);
          CHECK(relinkRes.error().code == Error::Code::InvalidInput);
          auto const updateRes = writer.updateManifest(uri, FileManifestBuilder::makeEmpty());
          REQUIRE_FALSE(updateRes);
          CHECK(updateRes.error().code == Error::Code::InvalidInput);
        }

        auto const optCurrent = writer.manifest("disc.flac");
        REQUIRE(optCurrent);
        CHECK(optCurrent->segmentCount() == 2);
        auto const optTaken = writer.manifest("taken.flac");
        REQUIRE(optTaken);
        CHECK(optTaken->segmentCount() == 0);
        auto const optMember = writer.get(ids[0]);
        REQUIRE(optMember);
        auto const oldUri = optMember->property().uri();
        REQUIRE(oldUri == "disc.flac");
        return writer.relinkCarrier(oldUri, "moved.flac", FileManifestBuilder::makeEmpty());
      }));
    REQUIRE(transaction.commit());

    auto const read = library.readTransaction();
    auto const manifests = library.manifest().reader(read);
    CHECK_FALSE(manifests.get("disc.flac"));
    CHECK(manifests.get("taken.flac"));
    auto const optMoved = manifests.get("moved.flac");
    REQUIRE(optMoved);
    CHECK(std::ranges::equal(optMoved->segmentTrackIds(), std::array{ids[1], ids[0]}));

    auto const tracks = library.tracks().reader(read);

    for (auto const id : ids)
    {
      auto const optTrack = tracks.get(id);
      REQUIRE(optTrack);
      CHECK(optTrack->property().uri() == "moved.flac");
    }
  }

  TEST_CASE("Carrier Track - a shorter relink can add a cover that would overflow at the old URI")
  {
    auto const temp = ao::test::TempDir{};
    auto const path = temp.path() / "db";
    auto const value = std::string(65'444, 'v');
    auto ids = std::vector<TrackId>{};
    {
      auto library = makeTestMusicLibrary(temp.path(), path);
      auto tracks = std::array{segmentTrack(9, 1000, 588), segmentTrack(2, 0, 588)};
      tracks[0].customMetadata().add("key", value);

      for (auto& track : tracks)
      {
        track.property().uri("disc1234.flac");
      }

      auto setup = writeTransaction(library);
      auto const idsRes =
        setup.apply([&](LibraryWrite& write)
                    { return write.tracks().createCarrier(tracks, FileManifestBuilder::makeEmpty(), 2000); });
      REQUIRE(idsRes);
      ids = *idsRes;
      REQUIRE(setup.commit());

      auto transaction = writeTransaction(library);
      REQUIRE(transaction.apply(
        [&](LibraryWrite& write) -> Result<>
        {
          auto writer = write.tracks();
          auto members = std::array{writer.loadForEdit(ids[1]).value(), writer.loadForEdit(ids[0]).value()};
          auto const oldUri = members[0].property().uri();
          auto const cover = std::array{std::byte{1}, std::byte{2}};
          members[0].metadata().artist("New artist");
          members[1].coverArt().add(PictureType::FrontCover, cover);
          auto const oversizedRes = writer.validate(members[1]);
          REQUIRE_FALSE(oversizedRes);
          CHECK(oversizedRes.error().code == Error::Code::ValueTooLarge);
          for (auto& member : members)
          {
            member.property().uri("disc.flac");
          }

          return writer.relinkCarrierWithMembers(
            oldUri, "disc.flac", FileManifestBuilder::makeEmpty().fileSize(9876), members);
        }));
      REQUIRE(transaction.commit());
    }

    auto const library = makeTestMusicLibrary(temp.path(), path);
    auto const read = library.readTransaction();
    auto const manifests = library.manifest().reader(read);
    CHECK_FALSE(manifests.get("disc1234.flac"));
    auto const optManifest = manifests.get("disc.flac");
    REQUIRE(optManifest);
    CHECK(optManifest->fileSize() == 9876);
    CHECK(optManifest->totalFrames() == 2000);
    CHECK(std::ranges::equal(optManifest->segmentTrackIds(), std::array{ids[1], ids[0]}));
    auto const reader = library.tracks().reader(read);
    auto const first = reader.get(ids[1]).value();
    auto const last = reader.get(ids[0]).value();
    CHECK(first.metadata().artistId() == library.dictionary().findId("New artist"));
    CHECK(first.coverArt().empty());
    CHECK(last.coverArt().count() == 1);
    CHECK(last.customMetadata().get(library.dictionary().findId("key").value()) == value);
  }

  TEST_CASE("Carrier Track - rejected final members leave the original carrier and staged resources untouched")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const ids = createCarrier(library);
    auto members = std::vector{segmentTrack(2, 0, 588), segmentTrack(9, 1000, 588)};
    auto const cover = std::array{std::byte{1}, std::byte{2}};
    auto value = std::string{};
    members.front().metadata().artist("Rejected artist");
    members.front().coverArt().add(PictureType::FrontCover, cover);
    auto destination = std::string_view{"moved.flac"};
    auto expected = Error::Code::InvalidInput;

    SECTION("empty")
    {
      members.clear();
    }

    SECTION("incomplete")
    {
      members.pop_back();
    }

    SECTION("extra")
    {
      members.push_back(segmentTrack(10, 1600, 100));
    }

    SECTION("reordered")
    {
      std::ranges::reverse(members);
    }

    SECTION("duplicate")
    {
      members.back() = members.front();
    }

    SECTION("different ordinal with the same range")
    {
      members.back() = segmentTrack(8, 1000, 588);
    }

    SECTION("different range")
    {
      members.back() = segmentTrack(9, 1001, 588);
    }

    SECTION("different sample rate with the same duration")
    {
      members.back().property().sampleRate(SampleRate{45000});
    }

    SECTION("oversized last record")
    {
      value.assign(65'535, 'v');
      members.back().customMetadata().add("key", value);
      expected = Error::Code::ValueTooLarge;
    }

    SECTION("unchanged URI")
    {
      destination = "disc.flac";
    }

    SECTION("noncanonical destination")
    {
      destination = "./moved.flac";
    }

    SECTION("unknown resource")
    {
      members.back().coverArt().add(PictureType::FrontCover, ResourceId{123});
      expected = Error::Code::NotFound;
    }

    for (auto& member : members)
    {
      member.property().uri(destination);
    }

    SECTION("wrong member destination")
    {
      members.back().property().uri("other.flac");
    }

    auto transaction = writeTransaction(library);
    REQUIRE(transaction.apply(
      [&](LibraryWrite& write) -> Result<>
      {
        auto writer = write.tracks();
        auto const rejectedRes =
          writer.relinkCarrierWithMembers("disc.flac", destination, FileManifestBuilder::makeEmpty(), members);
        REQUIRE_FALSE(rejectedRes);
        CHECK(rejectedRes.error().code == expected);
        return {};
      }));
    REQUIRE(transaction.commit());
    auto const read = library.readTransaction();
    CHECK_FALSE(library.manifest().reader(read).get("moved.flac"));
    auto const optManifest = library.manifest().reader(read).get("disc.flac");
    REQUIRE(optManifest);
    CHECK(optManifest->fileSize() == 12345);
    CHECK(std::ranges::equal(optManifest->segmentTrackIds(), std::array{ids[1], ids[0]}));
    CHECK(library.tracks().reader(read).get(ids[1]).value().property().uri() == "disc.flac");
    CHECK_FALSE(library.dictionary().findId("Rejected artist"));
    CHECK(library.resources().reader(read).maxKey() == kInvalidResourceId);
  }

  TEST_CASE("Carrier Track - running out of storage during a member move aborts the entire write")
  {
    auto const temp = ao::test::TempDir{};
    constexpr auto kMapBytes = std::uint64_t{1024} * 1024;
    auto library = ao::test::requireValue(MusicLibrary::open(
      temp.path(), temp.path() / "db", MusicLibrary::Options{.pinnedMapBytes = kMapBytes, .flushCommits = false}));
    auto members = std::vector<TrackBuilder>{};

    for (std::uint16_t ordinal = 1; ordinal <= 20; ++ordinal)
    {
      members.push_back(segmentTrack(ordinal, ordinal, 1));
    }

    auto setup = writeTransaction(library);
    auto const idsRes = setup.apply(
      [&](LibraryWrite& write) { return write.tracks().createCarrier(members, FileManifestBuilder::makeEmpty(), 21); });
    REQUIRE(idsRes);
    REQUIRE(setup.commit());
    auto const revision = library.libraryRevision(library.readTransaction());
    auto const value = std::string(60'000, 'v');
    auto const cover = std::array{std::byte{1}, std::byte{2}};
    members.front().coverArt().add(PictureType::FrontCover, cover);

    for (auto& member : members)
    {
      member.property().uri("moved.flac");
      member.customMetadata().add("new field", value);
    }

    auto transaction = writeTransaction(library);
    auto const failureRes = transaction.apply(
      [&](LibraryWrite& write) -> Result<>
      {
        std::ignore =
          write.tracks().relinkCarrierWithMembers("disc.flac", "moved.flac", FileManifestBuilder::makeEmpty(), members);
        return {};
      });
    REQUIRE_FALSE(failureRes);
    CHECK(failureRes.error().code == Error::Code::StorageFull);
    auto const read = library.readTransaction();
    CHECK(library.libraryRevision(read) == revision);
    CHECK_FALSE(library.dictionary().findId("new field"));
    CHECK(library.resources().reader(read).maxKey() == kInvalidResourceId);
    CHECK_FALSE(library.manifest().reader(read).get("moved.flac"));
    auto const optManifest = library.manifest().reader(read).get("disc.flac");
    REQUIRE(optManifest);
    CHECK(std::ranges::equal(optManifest->segmentTrackIds(), *idsRes));
    auto const first = library.tracks().reader(read).get(idsRes->front()).value();
    CHECK(first.property().uri() == "disc.flac");
    CHECK(first.coverArt().empty());
  }

  TEST_CASE("Carrier Track - a later root failure rolls back aggregate membership relink and removal")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const ids = createCarrier(library);
    auto listId = kInvalidListId;
    {
      auto transaction = writeTransaction(library);
      REQUIRE(transaction.apply(
        [&](LibraryWrite& write) -> Result<>
        {
          auto list = ListBuilder::makeEmpty();
          list.name("Preserved");
          list.orderTrackIds().add(ids[0]).add(ids[1]);
          auto createdRes = write.lists().create(list);
          REQUIRE(createdRes);
          listId = *createdRes;
          return {};
        }));
      REQUIRE(transaction.commit());
    }
    auto transaction = writeTransaction(library);
    auto res = transaction.apply(
      [&](LibraryWrite& write) -> Result<>
      {
        auto writer = write.tracks();
        auto append = std::array{segmentTrack(5, 600, 300)};
        REQUIRE(writer.addCarrierMembers("disc.flac", append));
        REQUIRE(writer.relinkCarrier("disc.flac", "rolled-back.flac", FileManifestBuilder::makeEmpty()));
        REQUIRE(writer.remove(ids[0]));
        return makeError(Error::Code::InvalidInput, "Rollback aggregate operations");
      });
    REQUIRE_FALSE(res);
    auto const read = library.readTransaction();
    CHECK(library.tracks().reader(read).entryCount() == 2);
    CHECK_FALSE(library.manifest().reader(read).get("rolled-back.flac"));
    CHECK(std::ranges::equal(
      library.manifest().reader(read).get("disc.flac")->segmentTrackIds(), std::array{ids[1], ids[0]}));
    CHECK(std::ranges::equal(library.lists().reader(read).get(listId)->orderTrackIds(), std::array{ids[0], ids[1]}));
  }

  TEST_CASE("Carrier Track - handled append rejection stages nothing before a successful append commits")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const ids = createCarrier(library);
    auto append = std::array{segmentTrack(5, 600, 300)};

    SECTION("overlap existing predecessor")
    {
      append[0] = segmentTrack(5, 500, 300);
    }

    SECTION("overlap existing successor")
    {
      append[0] = segmentTrack(5, 600, 401);
    }

    SECTION("outside extent")
    {
      append[0] = segmentTrack(10, 1900, 101);
    }

    SECTION("duplicate existing ordinal")
    {
      append[0] = segmentTrack(2, 600, 300);
    }

    SECTION("different URI")
    {
      append[0].property().uri("another.flac");
    }

    SECTION("different rate")
    {
      append[0].property().sampleRate(SampleRate{48000});
    }

    auto const dictionarySize = library.dictionary().size();
    auto const coverBytes = std::array{std::byte{0x41}, std::byte{0x42}};
    append[0].metadata().artist("Rejected append artist");
    append[0].coverArt().add(PictureType::FrontCover, std::span<std::byte const>{coverBytes});

    auto transaction = writeTransaction(library);
    auto res = transaction.apply(
      [&](LibraryWrite& write) -> Result<std::vector<TrackId>>
      {
        auto writer = write.tracks();
        auto rejectedRes = writer.addCarrierMembers("disc.flac", append);
        REQUIRE_FALSE(rejectedRes);
        CHECK(rejectedRes.error().code == Error::Code::InvalidInput);
        auto const optManifest = writer.manifest("disc.flac");
        REQUIRE(optManifest);
        CHECK(std::ranges::equal(optManifest->segmentTrackIds(), std::array{ids[1], ids[0]}));
        // Handle the rejection rather than aborting the root: a later commit
        // must not publish dictionary, Resource or id effects from preflight.
        auto const valid = std::array{segmentTrack(5, 600, 300)};
        return writer.addCarrierMembers("disc.flac", valid);
      });
    REQUIRE(res);
    REQUIRE(res->size() == 1);
    CHECK(res->front() == TrackId{3});
    REQUIRE(transaction.commit());

    auto const read = library.readTransaction();
    auto const reader = library.tracks().reader(read);
    CHECK(reader.entryCount() == 3);
    auto const optManifest = library.manifest().reader(read).get("disc.flac");
    REQUIRE(optManifest);
    CHECK(std::ranges::equal(optManifest->segmentTrackIds(), std::array{ids[1], res->front(), ids[0]}));
    auto const optAdded = reader.get(res->front());
    REQUIRE(optAdded);
    CHECK(optAdded->property().segment() == TrackSegment{.startFrame = 600, .frameCount = 300, .ordinal = 5});
    CHECK(optAdded->coverArt().empty());
    CHECK(library.dictionary().size() == dictionarySize);
    CHECK_FALSE(library.dictionary().findId("Rejected append artist"));
    auto const resources = library.resources().reader(read);
    CHECK(resources.begin() == resources.end());
  }

  TEST_CASE("Carrier Track - a rejected later member does not consume append IDs")
  {
    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const ids = createCarrier(library);
    auto accepted = std::array{segmentTrack(7, 800, 100), segmentTrack(5, 600, 100)};
    accepted[0].metadata().artist("Seventh member");
    accepted[1].metadata().artist("Fifth member");
    auto rejected = accepted;
    auto const cover = std::array{std::byte{0x41}, std::byte{0x42}};
    rejected[0].metadata().artist("Rejected member");
    rejected[0].coverArt().add(PictureType::FrontCover, std::span<std::byte const>{cover});
    rejected[1].customMetadata().add("duplicate", "first").add("duplicate", "second");

    auto transaction = writeTransaction(library);
    auto const appendedRes = transaction.apply(
      [&](LibraryWrite& write) -> Result<std::vector<TrackId>>
      {
        auto writer = write.tracks();
        auto const rejectedRes = writer.addCarrierMembers("disc.flac", rejected);
        REQUIRE_FALSE(rejectedRes);
        CHECK(rejectedRes.error().code == Error::Code::InvalidInput);
        CHECK(library.tracks().reader(write).entryCount() == 2);
        {
          auto const optManifest = writer.manifest("disc.flac");
          REQUIRE(optManifest);
          CHECK(std::ranges::equal(optManifest->segmentTrackIds(), std::array{ids[1], ids[0]}));
        }
        // Commit the same operation so a partial resolution cannot hide behind rollback.
        return writer.addCarrierMembers("disc.flac", accepted);
      });
    REQUIRE(appendedRes);
    REQUIRE(*appendedRes == std::vector{TrackId{3}, TrackId{4}});
    REQUIRE(transaction.commit());

    auto const read = library.readTransaction();
    auto const reader = library.tracks().reader(read);
    CHECK(reader.entryCount() == 4);
    auto const optManifest = library.manifest().reader(read).get("disc.flac");
    REQUIRE(optManifest);
    CHECK(std::ranges::equal(
      optManifest->segmentTrackIds(), std::array{ids[1], (*appendedRes)[1], (*appendedRes)[0], ids[0]}));
    auto const optSeventh = reader.get((*appendedRes)[0]);
    auto const optFifth = reader.get((*appendedRes)[1]);
    REQUIRE(optSeventh);
    REQUIRE(optFifth);
    CHECK(optSeventh->property().segment() == TrackSegment{.startFrame = 800, .frameCount = 100, .ordinal = 7});
    CHECK(optFifth->property().segment() == TrackSegment{.startFrame = 600, .frameCount = 100, .ordinal = 5});
    CHECK(optSeventh->metadata().artistId() == DictionaryId{1});
    CHECK(optFifth->metadata().artistId() == DictionaryId{2});
    auto const& dictionary = library.dictionary();
    CHECK(dictionary.findId("Seventh member") == DictionaryId{1});
    CHECK(dictionary.findId("Fifth member") == DictionaryId{2});
    CHECK(dictionary.size() == 2);
    CHECK(library.resources().reader(read).maxKey() == kInvalidResourceId);
  }

  TEST_CASE("Carrier Track - exhausting IDs on the second append aborts the first allocation")
  {
    auto const temp = ao::test::TempDir{};
    auto const path = temp.path() / "db";
    auto ids = std::vector<TrackId>{};
    {
      auto library = makeTestMusicLibrary(temp.path(), path);
      ids = createCarrier(library);
    }
    {
      auto environment = lmdb::test::openEnvironment(path, {.flags = MDB_NOTLS, .maxDatabases = 8});
      auto transaction = lmdb::test::beginWriteTransaction(environment);
      coverRawIdSpace(transaction, UINT32_MAX - 1U);
      REQUIRE(transaction.commit());
    }

    auto library = makeTestMusicLibrary(temp.path(), path);
    auto append = std::array{segmentTrack(7, 800, 100), segmentTrack(5, 600, 100)};
    append[1].metadata().artist("Rolled back");
    auto transaction = writeTransaction(library);
    auto const failureRes = transaction.apply(
      [&](LibraryWrite& write) -> Result<>
      {
        std::ignore = write.tracks().addCarrierMembers("disc.flac", append);
        return {};
      });
    REQUIRE_FALSE(failureRes);
    CHECK(failureRes.error().code == Error::Code::ResourceExhausted);
    CHECK_FALSE(library.dictionary().findId("Rolled back"));
    {
      auto const read = library.readTransaction();
      CHECK(library.tracks().reader(read).entryCount() == 2);
      auto const optManifest = library.manifest().reader(read).get("disc.flac");
      REQUIRE(optManifest);
      CHECK(std::ranges::equal(optManifest->segmentTrackIds(), std::array{ids[1], ids[0]}));
    }

    auto retry = writeTransaction(library);
    auto const retryRes = retry.apply(
      [&](LibraryWrite& write) { return write.tracks().addCarrierMembers("disc.flac", std::span{append}.first(1)); });
    REQUIRE(retryRes);
    CHECK(*retryRes == std::vector{TrackId{UINT32_MAX}});
    REQUIRE(retry.commit());
    auto const read = library.readTransaction();
    auto const optManifest = library.manifest().reader(read).get("disc.flac");
    REQUIRE(optManifest);
    CHECK(std::ranges::equal(optManifest->segmentTrackIds(), std::array{ids[1], TrackId{UINT32_MAX}, ids[0]}));
  }

  TEST_CASE("Carrier Track - open rejects malformed persisted carrier structures")
  {
    auto const temp = ao::test::TempDir{};
    auto ids = std::vector<TrackId>{};
    auto const path = temp.path() / "db";
    {
      auto library = makeTestMusicLibrary(temp.path(), path);
      ids = createCarrier(library);
    }

    SECTION("nonzero reserved")
    {
      changeTrack(path, "tracks_cold", ids[0], [](auto& bytes) { segmentBlock(bytes).reserved = 1; });
    }

    SECTION("ordinal zero")
    {
      changeTrack(path, "tracks_cold", ids[0], [](auto& bytes) { segmentBlock(bytes).ordinal = 0; });
    }

    SECTION("ordinal too large")
    {
      changeTrack(path, "tracks_cold", ids[0], [](auto& bytes) { segmentBlock(bytes).ordinal = 100; });
    }

    SECTION("zero frame count")
    {
      changeTrack(path, "tracks_cold", ids[0], [](auto& bytes) { segmentBlock(bytes).frameCountLo = 0; });
    }

    SECTION("range overflow")
    {
      changeTrack(path,
                  "tracks_cold",
                  ids[0],
                  [](auto& bytes)
                  {
                    auto& block = segmentBlock(bytes);
                    block.startFrameLo = UINT32_MAX;
                    block.startFrameHi = UINT32_MAX;
                  });
    }

    SECTION("outside extent")
    {
      changeManifest(path,
                     [](auto& bytes)
                     {
                       std::uint64_t frames = 1500;
                       std::memcpy(bytes.data() + 52, &frames, 8);
                     });
    }

    SECTION("overlap")
    {
      changeTrack(path, "tracks_cold", ids[0], [](auto& bytes) { segmentBlock(bytes).startFrameLo = 500; });
    }

    SECTION("reversed ordinals")
    {
      changeTrack(path, "tracks_cold", ids[0], [](auto& bytes) { segmentBlock(bytes).ordinal = 1; });
    }

    SECTION("duplicate ordinals")
    {
      changeTrack(path, "tracks_cold", ids[0], [](auto& bytes) { segmentBlock(bytes).ordinal = 2; });
    }

    SECTION("unequal sample rates with equal derived durations")
    {
      changeTrack(path,
                  "tracks_hot",
                  ids[0],
                  [](auto& bytes)
                  { utility::layout::viewMutable<TrackHotHeader>(bytes)->sampleRate = SampleRate{45000}; });
    }

    SECTION("zero sample rate")
    {
      changeTrack(path,
                  "tracks_hot",
                  ids[0],
                  [](auto& bytes) { utility::layout::viewMutable<TrackHotHeader>(bytes)->sampleRate = SampleRate{}; });
    }

    SECTION("contradictory duration")
    {
      changeTrack(path,
                  "tracks_cold",
                  ids[0],
                  [](auto& bytes)
                  { utility::layout::viewMutable<TrackColdHeader>(bytes)->duration = TrackDuration{14}; });
    }

    SECTION("missing segment block")
    {
      changeTrack(path,
                  "tracks_cold",
                  ids[0],
                  [](auto& bytes) { utility::layout::viewMutable<TrackColdHeader>(bytes)->blockOffsets[4] = 0; });
    }

    SECTION("mismatched URI")
    {
      changeTrack(path,
                  "tracks_cold",
                  ids[0],
                  [](auto& bytes)
                  {
                    auto const* header = utility::layout::view<TrackColdHeader>(bytes);
                    bytes[header->uriOffset] = std::byte{'x'};
                  });
    }

    SECTION("header Track id in carrier")
    {
      changeManifest(
        path, [](auto& bytes) { utility::layout::viewMutable<FileManifestHeader>(bytes)->trackId = TrackId{1}; });
    }

    SECTION("missing member")
    {
      changeManifest(path,
                     [](auto& bytes)
                     {
                       auto id = TrackId{100};
                       std::memcpy(bytes.data() + 60, &id, 4);
                     });
    }

    SECTION("duplicate member")
    {
      changeManifest(path, [](auto& bytes) { std::memcpy(bytes.data() + 64, bytes.data() + 60, 4); });
    }

    SECTION("reversed members")
    {
      changeManifest(path,
                     [](auto& bytes)
                     {
                       auto* ids = utility::layout::viewArrayMutable<TrackId>(std::span{bytes}.subspan(60)).data();
                       std::swap(ids[0], ids[1]);
                     });
    }

    SECTION("zero extent")
    {
      changeManifest(path, [](auto& bytes) { std::fill(bytes.begin() + 52, bytes.begin() + 60, std::byte{0}); });
    }

    SECTION("zero member")
    {
      changeManifest(path, [](auto& bytes) { std::fill(bytes.begin() + 60, bytes.begin() + 64, std::byte{0}); });
    }

    SECTION("too many members")
    {
      changeManifest(
        path, [](auto& bytes) { utility::layout::viewMutable<FileManifestHeader>(bytes)->segmentCount = 100; });
    }

    SECTION("truncated tail")
    {
      changeManifest(path, [](auto& bytes) { bytes.pop_back(); });
    }

    SECTION("trailing bytes")
    {
      changeManifest(path, [](auto& bytes) { bytes.push_back(std::byte{0}); });
    }

    SECTION("whole row with carrier tail")
    {
      changeManifest(path,
                     [](auto& bytes)
                     {
                       auto* header = utility::layout::viewMutable<FileManifestHeader>(bytes);
                       header->segmentCount = 0;
                       header->trackId = TrackId{1};
                     });
    }

    auto openRes = openTestMusicLibrary(temp.path(), path);
    REQUIRE_FALSE(openRes);
    CHECK(openRes.error().code == Error::Code::CorruptData);
  }

  TEST_CASE("Carrier Track - high frame words and zero millisecond members survive reopen")
  {
    auto const temp = ao::test::TempDir{};
    auto ids = std::vector<TrackId>{};
    {
      auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
      auto tracks = std::array{segmentTrack(1, 0, 1), segmentTrack(99, 0x100000000ULL, 0x10000024cULL)};
      tracks[0].property().sampleRate(SampleRate{192000});
      tracks[1].property().sampleRate(SampleRate{192000});
      auto transaction = writeTransaction(library);
      auto idsRes = transaction.apply(
        [&](LibraryWrite& write)
        { return write.tracks().createCarrier(tracks, FileManifestBuilder::makeEmpty(), 0x20000024cULL); });
      REQUIRE(idsRes);
      ids = *idsRes;
      REQUIRE(transaction.commit());
    }
    auto const library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const read = library.readTransaction();
    auto const reader = library.tracks().reader(read);
    CHECK(reader.get(ids[0])->property().duration() == std::chrono::milliseconds{0});
    auto const second = *reader.get(ids[1]);
    CHECK(second.property().segment() ==
          TrackSegment{.startFrame = 0x100000000ULL, .frameCount = 0x10000024cULL, .ordinal = 99});
    CHECK(second.property().duration() == std::chrono::milliseconds{22369624});
    CHECK(library.manifest().reader(read).get("disc.flac")->totalFrames() == 0x20000024cULL);
  }

  TEST_CASE("Carrier Track - frame duration and manifest references use exact arithmetic and four byte alignment")
  {
    CHECK(sizeof(TrackSegmentBlock) == 20);
    CHECK(alignof(TrackSegmentBlock) == 4);
    CHECK(offsetof(FileManifestHeader, segmentCount) == 50);
    CHECK(segmentDuration(588, SampleRate{44100}) == TrackDuration{13});
    CHECK(segmentDuration(44, SampleRate{44100}) == TrackDuration{0});
    CHECK_FALSE(segmentDuration(UINT64_MAX, SampleRate{1}));
    CHECK_FALSE(segmentDuration(588, SampleRate{}));
    alignas(8) auto storage = std::array<std::byte, 68>{};
    auto const bytes = std::span{storage}.subspan(4);
    auto* header = utility::layout::viewMutable<FileManifestHeader>(bytes);
    header->segmentCount = 1;
    std::uint64_t frames = 1234567890123;
    auto id = TrackId{42};
    std::memcpy(bytes.data() + 52, &frames, 8);
    std::memcpy(bytes.data() + 60, &id, 4);
    REQUIRE(validateFileManifestPayload(bytes));
    auto const view = FileManifestView{bytes};
    REQUIRE(view.isValid());
    CHECK(view.totalFrames() == frames);
    REQUIRE(view.segmentTrackIds().size() == 1);
    CHECK(view.segmentTrackIds().front() == id);
  }
} // namespace ao::library::test
