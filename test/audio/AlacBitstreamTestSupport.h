// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "lib/audio/detail/AlacPacketDecoder.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

namespace ao::audio::test
{
  // Hand-built ALAC bitstreams for tests, written from
  // doc/reference/media/alac-bitstream.md independently of the production decoder.
  class AlacBitWriter final
  {
  public:
    // Appends the low bitCount (0-32) bits of value, most significant first.
    AlacBitWriter& write(std::uint32_t value, std::uint32_t bitCount);

    std::vector<std::uint8_t> const& bytes() const noexcept;
    std::size_t bitCount() const noexcept;

  private:
    std::vector<std::uint8_t> _bytes;
    std::size_t _bitCount = 0;
  };

  enum class AlacElementTag : std::uint8_t
  {
    SingleChannel = 0,
    ChannelPair = 1,
    Coupling = 2,
    LowFrequency = 3,
    DataStream = 4,
    ProgramConfig = 5,
    Fill = 6,
    End = 7,
  };

  struct AlacElementHeader final
  {
    std::uint32_t instanceTag = 0;
    std::uint32_t reserved = 0;
    std::uint32_t shiftBytes = 0;
    bool isUncompressed = false;
    std::optional<std::uint32_t> optSampleCount{};
  };

  struct AlacChannelPredictor final
  {
    std::uint32_t mode = 0;
    std::uint32_t denShift = 0;
    std::uint32_t pbFactor = 0;
    // coefCount is the size; 31 coefficients write coefCount 31.
    std::vector<std::int16_t> coefs{};
  };

  // Every field of the 24-byte ALACSpecificConfig.
  struct AlacTestConfig final
  {
    std::uint32_t frameLength = 4;
    std::uint8_t compatibleVersion = 0;
    std::uint8_t bitDepth = 16;
    std::uint8_t pb = 40;
    std::uint8_t mb = 10;
    std::uint8_t kb = 14;
    std::uint8_t channelCount = 1;
    std::uint16_t maxRun = 255;
    std::uint32_t maxFrameBytes = 0;
    std::uint32_t avgBitRate = 0;
    std::uint32_t sampleRate = 44100;
  };

  std::array<std::byte, detail::kAlacSpecificConfigBytes> makeAlacSpecificConfig(AlacTestConfig const& config);

  void writeAlacTag(AlacBitWriter& writer, AlacElementTag tag);
  void writeAlacElementHeader(AlacBitWriter& writer, AlacElementTag tag, AlacElementHeader const& header);
  // Writes mixBits, mixRes, and one predictor per channel.
  void writeAlacCompressedPrelude(AlacBitWriter& writer,
                                  std::uint32_t mixBits,
                                  std::int32_t mixRes,
                                  std::span<AlacChannelPredictor const> predictors);

  // A Rice code below the escape: prefix (0-8) one bits, a zero, then the
  // low suffixBits bits of suffix.
  void writeRiceCode(AlacBitWriter& writer, std::uint32_t prefix, std::uint32_t suffix, std::uint32_t suffixBits);
  // Nine one bits followed by escapeBits bits of code.
  void writeRiceEscape(AlacBitWriter& writer, std::uint32_t code, std::uint32_t escapeBits);

  // kb = 1 fixes the Rice parameter at 1, and mb >= 128 with pbFactor 0 keeps
  // the history above the zero-run threshold.
  AlacTestConfig makeUnaryAlacConfig(std::uint8_t bitDepth, std::uint8_t channelCount, std::uint32_t frameLength);

  // A compressed element for makeUnaryAlacConfig: predictors need pbFactor 0.
  struct AlacUnaryElement final
  {
    AlacElementTag tag = AlacElementTag::SingleChannel;
    AlacElementHeader header{};
    std::uint32_t mixBits = 0;
    std::int32_t mixRes = 0;
    std::vector<AlacChannelPredictor> predictors{};
    // Stream order, 8 * shiftBytes bits each.
    std::vector<std::uint32_t> shiftedBits{};
    std::vector<std::vector<std::int32_t>> residuals{};
    std::uint32_t escapeBits = 16;
  };

  void writeAlacUnaryElement(AlacBitWriter& writer, AlacUnaryElement const& element);

  // Decodes one packet into its native little-endian containers.
  std::expected<std::vector<std::byte>, detail::AlacPacketFault> decodeAlacPacketBytes(
    AlacTestConfig const& config,
    std::span<std::uint8_t const> packet);
  // Decodes one packet and reads every interleaved sample back from its
  // signed container, so a 20-bit sample reads as 16 times its value.
  std::expected<std::vector<std::int32_t>, detail::AlacPacketFault> decodeAlacPacket(
    AlacTestConfig const& config,
    std::span<std::uint8_t const> packet);
} // namespace ao::audio::test
