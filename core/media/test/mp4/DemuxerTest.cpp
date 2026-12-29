// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/media/mp4/Demuxer.h>

#include "audio/testing/AudioFixtureSupport.h"
#include "media/testing/mp4/TestAtoms.h"
#include <ao/media/mp4/Atom.h>
#include <ao/media/mp4/TrackSelection.h>
#include <ao/utility/MappedFile.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::media::mp4::test
{
  namespace
  {
    std::vector<std::byte> toBytes(std::vector<std::uint8_t> const& bytes)
    {
      auto result = std::vector<std::byte>{};
      result.reserve(bytes.size());

      for (auto const byte : bytes)
      {
        result.push_back(static_cast<std::byte>(byte));
      }

      return result;
    }

    std::vector<std::uint8_t> makeAlacStsd()
    {
      auto const config = ao::test::mp4::makeAtom("alac", {9, 8, 7});
      return ao::test::mp4::makeStsdAtom("alac", config);
    }

    std::vector<std::uint8_t> makeSampleTable(std::vector<std::uint8_t> const& stsd,
                                              std::vector<std::uint8_t> const& stsz,
                                              std::vector<std::uint8_t> const& stsc,
                                              std::vector<std::uint8_t> const& chunkOffsets,
                                              std::vector<std::uint8_t> const& stts = ao::test::mp4::makeSttsAtom())
    {
      auto body = std::vector<std::uint8_t>{};
      body.insert(body.end(), stsd.begin(), stsd.end());
      body.insert(body.end(), stsz.begin(), stsz.end());
      body.insert(body.end(), stts.begin(), stts.end());
      body.insert(body.end(), stsc.begin(), stsc.end());
      body.insert(body.end(), chunkOffsets.begin(), chunkOffsets.end());
      return ao::test::mp4::makeAtom("stbl", body);
    }

    std::vector<std::uint8_t> makeSampleTable(std::vector<std::uint8_t> const& stsd,
                                              std::vector<std::uint8_t> const& stsz,
                                              std::vector<std::uint8_t> const& chunkOffsets)
    {
      return makeSampleTable(stsd, stsz, ao::test::mp4::makeStscAtom(), chunkOffsets);
    }

    std::vector<std::byte> makeFile(std::vector<std::uint8_t> const& track)
    {
      return toBytes(ao::test::mp4::makeAtom("moov", track));
    }

    std::vector<std::uint8_t> makeMovieHeader(std::uint32_t timescale, bool version1 = false)
    {
      auto body = std::vector<std::uint8_t>(version1 ? 20 : 12);
      body[0] = version1 ? 1 : 0;
      ao::test::mp4::appendBe32(body, timescale);
      body.resize(version1 ? 112 : 100);
      return ao::test::mp4::makeAtom("mvhd", body);
    }

    std::vector<std::uint8_t> makeEditList(std::uint64_t duration = 40,
                                           std::int64_t first = 441,
                                           bool version1 = false,
                                           std::uint32_t count = 1,
                                           std::uint32_t rate = 0x00010000)
    {
      auto body = std::vector<std::uint8_t>{static_cast<std::uint8_t>(version1), 0, 0, 0};
      ao::test::mp4::appendBe32(body, count);

      for (std::uint32_t i = 0; i < count; ++i)
      {
        if (version1)
        {
          ao::test::mp4::appendBe64(body, duration);
          ao::test::mp4::appendBe64(body, static_cast<std::uint64_t>(first));
        }
        else
        {
          ao::test::mp4::appendBe32(body, static_cast<std::uint32_t>(duration));
          ao::test::mp4::appendBe32(body, static_cast<std::uint32_t>(first));
        }

        ao::test::mp4::appendBe32(body, rate);
      }

      return ao::test::mp4::makeAtom("elst", body);
    }

    std::vector<std::uint8_t> makeTimingTable(std::vector<std::pair<std::uint32_t, std::uint32_t>> const& runs)
    {
      auto body = std::vector<std::uint8_t>(4);
      ao::test::mp4::appendBe32(body, static_cast<std::uint32_t>(runs.size()));

      for (auto const& [count, duration] : runs)
      {
        ao::test::mp4::appendBe32(body, count);
        ao::test::mp4::appendBe32(body, duration);
      }

      return ao::test::mp4::makeAtom("stts", body);
    }

    std::vector<std::uint8_t> makePresentationTrack(std::vector<std::uint8_t> const& edits,
                                                    std::vector<std::uint8_t> const& mediaHeader,
                                                    std::vector<std::uint8_t> const& timing,
                                                    bool duplicateTable = false)
    {
      auto const esds = ao::test::mp4::makeAtom("esds", {0, 0, 0, 0, 5, 2, 0x12, 0x10});
      auto table = makeSampleTable(ao::test::mp4::makeStsdAtom("mp4a", esds),
                                   ao::test::mp4::makeStszAtom(4, 3),
                                   ao::test::mp4::makeStscAtom(3),
                                   ao::test::mp4::makeStcoAtom(),
                                   timing);

      if (duplicateTable)
      {
        auto const duplicate = table;
        table.append_range(duplicate);
      }

      auto const track = ao::test::mp4::makeTrackAtomWithMdhd("soun", table, mediaHeader);
      auto body = std::vector<std::uint8_t>{track.begin() + 8, track.end()};
      body.append_range(edits);
      return ao::test::mp4::makeAtom("trak", body);
    }
  } // namespace

  static_assert(!std::is_constructible_v<Demuxer, std::span<std::byte const>>);
  static_assert(std::is_nothrow_move_constructible_v<Demuxer>);
  static_assert(!std::is_move_assignable_v<Demuxer>);

  TEST_CASE("MP4 Demuxer - rejects infeasible fixed-size sample counts before expansion")
  {
    constexpr auto kHugeCount = std::numeric_limits<std::uint32_t>::max();
    auto sampleCount = kHugeCount;
    std::uint32_t sampleSize = 1;
    auto stsc = ao::test::mp4::makeStscAtom(kHugeCount);
    auto stts = ao::test::mp4::makeSttsAtom(kHugeCount);
    auto chunkOffsets = ao::test::mp4::makeStcoAtom();
    auto expectedMessage = std::string_view{};

    SECTION("Matching compact tables cannot justify more fixed-size bytes than the file")
    {
      expectedMessage = "MP4 fixed-size samples or index exceed file size";
    }

    SECTION("A missing sample-to-chunk table cannot admit the declared count")
    {
      expectedMessage = "Missing MP4 samples, chunk offsets, or sample-to-chunk table";
      stsc.clear();
    }

    SECTION("A small chunk mapping cannot admit the declared count")
    {
      expectedMessage = "MP4 sample-to-chunk table does not cover every sample";
      stsc = ao::test::mp4::makeStscAtom();
    }

    SECTION("Missing timing keeps the byte-feasibility requirement")
    {
      expectedMessage = "MP4 fixed-size samples or index exceed file size";
      stts.clear();
    }

    SECTION("Zero samples are rejected")
    {
      expectedMessage = "Failed to extract track extradata or sample table";
      sampleCount = 0;
      stsc = ao::test::mp4::makeStscAtom();
      stts = ao::test::mp4::makeSttsAtom();
    }

    SECTION("Fixed-size byte multiplication cannot wrap at 32 bits")
    {
      expectedMessage = "MP4 fixed-size samples or index exceed file size";
      sampleCount = 2;
      sampleSize = 0x80000000U;
      stsc = ao::test::mp4::makeStscAtom(2);
      stts = ao::test::mp4::makeSttsAtom(2);
    }

    SECTION("Chunk expansion cannot exceed the sample count")
    {
      expectedMessage = "MP4 sample-to-chunk table has too many samples";
      sampleCount = 2;
      sampleSize = 4;
      stts = ao::test::mp4::makeSttsAtom(2);
    }

    SECTION("Timing expansion cannot exceed the sample count")
    {
      expectedMessage = "MP4 timing table has too many samples";
      sampleCount = 2;
      sampleSize = 4;
      stsc = ao::test::mp4::makeStscAtom(2);
    }

    SECTION("Chunk-run multiplication cannot wrap at 32 bits")
    {
      expectedMessage = "MP4 sample-to-chunk table has too many samples";
      auto body = std::vector<std::uint8_t>{};

      for (auto const value : {0U, 2U, 0U, 1U})
      {
        ao::test::mp4::appendBe32(body, value);
      }

      chunkOffsets = ao::test::mp4::makeAtom("stco", body);
    }

    SECTION("Timing entries must cover every sample")
    {
      expectedMessage = "MP4 timing table does not cover every sample";
      sampleCount = 2;
      stsc = ao::test::mp4::makeStscAtom(2);
      stts = ao::test::mp4::makeSttsAtom();
    }

    SECTION("Timing deltas must be nonzero")
    {
      expectedMessage = "Invalid MP4 time-to-sample entry";
      sampleCount = 1;
      stsc = ao::test::mp4::makeStscAtom();
      stts = ao::test::mp4::makeSttsAtom(1, 0);
    }

    auto const stsz = ao::test::mp4::makeStszAtom(sampleSize, sampleCount);
    auto const stbl = makeSampleTable(makeAlacStsd(), stsz, stsc, chunkOffsets, stts);
    auto const fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", stbl));
    REQUIRE(fileData.size() < 512);
    auto const res = Demuxer::parse(fileData, "alac");
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::FormatRejected);
    CHECK(res.error().message == expectedMessage);
  }

  TEST_CASE("MP4 Demuxer - fixed-size sample index must fit the mapped file budget")
  {
    constexpr std::uint32_t kSampleCount = 1024;
    auto const fileSize = GENERATE(std::size_t{kSampleCount},
                                   (kSampleCount * sizeof(Demuxer::SampleEntry)) - 1,
                                   kSampleCount * sizeof(Demuxer::SampleEntry));
    CAPTURE(fileSize);
    auto const stbl = makeSampleTable(makeAlacStsd(),
                                      ao::test::mp4::makeStszAtom(1, kSampleCount),
                                      ao::test::mp4::makeStscAtom(kSampleCount),
                                      ao::test::mp4::makeStcoAtom(),
                                      ao::test::mp4::makeSttsAtom(kSampleCount));
    auto fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", stbl));
    REQUIRE(fileData.size() < fileSize);
    fileData.resize(fileSize);

    if (auto const res = Demuxer::parse(fileData, "alac"); fileSize < kSampleCount * sizeof(Demuxer::SampleEntry))
    {
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK(res.error().message == "MP4 fixed-size samples or index exceed file size");
    }
    else
    {
      REQUIRE(res);
      CHECK(res->sampleCount() == kSampleCount);
      CHECK(res->sampleInfo(kSampleCount - 1).offset == kSampleCount - 1);
      CHECK(res->samplePayload(kSampleCount - 1).size() == 1);
    }
  }

  TEST_CASE("MP4 Demuxer - rejects malformed compact sample table entries")
  {
    auto stsz = ao::test::mp4::makeStszAtom();
    auto stsc = ao::test::mp4::makeStscAtom();
    auto stts = ao::test::mp4::makeSttsAtom();
    auto expectedMessage = std::string_view{};

    SECTION("Chunk mappings must have strictly increasing first chunks")
    {
      auto body = std::vector<std::uint8_t>{};

      // Two mappings both begin at chunk one.
      for (auto const value : {0U, 2U, 1U, 1U, 1U, 1U, 1U, 1U})
      {
        ao::test::mp4::appendBe32(body, value);
      }

      stsc = ao::test::mp4::makeAtom("stsc", body);
      expectedMessage = "MP4 sample-to-chunk entries are not ordered";
    }

    SECTION("A chunk mapping cannot contain zero samples")
    {
      stsc = ao::test::mp4::makeStscAtom(0);
      expectedMessage = "Invalid MP4 sample-to-chunk entry";
    }

    SECTION("Fixed-size sample tables cannot contain trailing entry bytes")
    {
      auto body = std::vector<std::uint8_t>{};

      // Version/flags, fixed size, count, and an extraneous entry.
      for (auto const value : {0U, 4U, 1U, 4U})
      {
        ao::test::mp4::appendBe32(body, value);
      }

      stsz = ao::test::mp4::makeAtom("stsz", body);
      expectedMessage = "Malformed fixed-size stsz atom";
    }

    SECTION("A timing entry cannot contain zero samples")
    {
      stts = ao::test::mp4::makeSttsAtom(0);
      expectedMessage = "Invalid MP4 time-to-sample entry";
    }

    auto const stbl = makeSampleTable(makeAlacStsd(), stsz, stsc, ao::test::mp4::makeStcoAtom(), stts);
    auto const fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", stbl));
    auto const res = Demuxer::parse(fileData, "alac");

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::FormatRejected);
    CHECK(res.error().message == expectedMessage);
  }

  TEST_CASE("MP4 Demuxer - preserves packets across chunk runs and missing payload")
  {
    auto stscBody = std::vector<std::uint8_t>{};

    for (auto const value : {0U, 2U, 1U, 2U, 1U, 2U, 1U, 1U})
    {
      ao::test::mp4::appendBe32(stscBody, value);
    }

    auto chunkBody = std::vector<std::uint8_t>{};

    for (auto const value : {0U, 2U, 8U, 14U})
    {
      ao::test::mp4::appendBe32(chunkBody, value);
    }

    auto sttsBody = std::vector<std::uint8_t>{};

    for (auto const value : {0U, 2U, 2U, 1024U, 1U, 512U})
    {
      ao::test::mp4::appendBe32(sttsBody, value);
    }

    auto stsz = ao::test::mp4::makeStszAtom(2, 3);
    auto stts = ao::test::mp4::makeAtom("stts", sttsBody);
    auto stsc = ao::test::mp4::makeAtom("stsc", stscBody);
    auto chunkOffsets = ao::test::mp4::makeAtom("stco", chunkBody);
    bool missingPayload = false;
    bool hasTiming = true;
    auto firstPacket = std::vector{std::byte{1}, std::byte{2}};
    auto secondPacket = std::vector{std::byte{3}, std::byte{4}};

    SECTION("Compact sample tables")
    {
    }

    SECTION("Extended sample tables")
    {
      stsz = ao::test::mp4::makeExtendedFromCompactAtom(stsz);
      stts = ao::test::mp4::makeExtendedFromCompactAtom(stts);
      stsc = ao::test::mp4::makeExtendedFromCompactAtom(stsc);
      chunkOffsets = ao::test::mp4::makeExtendedFromCompactAtom(chunkOffsets);
    }

    SECTION("Explicit sample sizes retain their byte-backed count")
    {
      auto body = std::vector<std::uint8_t>{};

      for (auto const value : {0U, 0U, 3U, 1U, 3U, 2U})
      {
        ao::test::mp4::appendBe32(body, value);
      }

      stsz = ao::test::mp4::makeAtom("stsz", body);
      firstPacket = {std::byte{1}};
      secondPacket = {std::byte{2}, std::byte{3}, std::byte{4}};
    }

    SECTION("Timing remains optional")
    {
      hasTiming = false;
      stts.clear();
    }

    SECTION("Missing packet bytes remain an empty payload")
    {
      missingPayload = true;
      auto co64Body = std::vector<std::uint8_t>{};
      ao::test::mp4::appendBe32(co64Body, 0);
      ao::test::mp4::appendBe32(co64Body, 2);
      ao::test::mp4::appendBe64(co64Body, 8);
      ao::test::mp4::appendBe64(co64Body, 4096);
      chunkOffsets = ao::test::mp4::makeAtom("co64", co64Body);
    }

    auto const stbl = makeSampleTable(makeAlacStsd(), stsz, stsc, chunkOffsets, stts);
    auto data = ao::test::mp4::makeAtom("mdat", {1, 2, 3, 4, 0, 0, 5, 6});
    auto const moov = ao::test::mp4::makeAtom("moov", ao::test::mp4::makeTrackAtom("soun", stbl, 48000, 2560));
    data.insert(data.end(), moov.begin(), moov.end());
    auto const fileData = toBytes(data);
    auto const res = Demuxer::parse(fileData, "alac");
    REQUIRE(res);
    REQUIRE(res->sampleCount() == 3);
    CHECK(res->sampleInfo(0).offset == 8);
    CHECK(res->sampleInfo(1).offset == 8 + firstPacket.size());
    CHECK(res->sampleInfo(2).offset == (missingPayload ? 4096U : 14U));
    CHECK(res->sampleInfo(2).size == 2);
    CHECK(res->sampleInfo(2).startTime == (hasTiming ? 2048U : 0U));
    CHECK(res->sampleInfo(2).duration == (hasTiming ? 512U : 0U));
    CHECK(res->sampleIndexAtTime(2560) == 3);

    if (!hasTiming)
    {
      CHECK(res->sampleIndexAtTime(1000) == 1); // Proportional fallback within the track duration.
    }

    CHECK(std::ranges::equal(res->samplePayload(0), firstPacket));
    CHECK(std::ranges::equal(res->samplePayload(1), secondPacket));

    if (missingPayload)
    {
      CHECK(res->samplePayload(2).empty());
    }
    else
    {
      CHECK(std::ranges::equal(res->samplePayload(2), std::array{std::byte{5}, std::byte{6}}));
    }
  }

  TEST_CASE("MP4 findAudioTrack - does not select an audio track without a sample table")
  {
    auto const fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", {}));
    auto const res = findAudioTrack(AtomView::root(fileData), "alac");

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotFound);
  }

  TEST_CASE("MP4 Demuxer - rejects malformed sample-table inputs")
  {
    SECTION("Empty data returns FormatRejected")
    {
      auto const emptyData = std::vector<std::byte>{};
      auto const res = Demuxer::parse(emptyData, "alac");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
    }

    SECTION("Small garbage data returns FormatRejected")
    {
      auto const garbage = std::array{std::byte{0x00}, std::byte{0x01}, std::byte{0x02}};
      auto const res = Demuxer::parse(garbage, "alac");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
    }

    SECTION("Short audio sample entry returns FormatRejected")
    {
      auto const shortEntry = ao::test::mp4::makeAtom("alac", {});
      auto const stsd = ao::test::mp4::makeStsdAtomFromSampleEntry(shortEntry);
      auto const stbl = ao::test::mp4::makeSampleTableAtom(stsd);
      auto const fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", stbl));
      auto const res = Demuxer::parse(fileData, "alac");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
    }

    SECTION("Multiple sample descriptions are not selected implicitly")
    {
      auto const alacConfig = ao::test::mp4::makeAtom("alac", {9, 8, 7});
      auto const alacEntry = ao::test::mp4::makeAudioSampleEntryAtom("alac", alacConfig);
      auto const mp4aEntry = ao::test::mp4::makeAudioSampleEntryAtom("mp4a", ao::test::mp4::makeAtom("esds", {}));
      auto const stsd = ao::test::mp4::makeStsdAtomFromSampleEntries({alacEntry, mp4aEntry});
      auto const stbl = ao::test::mp4::makeSampleTableAtom(stsd);
      auto const fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", stbl));
      auto const res = Demuxer::parse(fileData, "alac");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
    }

    SECTION("Unsupported sample description mappings are rejected")
    {
      auto const stsc = ao::test::mp4::makeStscAtom(1, 2);
      auto const stbl =
        makeSampleTable(makeAlacStsd(), ao::test::mp4::makeStszAtom(4), stsc, ao::test::mp4::makeStcoAtom());
      auto const fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", stbl));
      auto const res = Demuxer::parse(fileData, "alac");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK(res.error().message == "Invalid MP4 sample-to-chunk entry");
    }

    SECTION("First sample-to-chunk entry must start at the first chunk")
    {
      auto const stsc = ao::test::mp4::makeStscAtom(1, 1, 2);
      auto const stbl =
        makeSampleTable(makeAlacStsd(), ao::test::mp4::makeStszAtom(4), stsc, ao::test::mp4::makeStcoAtom());
      auto const fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", stbl));
      auto const res = Demuxer::parse(fileData, "alac");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK(res.error().message == "MP4 sample-to-chunk entry references an invalid chunk");
    }

    SECTION("A chunk offset atom extending beyond the sample table is rejected at the demuxer boundary")
    {
      auto stco = ao::test::mp4::makeStcoAtom();
      stco.pop_back();
      auto const stbl = makeSampleTable(makeAlacStsd(), ao::test::mp4::makeStszAtom(4), stco);
      auto const fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", stbl));
      auto const res = Demuxer::parse(fileData, "alac");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK(res.error().message == "mp4 atom size exceeds its container boundary");
      CHECK(std::string_view{res.error().location.file_name()}.ends_with("Atom.cpp"));
    }

    SECTION("Declared sample count must fit the stsz atom")
    {
      auto stszBody = std::vector<std::uint8_t>{};
      ao::test::mp4::appendBe32(stszBody, 0);
      ao::test::mp4::appendBe32(stszBody, 0);
      ao::test::mp4::appendBe32(stszBody, std::numeric_limits<std::uint32_t>::max());
      auto const stsz = ao::test::mp4::makeAtom("stsz", stszBody);
      auto const stbl = makeSampleTable(makeAlacStsd(), stsz, ao::test::mp4::makeStcoAtom());
      auto const fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", stbl));
      auto const res = Demuxer::parse(fileData, "alac");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK(res.error().message == "Malformed stsz entry table");
      CHECK(std::string_view{res.error().location.file_name()}.ends_with("Demuxer.cpp"));
    }

    SECTION("64-bit chunk offset arithmetic cannot wrap")
    {
      auto co64Body = std::vector<std::uint8_t>{};
      ao::test::mp4::appendBe32(co64Body, 0);
      ao::test::mp4::appendBe32(co64Body, 1);
      ao::test::mp4::appendBe64(co64Body, std::numeric_limits<std::uint64_t>::max() - 1U);
      auto const co64 = ao::test::mp4::makeAtom("co64", co64Body);
      auto const stbl = makeSampleTable(makeAlacStsd(), ao::test::mp4::makeStszAtom(4), co64);
      auto const fileData = makeFile(ao::test::mp4::makeTrackAtom("soun", stbl));
      auto const res = Demuxer::parse(fileData, "alac");
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK(res.error().message == "MP4 sample offset overflow");
    }
  }

  TEST_CASE("MP4 Demuxer - selected track ignores unrelated trailing structure")
  {
    auto const config = ao::test::mp4::makeAtom("alac", {9, 8, 7});
    auto const track = ao::test::mp4::makeCompleteAudioTrackAtom("alac", config, 48000, 96000, 7, 2048, 321);

    SECTION("Extended-size mdat after moov")
    {
      auto data = ao::test::mp4::makeAtom("moov", track);
      auto const mdat = ao::test::mp4::makeExtendedAtom("mdat", {1, 2, 3});
      data.insert(data.end(), mdat.begin(), mdat.end());
      auto const fileData = toBytes(data);
      REQUIRE(Demuxer::parse(fileData, "alac"));
    }

    SECTION("End-of-file mdat after moov")
    {
      auto data = ao::test::mp4::makeAtom("moov", track);
      auto const mdat = ao::test::mp4::makeEndOfFileAtom("mdat", {1, 2, 3});
      data.insert(data.end(), mdat.begin(), mdat.end());
      auto const fileData = toBytes(data);
      REQUIRE(Demuxer::parse(fileData, "alac"));
    }

    SECTION("Malformed sibling after selected track")
    {
      auto moovBody = track;
      auto const malformedSibling = std::array<std::uint8_t, 8>{0x00, 0x00, 0x00, 0x10, 'f', 'r', 'e', 'e'};
      moovBody.insert(moovBody.end(), malformedSibling.begin(), malformedSibling.end());
      auto const fileData = toBytes(ao::test::mp4::makeAtom("moov", moovBody));
      REQUIRE(Demuxer::parse(fileData, "alac"));
    }

    SECTION("Unrelated video track has a huge fixed-size sample count")
    {
      auto const videoStbl = makeSampleTable(ao::test::mp4::makeStsdAtom("avc1"),
                                             ao::test::mp4::makeStszAtom(1, std::numeric_limits<std::uint32_t>::max()),
                                             ao::test::mp4::makeStcoAtom());
      auto moovBody = ao::test::mp4::makeTrackAtom("vide", videoStbl);
      moovBody.insert(moovBody.end(), track.begin(), track.end());
      auto const fileData = toBytes(ao::test::mp4::makeAtom("moov", moovBody));
      auto const res = Demuxer::parse(fileData, "alac");
      REQUIRE(res);
      CHECK(res->sampleCount() == 1);
      CHECK(res->sampleInfo(0).size == 7);
    }
  }

  TEST_CASE("MP4 Demuxer - parses version 1 media timing")
  {
    auto const stbl = ao::test::mp4::makeSampleTableAtom(makeAlacStsd());
    constexpr std::uint64_t kDuration = 0x100017700ULL;
    auto const mdhd = ao::test::mp4::makeMdhdVersion1Atom(48000, kDuration);
    auto const track = ao::test::mp4::makeTrackAtomWithMdhd("soun", stbl, mdhd);
    auto const fileData = makeFile(track);
    auto const demuxerRes = Demuxer::parse(fileData, "alac");

    REQUIRE(demuxerRes);
    CHECK(demuxerRes->timescale() == 48000);
    CHECK(demuxerRes->duration() == kDuration);
  }

  TEST_CASE("MP4 Demuxer - parses extended-size media timing and sample tables")
  {
    auto const stsd = ao::test::mp4::makeExtendedFromCompactAtom(makeAlacStsd());
    auto const stsz = ao::test::mp4::makeExtendedFromCompactAtom(ao::test::mp4::makeStszAtom(7));
    auto const stsc = ao::test::mp4::makeExtendedFromCompactAtom(ao::test::mp4::makeStscAtom());
    auto const stco = ao::test::mp4::makeExtendedFromCompactAtom(ao::test::mp4::makeStcoAtom(321));
    auto const stbl = makeSampleTable(stsd, stsz, stsc, stco);
    auto const mdhd = ao::test::mp4::makeExtendedFromCompactAtom(ao::test::mp4::makeMdhdAtom(48000, 96000));
    auto const track = ao::test::mp4::makeTrackAtomWithMdhd("soun", stbl, mdhd);
    auto const fileData = makeFile(track);
    auto const demuxerRes = Demuxer::parse(fileData, "alac");

    REQUIRE(demuxerRes);
    CHECK(demuxerRes->timescale() == 48000);
    CHECK(demuxerRes->duration() == 96000);
    CHECK(demuxerRes->sampleCount() == 1);
    CHECK(demuxerRes->sampleInfo(0).offset == 321);
    CHECK(demuxerRes->sampleInfo(0).size == 7);
  }

  TEST_CASE("MP4 Demuxer - admits an exact AAC edit from its selected movie")
  {
    using namespace ao::test::mp4;
    auto const version1 = GENERATE(false, true);
    CAPTURE(version1);
    auto const edit = makeEditList(40, 441, version1);
    auto const media = makeMdhdVersion1Atom(44100, 2205);
    auto const track = makePresentationTrack(makeAtom("edts", edit), media, makeTimingTable({{2, 1024}, {1, 157}}));
    auto movie = makeMovieHeader(1000, version1);
    movie.append_range(track);
    auto otherMovie = makeMovieHeader(1);
    otherMovie.append_range(makeVideoTrackAtom());
    auto file = makeAtom("moov", otherMovie);
    file.append_range(makeAtom("moov", movie));
    file.push_back(0); // Unrelated malformed top-level tail is not traversed.
    auto const bytes = toBytes(file);
    auto const res = Demuxer::parse(bytes, "mp4a");

    REQUIRE(res);
    CHECK(res->duration() == 2205);
    auto const optPresentation = res->presentationEdit();
    REQUIRE(optPresentation);
    CHECK(optPresentation->firstTime == 441);
    CHECK(optPresentation->duration == 1764);
    CHECK(optPresentation->regularPacketDuration == 1024);
    CHECK(optPresentation->lastPacketDuration == 157);
  }

  TEST_CASE("MP4 Demuxer - preserves explicit AAC bounds at media start")
  {
    using namespace ao::test::mp4;
    auto movie = makeExtendedFromCompactAtom(makeMovieHeader(1000));
    auto const edits = makeExtendedAtom("edts", makeExtendedFromCompactAtom(makeEditList(50, 0)));
    auto mediaBody = std::vector<std::uint8_t>(12);
    appendBe32(mediaBody, 44100);
    appendBe32(mediaBody, 2205);
    appendBe32(mediaBody, 0);
    movie.append_range(
      makePresentationTrack(edits, makeAtom("mdhd", mediaBody), makeTimingTable({{2, 1024}, {1, 157}})));
    auto const bytes = makeFile(movie);
    auto const res = Demuxer::parse(bytes, "mp4a");

    REQUIRE(res);
    auto const optPresentation = res->presentationEdit();
    REQUIRE(optPresentation);
    CHECK(optPresentation->firstTime == 0);
    CHECK(optPresentation->duration == 2205);
  }

  TEST_CASE("MP4 Demuxer - withholds untrustworthy optional AAC presentation timing")
  {
    using namespace ao::test::mp4;
    auto media = makeMdhdVersion1Atom(44100, 2205);
    auto edit = makeEditList();
    auto timing = makeTimingTable({{2, 1024}, {1, 157}});
    auto movie = makeMovieHeader(1000);
    bool duplicateTable = false;

    SECTION("No owning movie timescale")
    {
      movie.clear();
    }

    SECTION("Conflicting movie timescale")
    {
      movie.append_range(makeMovieHeader(48000));
    }

    SECTION("No edit")
    {
      edit.clear();
    }

    SECTION("Multiple edit entries")
    {
      edit = makeEditList(40, 441, false, 2);
    }

    SECTION("Declared edit count exceeds the one complete entry")
    {
      // Keep the v0 box size and entry unchanged so only the count invalidates it.
      replaceBe32(edit, 12, 1, 2);
    }

    SECTION("Unsupported edit rate")
    {
      edit = makeEditList(40, 441, false, 1, 0x00010001);
    }

    SECTION("Negative media time")
    {
      edit = makeEditList(40, -1, true);
    }

    SECTION("Zero duration")
    {
      edit = makeEditList(0);
    }

    SECTION("The edit atom extends past its container")
    {
      edit.pop_back();
    }

    SECTION("A complete version 1 edit entry with a trailing payload byte")
    {
      auto const valid = makeEditList(40, 441, true);
      auto body = std::vector<std::uint8_t>{valid.begin() + 8, valid.end()};
      body.push_back(0);
      edit = makeAtom("elst", body);
    }

    SECTION("Duplicate edit list")
    {
      edit.append_range(makeEditList(50, 0));
    }

    SECTION("The edit duration does not convert to whole media ticks")
    {
      edit = makeEditList(41);
    }

    SECTION("The next exactly convertible duration would overrun the media")
    {
      // At this start, the 40-tick edit fits exactly; 50 is the next multiple of 10.
      edit = makeEditList(50);
    }

    SECTION("An exactly convertible movie duration would wrap to a small media duration")
    {
      // Conversion is (duration / 10) * 441. The first product above UINT64_MAX
      // would wrap below 441 and appear to fit the remaining 1764 media ticks.
      constexpr auto kFirstOverflowingUnits = (std::numeric_limits<std::uint64_t>::max() / 441) + 1;
      edit = makeEditList(kFirstOverflowingUnits * 10, 441, true);
    }

    SECTION("Media duration does not match stts")
    {
      media = makeMdhdVersion1Atom(44100, 2206);
    }

    SECTION("Conflicting media header")
    {
      media.append_range(makeMdhdVersion1Atom(48000, 2205));
    }

    SECTION("Multiple possible sample table owners")
    {
      duplicateTable = true;
    }

    SECTION("Missing stts")
    {
      timing.clear();
    }

    SECTION("Conflicting stts")
    {
      timing.append_range(makeTimingTable({{2, 1000}, {1, 205}}));
    }

    SECTION("Non-final timing varies")
    {
      timing = makeTimingTable({{1, 1023}, {1, 1025}, {1, 157}});
    }

    SECTION("Composition offsets are outside the contract")
    {
      addAtom(timing, "ctts", {0, 0, 0, 0, 0, 0, 0, 0});
    }

    movie.append_range(makePresentationTrack(makeAtom("edts", edit), media, timing, duplicateTable));
    auto const bytes = makeFile(movie);
    auto const res = Demuxer::parse(bytes, "mp4a");

    REQUIRE(res);
    CHECK(res->sampleCount() == 3);
    CHECK_FALSE(res->presentationEdit());
  }

  TEST_CASE("MP4 Demuxer - extracts AAC AudioSpecificConfig")
  {
    auto const testFile = audio::test::requireAudioFixture("basic_metadata.m4a");

    auto mappedFile = utility::MappedFile{};
    REQUIRE(mappedFile.map(testFile));

    auto const res = Demuxer::parse(mappedFile.bytes(), "mp4a");

    REQUIRE(res);
    CHECK_FALSE(res->magicCookie().empty());
    CHECK(res->sampleCount() > 0);
  }

  TEST_CASE("MP4 Demuxer - finds the AAC cookie in a sibling after a child list without a match")
  {
    auto const esds =
      ao::test::mp4::makeAtom("esds",
                              {
                                0,    0,    0,    0, // FullBox version and flags
                                0x03, 6,             // First ES descriptor, without a cookie
                                0,    1,    0,       // ES ID and flags
                                0x06, 1,    2,       // SL config descriptor
                                0x03, 25,            // Second ES descriptor
                                0,    2,    0,       // ES ID and flags
                                0x04, 17,            // Decoder config descriptor
                                0x40, 0x15, 0,    0,    0, 0, 0, 0, 0, 0, 0, 0, 0, // Decoder config fields
                                0x05, 2,    0x12, 0x10,                            // AudioSpecificConfig
                                0x06, 1,    2,                                     // SL config descriptor
                              });
    auto const fileData = makeFile(ao::test::mp4::makeCompleteAudioTrackAtom("mp4a", esds, 48000, 96000, 7, 2048, 321));
    auto const res = Demuxer::parse(fileData, "mp4a");

    REQUIRE(res);
    REQUIRE(res->magicCookie().size() == 2);
    CHECK(res->magicCookie()[0] == std::byte{0x12});
    CHECK(res->magicCookie()[1] == std::byte{0x10});
  }

  TEST_CASE("MP4 Demuxer - searches AAC descriptor children before deferred siblings")
  {
    auto const malformedChild = GENERATE(false, true);
    // A length of three extends past the decoder config, not into its valid sibling.
    std::uint8_t const childLength = malformedChild ? 3 : 2;
    auto const expectedCookie =
      malformedChild ? std::array{std::byte{0x11}, std::byte{0x90}} : std::array{std::byte{0x12}, std::byte{0x10}};

    auto const esds =
      ao::test::mp4::makeAtom("esds",
                              {
                                0,    0,           0,    0,                               // FullBox version and flags
                                0x03, 26,          0,    1,    0,                         // ES descriptor and fields
                                0x04, 17,                                                 // Decoder config descriptor
                                0x40, 0x15,        0,    0,    0, 0, 0, 0, 0, 0, 0, 0, 0, // Config fields
                                0x05, childLength, 0x12, 0x10,                            // Config child
                                0x05, 2,           0x11, 0x90, // Config sibling inside the ES descriptor
                                0x05, 2,           0x11, 0x10, // Outer sibling after the ES descriptor
                              });
    auto const fileData = makeFile(ao::test::mp4::makeCompleteAudioTrackAtom("mp4a", esds, 48000, 96000, 7, 2048, 321));
    auto const res = Demuxer::parse(fileData, "mp4a");

    REQUIRE(res);
    CHECK(std::ranges::equal(res->magicCookie(), expectedCookie));
  }

  TEST_CASE("MP4 Demuxer - finds the AAC cookie through nested descriptor lists")
  {
    auto descriptors = std::vector<std::uint8_t>{
      0x04, 17,                                          // Decoder config descriptor
      0x40, 0x15, 0,    0,    0, 0, 0, 0, 0, 0, 0, 0, 0, // Config fields
      0x05, 2,    0x12, 0x10,                            // AudioSpecificConfig
    };
    constexpr std::size_t kLayerCount = 12;
    constexpr auto kSibling = std::array<std::uint8_t, 3>{0x06, 1, 2}; // SL config descriptor

    // Build a small synthetic hierarchy inside out, with a sibling at each level.
    for (std::size_t layer = 0; layer < kLayerCount; ++layer)
    {
      auto const payloadSize = 3 + descriptors.size() + kSibling.size(); // ES ID, flags, and children
      REQUIRE(payloadSize < 128);                                        // Each layer fits a single length byte.
      auto es = std::vector<std::uint8_t>{0x03, static_cast<std::uint8_t>(payloadSize), 0, 1, 0};
      es.append_range(descriptors);
      es.append_range(kSibling);
      descriptors.swap(es);
    }

    auto body = std::vector<std::uint8_t>{0, 0, 0, 0}; // FullBox version and flags
    body.append_range(descriptors);
    auto const esds = ao::test::mp4::makeAtom("esds", body);
    auto const fileData = makeFile(ao::test::mp4::makeCompleteAudioTrackAtom("mp4a", esds, 48000, 96000, 7, 2048, 321));
    auto const res = Demuxer::parse(fileData, "mp4a");

    REQUIRE(res);
    CHECK(std::ranges::equal(res->magicCookie(), std::array{std::byte{0x12}, std::byte{0x10}}));
  }

  TEST_CASE("MP4 Demuxer - binds sample table to selected audio track")
  {
    auto const esdsAtom =
      ao::test::mp4::makeAtom("esds",
                              {
                                0,    0,    0,    0,        // FullBox version and flags
                                0x03, 0x80, 0x80, 0x80, 30, // ES descriptor with four-byte length
                                0,    1,    0xE0,           // ES ID and three optional fields
                                0,    2,                    // Depends on ES ID 2
                                3,    'a',  'u',  'd',      // URL
                                0,    3,                    // OCR ES ID
                                0x04, 17,                   // Decoder config descriptor
                                0x40, 0x15, 0,    0,    0,  0, 0, 0, 0, 0, 0, 0, 0, // AAC audio configuration header
                                0x05, 2,    0x12, 0x10,                             // AudioSpecificConfig
                              });
    auto const audioTrack = ao::test::mp4::makeCompleteAudioTrackAtom("mp4a", esdsAtom, 48000, 96000, 7, 2048, 321);
    auto const videoTrack = ao::test::mp4::makeVideoTrackAtom("avc1");

    auto moovBody = std::vector<std::uint8_t>{};
    moovBody.insert(moovBody.end(), videoTrack.begin(), videoTrack.end());
    moovBody.insert(moovBody.end(), audioTrack.begin(), audioTrack.end());

    auto data = std::vector<std::uint8_t>{};
    ao::test::mp4::addAtom(data, "moov", moovBody);

    auto fileData = toBytes(data);
    auto const res = Demuxer::parse(fileData, "mp4a");

    REQUIRE(res);
    CHECK(res->timescale() == 48000);
    CHECK(res->duration() == 96000);
    CHECK(res->sampleCount() == 1);
    CHECK(res->sampleInfo(0).offset == 321);
    CHECK(res->sampleInfo(0).size == 7);
    CHECK(res->sampleInfo(0).duration == 2048);
    REQUIRE(res->magicCookie().size() == 2);
    CHECK(res->magicCookie()[0] == std::byte{0x12});
    CHECK(res->magicCookie()[1] == std::byte{0x10});
  }

  TEST_CASE("MP4 Demuxer - seek lookup preserves packet-boundary semantics")
  {
    constexpr std::uint32_t kSampleCount = 8;
    constexpr std::uint32_t kSampleDelta = 1024;
    constexpr std::uint64_t kTotalDuration = static_cast<std::uint64_t>(kSampleCount) * kSampleDelta;
    auto body = std::vector<std::uint8_t>{};
    auto const stsd = makeAlacStsd();
    auto const stsz = ao::test::mp4::makeStszAtom(4, kSampleCount);
    auto const stts = ao::test::mp4::makeSttsAtom(kSampleCount, kSampleDelta);
    auto const stsc = ao::test::mp4::makeStscAtom(kSampleCount);
    auto const stco = ao::test::mp4::makeStcoAtom();
    body.insert(body.end(), stsd.begin(), stsd.end());
    body.insert(body.end(), stsz.begin(), stsz.end());
    body.insert(body.end(), stts.begin(), stts.end());
    body.insert(body.end(), stsc.begin(), stsc.end());
    body.insert(body.end(), stco.begin(), stco.end());
    auto const stbl = ao::test::mp4::makeAtom("stbl", body);
    auto const track = ao::test::mp4::makeTrackAtom("soun", stbl, 48000, kTotalDuration);
    auto fileData = makeFile(track);
    // Supply the fixed-size index budget so this fixture isolates seek timing.
    fileData.append_range(
      toBytes(ao::test::mp4::makeAtom("mdat", std::vector<std::uint8_t>(kSampleCount * sizeof(Demuxer::SampleEntry)))));
    auto const res = Demuxer::parse(fileData, "alac");

    REQUIRE(res);
    CHECK(res->sampleIndexAtTime(0) == 0);
    CHECK(res->sampleIndexAtTime(kSampleDelta - 1) == 0);
    CHECK(res->sampleIndexAtTime(kSampleDelta) == 1);
    CHECK(res->sampleIndexAtTime(kTotalDuration - 1) == kSampleCount - 1);
    CHECK(res->sampleIndexAtTime(kTotalDuration) == kSampleCount);
    CHECK(res->sampleIndexAtTime(std::numeric_limits<std::uint64_t>::max()) == kSampleCount);
  }
} // namespace ao::media::mp4::test
