// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/detail/AlacPacketDecoder.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <vector>

namespace ao::audio::detail
{
  namespace
  {
    constexpr std::size_t kBitsPerByte = 8;
    constexpr std::uint32_t kMaxFrameLength = 16384;
    constexpr std::uint32_t kMaxSampleRate = 384000;
    constexpr std::uint8_t kMaxChannelCount = 8;
    constexpr auto kSupportedBitDepths = std::array<std::uint8_t, 4>{16, 20, 24, 32};

    constexpr std::size_t kCompatibleVersionOffset = 4;
    constexpr std::size_t kBitDepthOffset = 5;
    constexpr std::size_t kPbOffset = 6;
    constexpr std::size_t kMbOffset = 7;
    constexpr std::size_t kKbOffset = 8;
    constexpr std::size_t kChannelCountOffset = 9;
    constexpr std::size_t kSampleRateOffset = 20;

    constexpr std::uint32_t kTagBits = 3;
    constexpr std::uint32_t kInstanceTagBits = 4;
    constexpr std::uint32_t kReservedBits = 12;
    constexpr std::uint32_t kShiftBytesBits = 2;
    constexpr std::uint32_t kReservedShiftBytes = 3;
    constexpr std::uint32_t kSampleCountBits = 32;
    constexpr std::uint32_t kMixBits = 8;
    constexpr std::uint32_t kMaxMixShift = 31;
    constexpr std::uint32_t kModeBits = 4;
    constexpr std::uint32_t kDenShiftBits = 4;
    constexpr std::uint32_t kPbFactorBits = 3;
    constexpr std::uint32_t kCoefCountBits = 5;
    constexpr std::uint32_t kCoefBits = 16;
    constexpr std::uint32_t kIntegratingCoefCount = 31;
    constexpr std::size_t kMaxFilterOrder = 30;
    constexpr std::uint32_t kDataStreamCountBits = 8;
    constexpr std::uint32_t kDataStreamExtendedCount = 255;
    constexpr std::uint32_t kFillCountBits = 4;
    constexpr std::uint32_t kFillExtendedCount = 15;
    constexpr std::uint32_t kCountExtensionBits = 8;

    constexpr std::uint32_t kMaxRicePrefix = 9;
    constexpr std::uint32_t kMinRiceLimit = 1;
    constexpr std::uint32_t kMaxRiceLimit = 16;
    constexpr std::uint32_t kHistoryShift = 9;
    constexpr std::uint32_t kMaxHistory = 65535;
    constexpr std::uint32_t kZeroRunThreshold = 512;
    constexpr std::uint32_t kMaxZeroRunHistory = 128;
    constexpr std::uint32_t kZeroRunEscapeBits = 16;
    constexpr std::uint32_t kMaxCarriedZeroRun = 65535;
    constexpr std::uint32_t kMaxResidualValue = 0xFFFF'FFFE;

    enum class ElementTag : std::uint8_t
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

    std::uint32_t readBigEndian32(std::span<std::byte const, kAlacSpecificConfigBytes> bytes,
                                  std::size_t offset) noexcept
    {
      std::uint32_t value = 0;

      for (auto const byte : bytes.subspan(offset, sizeof(value)))
      {
        value = (value << 8U) | std::to_integer<std::uint32_t>(byte);
      }

      return value;
    }

    // Reads most-significant bit first. The position may pass the packet end:
    // isPastEnd() then reports a consumed bit outside the packet, and every
    // bit at or after the end reads as zero.
    class BitReader final
    {
    public:
      explicit BitReader(std::span<std::byte const> bytes) noexcept
        : _bytes{bytes}
      {
      }

      bool isPastEnd() const noexcept { return _position > _bytes.size() * 8U; }

