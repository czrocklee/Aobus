// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/AacDecoderSession.h"
#include "audio/test/AacNativeTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "media/testing/mp4/TestAtoms.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/audio/DecodedStreamInfo.h>
#include <ao/audio/PcmBlock.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/SampleEncoding.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <ranges>
#include <span>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    constexpr auto kImplicitFixture = "test/data/audio/aac-presentation/implicit-sbr.m4a";
    constexpr std::uint32_t kCoreRate = 22050;
    constexpr std::uint32_t kSbrRate = 44100;
    constexpr std::size_t kImplicitMediaTimeOffset = 13106;
    constexpr std::uint32_t kEncoderDelay = 5058;
    constexpr std::uint32_t kEncoderCoreDelay = 4096;

    struct Playback final
    {
      PcmFormat format;
      std::chrono::milliseconds duration;
      std::uint64_t frames = 0;
      std::vector<std::byte> pcm = {};
    };

    Playback readPlayback(std::filesystem::path const& path)
    {
      auto const decoderPtr = ao::test::requireValue(AacDecoderSession::open(path, SampleEncoding::Signed16Le));
      auto const info = decoderPtr->streamInfo();
      auto const bytesPerFrame = frameBytes(info.outputFormat);
      REQUIRE(bytesPerFrame > 0);
      auto result = Playback{.format = info.outputFormat, .duration = info.duration};
      bool ended = false;

      for (std::int32_t read = 0; read < 128 && !ended; ++read)
      {
        auto const block = ao::test::requireValue(decoderPtr->readNextBlock());
        REQUIRE(block.frames > 0);
        REQUIRE(block.bytes.size() == block.frames * bytesPerFrame);
        CHECK(block.firstFrameIndex == result.frames);
        result.pcm.append_range(block.bytes);
        result.frames += block.frames;
        ended = block.endOfStream;
      }

      REQUIRE(ended);
      auto const eof = ao::test::requireValue(decoderPtr->readNextBlock());
      CHECK(eof.endOfStream);
      CHECK(eof.frames == 0);
      CHECK(eof.bytes.empty());
      return result;
    }

    void requireImplicitSbrGeometry(NativeAacPcm const& native)
    {
      // Full FDK decodes SBR; an LC-only FDK emits the half-rate core.
      REQUIRE((native.sampleRate == kCoreRate || native.sampleRate == kSbrRate));
      REQUIRE(native.framesPerPacket == (native.sampleRate == kCoreRate ? 1024U : 2048U));
      REQUIRE(native.codedPackets == 46);
    }

    void checkNativePcm(Playback const& actual, NativeAacPcm const& native, std::size_t firstFrame = 0)
    {
      REQUIRE(actual.format.sampleRate == native.sampleRate);
      REQUIRE(actual.format.channels == native.channels);
      REQUIRE(actual.format.encoding == SampleEncoding::Signed16Le);

      auto const samples = native.packets | std::views::join | std::ranges::to<std::vector>();
      auto const reference = std::as_bytes(std::span<std::int16_t const>{samples});
      auto const start = firstFrame * frameBytes(actual.format);
      REQUIRE(start <= reference.size());
      REQUIRE(actual.pcm.size() <= reference.size() - start);
      CHECK(std::ranges::equal(actual.pcm, reference.subspan(start, actual.pcm.size())));
    }

    void checkSamePlayback(Playback const& actual, Playback const& expected)
    {
      CHECK(actual.format == expected.format);
      CHECK(actual.duration == expected.duration);
      CHECK(actual.frames == expected.frames);
      CHECK(std::ranges::equal(actual.pcm, expected.pcm));
    }
  } // namespace

  TEST_CASE("AacDecoderSession - implicit SBR plays native PCM regardless of edit origin")
  {
    auto const path = ao::test::testInputPath(kImplicitFixture);
    auto const bytes = readFileBytes(path);
    auto const native = decodeNativeMp4(bytes, NativeAacExtent::CodedPackets);
    requireImplicitSbrGeometry(native);

    auto uneditedBytes = bytes;
    ao::test::mp4::disableAacEdit(uneditedBytes);
    auto const noEdit = ao::test::TempFile{uneditedBytes, ".m4a"};
    auto const unedited = readPlayback(noEdit.path);
    CHECK(unedited.frames == (native.sampleRate == kCoreRate ? 47104U : 94208U));
    CHECK(unedited.duration == std::chrono::milliseconds{2114});
    checkNativePcm(unedited, native);

    SECTION("Edit starts at the encoder's full delay")
    {
      checkSamePlayback(readPlayback(path), unedited);
    }

    SECTION("Edit starts at the encoder's core delay")
    {
      auto coreDelayBytes = bytes;
      ao::test::mp4::replaceBe32(coreDelayBytes, kImplicitMediaTimeOffset, kEncoderDelay, kEncoderCoreDelay);
      auto const coreDelay = ao::test::TempFile{coreDelayBytes, ".m4a"};
      checkSamePlayback(readPlayback(coreDelay.path), unedited);
    }
  }

  TEST_CASE("AacDecoderSession - late implicit SBR invalidates an admitted edit before its PCM is returned")
  {
    using std::chrono::milliseconds;
    auto const path = ao::test::testInputPath("test/data/audio/aac-presentation/late-sbr.m4a");
    auto const native = decodeNativeMp4(readFileBytes(path), NativeAacExtent::UntilFormatChange);
    REQUIRE(native.sampleRate == kCoreRate);
    REQUIRE(native.channels == 1);
    REQUIRE(native.framesPerPacket == 1024);
    REQUIRE(native.codedPackets == 24);

    if (native.packets.size() == native.codedPackets)
    {
      // Core-only FDK sees no switch. The bare ASC cannot justify applying this edit.
      auto const actual = readPlayback(path);
      CHECK(actual.duration == milliseconds{1114});
      CHECK(actual.frames == 24576);
      checkNativePcm(actual, native);
    }
    else
    {
      // The first SBR-bearing AU successfully decoded in FDK, but changed output identity.
      REQUIRE(native.packets.size() == 10);
      auto const samples = native.packets | std::views::join | std::ranges::to<std::vector>();
      auto const editStart = 256U + native.addedDelayFrames;
      REQUIRE(editStart < samples.size());
      auto const reference = std::span<std::int16_t const>{samples}.subspan(editStart);
      auto const decoderPtr = ao::test::requireValue(AacDecoderSession::open(path, SampleEncoding::Signed16Le));
      REQUIRE(decoderPtr->streamInfo().duration == milliseconds{1102});
      auto const readAt = [&](std::size_t frame)
      {
        auto const block = ao::test::requireValue(decoderPtr->readNextBlock());
        REQUIRE(block.firstFrameIndex == frame);
        REQUIRE(block.frames > 0);
        REQUIRE_FALSE(block.endOfStream);
        REQUIRE(frame < reference.size());
        REQUIRE(block.frames <= reference.size() - frame);
        REQUIRE(std::ranges::equal(block.bytes, std::as_bytes(reference.subspan(frame, block.frames))));
        return block;
      };

      for (std::size_t frame = 0; frame < reference.size();)
      {
        frame += readAt(frame).frames;
      }

      auto const changedRes = decoderPtr->readNextBlock();
      REQUIRE_FALSE(changedRes);
      CHECK(changedRes.error().code == Error::Code::NotSupported);
      decoderPtr->flush();
      auto const retryRes = decoderPtr->readNextBlock();
      REQUIRE_FALSE(retryRes);
      CHECK(retryRes.error().code == Error::Code::DecodeFailed);

      // A distant seek must encounter the switch, not short-restart past it. Its failure
      // is transactional: the valid earlier position and its borrowed PCM survive.
      REQUIRE(decoderPtr->seek(milliseconds{75}));
      auto const borrowed = readAt(1653);
      auto const saved = std::vector<std::byte>{borrowed.bytes.begin(), borrowed.bytes.end()};
      auto const acrossRes = decoderPtr->seek(milliseconds{900});
      REQUIRE_FALSE(acrossRes);
      CHECK(acrossRes.error().code == Error::Code::NotSupported);
      CHECK(std::ranges::equal(borrowed.bytes, saved));
      readAt(1653 + borrowed.frames);
    }
  }

  TEST_CASE("AacDecoderSession - unextended LC edits require a provider that can distinguish implicit SBR")
  {
    auto const implicitPath = ao::test::testInputPath(kImplicitFixture);
    auto const providerProbe = decodeNativeMp4(readFileBytes(implicitPath), NativeAacExtent::FirstPacket);
    requireImplicitSbrGeometry(providerProbe);

    constexpr std::uint32_t kCodedFrames = 30720;
    constexpr std::uint32_t kShortFrames = 20480;
    auto const path = requireAudioFixture("aac-seek/lc-drc.m4a");
    auto const original = readFileBytes(path);
    auto const native = decodeNativeMp4(original, NativeAacExtent::CodedPackets);
    REQUIRE(native.sampleRate == 48000);
    REQUIRE(native.framesPerPacket == 1024);
    REQUIRE(native.channels == 2);
    REQUIRE(native.codedPackets == 30);

    auto bytes = original;
    // This real LC stream has the unextended ASC 11 90. Late in-band DRC
    // does not change the timeline admitted at its first access unit.
    // Both clocks are 48 kHz; shorten the edit without changing media_time.
    ao::test::mp4::replaceBe32(bytes, 10316, kCodedFrames, kShortFrames); // mvhd duration
    ao::test::mp4::replaceBe32(bytes, 10436, kCodedFrames, kShortFrames); // tkhd duration
    ao::test::mp4::replaceBe32(bytes, 10524, kCodedFrames, kShortFrames); // elst segment_duration
    auto const shortened = ao::test::TempFile{bytes, ".m4a"};

    if (auto const actual = readPlayback(shortened.path); providerProbe.sampleRate == kCoreRate)
    {
      // With no SBR support, an unextended LC ASC alone cannot exclude SBR.
      auto uneditedBytes = original;
      ao::test::mp4::disableAacEdit(uneditedBytes);
      auto const noEdit = ao::test::TempFile{uneditedBytes, ".m4a"};
      auto const unedited = readPlayback(noEdit.path);
      CHECK(unedited.frames == kCodedFrames);
      CHECK(unedited.duration == std::chrono::milliseconds{640});
      checkNativePcm(unedited, native);
      checkSamePlayback(actual, unedited);
    }
    else
    {
      CHECK(actual.duration == std::chrono::milliseconds{426});
      CHECK(actual.frames == kShortFrames);
      // This edit starts at media frame zero, after FDK's own delay.
      checkNativePcm(actual, native, native.addedDelayFrames);
    }
  }
} // namespace ao::audio::test
