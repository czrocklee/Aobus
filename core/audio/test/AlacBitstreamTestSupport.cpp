// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/test/AlacBitstreamTestSupport.h"

#include "audio/detail/AlacPacketDecoder.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    void putBigEndian(std::span<std::byte> destination, std::uint32_t value)
    {
      for (auto index = destination.size(); index-- > 0;)
      {
        destination[index] = static_cast<std::byte>(value & 0xFFU);
        value >>= 8U;
      }
    }

    // The unsigned code of a residual: 2e for e >= 0, otherwise -2e - 1.
    std::uint32_t alacResidualCode(std::int32_t residual)
    {
      auto const magnitude = static_cast<std::uint32_t>(residual);
      return residual >= 0 ? 2U * magnitude : (2U * (0U - magnitude)) - 1U;
    }

    // Writes a residual for a channel whose Rice parameter is 1, which kb = 1
    // guarantees: unary below 9, otherwise the escape.
    void writeUnaryResidual(AlacBitWriter& writer, std::int32_t residual, std::uint32_t escapeBits)
    {
      if (auto const code = alacResidualCode(residual); code < 9U)
      {
        writeRiceCode(writer, code, 0, 0);
      }
      else
      {
        writeRiceEscape(writer, code, escapeBits);
      }
    }
  } // namespace

  AlacBitWriter& AlacBitWriter::write(std::uint32_t value, std::uint32_t bitCount)
  {
    REQUIRE(bitCount <= 32U);

    for (auto bit = bitCount; bit > 0; --bit)
    {
      if ((_bitCount % 8U) == 0U)
      {
        _bytes.push_back(0);
      }

      auto const shift = 7U - (_bitCount % 8U);
      _bytes.back() |= static_cast<std::uint8_t>(((value >> (bit - 1U)) & 1U) << shift);
      ++_bitCount;
    }

    return *this;
  }

  std::vector<std::uint8_t> const& AlacBitWriter::bytes() const noexcept
  {
    return _bytes;
  }

  std::size_t AlacBitWriter::bitCount() const noexcept
  {
    return _bitCount;
  }

  std::array<std::byte, detail::kAlacSpecificConfigBytes> makeAlacSpecificConfig(AlacTestConfig const& config)
  {
    auto bytes = std::array<std::byte, detail::kAlacSpecificConfigBytes>{};
    auto const view = std::span{bytes};
    putBigEndian(view.subspan(0, 4), config.frameLength);
    view[4] = std::byte{config.compatibleVersion};
    view[5] = std::byte{config.bitDepth};
    view[6] = std::byte{config.pb};
    view[7] = std::byte{config.mb};
    view[8] = std::byte{config.kb};
    view[9] = std::byte{config.channelCount};
    putBigEndian(view.subspan(10, 2), config.maxRun);
    putBigEndian(view.subspan(12, 4), config.maxFrameBytes);
    putBigEndian(view.subspan(16, 4), config.avgBitRate);
    putBigEndian(view.subspan(20, 4), config.sampleRate);
    return bytes;
  }

  void writeAlacTag(AlacBitWriter& writer, AlacElementTag tag)
  {
    writer.write(static_cast<std::uint32_t>(tag), 3);
  }

  void writeAlacElementHeader(AlacBitWriter& writer, AlacElementTag tag, AlacElementHeader const& header)
  {
    writeAlacTag(writer, tag);
    writer.write(header.instanceTag, 4);
    writer.write(header.reserved, 12);
    writer.write(header.optSampleCount ? 1U : 0U, 1);
    writer.write(header.shiftBytes, 2);
    writer.write(header.isUncompressed ? 1U : 0U, 1);

    if (header.optSampleCount)
    {
      writer.write(*header.optSampleCount, 32);
    }
  }

  void writeAlacCompressedPrelude(AlacBitWriter& writer,
                                  std::uint32_t mixBits,
                                  std::int32_t mixRes,
                                  std::span<AlacChannelPredictor const> predictors)
  {
    writer.write(mixBits, 8);
    writer.write(static_cast<std::uint32_t>(mixRes), 8);

    for (auto const& predictor : predictors)
    {
      REQUIRE(predictor.coefs.size() <= 31U);
      writer.write(predictor.mode, 4);
      writer.write(predictor.denShift, 4);
      writer.write(predictor.pbFactor, 3);
      writer.write(static_cast<std::uint32_t>(predictor.coefs.size()), 5);

      for (auto const coef : predictor.coefs)
      {
        writer.write(static_cast<std::uint16_t>(coef), 16);
      }
    }
  }

  void writeRiceCode(AlacBitWriter& writer, std::uint32_t prefix, std::uint32_t suffix, std::uint32_t suffixBits)
  {
    REQUIRE(prefix < 9U);
    writer.write((1U << prefix) - 1U, prefix);
    writer.write(0, 1);
    writer.write(suffix, suffixBits);
  }

  void writeRiceEscape(AlacBitWriter& writer, std::uint32_t code, std::uint32_t escapeBits)
  {
    writer.write(0x1FF, 9);
    writer.write(code, escapeBits);
  }

  AlacTestConfig makeUnaryAlacConfig(std::uint8_t bitDepth, std::uint8_t channelCount, std::uint32_t frameLength)
  {
    return AlacTestConfig{
      .frameLength = frameLength,
      .bitDepth = bitDepth,
      .mb = 200,
      .kb = 1,
      .channelCount = channelCount,
    };
  }

  void writeAlacUnaryElement(AlacBitWriter& writer, AlacUnaryElement const& element)
  {
    writeAlacElementHeader(writer, element.tag, element.header);
    writeAlacCompressedPrelude(writer, element.mixBits, element.mixRes, element.predictors);

    for (auto const low : element.shiftedBits)
    {
      writer.write(low, 8U * element.header.shiftBytes);
    }

    for (auto const& channel : element.residuals)
    {
      for (auto const residual : channel)
      {
        writeUnaryResidual(writer, residual, element.escapeBits);
      }
    }
  }

  std::expected<std::vector<std::byte>, detail::AlacPacketFault> decodeAlacPacketBytes(
    AlacTestConfig const& config,
    std::span<std::uint8_t const> packet)
  {
    auto const specificConfig = makeAlacSpecificConfig(config);
    auto decoderRes = detail::AlacPacketDecoder::create(specificConfig);
    REQUIRE(decoderRes);

    auto pcm = std::vector<std::byte>(decoderRes->maxPacketPcmBytes());
    auto const framesRes = decoderRes->decode(std::as_bytes(packet), pcm);

    if (!framesRes)
    {
      return std::unexpected{framesRes.error()};
    }

    pcm.resize(static_cast<std::size_t>(*framesRes) * config.channelCount * decoderRes->sampleBytes());
    return pcm;
  }

  std::expected<std::vector<std::int32_t>, detail::AlacPacketFault> decodeAlacPacket(
    AlacTestConfig const& config,
    std::span<std::uint8_t const> packet)
  {
    auto const bytesRes = decodeAlacPacketBytes(config, packet);

    if (!bytesRes)
    {
      return std::unexpected{bytesRes.error()};
    }

    auto const containerBytes = (config.bitDepth + 7U) / 8U;
    REQUIRE(bytesRes->size() % containerBytes == 0U);
    auto samples = std::vector<std::int32_t>{};

    for (std::size_t offset = 0; offset < bytesRes->size(); offset += containerBytes)
    {
      std::uint32_t container = 0;

      for (std::size_t byteIndex = 0; byteIndex < containerBytes; ++byteIndex)
      {
        container |= std::to_integer<std::uint32_t>((*bytesRes)[offset + byteIndex]) << (8U * byteIndex);
      }

      auto const unusedBits = 32U - (8U * containerBytes);
      samples.push_back(static_cast<std::int32_t>(container << unusedBits) >> unusedBits);
    }

    return samples;
  }
} // namespace ao::audio::test