      // Examines count (1-32) bits without consuming them.
      std::uint32_t peek(std::uint32_t count) const noexcept
      {
        auto const byteIndex = _position / 8U;
        auto const bitIndex = static_cast<std::uint32_t>(_position % 8U);
        std::uint64_t window = 0;

        if (byteIndex + sizeof(window) <= _bytes.size())
        {
          std::memcpy(&window, _bytes.subspan(byteIndex, sizeof(window)).data(), sizeof(window));

          if constexpr (std::endian::native == std::endian::little)
          {
            window = std::byteswap(window);
          }
        }
        else
        {
          for (std::size_t offset = 0; offset < sizeof(window); ++offset)
          {
            window <<= 8U;

            if (byteIndex + offset < _bytes.size())
            {
              window |= std::to_integer<std::uint64_t>(_bytes[byteIndex + offset]);
            }
          }
        }

        return static_cast<std::uint32_t>((window << bitIndex) >> (64U - count));
      }

      std::uint32_t read(std::uint32_t count) noexcept
      {
        auto const value = peek(count);
        _position += count;
        return value;
      }

      void skip(std::size_t count) noexcept { _position += count; }

      void alignToByte() noexcept { _position = (_position + kBitsPerByte - 1U) / kBitsPerByte * kBitsPerByte; }

    private:
      std::span<std::byte const> _bytes;
      std::size_t _position = 0;
    };

    std::int32_t signExtend(std::uint32_t value, std::uint32_t width) noexcept
    {
      auto const unusedBits = 32U - width;
      return static_cast<std::int32_t>(value << unusedBits) >> unusedBits;
    }

    std::uint32_t wrap(std::int32_t value) noexcept
    {
      return static_cast<std::uint32_t>(value);
    }

    std::int32_t signOf(std::int32_t value) noexcept
    {
      return static_cast<std::int32_t>(value > 0) - static_cast<std::int32_t>(value < 0);
    }

    std::uint32_t lowBitMask(std::uint32_t bitCount) noexcept
    {
      return (std::uint32_t{1} << bitCount) - 1U;
    }

    std::uint32_t readRiceValue(BitReader& reader,
                                std::uint32_t suffixBits,
                                std::uint32_t multiplier,
                                std::uint32_t escapeBits) noexcept
    {
      auto const bits = reader.peek(32);
      auto const prefix = std::min(static_cast<std::uint32_t>(std::countl_one(bits)), kMaxRicePrefix);

      if (prefix == kMaxRicePrefix)
      {
        reader.skip(kMaxRicePrefix);
        return reader.read(escapeBits);
      }

      auto const suffix = (bits << (prefix + 1U)) >> (32U - suffixBits);

      if (suffix >= 2U)
      {
        reader.skip(prefix + 1U + suffixBits);
        return (prefix * multiplier) + suffix - 1U;
      }

      reader.skip(prefix + suffixBits);
      return prefix * multiplier;
    }

    struct RiceSetup final
    {
      std::uint32_t historyMultiplier = 0;
      std::uint32_t initialHistory = 0;
      std::uint32_t limit = 0;
      std::uint32_t escapeBits = 0;
    };

    std::expected<void, AlacPacketFault> decodeResiduals(BitReader& reader,
                                                         RiceSetup const& setup,
                                                         std::span<std::int32_t> residuals) noexcept
    {
      auto const count = residuals.size();
      std::uint32_t history = setup.initialHistory;
      std::uint32_t runCarry = 0;
      std::size_t index = 0;

      while (index < count)
      {
        auto const historyBits = static_cast<std::uint32_t>(std::bit_width((history >> kHistoryShift) + 3U)) - 1U;
        auto const suffixBits = std::min(historyBits, setup.limit);
        auto const code = readRiceValue(reader, suffixBits, lowBitMask(suffixBits), setup.escapeBits);

        if (code > kMaxResidualValue - runCarry)
        {
          return std::unexpected{AlacPacketFault::ResidualOutOfRange};
        }

        auto const value = code + runCarry;
        auto const magnitude = (value + 1U) >> 1U;
        residuals[index] = static_cast<std::int32_t>((value & 1U) != 0U ? 0U - magnitude : magnitude);
        ++index;
        history = (setup.historyMultiplier * value) + history - ((setup.historyMultiplier * history) >> kHistoryShift);

        if (code > kMaxHistory)
        {
          history = kMaxHistory;
        }

        runCarry = 0;

        if ((history << 2U) < kZeroRunThreshold && index < count)
        {
          if (history >= kMaxZeroRunHistory)
          {
            return std::unexpected{AlacPacketFault::ZeroRunHistoryOutOfRange};
          }

          auto const runBits = static_cast<std::uint32_t>(std::countl_zero(history)) - 24U + ((history + 16U) >> 6U);
          auto const run =
            readRiceValue(reader, runBits, lowBitMask(runBits) & lowBitMask(setup.limit), kZeroRunEscapeBits);

          if (run > count - index)
          {
            return std::unexpected{AlacPacketFault::ZeroRunOverflow};
          }

          std::ranges::fill(residuals.subspan(index, run), 0);
          index += run;
          runCarry = run < kMaxCarriedZeroRun ? 1U : 0U;
          history = 0;
        }
      }

      return {};
    }

