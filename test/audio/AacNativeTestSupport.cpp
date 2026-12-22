// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/test/AacNativeTestSupport.h"

#include <ao/media/mp4/Demuxer.h>
#include <ao/utility/Raii.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fdk-aac/FDK_audio.h>
#include <fdk-aac/aacdecoder_lib.h>
#include <fdk-aac/machine_type.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    static_assert(sizeof(::INT_PCM) == sizeof(std::int16_t), "AAC native PCM must use 16-bit samples");

    std::vector<::UCHAR> copyNativeInput(std::span<std::byte const> bytes)
    {
      REQUIRE_FALSE(bytes.empty());
      REQUIRE(std::in_range<::UINT>(bytes.size()));
      auto result = std::vector<::UCHAR>(bytes.size());
      std::memcpy(result.data(), bytes.data(), bytes.size());
      return result;
    }
  } // namespace

  NativeAacPcm decodeNativeMp4(std::span<std::uint8_t const> fileData, NativeAacExtent extent)
  {
    auto const demuxerRes = media::mp4::Demuxer::parse(std::as_bytes(fileData), "mp4a");
    REQUIRE(demuxerRes);
    REQUIRE(demuxerRes->sampleCount() > 0);

    auto decoderPtr = utility::makeUniquePtr<::aacDecoder_Close>(::aacDecoder_Open(TT_MP4_RAW, 1));
    REQUIRE(decoderPtr);
    REQUIRE(::aacDecoder_SetParam(decoderPtr.get(), AAC_PCM_OUTPUT_CHANNEL_MAPPING, 1) == AAC_DEC_OK);
    REQUIRE(::aacDecoder_SetParam(decoderPtr.get(), AAC_PCM_MAX_OUTPUT_CHANNELS, 0) == AAC_DEC_OK);
    REQUIRE(::aacDecoder_SetParam(decoderPtr.get(), AAC_PCM_MIN_OUTPUT_CHANNELS, 0) == AAC_DEC_OK);

    auto config = copyNativeInput(demuxerRes->magicCookie());
    auto configData = std::array{config.data()};
    auto configSize = std::to_array<::UINT>({static_cast<::UINT>(config.size())});
    REQUIRE(::aacDecoder_ConfigRaw(decoderPtr.get(), configData.data(), configSize.data()) == AAC_DEC_OK);

    auto native = NativeAacPcm{};
    native.codedPackets = demuxerRes->sampleCount();
    auto pcm = std::array<::INT_PCM, 16384>{};

    auto const decodeFrame = [&](::UINT flags)
    {
      REQUIRE(::aacDecoder_DecodeFrame(decoderPtr.get(), pcm.data(), static_cast<::INT>(pcm.size()), flags) ==
              AAC_DEC_OK);
      auto const* const info = ::aacDecoder_GetStreamInfo(decoderPtr.get());
      REQUIRE(info != nullptr);
      REQUIRE(info->sampleRate > 0);
      REQUIRE(info->frameSize > 0);
      REQUIRE(info->numChannels > 0);
      REQUIRE(std::in_range<std::uint8_t>(info->numChannels));
      auto const sampleCount = static_cast<std::size_t>(info->frameSize) * static_cast<std::size_t>(info->numChannels);
      REQUIRE(sampleCount <= pcm.size());

      if (extent == NativeAacExtent::UntilFormatChange && !native.packets.empty() &&
          (std::cmp_not_equal(info->sampleRate, native.sampleRate) ||
           std::cmp_not_equal(info->numChannels, native.channels)))
      {
        return false;
      }

      if (native.packets.empty())
      {
        native.aot = info->aot;
        native.extAot = info->extAot;
        native.addedDelayFrames = info->outputDelay;
        native.sampleRate = static_cast<std::uint32_t>(info->sampleRate);
        native.framesPerPacket = static_cast<std::uint32_t>(info->frameSize);
        native.channels = static_cast<std::uint8_t>(info->numChannels);
      }

#ifdef AC_DRC_PRESENT
      native.hasDrc = native.hasDrc || (info->flags & AC_DRC_PRESENT) != 0;
#endif
      REQUIRE(info->outputDelay == native.addedDelayFrames);
      REQUIRE(std::cmp_equal(info->sampleRate, native.sampleRate));
      REQUIRE(std::cmp_equal(info->frameSize, native.framesPerPacket));
      REQUIRE(std::cmp_equal(info->numChannels, native.channels));
      auto const samples = std::span<::INT_PCM const>{pcm}.first(sampleCount);
      native.packets.emplace_back(samples.begin(), samples.end());
      return true;
    };

    auto const packetsToDecode = extent == NativeAacExtent::FirstPacket ? 1U : native.codedPackets;

    for (std::uint32_t packetIndex = 0; packetIndex < packetsToDecode; ++packetIndex)
    {
      CAPTURE(packetIndex);
      auto input = copyNativeInput(demuxerRes->samplePayload(packetIndex));
      auto inputData = std::array{input.data()};
      auto inputSize = std::to_array<::UINT>({static_cast<::UINT>(input.size())});
      auto bytesValid = inputSize[0];
      REQUIRE(::aacDecoder_Fill(decoderPtr.get(), inputData.data(), inputSize.data(), &bytesValid) == AAC_DEC_OK);
      REQUIRE(bytesValid == 0);

      if (!decodeFrame(0))
      {
        break;
      }
    }

    if (extent == NativeAacExtent::Drained)
    {
      for (std::uint64_t flushed = 0; flushed < native.addedDelayFrames; flushed += native.framesPerPacket)
      {
        CAPTURE(flushed);
        decodeFrame(AACDEC_FLUSH);
      }
    }

    return native;
  }
} // namespace ao::audio::test
