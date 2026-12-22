// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/AacDecoderSession.h"

#include "audio/test/DecoderTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "media/testing/mp4/TestAtoms.h"
#include "testing/TestFixtureSupport.h"
#include <ao/AudioCodec.h>
#include <ao/audio/SampleEncoding.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>

namespace ao::audio::test
{
  namespace
  {
    void checkSeekToPublishedEnd(AacDecoderSession& decoder)
    {
      auto const duration = decoder.streamInfo().duration;

      for (auto const offset : {duration, duration + std::chrono::milliseconds{1}})
      {
        REQUIRE(decoder.seek(std::chrono::milliseconds{500}));
        auto const interior = ao::test::requireValue(decoder.readNextBlock());
        REQUIRE(interior.frames > 0);
        REQUIRE_FALSE(interior.endOfStream);
        REQUIRE(decoder.seek(offset));
        auto const eofRes = decoder.readNextBlock();
        REQUIRE(eofRes);
        CHECK(eofRes->endOfStream);
        CHECK(eofRes->frames == 0);
        CHECK(eofRes->bytes.empty());
      }
    }
  } // namespace

  TEST_CASE("AacDecoderSession - decodes happy path")
  {
    auto const testFile = requireAudioFixture("basic_metadata.m4a");

    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(testFile, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;

    auto const info = decoder.streamInfo();
    CHECK(info.codec == AudioCodec::Aac);
    CHECK(info.duration >= std::chrono::milliseconds{950});
    CHECK(info.sourceFormat.precisionBits == 16);
    CHECK(info.isLossy);

    auto const blockRes = decoder.readNextBlock();
    REQUIRE(blockRes);
    CHECK_FALSE(blockRes->bytes.empty());
    CHECK(blockRes->frames > 0);
    CHECK(blockRes->firstFrameIndex == 0);
  }

  TEST_CASE("AacDecoderSession - seeks near the end return only the remaining presented frames")
  {
    auto const testFile = requireAudioFixture("basic_metadata.m4a");

    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(testFile, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;

    auto const info = decoder.streamInfo();
    // The one-second edit presents 44100 frames at 44.1 kHz. The seek
    // resolves to presented frame floor(999 * 44.1), not a raw AAC frame.
    REQUIRE(info.duration == std::chrono::seconds{1});
    REQUIRE(info.sourceFormat.sampleRate == 44100);
    REQUIRE(decoder.seek(std::chrono::milliseconds{999}));
    auto const blockRes = decoder.readNextBlock();

    REQUIRE(blockRes);
    CHECK(blockRes->firstFrameIndex == 44055);
    CHECK(blockRes->frames == 45);
    CHECK(blockRes->bytes.size() == std::size_t{45} * 2 * sizeof(std::int16_t));
    CHECK(blockRes->endOfStream);

    checkSeekToPublishedEnd(decoder);
  }

  TEST_CASE("AacDecoderSession - a short final stts entry without an edit does not trim native PCM")
  {
    auto bytes = readFileBytes(requireAudioFixture("basic_metadata.m4a"));
    ao::test::mp4::disableAacEdit(bytes);
    auto const rawFile = ao::test::TempFile{bytes, ".m4a"};
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(rawFile.path, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;

    // The last of 45 AAC-LC packets declares just 68 media ticks but decodes
    // to the usual 1024 frames. The published duration is floored to ms.
    auto const info = decoder.streamInfo();
    REQUIRE(info.duration == std::chrono::milliseconds{1023});
    REQUIRE(info.sourceFormat.sampleRate == 44100);

    SECTION("Sequential output retains all frames in the final packet")
    {
      CHECK(readUntilStableEndOfStream(decoder, 256) == 46080);
    }

    SECTION("A seek before the published duration retains the remaining raw frames")
    {
      REQUIRE(decoder.seek(std::chrono::milliseconds{1022}));
      auto const blockRes = decoder.readNextBlock();
      REQUIRE(blockRes);
      CHECK(blockRes->firstFrameIndex == 45070);
      CHECK(blockRes->frames == 1010);
      CHECK(blockRes->bytes.size() == std::size_t{1010} * 2 * sizeof(std::int16_t));
      CHECK(blockRes->endOfStream);
      checkSeekToPublishedEnd(decoder);
    }
  }

  TEST_CASE("AacDecoderSession - reports error paths")
  {
    SECTION("Non-existent file")
    {
      CHECK(!AacDecoderSession::open("/path/to/nowhere/nonexistent.m4a", SampleEncoding::Signed16Le));
    }

    SECTION("Invalid file content")
    {
      auto const tempFile = ao::test::TempFile{".m4a"};
      {
        auto ofs = std::ofstream{tempFile.path, std::ios::binary};
        ofs << "NOT AN AAC FILE! Random garbage data...";
      }

      CHECK(!AacDecoderSession::open(tempFile.path, SampleEncoding::Signed16Le));
    }
  }

  TEST_CASE("AacDecoderSession - reports end of stream after the one-second edited extent")
  {
    auto const testFile = requireAudioFixture("basic_metadata.m4a");

    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(testFile, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;

    CHECK(decoder.streamInfo().duration == std::chrono::seconds{1});
    CHECK(readUntilStableEndOfStream(decoder, 256) == 44100);
  }
} // namespace ao::audio::test