    struct PredictorSetup final
    {
      std::uint32_t mode = 0;
      std::uint32_t denShift = 0;
      std::uint32_t pbFactor = 0;
      std::uint32_t coefCount = 0;
      std::array<std::int16_t, kIntegratingCoefCount> coefs{};
    };

    // Integrates values in place: v[j] = sx(v[j] + v[j - 1], width).
    void integrate(std::span<std::int32_t> values, std::uint32_t width) noexcept
    {
      for (std::size_t index = 1; index < values.size(); ++index)
      {
        values[index] = signExtend(wrap(values[index]) + wrap(values[index - 1U]), width);
      }
    }

    void adaptCoefficients(std::span<std::int16_t> coefs,
                           std::span<std::int32_t const> differences,
                           std::int32_t residual,
                           std::uint32_t denShift) noexcept
    {
      auto const order = coefs.size();

      if (auto remaining = residual; residual > 0)
      {
        for (auto index = order; index-- > 0;)
        {
          auto const direction = signOf(differences[index]);
          coefs[index] = static_cast<std::int16_t>(coefs[index] - direction);
          auto const step = static_cast<std::int32_t>(wrap(direction) * wrap(differences[index])) >> denShift;
          remaining =
            static_cast<std::int32_t>(wrap(remaining) - (static_cast<std::uint32_t>(order - index) * wrap(step)));

          if (remaining <= 0)
          {
            break;
          }
        }
      }
      else if (residual < 0)
      {
        for (auto index = order; index-- > 0;)
        {
          auto const direction = signOf(differences[index]);
          coefs[index] = static_cast<std::int16_t>(coefs[index] + direction);
          auto const step = static_cast<std::int32_t>(wrap(-direction) * wrap(differences[index])) >> denShift;
          remaining =
            static_cast<std::int32_t>(wrap(remaining) - (static_cast<std::uint32_t>(order - index) * wrap(step)));

          if (remaining >= 0)
          {
            break;
          }
        }
      }
    }

    void applyAdaptiveFilter(std::span<std::int32_t> values,
                             std::span<std::int16_t> coefs,
                             std::uint32_t denShift,
                             std::uint32_t width) noexcept
    {
      auto const order = coefs.size();
      auto const rounding = std::uint32_t{1} << (denShift - 1U);
      auto differences = std::array<std::int32_t, kMaxFilterOrder>{};
      auto const activeDifferences = std::span<std::int32_t>{differences}.first(order);

      for (auto index = order + 1U; index < values.size(); ++index)
      {
        auto const residual = values[index];
        auto const base = values[index - order - 1U];
        std::uint32_t weightedSum = 0;

        for (std::size_t tap = 0; tap < order; ++tap)
        {
          activeDifferences[tap] = static_cast<std::int32_t>(wrap(base) - wrap(values[index - 1U - tap]));
          weightedSum += wrap(coefs[tap]) * wrap(activeDifferences[tap]);
        }

        auto const correction = static_cast<std::int32_t>(rounding - weightedSum) >> denShift;
        values[index] = signExtend(wrap(residual) + wrap(base) + wrap(correction), width);
        adaptCoefficients(coefs, activeDifferences, residual, denShift);
      }
    }

