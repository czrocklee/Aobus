// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "AacNativeTestSupport.h"
#include "DecoderTestSupport.h"
#include "lib/audio/AacDecoderSession.h"
#include "test/TestFixtureSupport.h"
#include "test/audio/AudioFixtureSupport.h"
#include "test/media/mp4/TestAtoms.h"
#include <ao/audio/DecodedStreamInfo.h>
#include <ao/audio/PcmBlock.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    using std::chrono::milliseconds;

    constexpr std::size_t kLcFramesPerAu = 1024;
    constexpr std::size_t kProgramFrames = 614848;
    constexpr std::size_t kSourceWindowFrames = 512;
    constexpr std::size_t kSourceWindowBytes = kSourceWindowFrames * sizeof(std::int16_t);
    constexpr auto kProgramDuration = milliseconds{13942};
    constexpr std::string_view kDrainFixture = "test/data/audio/aac-presentation/drain-44100.m4a";

    std::vector<std::byte> readMonoPcm(AacDecoderSession& decoder,
                                       std::size_t firstFrame,
                                       std::size_t frames,
                                       bool expectEof)
    {
      auto result = std::vector<std::byte>{};
      auto const expectedBytes = frames * sizeof(std::int16_t);
      result.reserve(expectedBytes);

      while (result.size() < expectedBytes)
      {
        auto const block = ao::test::requireValue(decoder.readNextBlock());
        CAPTURE(block.firstFrameIndex, block.frames);
        REQUIRE(block.frames > 0);
        REQUIRE(block.bytes.size() == sizeof(std::int16_t) * block.frames);
        CHECK(block.firstFrameIndex == firstFrame + (result.size() / sizeof(std::int16_t)));
        auto const remaining = expectedBytes - result.size();

        if (expectEof)
        {
          REQUIRE(block.bytes.size() <= remaining);
        }

        CHECK(block.endOfStream == (expectEof && block.bytes.size() == remaining));
        result.append_range(block.bytes.first(std::min(remaining, block.bytes.size())));
      }

      if (expectEof)
      {
        checkStableEof(decoder);
      }

      return result;
    }

    std::vector<std::uint8_t> loadDrainSourceWindows()
    {
      auto bytes = readFileBytes(ao::test::testInputPath("test/data/audio/aac-presentation/drain-44100-windows.s16le"));
      REQUIRE(bytes.size() == 3 * kSourceWindowBytes);
      return bytes;
    }

    void checkMonoPcmError(std::span<std::byte const> actual, std::span<std::byte const> expected, double limit)
    {
      REQUIRE(actual.size() == expected.size());
      double errorEnergy = 0.0;
      double signalEnergy = 0.0;

      for (std::size_t i = 0; i < expected.size() / sizeof(std::int16_t); ++i)
      {
        auto const target = static_cast<double>(readSigned16LePcmSample(expected, i));
        auto const error = readSigned16LePcmSample(actual, i) - target;
        errorEnergy += error * error;
        signalEnergy += target * target;
      }

      REQUIRE(signalEnergy > 0.0);
      CHECK(std::sqrt(errorEnergy / signalEnergy) < limit);
    }
  } // namespace

  TEST_CASE("AacDecoderSession - a single edited AAC access unit presents its delayed waveform")
  {
    auto const path = ao::test::testInputPath("test/data/audio/aac-presentation/single-au-44100.m4a");
    auto bytes = readFileBytes(path);
    auto const native = decodeNativeMp4(bytes, NativeAacExtent::Drained);
    REQUIRE(native.codedPackets == 1);
    REQUIRE(native.framesPerPacket == kLcFramesPerAu);
    REQUIRE(native.channels == 1);
    REQUIRE(native.sampleRate == 44100);
    auto const uninterrupted = native.packets | std::views::join | std::ranges::to<std::vector>();
    auto const checkEdit = [&](std::size_t first, std::size_t frames, milliseconds mediaDuration)
    {
      auto const start = native.addedDelayFrames + first;
      REQUIRE(start + frames > kLcFramesPerAu);
      REQUIRE(start + frames <= uninterrupted.size());
      auto const selected = std::span<std::int16_t const>{uninterrupted}.subspan(start, frames);
      REQUIRE(std::ranges::any_of(selected, [](std::int16_t sample) { return sample != 0; }));
      auto const edited = ao::test::TempFile{bytes, ".m4a"};
      ao::test::mp4::disableAacEdit(bytes);
      auto const unedited = ao::test::TempFile{bytes, ".m4a"};
      auto const rawPtr = ao::test::requireValue(AacDecoderSession::open(unedited.path, SampleEncoding::Signed16Le));
      CHECK(rawPtr->streamInfo().duration == mediaDuration);
      auto const raw = readMonoPcm(*rawPtr, 0, kLcFramesPerAu, true);
      CHECK(std::ranges::equal(raw, std::as_bytes(std::span<std::int16_t const>{native.packets.front()})));

      auto const editedPtr = ao::test::requireValue(AacDecoderSession::open(edited.path, SampleEncoding::Signed16Le));
      auto const editDuration = milliseconds{frames * 1000 / native.sampleRate};
      CHECK(editedPtr->streamInfo().duration == editDuration);
      auto const checkSelection = [&]
      {
        auto const pcm = readMonoPcm(*editedPtr, 0, frames, true);
        CHECK(std::ranges::equal(pcm, std::as_bytes(selected)));
      };
      checkSelection();
      REQUIRE(editedPtr->seek(editDuration));
      checkStableEof(*editedPtr);
      REQUIRE(editedPtr->seek(milliseconds{0}));
      checkSelection();
    };

    SECTION("Interior edit in a full-length access unit")
    {
      checkEdit(128, 768, milliseconds{23});
    }

    SECTION("A sole short packet presents the same 882 frames on either media clock")
    {
      auto const mediaScale = GENERATE(1000U, 44100U);
      CAPTURE(mediaScale);
      // The same 20 ms edit on the same AU. Only the fine media clock can
      // represent a full 1024-frame stride; neither file has a non-final AU.
      auto const delta = mediaScale / 50U;
      using ao::test::mp4::replaceBe32;
      replaceBe32(bytes, 531, 44100, 1000);       // mvhd timescale
      replaceBe32(bytes, 535, 768, 20);           // mvhd duration
      replaceBe32(bytes, 655, 768, 20);           // tkhd duration
      replaceBe32(bytes, 747, 44100, mediaScale); // mdhd timescale
      replaceBe32(bytes, 751, 1024, delta);       // mdhd duration
      replaceBe32(bytes, 998, 1024, delta);       // sole stts delta
      replaceBe32(bytes, 1148, 768, 20);          // elst duration
      replaceBe32(bytes, 1152, 128, 0);           // elst media_time
      checkEdit(0, 882, milliseconds{20});
    }
  }

  TEST_CASE("AacDecoderSession - a drained LC stream can rewind beyond the replay window without a worker")
  {
    auto const path = ao::test::testInputPath(kDrainFixture);
    auto const decoderPtr = ao::test::requireValue(AacDecoderSession::open(path, SampleEncoding::Signed16Le));
    REQUIRE(decoderPtr->streamInfo().duration == kProgramDuration);
    constexpr auto kRewindOffset = milliseconds{500};
    constexpr std::size_t kRewindFrame = 22050;
    // A restart from zero would require a scan; this target is also outside the 12-second replay window.
    CHECK_FALSE(decoderPtr->needsSeekWorker(kRewindOffset));
    REQUIRE(readUntilStableEndOfStream(*decoderPtr, 608) == kProgramFrames);

    SECTION("Natural EOF")
    {
    }

    SECTION("Explicit End after draining")
    {
      REQUIRE(decoderPtr->seek(kProgramDuration));
      checkStableEof(*decoderPtr);
    }

    CHECK_FALSE(decoderPtr->needsSeekWorker(kRewindOffset));
    REQUIRE(decoderPtr->seek(kRewindOffset));
    auto const pcm = readMonoPcm(*decoderPtr, kRewindFrame, kSourceWindowFrames, false);
    auto const source = loadDrainSourceWindows();
    auto const sourceBytes = std::as_bytes(std::span<std::uint8_t const>{source});
    checkMonoPcmError(pcm, sourceBytes.subspan(kSourceWindowBytes, kSourceWindowBytes), 0.25);
  }

  TEST_CASE("AacDecoderSession - a 44.1 kHz AAC seek in native drain output reconstructs the program tail")
  {
    auto const path = ao::test::testInputPath(kDrainFixture);
    constexpr auto kTailOffset = milliseconds{13941};
    constexpr std::size_t kTailFrame = 614798;
    constexpr std::size_t kMediaStart = 1024;
    auto const native = decodeNativeMp4(readFileBytes(path), NativeAacExtent::FirstPacket);
    REQUIRE(native.framesPerPacket == kLcFramesPerAu);
    auto const codedFrames = native.codedPackets * kLcFramesPerAu;
    CAPTURE(native.addedDelayFrames, codedFrames);
    // Verify that the target starts after the last coded block with the installed provider's delay.
    REQUIRE(kTailFrame + kMediaStart + native.addedDelayFrames >= codedFrames);

    auto const decoderPtr = ao::test::requireValue(AacDecoderSession::open(path, SampleEncoding::Signed16Le));
    auto const info = decoderPtr->streamInfo();
    REQUIRE(info.sourceFormat.sampleRate == 44100);
    REQUIRE(info.sourceFormat.channels == 1);
    REQUIRE(info.duration == kProgramDuration);
    auto const uninterrupted = readMonoPcm(*decoderPtr, 0, kProgramFrames, true);
    auto const source = loadDrainSourceWindows();
    auto const sourceBytes = std::as_bytes(std::span<std::uint8_t const>{source});
    auto const presentation = std::span{uninterrupted};
    checkMonoPcmError(presentation.first(kSourceWindowBytes), sourceBytes.first(kSourceWindowBytes), 0.30);
    checkMonoPcmError(presentation.last(kSourceWindowBytes), sourceBytes.last(kSourceWindowBytes), 0.25);

    REQUIRE(decoderPtr->seek(kTailOffset));
    constexpr auto kTailFrames = kProgramFrames - kTailFrame;
    constexpr auto kTailBytes = kTailFrames * sizeof(std::int16_t);
    auto const tail = readMonoPcm(*decoderPtr, kTailFrame, kTailFrames, true);
    checkMonoPcmError(tail, presentation.last(kTailBytes), 0.025);
    checkMonoPcmError(tail, sourceBytes.last(kTailBytes), 0.25);
  }
} // namespace ao::audio::test
