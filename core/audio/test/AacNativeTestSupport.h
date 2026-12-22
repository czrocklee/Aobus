// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <fdk-aac/FDK_audio.h>

#include <cstdint>
#include <span>
#include <vector>

namespace ao::audio::test
{
  enum class NativeAacExtent : std::uint8_t
  {
    FirstPacket,
    UntilFormatChange, // Exclude the first decoded AU with a different output rate or channel count.
    CodedPackets,
    Drained,
  };

  struct NativeAacPcm final
  {
    bool hasDrc = false;
    ::AUDIO_OBJECT_TYPE aot = ::AOT_NULL_OBJECT;
    ::AUDIO_OBJECT_TYPE extAot = ::AOT_NULL_OBJECT;
    std::uint32_t addedDelayFrames = 0;
    std::uint32_t sampleRate = 0;
    std::uint32_t framesPerPacket = 0;
    std::uint32_t codedPackets = 0; // Total input count, even for FirstPacket.
    std::uint8_t channels = 0;
    // Interleaved PCM in native channel order. Drained adds blocks after codedPackets.
    std::vector<std::vector<std::int16_t>> packets;
  };

  // Decode uninterrupted with FDK, without applying MP4 edits or using Aobus's AAC session.
  NativeAacPcm decodeNativeMp4(std::span<std::uint8_t const> fileData, NativeAacExtent extent);
} // namespace ao::audio::test
