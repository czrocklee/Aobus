// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/AlacDecoderSession.h"
#include "audio/DecoderFactory.h"
#include "audio/test/AlacBitstreamTestSupport.h"
#include "audio/test/AlacFrameTestSupport.h"
#include "audio/test/DecoderTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/audio/DecoderSession.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/utility/ByteView.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    std::vector<std::uint8_t> uncompressedPairPacket(AlacElementHeader const& header, std::uint32_t frames)
    {
      auto writer = AlacBitWriter{};
      auto pairHeader = header;
      pairHeader.isUncompressed = true;
      writeAlacElementHeader(writer, AlacElementTag::ChannelPair, pairHeader);

      for (std::uint32_t frame = 0; frame < frames; ++frame)
      {
        writer.write(0x0100U + frame, 16);
        writer.write(0x0200U + frame, 16);
      }

      writeAlacTag(writer, AlacElementTag::End);
      return writer.bytes();
    }
  } // namespace

  TEST_CASE("AlacDecoderSession - a compressed 16-bit stream decodes to its lossless WAV source")
  {
    // generate_test_files.sh renders both files from the same 44.1 kHz s16
    // source without resampling.
    auto alacPtr = ao::test::requireValue(AlacDecoderSession::open(requireAudioFixture("alac16.m4a"), std::nullopt));
    auto wavPtr = ao::test::requireValue(openDecoderSession(requireAudioFixture("basic_metadata.wav"), std::nullopt));
    REQUIRE(alacPtr->streamInfo().outputFormat.encoding == SampleEncoding::Signed16Le);
    REQUIRE(wavPtr->streamInfo().outputFormat.encoding == SampleEncoding::Signed16Le);

    auto const alacPcm = readAllPcm(*alacPtr);
    auto const wavPcm = readAllPcm(*wavPtr);

    REQUIRE_FALSE(alacPcm.empty());
    CHECK(alacPcm.size() == wavPcm.size());
    CHECK(std::ranges::equal(alacPcm, wavPcm));
  }

  TEST_CASE("AlacDecoderSession - a partial packet publishes only its decoded frames")
  {
    auto const bytes = buildAlacUncompressedFileBytes({.packet = uncompressedPairPacket({.optSampleCount = 3}, 3)});
    auto const temp = ao::test::TempFile{bytes, ".m4a"};
    auto decoderPtr = ao::test::requireValue(AlacDecoderSession::open(temp.path, SampleEncoding::Signed16Le));

    auto const blockRes = decoderPtr->readNextBlock();

    REQUIRE(blockRes);
    CHECK(blockRes->frames == 3);
    CHECK(blockRes->endOfStream);
    auto const expected =
      std::vector<std::uint8_t>{0x00, 0x01, 0x00, 0x02, 0x01, 0x01, 0x01, 0x02, 0x02, 0x01, 0x02, 0x02};
    CHECK(std::ranges::equal(blockRes->bytes, utility::bytes::view(std::span<std::uint8_t const>{expected})));
  }
} // namespace ao::audio::test