    void predict(std::span<std::int32_t> values, PredictorSetup& predictor, std::uint32_t width) noexcept
    {
      if (predictor.mode != 0U)
      {
        integrate(values, width);
      }

      if (predictor.coefCount == 0U)
      {
        return;
      }

      if (predictor.coefCount == kIntegratingCoefCount)
      {
        integrate(values, width);
        return;
      }

      auto const order = static_cast<std::size_t>(predictor.coefCount);
      integrate(values.first(std::min(order + 1U, values.size())), width);
      applyAdaptiveFilter(values, std::span<std::int16_t>{predictor.coefs}.first(order), predictor.denShift, width);
    }

    void unmix(std::span<std::int32_t> first,
               std::span<std::int32_t> second,
               std::uint32_t mixShift,
               std::int32_t mixWeight) noexcept
    {
      for (std::size_t index = 0; index < first.size(); ++index)
      {
        auto const firstValue = wrap(first[index]);
        auto const secondValue = wrap(second[index]);
        auto const weighted = static_cast<std::int32_t>(wrap(mixWeight) * secondValue) >> mixShift;
        auto const left = firstValue + secondValue - wrap(weighted);
        first[index] = static_cast<std::int32_t>(left);
        second[index] = static_cast<std::int32_t>(left - secondValue);
      }
    }

    class PcmWriter final
    {
    public:
      PcmWriter(std::span<std::byte> pcm, AlacConfig const& config, std::size_t sampleBytes) noexcept
        : _pcm{pcm}
        , _frameBytes{config.channelCount * sampleBytes}
        , _sampleBytes{sampleBytes}
        , _scaleShift{static_cast<std::uint32_t>((sampleBytes * 8U) - config.bitDepth)}
        , _bitDepth{config.bitDepth}
      {
      }

      // Stores the low bitDepth bits of value as a signed sample.
      void write(std::size_t frame, std::uint32_t slot, std::uint32_t value) noexcept
      {
        auto const scaled = wrap(signExtend(value, _bitDepth)) << _scaleShift;
        auto const destination = _pcm.subspan((frame * _frameBytes) + (slot * _sampleBytes), _sampleBytes);

        for (std::size_t byteIndex = 0; byteIndex < destination.size(); ++byteIndex)
        {
          destination[byteIndex] = static_cast<std::byte>(scaled >> (byteIndex * 8U));
        }
      }

    private:
      std::span<std::byte> _pcm;
      std::size_t _frameBytes;
      std::size_t _sampleBytes;
      std::uint32_t _scaleShift;
      std::uint32_t _bitDepth;
    };

    struct ChannelElement final
    {
      std::uint32_t firstSlot = 0;
      std::uint32_t slotCount = 0;
      std::uint32_t shift = 0;
      bool isCompressed = false;
    };

    bool isAcceptedShift(std::uint32_t shiftBytes, ChannelElement const& element, std::uint32_t bitDepth) noexcept
    {
      if (shiftBytes == 0U)
      {
        return !element.isCompressed || element.slotCount != 2U || bitDepth != 32U;
      }

      return element.isCompressed && (bitDepth == 24U || bitDepth == 32U);
    }

    void skipDataStreamElement(BitReader& reader) noexcept
    {
      reader.skip(kInstanceTagBits);
      bool const isByteAligned = reader.read(1) != 0U;
      auto count = reader.read(kDataStreamCountBits);

      if (count == kDataStreamExtendedCount)
      {
        count += reader.read(kCountExtensionBits);
      }

      if (isByteAligned)
      {
        reader.alignToByte();
      }

      reader.skip(static_cast<std::size_t>(count) * 8U);
    }

    void skipFillElement(BitReader& reader) noexcept
    {
      auto count = reader.read(kFillCountBits);

      if (count == kFillExtendedCount)
      {
        count += reader.read(kCountExtensionBits) - 1U;
      }

      reader.skip(static_cast<std::size_t>(count) * 8U);
    }

