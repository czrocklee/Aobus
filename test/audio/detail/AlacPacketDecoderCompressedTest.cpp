// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "test/audio/AlacBitstreamTestSupport.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    std::vector<std::int16_t> integratingCoefs(std::int16_t value)
    {
      auto coefs = std::vector<std::int16_t>(31, value);
      return coefs;
    }

    std::vector<std::uint8_t> singleChannelPacket(AlacChannelPredictor const& predictor,
                                                  std::vector<std::int32_t> const& residuals,
                                                  std::uint32_t escapeBits = 16)
    {
      auto writer = AlacBitWriter{};
      writeAlacUnaryElement(writer,
                            {
                              .predictors = {predictor},
                              .residuals = {residuals},
                              .escapeBits = escapeBits,
                            });
      writeAlacTag(writer, AlacElementTag::End);
      return writer.bytes();
    }

    // Writes one compressed single-channel element whose residual codes the
    // caller appends, then returns the packet.
    template<typename WriteCodes>
    std::vector<std::uint8_t> singleChannelPacketWithCodes(std::uint32_t pbFactor, WriteCodes writeCodes)
    {
      auto writer = AlacBitWriter{};
      writeAlacElementHeader(writer, AlacElementTag::SingleChannel, {});
      auto const predictors = std::vector<AlacChannelPredictor>{{.pbFactor = pbFactor}};
      writeAlacCompressedPrelude(writer, 0, 0, predictors);
      writeCodes(writer);
      return writer.bytes();
    }
  } // namespace

  TEST_CASE("AlacPacketDecoder - Rice codes adapt their parameter to the history")
  {
    // p = 40 * 4 / 4 and mb = 10 give k = 1, 1, 4, 4 for these four codes.
    auto const packet = singleChannelPacketWithCodes(4,
                                                     [](AlacBitWriter& writer)
                                                     {
                                                       writeRiceCode(writer, 5, 0, 0);
                                                       writeRiceEscape(writer, 200, 16);
                                                       writeRiceCode(writer, 2, 8, 4);
                                                       writeRiceCode(writer, 2, 0, 3);
                                                     });

    auto const samplesRes = decodeAlacPacket({.frameLength = 4, .pb = 40, .mb = 10, .kb = 14}, packet);

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{-3, 100, -19, 15});
  }

  TEST_CASE("AlacPacketDecoder - an escaped code above 65535 sets the history to 65535")
  {
    // The clamped history selects k = 7; the unclamped one would select k = 12.
    auto const packet = singleChannelPacketWithCodes(4,
                                                     [](AlacBitWriter& writer)
                                                     {
                                                       writeRiceEscape(writer, 70000, 24);
                                                       writeRiceCode(writer, 2, 47, 7);
                                                     });

    auto const samplesRes = decodeAlacPacket({.frameLength = 2, .bitDepth = 24, .pb = 40, .mb = 10, .kb = 14}, packet);

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{35000, 150});
  }

  TEST_CASE("AlacPacketDecoder - zero runs fill residuals and carry into the next code")
  {
    // pbFactor 0 and mb = 0 keep the history at 0, so a run follows every residual.
    auto const packet = singleChannelPacketWithCodes(0,
                                                     [](AlacBitWriter& writer)
                                                     {
                                                       writeRiceCode(writer, 6, 0, 0);
                                                       writeRiceCode(writer, 0, 3, 8);
                                                       writeRiceCode(writer, 3, 0, 0);
                                                       writeRiceCode(writer, 0, 0, 7);
                                                       writeRiceCode(writer, 0, 0, 0);
                                                       writeRiceCode(writer, 0, 4, 8);
                                                     });

    auto const samplesRes = decodeAlacPacket({.frameLength = 8, .mb = 0, .kb = 14}, packet);

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{3, 0, 0, 2, -1, 0, 0, 0});
  }

  TEST_CASE("AlacPacketDecoder - zero-run codes limit their multiplier with kb")
  {
    // With kb = 2 the run multiplier is 3, so prefix 1 and suffix 2 encode 4, not 256.
    auto const packet = singleChannelPacketWithCodes(0,
                                                     [](AlacBitWriter& writer)
                                                     {
                                                       writeRiceCode(writer, 0, 0, 0);
                                                       writeRiceCode(writer, 1, 2, 8);
                                                       writeRiceCode(writer, 2, 0, 0);
                                                       writeRiceCode(writer, 0, 3, 8);
                                                     });

    auto const samplesRes = decodeAlacPacket({.frameLength = 8, .mb = 0, .kb = 2}, packet);

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{0, 0, 0, 0, 0, -2, 0, 0});
  }

  TEST_CASE("AlacPacketDecoder - thirty-two-bit residual codes up to 2^32 - 2 decode without wrapping")
  {
    auto writer = AlacBitWriter{};
    writeAlacElementHeader(writer, AlacElementTag::SingleChannel, {});
    auto const predictors = std::vector<AlacChannelPredictor>{{}};
    writeAlacCompressedPrelude(writer, 0, 0, predictors);
    writeRiceEscape(writer, 0xFFFF'FFFD, 32);
    writeRiceEscape(writer, 0xFFFF'FFFE, 32);

    auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(32, 1, 2), writer.bytes());

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{-0x7FFF'FFFF, 0x7FFF'FFFF});
  }

  TEST_CASE("AlacPacketDecoder - a Rice suffix examined past the packet end reads as zero")
  {
    auto writer = AlacBitWriter{};
    writeAlacUnaryElement(writer, {.predictors = {{}}, .residuals = {{0}}});
    REQUIRE(writer.bitCount() % 8U == 0U);

    auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 1, 1), writer.bytes());

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{0});
  }

  TEST_CASE("AlacPacketDecoder - coefficient count 31 integrates at the residual width and ignores its coefficients")
  {
    auto const packet =
      singleChannelPacket({.coefs = integratingCoefs(std::numeric_limits<std::int16_t>::max())}, {32767, 1, -1, 3});

    auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 1, 4), packet);

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{32767, -32768, 32767, -32766});
  }

  TEST_CASE("AlacPacketDecoder - a nonzero mode integrates residuals before the coefficient rule")
  {
    SECTION("Coefficient count 0")
    {
      auto const packet = singleChannelPacket({.mode = 1}, {1, 2, 3, -10});

      auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 1, 4), packet);

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{1, 3, 6, -4});
    }

    SECTION("Coefficient count 31")
    {
      auto const packet = singleChannelPacket({.mode = 15, .coefs = integratingCoefs(0)}, {1, 2, 3, -10});

      auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 1, 4), packet);

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{1, 4, 10, 6});
    }
  }

  TEST_CASE("AlacPacketDecoder - the adaptive filter predicts from its coefficients and adapts them")
  {
    // Unadapted coefficients would predict 14 for the last sample.
    auto const packet = singleChannelPacket({.denShift = 2, .coefs = {1, 2}}, {10, 5, -3, 4, -6, 0});

    auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 1, 6), packet);

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{10, 15, 12, 17, 8, 16});
  }

  TEST_CASE("AlacPacketDecoder - coefficient adaptation stops once the remaining error changes sign")
  {
    // Adapting past either stop would yield -8 for sample 4 or -10 for sample 5.
    auto const packet = singleChannelPacket({.denShift = 1, .coefs = {0, 0}}, {-4, -4, -4, -2, 1, 0});

    auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 1, 6), packet);

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{-4, -8, -12, -6, -9, -12});
  }

  TEST_CASE("AlacPacketDecoder - coefficients adapt modulo 2^16")
  {
    // The coefficient 32767 adapts to -32768; an unwrapped 32768 would give 16385.
    auto const packet = singleChannelPacket({.denShift = 1, .coefs = {32767}}, {0, 1, 2, 0});

    auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 1, 4), packet);

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{0, 1, 16386, -16383});
  }

  TEST_CASE("AlacPacketDecoder - prediction wraps modulo 2^32")
  {
    SECTION("Integration")
    {
      auto const packet = singleChannelPacket({.coefs = integratingCoefs(0)}, {0x7FFF'FFFF, 1}, 32);

      auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(32, 1, 2), packet);

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{0x7FFF'FFFF, std::numeric_limits<std::int32_t>::min()});
    }

    SECTION("Weighted sum")
    {
      // 3 * -2^30 wraps to 2^30; the unwrapped sum would give 0x60000000.
      auto const packet = singleChannelPacket({.denShift = 1, .coefs = {3}}, {0, 0x4000'0000, 0}, 32);

      auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(32, 1, 3), packet);

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{0, 0x4000'0000, -0x2000'0000});
    }
  }

  TEST_CASE("AlacPacketDecoder - every element starts from its own coefficients")
  {
    auto writer = AlacBitWriter{};
    auto const element = AlacUnaryElement{
      .predictors = {{.denShift = 2, .coefs = {1, 2}}},
      .residuals = {{10, 5, -3, 4, -6, 0}},
    };
    writeAlacUnaryElement(writer, element);
    writeAlacUnaryElement(writer, element);

    auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 2, 6), writer.bytes());

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{10, 10, 15, 15, 12, 12, 17, 17, 8, 8, 16, 16});
  }

  TEST_CASE("AlacPacketDecoder - a channel pair unmixes with a flooring weighted shift")
  {
    auto const pair =
      [](std::uint32_t mixBits, std::int32_t mixRes, std::vector<std::int32_t> first, std::vector<std::int32_t> second)
    {
      auto writer = AlacBitWriter{};
      writeAlacUnaryElement(writer,
                            {
                              .tag = AlacElementTag::ChannelPair,
                              .mixBits = mixBits,
                              .mixRes = mixRes,
                              .predictors = {{}, {}},
                              .residuals = {std::move(first), std::move(second)},
                              .escapeBits = 17,
                            });
      return decodeAlacPacket(makeUnaryAlacConfig(16, 2, 2), writer.bytes());
    };

    SECTION("Positive weight")
    {
      auto const samplesRes = pair(2, 3, {10, -7}, {4, -5});

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{11, 7, -8, -3});
    }

    SECTION("Negative weight")
    {
      auto const samplesRes = pair(1, -2, {1, 0}, {3, 0});

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{7, 4, 0, 0});
    }

    SECTION("Zero weight keeps both channels for any shift")
    {
      auto const samplesRes = pair(255, 0, {5, -6}, {7, 8});

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{5, 7, -6, 8});
    }
  }

  TEST_CASE("AlacPacketDecoder - channel pair residuals carry one extra bit")
  {
    // Second-channel sample 1 integrates to 40000; a 16-bit width would wrap it.
    auto writer = AlacBitWriter{};
    writeAlacUnaryElement(writer,
                          {
                            .tag = AlacElementTag::ChannelPair,
                            .mixBits = 2,
                            .mixRes = 1,
                            .predictors = {{}, {.coefs = integratingCoefs(0)}},
                            .residuals = {{0, 0}, {20000, 20000}},
                            .escapeBits = 17,
                          });

    auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 2, 2), writer.bytes());

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{15000, -5000, 30000, -10000});
  }

  TEST_CASE("AlacPacketDecoder - a single-channel element ignores its mix fields")
  {
    auto writer = AlacBitWriter{};
    writeAlacUnaryElement(writer, {.mixBits = 255, .mixRes = -1, .predictors = {{}}, .residuals = {{1, 2}}});

    auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(16, 1, 2), writer.bytes());

    REQUIRE(samplesRes);
    CHECK(*samplesRes == std::vector<std::int32_t>{1, 2});
  }

  TEST_CASE("AlacPacketDecoder - shift restoration appends each slot's low bits")
  {
    SECTION("Twenty-four-bit single channel with one shift byte")
    {
      auto writer = AlacBitWriter{};
      writeAlacUnaryElement(writer,
                            {
                              .header = {.shiftBytes = 1},
                              .predictors = {{}},
                              .shiftedBits = {0xAB, 0x01},
                              .residuals = {{1, -2}},
                              .escapeBits = 16,
                            });

      auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(24, 1, 2), writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{0x1AB, -511});
    }

    SECTION("Twenty-four-bit single channel with two shift bytes")
    {
      auto writer = AlacBitWriter{};
      writeAlacUnaryElement(writer,
                            {
                              .header = {.shiftBytes = 2},
                              .predictors = {{}},
                              .shiftedBits = {0xBEEF},
                              .residuals = {{-1}},
                              .escapeBits = 8,
                            });

      auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(24, 1, 1), writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{-16657});
    }

    SECTION("Thirty-two-bit pair interleaves low bits by sample index")
    {
      auto writer = AlacBitWriter{};
      writeAlacUnaryElement(writer,
                            {
                              .tag = AlacElementTag::ChannelPair,
                              .header = {.shiftBytes = 2},
                              .predictors = {{}, {}},
                              .shiftedBits = {0x1111, 0x2222, 0x3333, 0x4444},
                              .residuals = {{1, -1}, {2, 3}},
                              .escapeBits = 17,
                            });

      auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(32, 2, 2), writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{0x0001'1111, 0x0002'2222, -0x0000'CCCD, 0x0003'4444});
    }

    SECTION("A pair unmixes before restoring its low bits")
    {
      auto writer = AlacBitWriter{};
      writeAlacUnaryElement(writer,
                            {
                              .tag = AlacElementTag::ChannelPair,
                              .header = {.shiftBytes = 1},
                              .mixBits = 1,
                              .mixRes = 1,
                              .predictors = {{}, {}},
                              .shiftedBits = {0x10, 0x20},
                              .residuals = {{5}, {3}},
                              .escapeBits = 17,
                            });

      auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(24, 2, 1), writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>{0x710, 0x420});
    }
  }

  TEST_CASE("AlacPacketDecoder - compressed elements accept every shift the bit depth allows")
  {
    struct AcceptedShift final
    {
      std::uint8_t bitDepth;
      bool isPair;
      std::uint32_t shiftBytes;
      std::int32_t sample;
    };
    // A residual of 1 restores to 1 << shift; a 20-bit sample fills the top of 24 bits.
    auto const accepted = std::vector<AcceptedShift>{
      {16, false, 0, 1},
      {16, true, 0, 1},
      {20, false, 0, 16},
      {20, true, 0, 16},
      {24, false, 0, 1},
      {24, false, 1, 0x100},
      {24, false, 2, 0x1'0000},
      {24, true, 0, 1},
      {24, true, 1, 0x100},
      {24, true, 2, 0x1'0000},
      {32, false, 0, 1},
      {32, false, 1, 0x100},
      {32, false, 2, 0x1'0000},
      {32, true, 1, 0x100},
      {32, true, 2, 0x1'0000},
    };

    for (auto const& shift : accepted)
    {
      CAPTURE(shift.bitDepth, shift.isPair, shift.shiftBytes);
      auto const channelCount = shift.isPair ? std::uint8_t{2} : std::uint8_t{1};
      auto writer = AlacBitWriter{};
      auto element = AlacUnaryElement{
        .tag = shift.isPair ? AlacElementTag::ChannelPair : AlacElementTag::SingleChannel,
        .header = {.shiftBytes = shift.shiftBytes},
        .predictors = std::vector<AlacChannelPredictor>(channelCount),
        .shiftedBits = std::vector<std::uint32_t>(channelCount, 0),
        .residuals = std::vector<std::vector<std::int32_t>>(channelCount, {1}),
      };

      if (shift.shiftBytes == 0U)
      {
        element.shiftedBits.clear();
      }

      writeAlacUnaryElement(writer, element);

      auto const samplesRes = decodeAlacPacket(makeUnaryAlacConfig(shift.bitDepth, channelCount, 1), writer.bytes());

      REQUIRE(samplesRes);
      CHECK(*samplesRes == std::vector<std::int32_t>(channelCount, shift.sample));
    }
  }
} // namespace ao::audio::test
