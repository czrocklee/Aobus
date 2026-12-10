// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

namespace ao::audio::detail
{
  // The ALACSpecificConfig carried at byte offset 12 of an `alac` cookie.
  constexpr std::size_t kAlacSpecificConfigBytes = 24;

  enum class AlacConfigFault : std::uint8_t
  {
    FrameLengthOutOfRange,
    UnsupportedCompatibleVersion,
    UnsupportedBitDepth,
    ChannelCountOutOfRange,
    SampleRateOutOfRange,
  };

  enum class AlacPacketFault : std::uint8_t
  {
    ReadPastEnd,
    SampleCountOutOfRange,
    SampleCountMismatch,
    EndBeforeLastSlot,
    ChannelOverflow,
    UnsupportedElement,
    ReservedBitsSet,
    ReservedShiftBytes,
    UnsupportedShift,
    MixShiftOutOfRange,
    ZeroDenShift,
    ZeroRunHistoryOutOfRange,
    ZeroRunOverflow,
    RiceLimitOutOfRange,
    ResidualOutOfRange,
  };

  // Validated configuration fields; the remaining ALACSpecificConfig fields
  // do not affect decoding.
  struct AlacConfig final
  {
    std::uint32_t frameLength = 0;
    std::uint32_t sampleRate = 0;
    std::uint8_t bitDepth = 0;
    std::uint8_t pb = 0;
    std::uint8_t mb = 0;
    std::uint8_t kb = 0;
    std::uint8_t channelCount = 0;
  };

  // Implements doc/reference/media/alac-bitstream.md. No state carries across
  // packets, so a decoder accepts packets in any order, including after a seek.
  class AlacPacketDecoder final
  {
  public:
    // Validates the configuration and sizes every decoding buffer.
    static std::expected<AlacPacketDecoder, AlacConfigFault> create(
      std::span<std::byte const, kAlacSpecificConfigBytes> specificConfig);

    AlacConfig const& config() const noexcept;
    // Container width of one output sample: 2 bytes for 16-bit, 3 for 20- and
    // 24-bit, and 4 for 32-bit streams.
    std::size_t sampleBytes() const noexcept;
    // Output capacity that decode() requires: one full frameLength packet.
    std::size_t maxPacketPcmBytes() const noexcept;

    // Decodes one packet into interleaved little-endian signed PCM in slot
    // order, scaling each sample to its full container width (a 20-bit sample
    // occupies the top 20 bits of 3 bytes), and returns the frame count.
    // Requires pcm.size() >= maxPacketPcmBytes(). Never allocates. After a
    // fault the contents of pcm are unspecified.
    std::expected<std::uint32_t, AlacPacketFault> decode(std::span<std::byte const> packet,
                                                         std::span<std::byte> pcm) noexcept;

  private:
    explicit AlacPacketDecoder(AlacConfig const& config);

    AlacConfig _config;
    std::vector<std::int32_t> _firstSlotValues;
    std::vector<std::int32_t> _secondSlotValues;
  };
} // namespace ao::audio::detail