    // State of one decode() call: the bit position, the packet sample count,
    // and the next output slot.
    class PacketDecoding final
    {
    public:
      PacketDecoding(AlacConfig const& config,
                     std::span<std::byte const> packet,
                     PcmWriter const& writer,
                     std::span<std::int32_t> firstSlotValues,
                     std::span<std::int32_t> secondSlotValues) noexcept
        : _config{config}
        , _reader{packet}
        , _writer{writer}
        , _firstSlotValues{firstSlotValues}
        , _secondSlotValues{secondSlotValues}
        , _frameCount{config.frameLength}
      {
      }

      std::expected<std::uint32_t, AlacPacketFault> decode() noexcept
      {
        while (_nextSlot < _config.channelCount)
        {
          if (auto const elementRes = decodeElement(); !elementRes)
          {
            return std::unexpected{faultAtPosition(elementRes.error())};
          }

          if (_reader.isPastEnd())
          {
            return std::unexpected{AlacPacketFault::ReadPastEnd};
          }
        }

        return _frameCount;
      }

    private:
      // A fault found after the reader passed the packet end is reported as
      // that earlier overrun.
      AlacPacketFault faultAtPosition(AlacPacketFault fault) const noexcept
      {
        return _reader.isPastEnd() ? AlacPacketFault::ReadPastEnd : fault;
      }

      std::expected<void, AlacPacketFault> decodeElement() noexcept
      {
        switch (static_cast<ElementTag>(_reader.read(kTagBits)))
        {
          case ElementTag::SingleChannel:
          case ElementTag::LowFrequency: return decodeChannelElement(1);
          case ElementTag::ChannelPair: return decodeChannelElement(2);
          case ElementTag::DataStream: skipDataStreamElement(_reader); return {};
          case ElementTag::Fill: skipFillElement(_reader); return {};
          case ElementTag::Coupling:
          case ElementTag::ProgramConfig: return std::unexpected{AlacPacketFault::UnsupportedElement};
          case ElementTag::End: return std::unexpected{AlacPacketFault::EndBeforeLastSlot};
        }

        return {};
      }

      std::expected<void, AlacPacketFault> decodeChannelElement(std::uint32_t slotCount) noexcept
      {
        if (_nextSlot + slotCount > _config.channelCount)
        {
          return std::unexpected{AlacPacketFault::ChannelOverflow};
        }

        auto const elementRes = readChannelElementHeader(slotCount);

        if (!elementRes)
        {
          return std::unexpected{elementRes.error()};
        }

        if (elementRes->isCompressed)
        {
          if (auto const compressedRes = decodeCompressedElement(*elementRes); !compressedRes)
          {
            return compressedRes;
          }
        }
        else
        {
          decodeUncompressedElement(*elementRes);
        }

        _nextSlot += slotCount;
        return {};
      }

      std::expected<ChannelElement, AlacPacketFault> readChannelElementHeader(std::uint32_t slotCount) noexcept
      {
        _reader.skip(kInstanceTagBits);

        if (_reader.read(kReservedBits) != 0U)
        {
          return std::unexpected{AlacPacketFault::ReservedBitsSet};
        }

        bool const isPartialFrame = _reader.read(1) != 0U;
        auto const shiftBytes = _reader.read(kShiftBytesBits);
        auto const element = ChannelElement{
          .firstSlot = _nextSlot,
          .slotCount = slotCount,
          .shift = shiftBytes * 8U,
          .isCompressed = _reader.read(1) == 0U,
        };

        if (shiftBytes == kReservedShiftBytes)
        {
          return std::unexpected{AlacPacketFault::ReservedShiftBytes};
        }

        if (!isAcceptedShift(shiftBytes, element, _config.bitDepth))
        {
          return std::unexpected{AlacPacketFault::UnsupportedShift};
        }

        if (isPartialFrame)
        {
          auto const sampleCount = _reader.read(kSampleCountBits);

          if (sampleCount == 0U || sampleCount > _config.frameLength)
          {
            return std::unexpected{AlacPacketFault::SampleCountOutOfRange};
          }

          if (_isFrameCountFixed && sampleCount != _frameCount)
          {
            return std::unexpected{AlacPacketFault::SampleCountMismatch};
          }

          _frameCount = sampleCount;
        }

        _isFrameCountFixed = true;
        return element;
      }

