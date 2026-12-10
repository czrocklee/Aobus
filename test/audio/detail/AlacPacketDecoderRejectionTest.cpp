// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lib/audio/detail/AlacPacketDecoder.h"
#include "test/audio/AlacBitstreamTestSupport.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    using enum detail::AlacPacketFault;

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

    std::vector<std::uint8_t> unaryPacket(AlacUnaryElement const& element)
    {
      auto writer = AlacBitWriter{};
      writeAlacUnaryElement(writer, element);
      writeAlacTag(writer, AlacElementTag::End);
      return writer.bytes();
    }

    AlacUnaryElement unaryPair(AlacElementHeader const& header, std::vector<std::uint32_t> shiftedBits = {})
    {
      return AlacUnaryElement{
        .tag = AlacElementTag::ChannelPair,
        .header = header,
        .predictors = {{}, {}},
        .shiftedBits = std::move(shiftedBits),
        .residuals = {{1}, {1}},
      };
    }

    void checkFault(AlacTestConfig const& config,
                    std::vector<std::uint8_t> const& packet,
                    detail::AlacPacketFault expected)
    {
      auto const samplesRes = decodeAlacPacket(config, packet);
      REQUIRE_FALSE(samplesRes);
      CHECK(samplesRes.error() == expected);
    }

    // p = 446 (pb 255, pbFactor 7). After these escaped codes the history is
    // 0x40000017, whose wrapped (h << 2) is 92.
    std::vector<std::uint8_t> wrappedHistoryPacket()
    {
      auto writer = AlacBitWriter{};
      writeAlacElementHeader(writer, AlacElementTag::SingleChannel, {});
      auto const predictors = std::vector<AlacChannelPredictor>{{.pbFactor = 7}};
      writeAlacCompressedPrelude(writer, 0, 0, predictors);

      for (std::uint32_t index = 0; index < 36; ++index)
      {
        writeRiceEscape(writer, 65535, 16);
      }

      writeRiceEscape(writer, 21485, 16);
      writeRiceEscape(writer, 53979, 16);
      return writer.bytes();
    }
  } // namespace

  TEST_CASE("AlacPacketDecoder - rejects a consumed bit past the packet end")
  {
    auto const config = AlacTestConfig{.frameLength = 4};

    SECTION("Empty packet")
    {
      checkFault(config, {}, ReadPastEnd);
    }

    SECTION("Uncompressed samples")
    {
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1, 2}, 16);
      checkFault(config, writer.bytes(), ReadPastEnd);
    }

    SECTION("Compressed residuals")
    {
      auto packet = unaryPacket({.predictors = {{}}, .residuals = {{0x1234, 0x1234, 0x1234, 0x1234}}});
      packet.resize(packet.size() - 3);
      checkFault(makeUnaryAlacConfig(16, 1, 4), packet, ReadPastEnd);
    }

    SECTION("Data stream bytes")
    {
      auto writer = AlacBitWriter{};
      writeAlacTag(writer, AlacElementTag::DataStream);
      writer.write(0, 4).write(0, 1).write(4, 8).write(0xFFFF, 16);
      checkFault(config, writer.bytes(), ReadPastEnd);
    }

    SECTION("Fill bytes")
    {
      auto writer = AlacBitWriter{};
      writeAlacTag(writer, AlacElementTag::Fill);
      writer.write(3, 4).write(0xFF, 8);
      checkFault(config, writer.bytes(), ReadPastEnd);
    }

    SECTION("A zero-filled tail that would break another rule")
    {
      // The reserved field already runs past the end before the kb = 0 check.
      checkFault({.frameLength = 4, .kb = 0}, {0x00}, ReadPastEnd);
    }
  }

  TEST_CASE("AlacPacketDecoder - rejects a partial-frame count of zero or above the frame length")
  {
    for (auto const sampleCount : {0U, 5U, 0xFFFF'FFFFU})
    {
      CAPTURE(sampleCount);
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1}, 16, {.optSampleCount = sampleCount});
      checkFault({.frameLength = 4}, writer.bytes(), SampleCountOutOfRange);
    }
  }

  TEST_CASE("AlacPacketDecoder - rejects channel elements that decode different counts")
  {
    auto const config = AlacTestConfig{.frameLength = 4, .channelCount = 2};
    auto writer = AlacBitWriter{};

    SECTION("A count after a full-length element")
    {
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1, 2, 3, 4}, 16);
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1, 2}, 16, {.optSampleCount = 2});
    }

    SECTION("A different count after a partial element")
    {
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1, 2}, 16, {.optSampleCount = 2});
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1, 2, 3}, 16, {.optSampleCount = 3});
    }

    checkFault(config, writer.bytes(), SampleCountMismatch);
  }

  TEST_CASE("AlacPacketDecoder - rejects END before every slot is filled")
  {
    auto writer = AlacBitWriter{};

    SECTION("No channel element")
    {
      writeAlacTag(writer, AlacElementTag::End);
    }

    SECTION("One of two slots")
    {
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1}, 16);
      writeAlacTag(writer, AlacElementTag::End);
    }

    checkFault({.frameLength = 1, .channelCount = 2}, writer.bytes(), EndBeforeLastSlot);
  }

  TEST_CASE("AlacPacketDecoder - rejects a channel pair beyond the configured channels")
  {
    SECTION("Mono")
    {
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::ChannelPair, {1, 2}, 16);
      checkFault({.frameLength = 1, .channelCount = 1}, writer.bytes(), ChannelOverflow);
    }

    SECTION("Second pair of three channels")
    {
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::ChannelPair, {1, 2}, 16);
      writeUncompressedElement(writer, AlacElementTag::ChannelPair, {3, 4}, 16);
      checkFault({.frameLength = 1, .channelCount = 3}, writer.bytes(), ChannelOverflow);
    }
  }

  TEST_CASE("AlacPacketDecoder - rejects shifted bits at sixteen and twenty bits")
  {
    for (std::uint8_t const bitDepth : {std::uint8_t{16}, std::uint8_t{20}})
    {
      CAPTURE(bitDepth);
      auto const single =
        unaryPacket({.header = {.shiftBytes = 1}, .predictors = {{}}, .shiftedBits = {0}, .residuals = {{1}}});
      checkFault(makeUnaryAlacConfig(bitDepth, 1, 1), single, UnsupportedShift);
      checkFault(
        makeUnaryAlacConfig(bitDepth, 2, 1), unaryPacket(unaryPair({.shiftBytes = 2}, {0, 0})), UnsupportedShift);
    }
  }

  TEST_CASE("AlacPacketDecoder - rejects shifted bits in uncompressed elements")
  {
    SECTION("Single channel")
    {
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1}, 24, {.shiftBytes = 1});
      checkFault({.frameLength = 1, .bitDepth = 24}, writer.bytes(), UnsupportedShift);
    }

    SECTION("Channel pair")
    {
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::ChannelPair, {1, 2}, 32, {.shiftBytes = 2});
      checkFault({.frameLength = 1, .bitDepth = 32, .channelCount = 2}, writer.bytes(), UnsupportedShift);
    }
  }

  TEST_CASE("AlacPacketDecoder - rejects a thirty-two-bit compressed pair without shifted bits")
  {
    checkFault(makeUnaryAlacConfig(32, 2, 1), unaryPacket(unaryPair({})), UnsupportedShift);
  }

  TEST_CASE("AlacPacketDecoder - rejects a weighted pair mix shift above 31")
  {
    auto element = unaryPair({});
    element.mixRes = 1;

    SECTION("Shift 31 is accepted")
    {
      element.mixBits = 31;

      auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 2, 1), unaryPacket(element));

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{2, 1});
    }

    SECTION("Shift 32 is rejected")
    {
      element.mixBits = 32;
      checkFault(makeUnaryAlacConfig(16, 2, 1), unaryPacket(element), MixShiftOutOfRange);
    }

    SECTION("Shift 255 with a negative weight is rejected")
    {
      element.mixBits = 255;
      element.mixRes = -1;
      checkFault(makeUnaryAlacConfig(16, 2, 1), unaryPacket(element), MixShiftOutOfRange);
    }
  }

  TEST_CASE("AlacPacketDecoder - rejects an adaptive predictor with a zero denominator shift")
  {
    for (std::size_t const coefCount : {std::size_t{1}, std::size_t{30}})
    {
      CAPTURE(coefCount);
      auto const predictor = AlacChannelPredictor{.coefs = std::vector<std::int16_t>(coefCount, 1)};
      auto const packet = unaryPacket({.predictors = {predictor}, .residuals = {{1, 2}}});
      checkFault(makeUnaryAlacConfig(16, 1, 2), packet, ZeroDenShift);
    }
  }

  TEST_CASE("AlacPacketDecoder - rejects a zero run whose history is 128 or more")
  {
    auto const packet = wrappedHistoryPacket();

    SECTION("The test runs while residuals remain")
    {
      checkFault({.frameLength = 40, .pb = 255, .mb = 10, .kb = 14}, packet, ZeroRunHistoryOutOfRange);
    }

    SECTION("The test is skipped after the last residual")
    {
      auto const samplesRes = decodeAlacPacket({.frameLength = 38, .pb = 255, .mb = 10, .kb = 14}, packet);

      REQUIRE(samplesRes);
      auto expected = std::vector<std::int32_t>(36, -32768);
      expected.push_back(-10743);
      expected.push_back(-26990);
      CHECK(*samplesRes == expected);
    }
  }

  TEST_CASE("AlacPacketDecoder - rejects a zero run past the packet sample count")
  {
    // The final run of 4 would start at index 5 of 8 residuals.
    auto writer = AlacBitWriter{};
    writeAlacElementHeader(writer, AlacElementTag::SingleChannel, {});
    auto const predictors = std::vector<AlacChannelPredictor>{{}};
    writeAlacCompressedPrelude(writer, 0, 0, predictors);
    writeRiceCode(writer, 6, 0, 0);
    writeRiceCode(writer, 0, 3, 8);
    writeRiceCode(writer, 3, 0, 0);
    writeRiceCode(writer, 0, 0, 7);
    writeRiceCode(writer, 0, 0, 0);
    writeRiceCode(writer, 0, 5, 8);

    checkFault({.frameLength = 8, .mb = 0, .kb = 14}, writer.bytes(), ZeroRunOverflow);
  }

  TEST_CASE("AlacPacketDecoder - rejects a residual code plus zero-run carry of 2^32 - 1 or more")
  {
    SECTION("Without a carry")
    {
      auto writer = AlacBitWriter{};
      writeAlacElementHeader(writer, AlacElementTag::SingleChannel, {});
      auto const predictors = std::vector<AlacChannelPredictor>{{}};
      writeAlacCompressedPrelude(writer, 0, 0, predictors);
      writeRiceEscape(writer, 0xFFFF'FFFF, 32);
      checkFault(makeUnaryAlacConfig(32, 1, 1), writer.bytes(), ResidualOutOfRange);
    }

    SECTION("After a zero run")
    {
      // mb = 0 and pbFactor 0 keep the history at 0, so residual 0 starts an
      // empty zero run that carries 1 into the next code.
      auto const afterZeroRun = [](std::uint32_t code)
      {
        auto writer = AlacBitWriter{};
        writeAlacElementHeader(writer, AlacElementTag::SingleChannel, {});
        auto const predictors = std::vector<AlacChannelPredictor>{{}};
        writeAlacCompressedPrelude(writer, 0, 0, predictors);
        writeRiceCode(writer, 0, 0, 0);
        writeRiceCode(writer, 0, 0, 7);
        writeRiceEscape(writer, code, 32);
        return writer.bytes();
      };
      auto const config = AlacTestConfig{.frameLength = 2, .bitDepth = 32, .mb = 0, .kb = 14};

      checkFault(config, afterZeroRun(0xFFFF'FFFE), ResidualOutOfRange);
      checkFault(config, afterZeroRun(0xFFFF'FFFF), ResidualOutOfRange);

      auto const samplesRes = decodeAlacPacket(config, afterZeroRun(0xFFFF'FFFD));
      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{0, 0x7FFF'FFFF});
    }
  }

  TEST_CASE("AlacPacketDecoder - rejects compressed elements unless kb is 1 to 16")
  {
    auto const compressed = unaryPacket({.predictors = {{}}, .residuals = {{1}}});

    SECTION("kb outside 1-16 rejects a compressed element")
    {
      for (std::uint8_t const kb : {std::uint8_t{0}, std::uint8_t{17}, std::uint8_t{255}})
      {
        CAPTURE(kb);
        checkFault({.frameLength = 1, .mb = 200, .kb = kb}, compressed, RiceLimitOutOfRange);
      }
    }

    SECTION("kb 16 decodes a compressed element")
    {
      auto const samplesRes = decodeAlacPacket({.frameLength = 1, .mb = 200, .kb = 16}, compressed);

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{1});
    }

    SECTION("kb 0 decodes an uncompressed element")
    {
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {7}, 16);

      auto const samplesRes = decodeAlacPacket({.frameLength = 1, .pb = 0, .mb = 0, .kb = 0}, writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{7});
    }
  }

  TEST_CASE("AlacPacketDecoder - rejects reserved bits, reserved shift bytes, and coupling or program elements")
  {
    auto const config = AlacTestConfig{.frameLength = 1};

    SECTION("Reserved bits")
    {
      auto writer = AlacBitWriter{};
      writeUncompressedElement(writer, AlacElementTag::SingleChannel, {1}, 16, {.reserved = 0x800});
      checkFault(config, writer.bytes(), ReservedBitsSet);
    }

    SECTION("Shift bytes 3")
    {
      auto writer = AlacBitWriter{};
      writeAlacElementHeader(writer, AlacElementTag::SingleChannel, {.shiftBytes = 3});
      writer.write(0, 32);
      checkFault(config, writer.bytes(), ReservedShiftBytes);
    }

    SECTION("Coupling and program elements")
    {
      for (auto const tag : {AlacElementTag::Coupling, AlacElementTag::ProgramConfig})
      {
        CAPTURE(static_cast<int>(tag));
        auto writer = AlacBitWriter{};
        writeAlacTag(writer, tag);
        writer.write(0, 32);
        checkFault(config, writer.bytes(), UnsupportedElement);
      }
    }
  }
} // namespace ao::audio::test
