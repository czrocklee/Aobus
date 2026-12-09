// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "lib/library/TrackRecordValidation.h"
#include "test/TestFixtureSupport.h"
#include "test/library/TrackBuilderTestSupport.h"
#include <ao/AudioCodec.h>
#include <ao/AudioScalars.h>
#include <ao/CoreIds.h>
#include <ao/PictureType.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/RecordingDate.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackView.h>
#include <ao/library/detail/TrackColdReader.h>
#include <ao/utility/ByteView.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ao::library::test
{
  namespace
  {
    TrackColdHeader const& coldHeader(std::span<std::byte const> coldData)
    {
      auto const* header = utility::layout::view<TrackColdHeader>(coldData);
      REQUIRE(header != nullptr);
      return *header;
    }

    std::uint16_t coldBlockOffset(TrackColdHeader const& header, TrackColdBlockSlot slot)
    {
      return header.blockOffsets[trackColdBlockSlotIndex(slot)];
    }

    constexpr std::size_t alignToWord(std::size_t size) noexcept
    {
      return ((size + 3U) / 4U) * 4U;
    }

    DictionaryId requireDictionaryId(DictionaryStore const& dictionary, std::string_view text)
    {
      auto const optId = dictionary.findId(text);
      REQUIRE(optId);
      return *optId;
    }

    std::vector<TrackColdBlockSlot> coldBlockSlots(std::span<std::byte const> coldData)
    {
      auto const reader = detail::TrackColdReader{coldData};
      REQUIRE(reader.isValid());

      auto const& header = reader.header();
      auto result = std::vector<TrackColdBlockSlot>{};

      for (auto const slot : {TrackColdBlockSlot::CoverArt,
                              TrackColdBlockSlot::Work,
                              TrackColdBlockSlot::CustomMetadata,
                              TrackColdBlockSlot::Performance})
      {
        if (coldBlockOffset(header, slot) != 0)
        {
          result.push_back(slot);
        }
      }

      return result;
    }
  } // namespace

  TEST_CASE("TrackBuilder - serializes empty builders")
  {
    auto builder = TrackBuilder::makeEmpty();
    builder.property().uri("track.flac");
    auto const [hotData, coldData] = serializeTestTrack(builder);
    auto const view = TrackView{hotData, coldData};

    CHECK(hotData.size() >= sizeof(TrackHotHeader));
    CHECK(!hotData.empty());
    REQUIRE(view.isHotValid());
    REQUIRE(view.isColdValid());
    CHECK(view.property().uri() == "track.flac");
    CHECK(view.metadata().title().empty());
    CHECK_FALSE(view.metadata().isTitleExplicitlyCleared());
    CHECK(view.metadata().artistId() == kInvalidDictionaryId);
    CHECK(view.metadata().albumId() == kInvalidDictionaryId);
    CHECK(view.metadata().genreId() == kInvalidDictionaryId);
    CHECK(view.metadata().albumArtistId() == kInvalidDictionaryId);
    CHECK(view.metadata().composerId() == kInvalidDictionaryId);
    CHECK(view.metadata().year() == 0);
    CHECK(view.property().codec() == AudioCodec::Unknown);
    CHECK(view.property().bitDepth() == BitDepth{});
    CHECK(view.property().sampleRate() == SampleRate{});
    CHECK(view.property().duration() == std::chrono::milliseconds{0});
    CHECK(view.property().bitrate() == Bitrate{});
    CHECK(view.property().channels() == Channels{});
    CHECK(view.metadata().trackNumber() == 0);
    CHECK(view.metadata().trackTotal() == 0);
    CHECK(view.metadata().discNumber() == 0);
    CHECK(view.metadata().discTotal() == 0);
    CHECK(view.tags().count() == 0);
    CHECK(view.tags().bloom() == 0);
    CHECK(view.work().empty());
    CHECK(view.performance().empty());
    CHECK(view.coverArt().count() == 0);
    CHECK(view.customMetadata().count() == 0);
  }

  TEST_CASE("TrackBuilder - serializes duration boundaries without changing their values")
  {
    auto builder = TrackBuilder::makeEmpty();
    builder.property().uri("duration.flac");
    auto duration = std::chrono::milliseconds{0};

    SECTION("Unknown duration")
    {
      duration = std::chrono::milliseconds{0};
    }

    SECTION("Maximum stored duration")
    {
      duration = std::chrono::milliseconds{2147483647};
    }

    builder.property().duration(duration);
    auto const [hotData, coldData] = serializeTestTrack(builder);
    auto const view = TrackView{hotData, coldData};

    REQUIRE(view.isColdValid());
    CHECK(view.property().duration() == duration);
  }

  TEST_CASE("TrackBuilder - serializes cold records without extension blocks")
  {
    auto context = TrackSerializationFixture{};

    SECTION("empty URI")
    {
      auto builder = TrackBuilder::makeEmpty();
      auto const res = context.trySerializeCold(builder);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    SECTION("non-empty URI")
    {
      auto builder = TrackBuilder::makeEmpty();
      builder.property().uri("abc");

      auto const coldData = context.serializeCold(builder);
      auto const& header = coldHeader(coldData);
      auto const view = TrackView{std::span<std::byte const>{}, coldData};

      CHECK(coldData.size() == sizeof(TrackColdHeader) + 4);
      CHECK(header.blockOffsets == std::array<std::uint16_t, kTrackColdBlockSlotCount>{});
      CHECK(header.uriOffset == sizeof(TrackColdHeader));
      CHECK(header.uriLength == 3);
      CHECK(view.property().uri() == "abc");
    }
  }

  TEST_CASE("TrackBuilder - serializes strings into hot payloads")
  {
    auto builder = TrackBuilder::makeEmpty();
    builder.metadata().title("Hello World").year(2021);
    builder.property().uri("music/test.flac");

    auto const [hotData, coldData] = serializeTestTrack(builder);

    CHECK(hotData.size() >= sizeof(TrackHotHeader));

    auto const* header = reinterpret_cast<TrackHotHeader const*>(hotData.data());

    CHECK(header->titleLength == 11);
    CHECK(header->year == 2021);

    auto const* payloadStart = reinterpret_cast<char const*>(hotData.data()) + sizeof(TrackHotHeader);
    CHECK(std::strncmp(payloadStart, "Hello World", 11) == 0);
  }

  TEST_CASE("TrackBuilder - an explicit title clear changes only bit zero of the tag length word")
  {
    auto context = TrackSerializationFixture{};

    for (auto const legacyTagBytes : std::to_array<std::uint16_t>({0, 8}))
    {
      auto builder = TrackBuilder::makeEmpty();

      if (legacyTagBytes != 0)
      {
        builder.tags().add("first").add("second");
      }

      auto const unmarkedRes = context.trySerializeHot(builder);
      REQUIRE(unmarkedRes);
      auto expectedMarked = *unmarkedRes;
      auto* header = utility::layout::viewMutable<TrackHotHeader>(expectedMarked);
      REQUIRE(header);
      CHECK(header->tagLengthAndFlags == legacyTagBytes);
      header->tagLengthAndFlags = static_cast<std::uint16_t>(legacyTagBytes + 1);

      builder.metadata().title("Old").clearTitleExplicitly();
      CHECK(builder.metadata().title().empty());
      CHECK(builder.metadata().isTitleExplicitlyCleared());
      auto const markedRes = context.trySerializeHot(builder);
      REQUIRE(markedRes);
      CHECK(*markedRes == expectedMarked);
      REQUIRE(validateSerializedHotTrack(*markedRes));

      auto const view = TrackView{*markedRes, {}};
      REQUIRE(view.isHotValid());
      CHECK(view.metadata().title().empty());
      CHECK(view.metadata().isTitleExplicitlyCleared());
      CHECK(view.tags().count() == legacyTagBytes / 4);
    }
  }

  TEST_CASE("TrackBuilder - ordinary title assignment removes an explicit title clear")
  {
    auto context = TrackSerializationFixture{};
    auto builder = TrackBuilder::makeEmpty();

    for (auto const title : std::array{std::string_view{""}, std::string_view{" "}})
    {
      builder.metadata().clearTitleExplicitly().title(title);
      CHECK_FALSE(builder.metadata().isTitleExplicitlyCleared());
      auto const hotRes = context.trySerializeHot(builder);
      REQUIRE(hotRes);
      auto const view = TrackView{*hotRes, {}};
      REQUIRE(view.isHotValid());
      CHECK(view.metadata().title() == title);
      CHECK_FALSE(view.metadata().isTitleExplicitlyCleared());
    }
  }

  TEST_CASE("TrackBuilder - serialize writes hot header fields")
  {
    auto builder = TrackBuilder::makeEmpty();
    builder.metadata().year(1999);
    builder.property().bitDepth(BitDepth{24}).uri("track.flac");

    auto const [hotData, coldData] = serializeTestTrack(builder);
    auto const* header = reinterpret_cast<TrackHotHeader const*>(hotData.data());

    CHECK(header->year == 1999);
    CHECK(header->bitDepth == 24);
  }

  TEST_CASE("TrackBuilder - serializes strings with special characters")
  {
    auto builder = TrackBuilder::makeEmpty();
    auto const* title = "Test: \"Quotes\" & 'Apostrophes'";
    builder.metadata().title(title);
    builder.property().uri("track.flac");

    auto const [hotData, coldData] = serializeTestTrack(builder);

    auto const* header = reinterpret_cast<TrackHotHeader const*>(hotData.data());
    auto const view = TrackView{hotData, coldData};
    CHECK(header->titleLength == std::strlen(title));
    CHECK(view.metadata().title() == title);
  }

  TEST_CASE("TrackBuilder - admits metadata as valid UTF-8 NFC")
  {
    auto context = TrackSerializationFixture{};
    auto builder = TrackBuilder::makeEmpty();
    builder.metadata().title("Cafe\u0301").artist("Dvor\u030Ca\u0301k");
    builder.customMetadata().add("re\u0301sume\u0301", "Cre\u0300me bru\u0302le\u0301e");
    builder.property().uri("track.flac");

    auto const [hotData, coldData] = context.serialize(builder);
    auto const view = TrackView{hotData, coldData};
    auto const artistId = requireDictionaryId(context.dictionary(), "Dvořák");
    auto const customKeyId = requireDictionaryId(context.dictionary(), "résumé");

    CHECK(view.metadata().title() == "Café");
    CHECK(view.metadata().artistId() == artistId);
    REQUIRE(view.customMetadata().get(customKeyId));
    CHECK(*view.customMetadata().get(customKeyId) == "Crème brûlée");
    CHECK_FALSE(context.dictionary().findId("Dvor\u030Ca\u0301k"));
  }

  TEST_CASE("TrackBuilder - rejects malformed UTF-8 text")
  {
    auto context = TrackSerializationFixture{};
    auto const malformed = std::string{"\xC0\xAF", 2};

    SECTION("title")
    {
      auto builder = TrackBuilder::makeEmpty();
      builder.metadata().title(malformed);
      auto const res = context.trySerializeHot(builder);

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
      CHECK(res.error().message.contains("Track title"));
    }

    SECTION("custom metadata value")
    {
      auto builder = TrackBuilder::makeEmpty();
      builder.customMetadata().add("key", malformed);
      builder.property().uri("track.flac");
      auto const res = context.trySerializeCold(builder);

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
      CHECK(res.error().message.contains("Custom metadata value"));
    }
  }

  TEST_CASE("TrackBuilder - rejects canonically duplicate custom metadata keys")
  {
    auto context = TrackSerializationFixture{};
    auto builder = TrackBuilder::makeEmpty();
    builder.customMetadata().add("résumé", "first").add("re\u0301sume\u0301", "second");
    builder.property().uri("track.flac");

    auto const res = context.trySerializeCold(builder);

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(res.error().message.contains("unique after NFC normalization"));
    CHECK(context.dictionary().size() == 0);
  }

  TEST_CASE("TrackBuilder - serialization is stable across repeated calls")
  {
    auto builder = TrackBuilder::makeEmpty();
    builder.metadata().title("Test");
    builder.property().uri("test.flac");

    auto const [hotData1, coldData1] = serializeTestTrack(builder);
    auto const [hotData2, coldData2] = serializeTestTrack(builder);

    CHECK(hotData1.size() == hotData2.size());
    CHECK(hotData1 == hotData2);
    CHECK(coldData1.size() == coldData2.size());
    CHECK(coldData1 == coldData2);
  }

  TEST_CASE("TrackBuilder - serialize writes cold header fields")
  {
    auto context = TrackSerializationFixture{};
    auto builder = TrackBuilder::makeEmpty();
    builder.metadata().trackNumber(5).trackTotal(10).discNumber(1).discTotal(2).credits(
      std::array{CreditView{.name = "Carlos Kleiber", .kind = CreditKind::Conductor},
                 CreditView{.name = "Vienna Philharmonic", .kind = CreditKind::Ensemble},
                 CreditView{.name = "Yo-Yo Ma", .kind = CreditKind::Soloist}});
    builder.property().uri("path/to/file.flac").duration(std::chrono::minutes{3});

    auto const [hotData, coldData] = context.serialize(builder);

    auto const* header = reinterpret_cast<TrackColdHeader const*>(coldData.data());
    CHECK(header->duration == std::chrono::minutes{3});
    CHECK(header->trackNumber == 5);
    CHECK(header->trackTotal == 10);
    CHECK(header->discNumber == 1);
    CHECK(header->discTotal == 2);
    CHECK(coldBlockOffset(*header, TrackColdBlockSlot::Performance) == sizeof(TrackColdHeader));
    CHECK(header->uriOffset ==
          sizeof(TrackColdHeader) + sizeof(TrackPerformanceBlock) + (3 * sizeof(TrackCreditEntry)));

    auto const view = TrackView{std::span<std::byte const>{}, coldData};
    CHECK(view.work().empty());
    REQUIRE(view.performance().credits(CreditKind::Conductor).size() == 1);
    REQUIRE(view.performance().credits(CreditKind::Ensemble).size() == 1);
    REQUIRE(view.performance().credits(CreditKind::Soloist).size() == 1);
    CHECK(view.performance().credits(CreditKind::Conductor)[0].nameId ==
          requireDictionaryId(context.dictionary(), "Carlos Kleiber"));
    CHECK(view.performance().credits(CreditKind::Ensemble)[0].nameId ==
          requireDictionaryId(context.dictionary(), "Vienna Philharmonic"));
    CHECK(view.performance().credits(CreditKind::Soloist)[0].nameId ==
          requireDictionaryId(context.dictionary(), "Yo-Yo Ma"));
  }

  TEST_CASE("TrackBuilder - writes extension blocks in deterministic order")
  {
    auto context = TrackSerializationFixture{};
    auto builder = TrackBuilder::makeEmpty();
    builder.property().uri("track.flac");
    builder.coverArt().add(PictureType::FrontCover, ResourceId{42});
    builder.metadata().work("Work").recordingDate(RecordingDate{.year = 1981});
    builder.customMetadata().add("key", "value");

    auto const coldData = context.serializeCold(builder);
    auto const& header = coldHeader(coldData);
    auto const slots = coldBlockSlots(coldData);

    REQUIRE(slots.size() == 4);
    CHECK(slots[0] == TrackColdBlockSlot::CoverArt);
    CHECK(slots[1] == TrackColdBlockSlot::Work);
    CHECK(slots[2] == TrackColdBlockSlot::CustomMetadata);
    CHECK(slots[3] == TrackColdBlockSlot::Performance);
    CHECK(coldBlockOffset(header, TrackColdBlockSlot::CoverArt) == sizeof(TrackColdHeader));
    CHECK(coldBlockOffset(header, TrackColdBlockSlot::CoverArt) < coldBlockOffset(header, TrackColdBlockSlot::Work));
    CHECK(coldBlockOffset(header, TrackColdBlockSlot::Work) <
          coldBlockOffset(header, TrackColdBlockSlot::CustomMetadata));
    CHECK(coldBlockOffset(header, TrackColdBlockSlot::CustomMetadata) <
          coldBlockOffset(header, TrackColdBlockSlot::Performance));
    CHECK(coldBlockOffset(header, TrackColdBlockSlot::Performance) < header.uriOffset);
  }

  TEST_CASE("TrackBuilder - writes custom block logical length and aligned padding")
  {
    auto context = TrackSerializationFixture{};
    auto builder = TrackBuilder::makeEmpty();
    builder.customMetadata().add("odd", "abc");
    builder.property().uri("uri");

    auto const coldData = context.serializeCold(builder);
    auto const& header = coldHeader(coldData);
    auto const customOffset = coldBlockOffset(header, TrackColdBlockSlot::CustomMetadata);
    auto const expectedPayloadLength =
      sizeof(CustomMetadataBlockHeader) + sizeof(CustomMetadataEntry) + std::string_view{"abc"}.size();
    auto const expectedAlignedPayloadLength = alignToWord(expectedPayloadLength);

    REQUIRE(customOffset == sizeof(TrackColdHeader));
    REQUIRE(header.uriOffset == customOffset + expectedAlignedPayloadLength);

    auto const customPayload =
      std::span<std::byte const>{coldData}.subspan(customOffset, header.uriOffset - customOffset);
    auto const* customHeader = utility::layout::view<CustomMetadataBlockHeader>(customPayload);
    REQUIRE(customHeader != nullptr);
    CHECK(customHeader->entryCount == 1);
    CHECK(customHeader->valueOffset == sizeof(CustomMetadataBlockHeader) + sizeof(CustomMetadataEntry));
    CHECK(customHeader->payloadLength == expectedPayloadLength);

    auto const* entry = utility::layout::view<CustomMetadataEntry>(
      customPayload.subspan(sizeof(CustomMetadataBlockHeader), sizeof(CustomMetadataEntry)));
    REQUIRE(entry != nullptr);
    CHECK(entry->keyId == requireDictionaryId(context.dictionary(), "odd"));
    CHECK(entry->valueOffset == customHeader->valueOffset);
    CHECK(entry->valueLength == 3);

    auto const customPadding = customPayload.subspan(customHeader->payloadLength);
    CHECK(std::ranges::all_of(customPadding, [](std::byte value) { return value == std::byte{0}; }));

    auto const uriPadding = std::span<std::byte const>{coldData}.subspan(header.uriOffset + header.uriLength);
    CHECK(std::ranges::all_of(uriPadding, [](std::byte value) { return value == std::byte{0}; }));

    auto const view = TrackView{std::span<std::byte const>{}, coldData};
    auto const oddId = requireDictionaryId(context.dictionary(), "odd");
    REQUIRE(view.customMetadata().get(oddId));
    CHECK(*view.customMetadata().get(oddId) == "abc");
    CHECK(view.property().uri() == "uri");
  }

  TEST_CASE("TrackBuilder - writes performance block for each standalone credit kind")
  {
    for (auto const kind : {CreditKind::Conductor, CreditKind::Ensemble, CreditKind::Soloist, CreditKind::Performer})
    {
      auto context = TrackSerializationFixture{};
      auto builder = TrackBuilder::makeEmpty();
      builder.metadata().credits(std::array{CreditView{.name = "Name", .kind = kind}});
      builder.property().uri("track.flac");
      auto const coldData = context.serializeCold(builder);
      auto const& header = coldHeader(coldData);
      auto const slots = coldBlockSlots(coldData);
      auto const view = TrackView{std::span<std::byte const>{}, coldData};
      REQUIRE(slots.size() == 1);
      CHECK(slots[0] == TrackColdBlockSlot::Performance);
      CHECK(coldBlockOffset(header, TrackColdBlockSlot::Performance) == sizeof(TrackColdHeader));
      CHECK(view.work().empty());
      REQUIRE(view.performance().credits(kind).size() == 1);
      CHECK(view.performance().credits(kind)[0].nameId == requireDictionaryId(context.dictionary(), "Name"));
    }
  }

  TEST_CASE("TrackBuilder - serializeCold writes cold view data")
  {
    auto builder = TrackBuilder::makeEmpty();
    builder.metadata().trackNumber(3);
    builder.property().uri("path/to/file.flac").duration(std::chrono::minutes{4});
    builder.customMetadata().add("key1", "value1").add("key2", "value2");

    auto context = TrackSerializationFixture{};
    auto const coldData = context.serializeCold(builder);

    auto const view = TrackView{std::span<std::byte const>{}, coldData};
    CHECK(view.property().duration() == std::chrono::minutes{4});
    CHECK(view.metadata().trackNumber() == 3);
    CHECK(view.property().uri() == "path/to/file.flac");
    auto const customMetadata = view.customMetadata();
    REQUIRE(customMetadata.count() == 2);
    auto entry = customMetadata.begin();
    CHECK(entry->first == DictionaryId{1});
    CHECK(entry->second == "value1");
    ++entry;
    CHECK(entry->first == DictionaryId{2});
    CHECK(entry->second == "value2");
    ++entry;
    CHECK(entry == customMetadata.end());
    CHECK(context.dictionary().get(DictionaryId{1}) == "key1");
    CHECK(context.dictionary().get(DictionaryId{2}) == "key2");
  }

  TEST_CASE("TrackBuilder - committed complete projection reconstructs builder fields")
  {
    auto context = TrackSerializationFixture{};

    auto original = TrackBuilder::makeEmpty();
    original.metadata()
      .title("Title")
      .albumArtist("Test Album Artist")
      .composer("Test Composer")
      .credits(std::array{CreditView{.name = "Test Conductor", .kind = CreditKind::Conductor},
                          CreditView{.name = "Test Ensemble", .kind = CreditKind::Ensemble},
                          CreditView{.name = "Test Soloist", .kind = CreditKind::Soloist}});
    original.property().uri("path.flac");

    auto const [hotData, coldData] = context.serialize(original);
    auto const view = TrackView{hotData, coldData};

    auto reconstructed = ao::test::requireValue(TrackBuilder::fromCommittedCompleteView(view, context.dictionary()));
    CHECK(reconstructed.metadata().title() == "Title");
    CHECK(reconstructed.metadata().albumArtist() == "Test Album Artist");
    CHECK(reconstructed.metadata().composer() == "Test Composer");
    REQUIRE(reconstructed.metadata().credits().size() == 3);
    CHECK(reconstructed.metadata().credits()[0].name == "Test Conductor");
    CHECK(reconstructed.metadata().credits()[0].kind == CreditKind::Conductor);
    CHECK(reconstructed.metadata().credits()[1].name == "Test Ensemble");
    CHECK(reconstructed.metadata().credits()[1].kind == CreditKind::Ensemble);
    CHECK(reconstructed.metadata().credits()[2].name == "Test Soloist");
    CHECK(reconstructed.metadata().credits()[2].kind == CreditKind::Soloist);
    CHECK(reconstructed.property().uri() == "path.flac");

    auto const& constBuilder = reconstructed;
    CHECK(constBuilder.property().uri() == "path.flac");
    CHECK(constBuilder.tags().names().empty());
  }

  TEST_CASE("TrackBuilder - serialized views expose property and metadata fields")
  {
    auto context = TrackSerializationFixture{};

    auto builder = TrackBuilder::makeEmpty();
    builder.metadata()
      .trackNumber(1)
      .trackTotal(10)
      .discNumber(2)
      .discTotal(3)
      .album("Album")
      .genre("Genre")
      .albumArtist("Album Artist")
      .credits(std::array{CreditView{.name = "Conductor", .kind = CreditKind::Conductor},
                          CreditView{.name = "Ensemble", .kind = CreditKind::Ensemble},
                          CreditView{.name = "Soloist", .kind = CreditKind::Soloist}});
    builder.coverArt().add(PictureType::FrontCover, ResourceId{42});
    builder.tags().add("tag1").add("tag2");
    builder.property().uri("track.flac");

    auto const [hotData, coldData] = context.serialize(builder);
    auto const view = TrackView{hotData, coldData};

    CHECK(view.metadata().trackNumber() == 1);
    CHECK(view.metadata().trackTotal() == 10);
    CHECK(view.metadata().discNumber() == 2);
    CHECK(view.metadata().discTotal() == 3);
    REQUIRE(view.coverArt().primary());
    CHECK(view.coverArt().primary()->resourceId == ResourceId{42});
    CHECK(view.metadata().albumId() == requireDictionaryId(context.dictionary(), "Album"));
    CHECK(view.metadata().genreId() == requireDictionaryId(context.dictionary(), "Genre"));
    CHECK(view.metadata().albumArtistId() == requireDictionaryId(context.dictionary(), "Album Artist"));
    REQUIRE(view.performance().credits(CreditKind::Conductor).size() == 1);
    REQUIRE(view.performance().credits(CreditKind::Ensemble).size() == 1);
    REQUIRE(view.performance().credits(CreditKind::Soloist).size() == 1);
    CHECK(view.performance().credits(CreditKind::Conductor)[0].nameId ==
          requireDictionaryId(context.dictionary(), "Conductor"));
    CHECK(view.performance().credits(CreditKind::Ensemble)[0].nameId ==
          requireDictionaryId(context.dictionary(), "Ensemble"));
    CHECK(view.performance().credits(CreditKind::Soloist)[0].nameId ==
          requireDictionaryId(context.dictionary(), "Soloist"));
    REQUIRE(view.tags().count() == 2);
    CHECK(view.tags().id(0) == DictionaryId{1});
    CHECK(view.tags().id(1) == DictionaryId{2});
    CHECK(context.dictionary().get(view.tags().id(0)) == "tag1");
    CHECK(context.dictionary().get(view.tags().id(1)) == "tag2");
  }

  TEST_CASE("TrackBuilder - canonical tag identity is serialized as a set")
  {
    auto context = TrackSerializationFixture{};
    auto builder = TrackBuilder::makeEmpty();
    builder.tags().add("résumé").add("re\u0301sume\u0301").add("résumé");
    builder.property().uri("track.flac");

    auto const [hotData, coldData] = context.serialize(builder);
    auto const view = TrackView{hotData, coldData};

    REQUIRE(view.tags().count() == 1);
    CHECK(context.dictionary().get(view.tags().id(0)) == "résumé");
  }
} // namespace ao::library::test