      void decodeUncompressedElement(ChannelElement const& element) noexcept
      {
        for (std::size_t frame = 0; frame < _frameCount; ++frame)
        {
          for (std::uint32_t slot = 0; slot < element.slotCount; ++slot)
          {
            _writer.write(frame, element.firstSlot + slot, _reader.read(_config.bitDepth));
          }
        }
      }

      std::expected<PredictorSetup, AlacPacketFault> readPredictorSetup() noexcept
      {
        auto predictor = PredictorSetup{
          .mode = _reader.read(kModeBits),
          .denShift = _reader.read(kDenShiftBits),
          .pbFactor = _reader.read(kPbFactorBits),
          .coefCount = _reader.read(kCoefCountBits),
        };

        for (auto& coef : std::span<std::int16_t>{predictor.coefs}.first(predictor.coefCount))
        {
          coef = static_cast<std::int16_t>(_reader.read(kCoefBits));
        }

        if (predictor.coefCount != 0U && predictor.coefCount != kIntegratingCoefCount && predictor.denShift == 0U)
        {
          return std::unexpected{AlacPacketFault::ZeroDenShift};
        }

        return predictor;
      }

      RiceSetup riceSetup(PredictorSetup const& predictor, std::uint32_t width) const noexcept
      {
        return RiceSetup{
          .historyMultiplier = (_config.pb * predictor.pbFactor) / 4U,
          .initialHistory = _config.mb,
          .limit = _config.kb,
          .escapeBits = width,
        };
      }

      std::expected<void, AlacPacketFault> decodeCompressedElement(ChannelElement const& element) noexcept
      {
        if (_config.kb < kMinRiceLimit || _config.kb > kMaxRiceLimit)
        {
          return std::unexpected{AlacPacketFault::RiceLimitOutOfRange};
        }

        bool const isPair = element.slotCount == 2U;
        auto const mixShift = _reader.read(kMixBits);
        auto const mixWeight = static_cast<std::int8_t>(_reader.read(kMixBits));

        if (isPair && mixWeight != 0 && mixShift > kMaxMixShift)
        {
          return std::unexpected{AlacPacketFault::MixShiftOutOfRange};
        }

        auto predictors = std::array<PredictorSetup, 2>{};

        for (auto& predictor : std::span{predictors}.first(element.slotCount))
        {
          auto predictorRes = readPredictorSetup();

          if (!predictorRes)
          {
            return std::unexpected{predictorRes.error()};
          }

          predictor = *predictorRes;
        }

        auto const shiftedBits = _reader;
        _reader.skip(static_cast<std::size_t>(element.shift) * _frameCount * element.slotCount);

        auto const width = _config.bitDepth - element.shift + (isPair ? 1U : 0U);
        auto const first = _firstSlotValues.first(_frameCount);
        auto const second = isPair ? _secondSlotValues.first(_frameCount) : std::span<std::int32_t>{};

        if (auto const residualRes = decodeResiduals(_reader, riceSetup(predictors[0], width), first); !residualRes)
        {
          return residualRes;
        }

        if (isPair)
        {
          if (auto const residualRes = decodeResiduals(_reader, riceSetup(predictors[1], width), second); !residualRes)
          {
            return residualRes;
          }
        }

        if (_reader.isPastEnd())
        {
          return std::unexpected{AlacPacketFault::ReadPastEnd};
        }

        predict(first, predictors[0], width);

        if (isPair)
        {
          predict(second, predictors[1], width);

          if (mixWeight != 0)
          {
            unmix(first, second, mixShift, mixWeight);
          }
        }

        storeCompressedElement(element, first, second, shiftedBits);
        return {};
      }

