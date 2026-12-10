// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lib/audio/detail/AlacPacketDecoder.h"

#include "test/audio/AlacBitstreamTestSupport.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    std::vector<std::byte> bytesOf(std::vector<std::uint8_t> const& values)
    {
      auto bytes = std::vector<std::byte>{};

      for (auto const value : values)
      {
        bytes.push_back(std::byte{value});
      }

      return bytes;
    }

    void writeUncompressedElement(AlacBitWriter& writer,
                                  AlacElementTag tag,
                                  std::vector<std::uint32_t> const& samples,
                                  std::uint32_t bitDepth,
                                  AlacElementHeader header = {})
    {
      header.isUncompressed = true;
      writeAlacElementHeader(writer, tag, header);

      for (auto const sample : samples)
      {
        writer.write(sample, bitDepth);
      }
    }
  } // namespace

  TEST_CASE("AlacPacketDecoder - configuration accepts every field at its range limits")
  {
    auto const limits = std::vector<AlacTestConfig>{
      {.frameLength = 1, .bitDepth = 16, .pb = 0, .mb = 0, .kb = 0, .channelCount = 1, .sampleRate = 1},
      {
        .frameLength = 16384,
        .bitDepth = 20,
        .pb = 255,
        .mb = 255,
        .kb = 255,
        .channelCount = 8,
        .maxRun = 0xFFFF,
        .maxFrameBytes = 0xFFFF'FFFF,
        .avgBitRate = 0xFFFF'FFFF,
        .sampleRate = 384000,
      },
      {.frameLength = 4096, .bitDepth = 24, .channelCount = 2, .sampleRate = 96000},
      {
        .frameLength = 0x0102,
        .bitDepth = 32,
        .pb = 40,
        .mb = 10,
        .kb = 14,
        .channelCount = 6,
        .sampleRate = 0x0001'0203,
      },
    };

    for (auto const& config : limits)
    {
      CAPTURE(config.frameLength, config.bitDepth, config.channelCount, config.sampleRate);
      auto const decoderRes = detail::AlacPacketDecoder::create(makeAlacSpecificConfig(config));
      REQUIRE(decoderRes);
      auto const& parsed = decoderRes->config();
      CHECK(parsed.frameLength == config.frameLength);
      CHECK(parsed.sampleRate == config.sampleRate);
      CHECK(parsed.bitDepth == config.bitDepth);
      CHECK(parsed.pb == config.pb);
      CHECK(parsed.mb == config.mb);
      CHECK(parsed.kb == config.kb);
      CHECK(parsed.channelCount == config.channelCount);
    }
  }

  TEST_CASE("AlacPacketDecoder - configuration rejects each field outside its accepted range")
  {
    using enum detail::AlacConfigFault;

    struct Rejection final
    {
      AlacTestConfig config;
      detail::AlacConfigFault fault;
    };
    auto const rejections = std::vector<Rejection>{
      {{.frameLength = 0}, FrameLengthOutOfRange},
      {{.frameLength = 16385}, FrameLengthOutOfRange},
      {{.compatibleVersion = 1}, UnsupportedCompatibleVersion},
      {{.compatibleVersion = 255}, UnsupportedCompatibleVersion},
      {{.bitDepth = 0}, UnsupportedBitDepth},
      {{.bitDepth = 8}, UnsupportedBitDepth},
      {{.bitDepth = 15}, UnsupportedBitDepth},
      {{.bitDepth = 17}, UnsupportedBitDepth},
      {{.bitDepth = 21}, UnsupportedBitDepth},
      {{.bitDepth = 31}, UnsupportedBitDepth},
      {{.bitDepth = 33}, UnsupportedBitDepth},
      {{.channelCount = 0}, ChannelCountOutOfRange},
      {{.channelCount = 9}, ChannelCountOutOfRange},
      {{.sampleRate = 0}, SampleRateOutOfRange},
      {{.sampleRate = 384001}, SampleRateOutOfRange},
    };

    for (auto const& rejection : rejections)
    {
      CAPTURE(rejection.config.frameLength,
              rejection.config.compatibleVersion,
              rejection.config.bitDepth,
              rejection.config.channelCount,
              rejection.config.sampleRate);
      auto const decoderRes = detail::AlacPacketDecoder::create(makeAlacSpecificConfig(rejection.config));
      REQUIRE_FALSE(decoderRes);
      CHECK(decoderRes.error() == rejection.fault);
    }
  }

  TEST_CASE("AlacPacketDecoder - output capacity covers one full frame length per channel")
  {
    struct Capacity final
    {
      std::uint8_t bitDepth;
      std::size_t sampleBytes;
    };

    for (auto const [bitDepth, sampleBytes] : std::vector<Capacity>{{16, 2}, {20, 3}, {24, 3}, {32, 4}})
    {
      CAPTURE(bitDepth);
      auto const decoderRes = detail::AlacPacketDecoder::create(
        makeAlacSpecificConfig({.frameLength = 4096, .bitDepth = bitDepth, .channelCount = 6}));
      REQUIRE(decoderRes);
      CHECK(decoderRes->sampleBytes() == sampleBytes);
      CHECK(decoderRes->maxPacketPcmBytes() == sampleBytes * 4096U * 6U);
    }
  }

  TEST_CASE("AlacPacketDecoder - uncompressed single-channel samples are signed big-endian fields")
  {
    auto writer = AlacBitWriter{};
    writeUncompressedElement(writer, AlacElementTag::SingleChannel, {0x1234, 0xFFFF, 0x8000}, 16);
    writeAlacTag(writer, AlacElementTag::End);

    auto const bytesRes = decodeAlacPacketBytes({.frameLength = 3}, writer.bytes());

    REQUIRE(bytesRes);
    CHECK(*bytesRes == bytesOf({0x34, 0x12, 0xFF, 0xFF, 0x00, 0x80}));
  }

  TEST_CASE("AlacPacketDecoder - uncompressed pair samples interleave by sample index")
  {
    auto writer = AlacBitWriter{};
    writeUncompressedElement(writer, AlacElementTag::ChannelPair, {1, 2, 0xFFFD, 0xFFFC}, 16);
    writeAlacTag(writer, AlacElementTag::End);

    auto const samplesRes = decodeAlacPacket({.frameLength = 2, .channelCount = 2}, writer.bytes());

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{1, 2, -3, -4});
  }

  TEST_CASE("AlacPacketDecoder - native containers scale each bit depth to their full width")
  {
    struct Placement final
    {
      std::uint8_t bitDepth;
      std::vector<std::uint32_t> samples;
      std::vector<std::uint8_t> bytes;
    };
    auto const placements = std::vector<Placement>{
      {16, {0x8001, 0x7FFF}, {0x01, 0x80, 0xFF, 0x7F}},
      {20, {0x80001, 0x7FFFF}, {0x10, 0x00, 0x80, 0xF0, 0xFF, 0x7F}},
      {24, {0x123456, 0xFEDCBA}, {0x56, 0x34, 0x12, 0xBA, 0xDC, 0xFE}},
      {32, {0x8000'0001, 0x1234'5678}, {0x01, 0x00, 0x00, 0x80, 0x78, 0x56, 0x34, 0x12}},
    };

    for (auto const& placement : placements)
    {
      CAPTURE(placement.bitDepth);
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, placement.samples, placement.bitDepth);

      auto const bytesRes = decodeAlacPacketBytes({.frameLength = 2, .bitDepth = placement.bitDepth}, writer.bytes());

      REQUIRE(bytesRes);
      CHECK(*bytesRes == bytesOf(placement.bytes));
    }
  }

  TEST_CASE("AlacPacketDecoder - channel elements fill slots in arrival order")
  {
    auto writer = AlacBitWriter{};
    writeUncompressedElement(writer, AlacElementTag::SingleChannel, {10}, 16, {.instanceTag = 15});
    writeUncompressedElement(writer, AlacElementTag::ChannelPair, {20, 30}, 16, {.instanceTag = 9});
    writeUncompressedElement(writer, AlacElementTag::LowFrequency, {40}, 16, {.instanceTag = 1});
    writeAlacTag(writer, AlacElementTag::End);

    auto const samplesRes = decodeAlacPacket({.frameLength = 1, .channelCount = 4}, writer.bytes());

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{10, 20, 30, 40});
  }

  TEST_CASE("AlacPacketDecoder - decoding completes at the last slot and ignores later bits")
  {
    auto writer = AlacBitWriter{};
    writeUncompressedElement(writer, AlacElementTag::SingleChannel, {0x0102}, 16);

    SECTION("Packet ends after the last element")
    {
      auto const samplesRes = decodeAlacPacket({.frameLength = 1}, writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{0x0102});
    }

    SECTION("Unparsable bits follow the last element")
    {
      writeAlacTag(writer, AlacElementTag::ProgramConfig);
      writer.write(0xFFFF'FFFF, 32);

      auto const samplesRes = decodeAlacPacket({.frameLength = 1}, writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{0x0102});
    }
  }

  TEST_CASE("AlacPacketDecoder - data stream and fill elements are skipped")
  {
    auto writer = AlacBitWriter{};
    auto const writeDataBytes = [&writer](std::uint32_t count)
    {
      for (std::uint32_t index = 0; index < count; ++index)
      {
        writer.write(0xFF, 8);
      }
    };

    SECTION("Single-byte counts")
    {
      writeAlacTag(writer, AlacElementTag::DataStream);
      writer.write(5, 4).write(0, 1).write(2, 8);
      writeDataBytes(2);
      writeAlacTag(writer, AlacElementTag::Fill);
      writer.write(3, 4);
      writeDataBytes(3);
    }

    SECTION("Extended counts")
    {
      writeAlacTag(writer, AlacElementTag::DataStream);
      writer.write(0, 4).write(0, 1).write(255, 8).write(1, 8);
      writeDataBytes(256);
      writeAlacTag(writer, AlacElementTag::Fill);
      writer.write(15, 4).write(3, 8);
      writeDataBytes(17);
      writeAlacTag(writer, AlacElementTag::Fill);
      writer.write(15, 4).write(0, 8);
      writeDataBytes(14);
    }

    SECTION("Byte alignment measured from the packet start")
    {
      writeAlacTag(writer, AlacElementTag::Fill);
      writer.write(0, 4);
      writeAlacTag(writer, AlacElementTag::DataStream);
      writer.write(0, 4).write(1, 1).write(1, 8);
      REQUIRE(writer.bitCount() == 23U);
      writer.write(0, 1);
      writeDataBytes(1);
    }

    writeUncompressedElement(writer, AlacElementTag::SingleChannel, {0x1357}, 16);

    auto const samplesRes = decodeAlacPacket({.frameLength = 1}, writer.bytes());

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{0x1357});
  }

  TEST_CASE("AlacPacketDecoder - a partial-frame count applies to its element and every later element")
  {
    auto const config = AlacTestConfig{.frameLength = 4, .channelCount = 2};

    SECTION("A later element without a count keeps the shortened count")
    {
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1, 2}, 16, {.optSampleCount = 2});
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {3, 4}, 16);
      writeAlacTag(writer, AlacElementTag::End);

      auto const samplesRes = decodeAlacPacket(config, writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{1, 3, 2, 4});
    }

    SECTION("A later element may repeat the same count")
    {
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1}, 16, {.optSampleCount = 1});
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {2}, 16, {.optSampleCount = 1});

      auto const samplesRes = decodeAlacPacket(config, writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{1, 2});
    }

    SECTION("A count may equal the frame length")
    {
      auto writer = AlacBitWriter{};
      writeUncompressedElement(
        writer, AlacElementTag::ChannelPair, {1, 2, 3, 4, 5, 6, 7, 8}, 16, {.optSampleCount = 4});

      auto const samplesRes = decodeAlacPacket(config, writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{1, 2, 3, 4, 5, 6, 7, 8});
    }
  }

  TEST_CASE("AlacPacketDecoder - a decoder decodes each packet independently")
  {
    auto const config = AlacTestConfig{.frameLength = 2};
    auto full = AlacBitWriter{};
    writeUncompressedElement(full, AlacElementTag::SingleChannel, {7, 8}, 16);
    auto partial = AlacBitWriter{};
    writeUncompressedElement(partial, AlacElementTag::SingleChannel, {9}, 16, {.optSampleCount = 1});
    auto decoderRes = detail::AlacPacketDecoder::create(makeAlacSpecificConfig(config));
    REQUIRE(decoderRes);
    auto pcm = std::vector<std::byte>(decoderRes->maxPacketPcmBytes());

    auto const partialRes = decoderRes->decode(std::as_bytes(std::span<std::uint8_t const>{partial.bytes()}), pcm);
    auto const fullRes = decoderRes->decode(std::as_bytes(std::span<std::uint8_t const>{full.bytes()}), pcm);

    REQUIRE(partialRes);
    CHECK(*partialRes == 1U);
    REQUIRE(fullRes);
    CHECK(*fullRes == 2U);
    CHECK(pcm == bytesOf({7, 0, 8, 0}));
  }
} // namespace ao::audio::test
