// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/media/mp4/Atom.h>
#include <ao/media/mp4/Demuxer.h>
#include <ao/utility/MappedFile.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>

namespace ao::audio::detail
{
  class Mp4PacketSource final
  {
  public:
    struct PresentationFrames final
    {
      std::uint64_t firstFrame = 0;
      std::uint64_t frameCount = 0;
    };

    Result<> open(std::filesystem::path const& filePath, std::string_view sampleEntry);
    void close() noexcept;

    Result<> seek(std::chrono::milliseconds offset, std::uint32_t fallbackTimescale = 0);

    bool isOpen() const noexcept;
    bool isAtEnd() const noexcept;
    std::span<std::byte const> packet() const;
    std::span<std::byte const> packetAt(std::uint32_t index) const;
    std::span<std::byte const> magicCookie() const;
    // Borrows the mapped file until close(), the next open(), or destruction.
    // Empty when closed or when the demuxer cannot associate the ALAC entry.
    media::mp4::OptionalAtom alacSampleEntry() const noexcept;
    std::uint32_t sampleIndex() const noexcept;
    std::uint32_t sampleCount() const noexcept;
    std::uint32_t timescale(std::uint32_t fallback = 0) const noexcept;
    std::chrono::milliseconds duration(std::uint32_t fallbackTimescale = 0) const noexcept;
    // A bounds-checked AAC edit in media PCM coordinates, before decoder delay.
    std::optional<PresentationFrames> presentationFrames(std::uint32_t sampleRate,
                                                         std::uint32_t framesPerPacket) const noexcept;
    std::uint64_t firstFrameIndex(std::uint32_t sampleRate, std::uint32_t fallbackFramesPerPacket) const noexcept;

    void setSampleIndex(std::uint32_t index) noexcept;
    void advance() noexcept;

  private:
    utility::MappedFile _mappedFile;
    std::optional<media::mp4::Demuxer> _optDemuxer;
    std::uint32_t _sampleIndex = 0;
  };
} // namespace ao::audio::detail