      void storeCompressedElement(ChannelElement const& element,
                                  std::span<std::int32_t const> first,
                                  std::span<std::int32_t const> second,
                                  BitReader shiftedBits) noexcept
      {
        auto const restore = [&shiftedBits, shift = element.shift](std::int32_t value)
        { return shift == 0U ? wrap(value) : (wrap(value) << shift) | shiftedBits.read(shift); };

        for (std::size_t frame = 0; frame < first.size(); ++frame)
        {
          _writer.write(frame, element.firstSlot, restore(first[frame]));

          if (!second.empty())
          {
            _writer.write(frame, element.firstSlot + 1U, restore(second[frame]));
          }
        }
      }

      AlacConfig const& _config;
      BitReader _reader;
      PcmWriter _writer;
      std::span<std::int32_t> _firstSlotValues;
      std::span<std::int32_t> _secondSlotValues;
      std::uint32_t _frameCount;
      std::uint32_t _nextSlot = 0;
      bool _isFrameCountFixed = false;
    };
  } // namespace

  std::expected<AlacPacketDecoder, AlacConfigFault> AlacPacketDecoder::create(
    std::span<std::byte const, kAlacSpecificConfigBytes> specificConfig)
  {
    auto const config = AlacConfig{
      .frameLength = readBigEndian32(specificConfig, 0),
      .sampleRate = readBigEndian32(specificConfig, kSampleRateOffset),
      .bitDepth = std::to_integer<std::uint8_t>(specificConfig[kBitDepthOffset]),
      .pb = std::to_integer<std::uint8_t>(specificConfig[kPbOffset]),
      .mb = std::to_integer<std::uint8_t>(specificConfig[kMbOffset]),
      .kb = std::to_integer<std::uint8_t>(specificConfig[kKbOffset]),
      .channelCount = std::to_integer<std::uint8_t>(specificConfig[kChannelCountOffset]),
    };

    if (config.frameLength == 0 || config.frameLength > kMaxFrameLength)
    {
      return std::unexpected{AlacConfigFault::FrameLengthOutOfRange};
    }

    if (specificConfig[kCompatibleVersionOffset] != std::byte{0})
    {
      return std::unexpected{AlacConfigFault::UnsupportedCompatibleVersion};
    }

    if (!std::ranges::contains(kSupportedBitDepths, config.bitDepth))
    {
      return std::unexpected{AlacConfigFault::UnsupportedBitDepth};
    }

    if (config.channelCount == 0 || config.channelCount > kMaxChannelCount)
    {
      return std::unexpected{AlacConfigFault::ChannelCountOutOfRange};
    }

    if (config.sampleRate == 0 || config.sampleRate > kMaxSampleRate)
    {
      return std::unexpected{AlacConfigFault::SampleRateOutOfRange};
    }

    return AlacPacketDecoder{config};
  }

  AlacConfig const& AlacPacketDecoder::config() const noexcept
  {
    return _config;
  }

  std::size_t AlacPacketDecoder::sampleBytes() const noexcept
  {
    return (static_cast<std::size_t>(_config.bitDepth) + kBitsPerByte - 1U) / kBitsPerByte;
  }

  std::size_t AlacPacketDecoder::maxPacketPcmBytes() const noexcept
  {
    return static_cast<std::size_t>(_config.frameLength) * _config.channelCount * sampleBytes();
  }

  std::expected<std::uint32_t, AlacPacketFault> AlacPacketDecoder::decode(std::span<std::byte const> packet,
                                                                          std::span<std::byte> pcm) noexcept
  {
    auto decoding =
      PacketDecoding{_config, packet, PcmWriter{pcm, _config, sampleBytes()}, _firstSlotValues, _secondSlotValues};
    return decoding.decode();
  }

  AlacPacketDecoder::AlacPacketDecoder(AlacConfig const& config)
    : _config{config}
  {
    _firstSlotValues.resize(config.frameLength);

    if (config.channelCount > 1U)
    {
      _secondSlotValues.resize(config.frameLength);
    }
  }
} // namespace ao::audio::detail
