// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "DecoderTestSupport.h"
#include "lib/audio/AacDecoderSession.h"
#include "test/TestFixtureSupport.h"
#include "test/audio/AudioFixtureSupport.h"
#include "test/media/mp4/TestAtoms.h"
#include <ao/audio/DecodedStreamInfo.h>
#include <ao/audio/PcmBlock.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>
#include <ao/media/mp4/Demuxer.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    using Samples = std::vector<std::int16_t>;
    using SampleView = std::span<std::int16_t const>;

    constexpr std::string_view kSignalFixture = "test/data/audio/aac-presentation/signal.m4a";
    constexpr std::uint32_t kOriginalEditStart = 1024;
    constexpr std::uint32_t kProgramFrames = 50640;
    constexpr std::uint32_t kCropFrames = 512;
    constexpr std::uint32_t kRegularPacketCount = 50;
    constexpr std::size_t kNativeFrames = 52224;
    constexpr std::uint32_t kMiddleFrame = 24000;
    constexpr std::size_t kWindowFrames = 768;
    constexpr std::size_t kPairedWindowFrames = kCropFrames + kWindowFrames;
    constexpr std::size_t kTailFrames = 512;
    constexpr double kSourceErrorLimit = 0.30;
    constexpr double kSeekErrorLimit = 0.025;

    void appendSamples(Samples& samples, std::span<std::byte const> bytes)
    {
      REQUIRE(bytes.size() % sizeof(std::int16_t) == 0);
      auto const previousSize = samples.size();
      samples.resize(previousSize + (bytes.size() / sizeof(std::int16_t)));
      auto const appended = std::span<std::int16_t>{samples}.subspan(previousSize);
      std::ranges::copy(bytes, std::as_writable_bytes(appended).begin());

      if constexpr (std::endian::native == std::endian::big)
      {
        for (auto& sample : appended)
        {
          sample = std::byteswap(sample);
        }
      }
    }

    Samples loadSourceWindows()
    {
      auto const bytes =
        readFileBytes(ao::test::testInputPath("test/data/audio/aac-presentation/source-windows.s16le"));
      auto samples = Samples{};
      appendSamples(samples, std::as_bytes(std::span<std::uint8_t const>{bytes}));
      REQUIRE(samples.size() == (2 * kPairedWindowFrames) + kTailFrames);
      return samples;
    }

    using ao::test::mp4::replaceBe32;

    struct SignalTiming final
    {
      std::uint32_t movieScale = 48000;
      std::uint32_t mediaScale = 48000;
      std::uint32_t regularDelta = 1024;
      std::uint32_t lastDelta = 464;
      std::uint32_t editStart = kOriginalEditStart;
      std::uint32_t editLength = kProgramFrames;
    };

    constexpr auto kAlternateTiming = SignalTiming{.movieScale = 90000,
                                                   .mediaScale = 90000,
                                                   .regularDelta = 1920,
                                                   .lastDelta = 870,
                                                   .editStart = 1920,
                                                   .editLength = 94950};

    std::vector<std::uint8_t> signalWithTiming(std::filesystem::path const& path, SignalTiming timing)
    {
      auto bytes = readFileBytes(path);
      // These are v0 field offsets in signal.m4a. Leave packet counts, offsets,
      // codec configuration and every encoded access unit unchanged.
      auto const mediaDuration = (kRegularPacketCount * timing.regularDelta) + timing.lastDelta;
      replaceBe32(bytes, 21070, 48000, timing.movieScale);             // mvhd timescale
      replaceBe32(bytes, 21074, kProgramFrames, timing.editLength);    // mvhd duration
      replaceBe32(bytes, 21194, kProgramFrames, timing.editLength);    // tkhd duration
      replaceBe32(bytes, 21282, kProgramFrames, timing.editLength);    // elst segment_duration
      replaceBe32(bytes, 21286, kOriginalEditStart, timing.editStart); // elst media_time
      replaceBe32(bytes, 21322, 48000, timing.mediaScale);             // mdhd timescale
      replaceBe32(bytes, 21326, 51664, mediaDuration);                 // mdhd duration
      replaceBe32(bytes, 21573, 1024, timing.regularDelta);            // stts regular delta
      replaceBe32(bytes, 21581, 464, timing.lastDelta);                // stts final delta
      return bytes;
    }

    ao::test::TempFile withEdit(std::filesystem::path const& path, std::uint32_t leadingCrop, std::uint32_t frameCount)
    {
      auto const bytes =
        signalWithTiming(path, {.editStart = kOriginalEditStart + leadingCrop, .editLength = frameCount});
      return ao::test::TempFile{bytes, ".m4a"};
    }

    Samples readThroughEof(AacDecoderSession& decoder, std::size_t firstFrame)
    {
      auto samples = Samples{};
      bool ended = false;

      for (std::int32_t read = 0; read < 128 && !ended; ++read)
      {
        auto const block = ao::test::requireValue(decoder.readNextBlock());
        CAPTURE(block.firstFrameIndex, block.frames);
        // The last nonempty block must carry EOF, not a subsequent empty block.
        REQUIRE(block.frames > 0);
        REQUIRE(block.bytes.size() == block.frames * sizeof(std::int16_t));
        CHECK(block.firstFrameIndex == firstFrame + samples.size());
        appendSamples(samples, block.bytes);
        ended = block.endOfStream;
      }

      REQUIRE(ended);
      checkStableEof(decoder);
      return samples;
    }

    void checkPcm(SampleView actual, std::size_t firstFrame, SampleView expected, double errorLimit)
    {
      CAPTURE(firstFrame, expected.size());
      REQUIRE(actual.size() >= firstFrame + expected.size());
      actual = actual.subspan(firstFrame, expected.size());
      double errorEnergy = 0.0;
      double signalEnergy = 0.0;

      for (std::size_t frame = 0; frame < expected.size(); ++frame)
      {
        auto const target = static_cast<double>(expected[frame]);
        auto const delta = actual[frame] - target;
        signalEnergy += target * target;
        errorEnergy += delta * delta;
      }

      REQUIRE(signalEnergy > 0.0);
      CHECK(std::sqrt(errorEnergy / signalEnergy) < errorLimit);
    }

    Samples decodeSignal(std::filesystem::path const& path, std::chrono::milliseconds duration)
    {
      auto const decoderPtr = ao::test::requireValue(AacDecoderSession::open(path, SampleEncoding::Signed16Le));
      auto const info = decoderPtr->streamInfo();
      CHECK(info.duration == duration);
      REQUIRE(info.sourceFormat.sampleRate == 48000);
      REQUIRE(info.sourceFormat.channels == 1);
      return readThroughEof(*decoderPtr, 0);
    }

    Samples decodeNativeSignal(std::filesystem::path const& path)
    {
      auto bytes = readFileBytes(path);
      ao::test::mp4::disableAacEdit(bytes);
      auto const nativeFile = ao::test::TempFile{bytes, ".m4a"};
      auto samples = decodeSignal(nativeFile.path, std::chrono::milliseconds{1076});
      REQUIRE(samples.size() == kNativeFrames);
      return samples;
    }

    void checkDecodedPresentation(std::filesystem::path const& path,
                                  SampleView source,
                                  std::size_t crop,
                                  std::chrono::milliseconds duration)
    {
      auto const samples = decodeSignal(path, duration);
      auto const frames = kProgramFrames - crop;
      CHECK(samples.size() == frames);
      auto const head = source.subspan(crop, kWindowFrames);
      auto const middle = source.subspan(kPairedWindowFrames + crop, kWindowFrames);
      auto const tail = source.last(kTailFrames);
      checkPcm(samples, 0, head, kSourceErrorLimit);
      checkPcm(samples, kMiddleFrame, middle, kSourceErrorLimit);
      checkPcm(samples, frames - kTailFrames, tail, kSourceErrorLimit);
      // The edge samples themselves are active; a window average alone can hide one zero sample.
      CHECK(std::abs(samples.front() - head.front()) < std::abs(head.front()) / 2);
      CHECK(std::abs(samples[frames - 1] - tail.back()) < std::abs(tail.back()) / 2);
    }

    void checkPresentationSeeks(std::filesystem::path const& path,
                                SampleView source,
                                std::size_t crop,
                                std::chrono::milliseconds tailOffset,
                                std::size_t tailFrame,
                                std::chrono::milliseconds endOffset)
    {
      auto const decoderPtr = ao::test::requireValue(AacDecoderSession::open(path, SampleEncoding::Signed16Le));
      auto const uninterrupted = readThroughEof(*decoderPtr, 0);
      auto const frames = kProgramFrames - crop;
      REQUIRE(uninterrupted.size() >= frames);
      auto const presentation = SampleView{uninterrupted}.first(frames);

      REQUIRE(decoderPtr->seek(std::chrono::milliseconds{500}));
      auto const middle = readThroughEof(*decoderPtr, kMiddleFrame);
      CHECK(middle.size() == frames - kMiddleFrame);
      checkPcm(middle, 0, source.subspan(kPairedWindowFrames + crop, kWindowFrames), kSourceErrorLimit);
      checkPcm(middle, 0, presentation.subspan(kMiddleFrame), kSeekErrorLimit);

      // The end seek must retire an active read position, not just leave natural EOF alone.
      REQUIRE(decoderPtr->seek(std::chrono::milliseconds{0}));
      auto const first = ao::test::requireValue(decoderPtr->readNextBlock());
      REQUIRE(first.frames > 0);
      CHECK(first.firstFrameIndex == 0);
      REQUIRE(decoderPtr->seek(endOffset));
      checkStableEof(*decoderPtr);

      REQUIRE(decoderPtr->seek(tailOffset));
      auto const tail = readThroughEof(*decoderPtr, tailFrame);
      CHECK(tail.size() == frames - tailFrame);
      checkPcm(tail, 0, source.last(frames - tailFrame), kSourceErrorLimit);
      checkPcm(tail, 0, presentation.subspan(tailFrame), kSeekErrorLimit);
    }
  } // namespace

  TEST_CASE("AacDecoderSession - AAC presentation decodes the selected program from first to last frame")
  {
    auto const original = ao::test::testInputPath(kSignalFixture);
    auto const source = loadSourceWindows();

    SECTION("Original edit")
    {
      checkDecodedPresentation(original, source, 0, std::chrono::milliseconds{1055});
    }

    SECTION("Same access units with the first 512 program frames cropped")
    {
      auto const cropped = withEdit(original, kCropFrames, kProgramFrames - kCropFrames);
      checkDecodedPresentation(cropped.path, source, kCropFrames, std::chrono::milliseconds{1044});
    }
  }

  TEST_CASE("AacDecoderSession - AAC presentation preserves PCM under an exact alternate timescale")
  {
    auto const original = ao::test::testInputPath(kSignalFixture);
    auto const variant = ao::test::TempFile{signalWithTiming(original, kAlternateTiming), ".m4a"};
    constexpr auto kDuration = std::chrono::milliseconds{1055};
    auto const originalPcm = decodeSignal(original, kDuration);
    auto const alternatePcm = decodeSignal(variant.path, kDuration);
    CHECK(alternatePcm.size() == kProgramFrames);
    CHECK(std::ranges::equal(alternatePcm, originalPcm));
  }

  TEST_CASE("AacDecoderSession - AAC presentation falls back to native PCM when timing does not fit PCM frames")
  {
    auto const original = ao::test::testInputPath(kSignalFixture);
    auto timing = kAlternateTiming;
    auto nativeDuration = std::chrono::milliseconds{1076};

    SECTION("Fractional full-packet duration in media ticks")
    {
      // 1920 is the truncated packet duration at 90001 Hz. The one-second edit
      // still has integral PCM endpoints, so those cannot reject it first.
      timing.mediaScale = 90001;
      timing.movieScale = 1000;
      timing.editStart = 0;
      timing.editLength = 1000;
    }

    SECTION("Incorrect regular packet duration on an exact clock")
    {
      ++timing.regularDelta;
    }

    SECTION("Final packet duration exceeds the full-packet duration")
    {
      timing.lastDelta = timing.regularDelta + 1;
      nativeDuration = std::chrono::milliseconds{1088};
    }

    SECTION("Fractional first frame with integral edit length")
    {
      ++timing.editStart;
      timing.editLength = 94935; // A multiple of 15 that keeps the edit in bounds.
    }

    SECTION("Fractional exclusive end with integral first frame")
    {
      --timing.editLength;
    }

    auto const bytes = signalWithTiming(original, timing);
    // These edits must reach the PCM timing check, not be rejected as invalid MP4 edits.
    auto const demuxer =
      ao::test::requireValue(media::mp4::Demuxer::parse(std::as_bytes(std::span<std::uint8_t const>{bytes}), "mp4a"));
    REQUIRE(demuxer.presentationEdit());
    auto const variant = ao::test::TempFile{bytes, ".m4a"};
    auto const nativePcm = decodeNativeSignal(original);
    auto const actualPcm = decodeSignal(variant.path, nativeDuration);
    CHECK(std::ranges::equal(actualPcm, nativePcm));
  }

  TEST_CASE("AacDecoderSession - AAC presentation honors an in-bounds millisecond edit at its declared extent")
  {
    auto const original = ao::test::testInputPath(kSignalFixture);
    constexpr auto kExactTailFrames = kProgramFrames - kCropFrames;
    constexpr std::uint32_t kExactInteriorFrames = 50080;
    constexpr std::uint32_t kMillisecondEditFrames = 50112;
    constexpr auto kDuration = std::chrono::milliseconds{1044};
    auto const tail = withEdit(original, kCropFrames, kExactTailFrames);
    auto const interior = withEdit(original, kCropFrames, kExactInteriorFrames);
    auto const rounded = ao::test::TempFile{
      signalWithTiming(
        original, {.movieScale = 1000, .editStart = kOriginalEditStart + kCropFrames, .editLength = 1044}),
      ".m4a"};

    auto const tailPcm = decodeSignal(tail.path, kDuration);
    auto const interiorPcm = decodeSignal(interior.path, std::chrono::milliseconds{1043});
    auto const roundedPcm = decodeSignal(rounded.path, kDuration);
    REQUIRE(tailPcm.size() == kExactTailFrames);
    REQUIRE(interiorPcm.size() == kExactInteriorFrames);
    REQUIRE(roundedPcm.size() == kMillisecondEditFrames);
    // The same declaration floors the tail edit by 16 frames and ceils the
    // interior edit by 32. The decoder cannot infer either intended endpoint.
    CHECK(std::ranges::equal(roundedPcm, SampleView{tailPcm}.first(kMillisecondEditFrames)));
    CHECK(std::ranges::equal(interiorPcm, SampleView{roundedPcm}.first(kExactInteriorFrames)));
  }

  TEST_CASE("AacDecoderSession - AAC presentation falls back when a millisecond edit overruns media timing")
  {
    auto const original = ao::test::testInputPath(kSignalFixture);
    // The declared end is 51696: beyond the media end (51664), but within the
    // physical decoded extent. Reject the entire edit rather than clamping it.
    auto const rounded = ao::test::TempFile{
      signalWithTiming(
        original, {.movieScale = 1000, .editStart = kOriginalEditStart + kCropFrames, .editLength = 1045}),
      ".m4a"};
    auto const nativePcm = decodeNativeSignal(original);
    auto const actualPcm = decodeSignal(rounded.path, std::chrono::milliseconds{1076});
    CHECK(std::ranges::equal(actualPcm, nativePcm));
  }

  TEST_CASE("AacDecoderSession - AAC presentation seeks land in program PCM and recover from EOF")
  {
    auto const original = ao::test::testInputPath(kSignalFixture);
    auto const source = loadSourceWindows();

    SECTION("Original edit")
    {
      auto const tailOffset = std::chrono::milliseconds{1053};
      checkPresentationSeeks(original, source, 0, tailOffset, 50544, std::chrono::milliseconds{1055});
    }

    SECTION("Same access units with the first 512 program frames cropped")
    {
      auto const cropped = withEdit(original, kCropFrames, kProgramFrames - kCropFrames);
      auto const tailOffset = std::chrono::milliseconds{1042};
      // The published 1044 ms is an end request even though sequential PCM has 16 more frames.
      checkPresentationSeeks(cropped.path, source, kCropFrames, tailOffset, 50016, std::chrono::milliseconds{1044});
    }
  }

  TEST_CASE("AacDecoderSession - AAC presentation exposes a sub-millisecond interior edit at zero")
  {
    auto const original = ao::test::testInputPath(kSignalFixture);
    auto const source = loadSourceWindows();
    constexpr std::uint32_t kShortFrames = 32;
    auto const edited = withEdit(original, kMiddleFrame, kShortFrames);
    auto const originalDecoderPtr =
      ao::test::requireValue(AacDecoderSession::open(original, SampleEncoding::Signed16Le));
    auto const uninterrupted = readThroughEof(*originalDecoderPtr, 0);
    REQUIRE(uninterrupted.size() >= kMiddleFrame + kShortFrames);
    auto const originalExcerpt = SampleView{uninterrupted}.subspan(kMiddleFrame, kShortFrames);
    auto const sourceExcerpt = SampleView{source}.subspan(kPairedWindowFrames, kShortFrames);

    auto const decoderPtr = ao::test::requireValue(AacDecoderSession::open(edited.path, SampleEncoding::Signed16Le));
    CHECK(decoderPtr->streamInfo().duration == std::chrono::milliseconds{0});
    auto const checkExcerpt = [&]
    {
      auto const samples = readThroughEof(*decoderPtr, 0);
      CHECK(samples.size() == kShortFrames);
      checkPcm(samples, 0, sourceExcerpt, kSourceErrorLimit);
      checkPcm(samples, 0, originalExcerpt, kSeekErrorLimit);
    };

    checkExcerpt();
    REQUIRE(decoderPtr->seek(std::chrono::milliseconds{0}));
    checkExcerpt();
    REQUIRE(decoderPtr->seek(std::chrono::milliseconds{0}));
    REQUIRE(decoderPtr->seek(std::chrono::milliseconds{1}));
    checkStableEof(*decoderPtr);
  }
} // namespace ao::audio::test
