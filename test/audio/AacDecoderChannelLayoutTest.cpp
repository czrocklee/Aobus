// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "AacNativeTestSupport.h"
#include "DecoderTestSupport.h"
#include "lib/audio/AacDecoderSession.h"
#include "lib/audio/DecoderFactory.h"
#include "test/TestFixtureSupport.h"
#include "test/audio/AudioFixtureSupport.h"
#include "test/media/mp4/TestAtoms.h"
#include <ao/AudioCodec.h>
#include <ao/audio/ChannelLayoutEvidence.h>
#include <ao/audio/DecodedStreamInfo.h>
#include <ao/audio/PcmBlock.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>
#include <ao/media/mp4/Demuxer.h>
#include <ao/utility/ByteView.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fdk-aac/FDK_audio.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#ifdef __linux__
#include <ao/Error.h>

#include <stop_token>
#endif

namespace ao::audio::test
{
  namespace
  {
    // Geometry of the retained aac-layout fixtures as measured by the pinned
    // FDK-AAC 2.0.3 harness: 13 raw packets, 1024 PCM frames per packet.
    constexpr std::uint32_t kAacFixtureSampleRate = 48000;
    constexpr std::uint64_t kAacFramesPerPacket = 1024;
    constexpr std::uint32_t kAacPacketCount = 13;
    constexpr std::uint64_t kAacTotalFrames = 13312;
    // elst in the retained layout files: start at media frame 1024 and
    // present 12288 frames, with movie and media clocks both at 48 kHz.
    constexpr std::uint32_t kLayoutMediaStart = 1024;
    constexpr auto kLayoutPresentationDuration = std::chrono::milliseconds{256};
    constexpr std::uint32_t kMdatPayloadOffset = 8;
    constexpr auto kAdaptedEncodings = std::to_array({SampleEncoding::Signed24PackedLe,
                                                      SampleEncoding::Signed24In32Le,
                                                      SampleEncoding::Signed32Le,
                                                      SampleEncoding::Float32Le});

    constexpr auto kDrcFixture = std::string_view{"aac-seek/lc-drc.m4a"};
    constexpr std::uint32_t kDrcCodedPackets = 30;
    // The retained file has one edit selecting [0, 30720) at 48 kHz.
    constexpr std::uint64_t kDrcProgramFrames = 30720;
    constexpr auto kDrcDuration = std::chrono::milliseconds{640};
    constexpr auto kNativeFramePastDrcOnset = 17 * kAacFramesPerPacket;

    struct AacLayoutCase final
    {
      std::string_view fixtureName;
      std::uint8_t channels;
      std::uint32_t speakerMask;
      ChannelLayoutOrigin origin;
      std::array<std::int16_t, 32> goldenWindow;
      std::size_t goldenPacketNonzeroSamples;
    };

    // Literal references from the independent x86-64 FDK-AAC 2.0.3 harness
    // (mapping 1, downmix and channel extension disabled), without Aobus code.
    // Cross-implementation windows allow one native s16 LSB; complete same-host
    // native PCM, adaptation and nonzero counts remain exact.
    constexpr auto kAacLayoutCases = std::to_array<AacLayoutCase>({
      {
        .fixtureName = "aac-layout/mono.m4a",
        .channels = 1,
        .speakerMask = 0x4,
        .origin = ChannelLayoutOrigin::Identified,
        .goldenWindow = {6, 5, 4, 5, 5, 4, 5, 6, 5, 4, 4, 4, 4, 4,  3,  2,
                         2, 3, 3, 2, 3, 4, 3, 2, 1, 0, 0, 1, 1, -2, -3, 0},
        .goldenPacketNonzeroSamples = 990,
      },
      {
        .fixtureName = "aac-layout/stereo.m4a",
        .channels = 2,
        .speakerMask = 0x3,
        .origin = ChannelLayoutOrigin::Identified,
        .goldenWindow = {16, 386, 18, 371, 22, 356, 25, 342, 26, 325, 26, 309, 26, 290, 22, 269,
                         20, 244, 23, 216, 25, 183, 24, 149, 25, 112, 29, 75,  28, 39,  26, 4},
        .goldenPacketNonzeroSamples = 2046,
      },
      {
        .fixtureName = "aac-layout/front3.m4a",
        .channels = 3,
        .speakerMask = 0x7,
        .origin = ChannelLayoutOrigin::Identified,
        .goldenWindow = {17, 146, -4, 18, 125, -3, 21, 107, -4, 24, 89, -5, 24, 73, -4, 24,
                         58, -3,  25, 44, -2,  22, 30, 0,   20, 15, 0,  24, -1, 0,  26, -18},
        .goldenPacketNonzeroSamples = 3039,
      },
      {
        .fixtureName = "aac-layout/back3.m4a",
        .channels = 3,
        .speakerMask = 0x103,
        .origin = ChannelLayoutOrigin::Identified,
        .goldenWindow = {16,  386, -5, 18,  371, -5, 22,  356, -4, 25,  342, -4, 26,  325, -3, 26,
                         309, -2,  26, 290, -2,  22, 269, 0,   20, 244, 1,   23, 216, 0,   25, 183},
        .goldenPacketNonzeroSamples = 3012,
      },
      {
        .fixtureName = "aac-layout/quad.m4a",
        .channels = 4,
        .speakerMask = 0x33,
        .origin = ChannelLayoutOrigin::Identified,
        .goldenWindow = {16, 386, 46, -85,  18, 371, 43, -101, 22, 356, 41, -115, 25, 342, 38, -129,
                         26, 325, 37, -140, 26, 309, 38, -145, 26, 290, 40, -150, 22, 269, 43, -152},
        .goldenPacketNonzeroSamples = 4091,
      },
      {
        .fixtureName = "aac-layout/back51.m4a",
        .channels = 6,
        .speakerMask = 0x3F,
        .origin = ChannelLayoutOrigin::Identified,
        .goldenWindow = {17, 146, -4, 54, 33, 49, 18, 125, -3, 53, 28, 27, 21, 107, -4, 53,
                         31, 7,   24, 89, -5, 52, 35, -19, 24, 73, -4, 51, 29, -44, 24, 58},
        .goldenPacketNonzeroSamples = 6097,
      },
      {
        .fixtureName = "aac-layout/surround71.m4a",
        .channels = 8,
        .speakerMask = 0x0,
        .origin = ChannelLayoutOrigin::Unknown,
        .goldenWindow = {17, 146, -4, 54, 33, 49, 16, -13, 18, 125, -3, 53, 28, 27,  30, -47,
                         21, 107, -4, 53, 31, 7,  43, -71, 24, 89,  -5, 52, 35, -19, 59, -96},
        .goldenPacketNonzeroSamples = 8143,
      },
      {
        .fixtureName = "aac-layout/wide71.m4a",
        .channels = 8,
        .speakerMask = 0x0,
        .origin = ChannelLayoutOrigin::Unknown,
        .goldenWindow = {17, 146, -4, 54, 33, 49, 16, -13, 18, 125, -3, 53, 28, 27,  30, -47,
                         21, 107, -4, 53, 31, 7,  43, -71, 24, 89,  -5, 52, 35, -19, 59, -96},
        .goldenPacketNonzeroSamples = 8143,
      },
    });

    ao::test::TempFile editLessFixture(std::string_view fixtureName)
    {
      auto fileData = readFileBytes(requireAudioFixture(fixtureName));
      ao::test::mp4::disableAacEdit(fileData);
      return ao::test::TempFile{fileData, ".m4a"};
    }

    std::vector<std::uint8_t> copyBytes(std::span<std::byte const> bytes)
    {
      auto const* const begin = utility::bytes::unsignedCharData(bytes);
      return {begin, begin + bytes.size()};
    }

    std::vector<std::int16_t> copySigned16LeSamples(std::span<std::byte const> bytes)
    {
      REQUIRE(bytes.size() % sizeof(std::int16_t) == 0);
      auto const sampleCount = bytes.size() / sizeof(std::int16_t);
      auto samples = std::vector<std::int16_t>(sampleCount);

      for (std::size_t index = 0; index < sampleCount; ++index)
      {
        samples[index] = readSigned16LePcmSample(bytes, index);
      }

      return samples;
    }

    NativeAacPcm decodeNativeFixture(std::string_view fixtureName)
    {
      return decodeNativeMp4(readFileBytes(requireAudioFixture(fixtureName)), NativeAacExtent::CodedPackets);
    }

    struct FixturePackets final
    {
      std::vector<std::uint8_t> table;
      std::vector<std::uint8_t> payload;
      std::uint32_t count = 0;
    };

    FixturePackets remuxFixturePackets(std::string_view name, std::uint32_t rate, std::uint32_t copies)
    {
      auto const fileData = readFileBytes(requireAudioFixture(name));
      auto const demuxerRes =
        media::mp4::Demuxer::parse(utility::bytes::view(std::span<std::uint8_t const>{fileData}), "mp4a");
      REQUIRE(demuxerRes);
      REQUIRE(demuxerRes->sampleCount() > 0);
      auto const count = demuxerRes->sampleCount() * copies;
      auto const cookie = copyBytes(demuxerRes->magicCookie());
      auto config = std::vector<std::uint8_t>{0, 0, 0, 0, 5, static_cast<std::uint8_t>(cookie.size())};
      config.append_range(cookie);
      auto table = ao::test::mp4::makeStsdAtom("mp4a", ao::test::mp4::makeAtom("esds", config), rate);
      auto sizes = std::vector<std::uint8_t>(8, 0);
      ao::test::mp4::appendBe32(sizes, count);
      auto payload = std::vector<std::uint8_t>{};

      for (std::uint32_t index = 0; index < count; ++index)
      {
        auto const packet = copyBytes(demuxerRes->samplePayload(index % demuxerRes->sampleCount()));
        ao::test::mp4::appendBe32(sizes, static_cast<std::uint32_t>(packet.size()));
        payload.append_range(packet);
      }

      ao::test::mp4::addAtom(table, "stsz", sizes);
      table.append_range(ao::test::mp4::makeStscAtom(count));
      table.append_range(ao::test::mp4::makeStcoAtom(kMdatPayloadOffset));
      return {.table = std::move(table), .payload = std::move(payload), .count = count};
    }

#ifdef __linux__
    constexpr std::uint32_t kRewindFixturePackets = 800;

    std::vector<std::uint8_t> heRewindFixture()
    {
      auto [table, payload, count] = remuxFixturePackets("aac-seek/he-single-rate.m4a", 32000, 10);
      REQUIRE(count == kRewindFixturePackets);
      table.append_range(ao::test::mp4::makeSttsAtom(count, 1024));
      auto data = ao::test::mp4::makeAtom("mdat", payload);
      auto const track =
        ao::test::mp4::makeTrackAtom("soun", ao::test::mp4::makeAtom("stbl", table), 32000, count * 1024);
      ao::test::mp4::addAtom(data, "moov", track);
      return data;
    }
#endif

    // Remux unchanged access units under either a millisecond track clock or
    // no packet timing at all. The original fixture remains the native oracle.
    std::vector<std::uint8_t> stereoFixtureWithTiming(bool hasTiming)
    {
      auto [table, payload, count] = remuxFixturePackets("aac-layout/stereo.m4a", kAacFixtureSampleRate, 1);
      REQUIRE(count == kAacPacketCount);

      if (hasTiming)
      {
        // Each three 1024-frame packets take exactly 64 ms at 48 kHz.
        auto timing = std::vector<std::uint8_t>(4, 0);
        ao::test::mp4::appendBe32(timing, kAacPacketCount);

        for (std::uint32_t index = 0; index < kAacPacketCount; ++index)
        {
          ao::test::mp4::appendBe32(timing, 1);
          ao::test::mp4::appendBe32(timing, index % 3 == 1 ? 22 : 21);
        }

        ao::test::mp4::addAtom(table, "stts", timing);
      }

      auto data = ao::test::mp4::makeAtom("mdat", payload);
      auto const track =
        ao::test::mp4::makeTrackAtom("soun", ao::test::mp4::makeAtom("stbl", table), 1000, hasTiming ? 277 : 0);
      ao::test::mp4::addAtom(data, "moov", track);
      return data;
    }

    std::vector<std::uint8_t> drcFixtureWithExplicitSbrAbsence()
    {
      // Add the ASC sync extension with sbrPresentFlag=0. Only the ASC and
      // its enclosing lengths change; mdat precedes moov so stco stays valid.
      // These are byte offsets in the exact checked-in fixture.
      constexpr auto kExtension = std::to_array<std::uint8_t>({0x56, 0xE5, 0x00});
      constexpr auto kExtensionSize = static_cast<std::uint32_t>(kExtension.size());
      constexpr auto kAtomSizes = std::to_array<std::pair<std::size_t, std::uint32_t>>({
        {10284, 835}, // moov
        {10400, 658}, // trak
        {10536, 522}, // mdia
        {10621, 437}, // minf
        {10681, 377}, // stbl
        {10689, 103}, // stsd
        {10705, 87},  // mp4a
        {10741, 51},  // esds
      });
      // Final byte of each four-byte MPEG-4 descriptor length.
      constexpr auto kDescriptorLengths =
        std::to_array<std::pair<std::size_t, std::uint8_t>>({{10757, 34}, {10765, 20}, {10783, 2}});
      auto data = readFileBytes(requireAudioFixture(kDrcFixture));
      REQUIRE(data.size() == 11119);
      auto const bytes = std::span<std::uint8_t>{data};

      for (auto const& [offset, size] : kAtomSizes)
      {
        ao::test::mp4::replaceBe32(bytes, offset, size, size + kExtensionSize);
      }

      for (auto const& [offset, size] : kDescriptorLengths)
      {
        CAPTURE(offset);
        REQUIRE(data[offset] == size);
        data[offset] = static_cast<std::uint8_t>(size + kExtensionSize);
      }

      constexpr auto kOriginalAsc = std::to_array<std::uint8_t>({0x11, 0x90});
      REQUIRE(std::ranges::equal(bytes.subspan(10784, kOriginalAsc.size()), kOriginalAsc));
      data.insert(data.begin() + 10786, kExtension.begin(), kExtension.end());

      auto const demuxerRes = media::mp4::Demuxer::parse(std::as_bytes(std::span<std::uint8_t const>{data}), "mp4a");
      REQUIRE(demuxerRes);
      auto const optEdit = demuxerRes->presentationEdit();
      REQUIRE(optEdit);
      REQUIRE(optEdit->firstTime == 0);
      REQUIRE(optEdit->duration == kDrcProgramFrames);
      return data;
    }

    void requireEditedDrcGeometry(NativeAacPcm const& native, ::AUDIO_OBJECT_TYPE extAot)
    {
      REQUIRE(native.aot == ::AOT_AAC_LC);
      REQUIRE(native.extAot == extAot);
      REQUIRE(native.sampleRate == kAacFixtureSampleRate);
      REQUIRE(native.framesPerPacket == kAacFramesPerPacket);
      REQUIRE(native.channels == 2);
      REQUIRE(native.addedDelayFrames > 0);
      REQUIRE(native.codedPackets == kDrcCodedPackets);
      REQUIRE(native.packets.size() > native.codedPackets);
    }

    PcmBlock checkEditedDrcBlock(AacDecoderSession& decoder, NativeAacPcm const& native, std::uint64_t frame)
    {
      CAPTURE(frame, native.addedDelayFrames);
      REQUIRE(frame < kDrcProgramFrames);
      auto const nativeFrame = frame + native.addedDelayFrames;
      auto const packetOffset = nativeFrame % native.framesPerPacket;
      auto const frames = std::min(native.framesPerPacket - packetOffset, kDrcProgramFrames - frame);
      auto const packet = nativeFrame / native.framesPerPacket;
      REQUIRE(packet < native.packets.size());
      auto const expected = std::span<std::int16_t const>{native.packets[packet]}.subspan(
        packetOffset * native.channels, frames * native.channels);
      auto const block = ao::test::requireValue(decoder.readNextBlock());
      CHECK(block.firstFrameIndex == frame);
      REQUIRE(block.frames == frames);
      REQUIRE(block.bytes.size() == expected.size() * sizeof(std::int16_t));
      CHECK(std::ranges::equal(copySigned16LeSamples(block.bytes), expected));
      CHECK(block.endOfStream == (frame + frames == kDrcProgramFrames));
      return block;
    }

    void checkEditedDrcRange(AacDecoderSession& decoder,
                             NativeAacPcm const& native,
                             std::uint64_t firstFrame,
                             std::uint64_t endFrame = kDrcProgramFrames)
    {
      auto frame = firstFrame;

      while (frame < endFrame)
      {
        frame += checkEditedDrcBlock(decoder, native, frame).frames;
      }

      REQUIRE(frame == endFrame);

      if (endFrame == kDrcProgramFrames)
      {
        checkStableEof(decoder);
      }
    }

    constexpr std::uint64_t kDrcFramesPerMillisecond = kAacFixtureSampleRate / 1000U;

    std::uint64_t drcFrameAt(std::chrono::milliseconds offset)
    {
      return static_cast<std::uint64_t>(offset.count()) * kDrcFramesPerMillisecond;
    }

    std::chrono::milliseconds ceilDrcOffset(std::uint64_t frame)
    {
      return std::chrono::milliseconds{(frame + kDrcFramesPerMillisecond - 1U) / kDrcFramesPerMillisecond};
    }

    void requireNativeFixtureGeometry(NativeAacPcm const& native, std::uint8_t channels)
    {
      REQUIRE(native.sampleRate == kAacFixtureSampleRate);
      REQUIRE(native.framesPerPacket == kAacFramesPerPacket);
      REQUIRE(native.channels == channels);
      REQUIRE(native.packets.size() == kAacPacketCount);
    }

    std::span<std::int16_t const> firstPresentedSamples(NativeAacPcm const& native)
    {
      // The first presented block is the rest of the native packet that
      // contains media frame 1024 after FDK's own delay, not raw packet zero.
      auto const rawStart = kLayoutMediaStart + native.addedDelayFrames;
      auto const packet = rawStart / native.framesPerPacket;
      auto const frameOffset = static_cast<std::size_t>(rawStart % native.framesPerPacket);
      REQUIRE(packet < native.packets.size());
      return std::span<std::int16_t const>{native.packets[packet]}.subspan(frameOffset * native.channels);
    }

    std::uint32_t goldenPacketIndex(NativeAacPcm const& native)
    {
      REQUIRE((native.addedDelayFrames == 720 || native.addedDelayFrames == 1744));
      // The known fixture window starts 304 frames after native added delay.
      // This test coordinate is not product delay or edit-list trimming.
      auto const goldenFrame = static_cast<std::uint64_t>(native.addedDelayFrames) + 304U;
      REQUIRE(goldenFrame % kAacFramesPerPacket == 0);
      auto const packetIndex = goldenFrame / kAacFramesPerPacket;
      REQUIRE(packetIndex < native.packets.size());
      return static_cast<std::uint32_t>(packetIndex);
    }

    std::size_t nonzeroSampleCount(std::vector<std::int16_t> const& samples)
    {
      return static_cast<std::size_t>(
        std::ranges::count_if(samples, [](std::int16_t const sample) { return sample != 0; }));
    }

    float readFloat32LePcmSample(std::span<std::byte const> bytes, std::size_t index)
    {
      REQUIRE(index < bytes.size() / sizeof(float));
      auto const offset = index * 4U;
      auto const bits = static_cast<std::uint32_t>(bytes[offset]) |
                        (static_cast<std::uint32_t>(bytes[offset + 1U]) << 8U) |
                        (static_cast<std::uint32_t>(bytes[offset + 2U]) << 16U) |
                        (static_cast<std::uint32_t>(bytes[offset + 3U]) << 24U);
      return std::bit_cast<float>(bits);
    }

    void checkReadyInfo(DecodedStreamInfo const& info, AacLayoutCase const& testCase)
    {
      CHECK(info.codec == AudioCodec::Aac);
      CHECK(info.isLossy);
      CHECK(info.sourceFormat.sampleRate == kAacFixtureSampleRate);
      CHECK(info.sourceFormat.channels == testCase.channels);
      CHECK(info.sourceFormat.precisionBits == 16);
      CHECK(info.sourceFormat.sampleKind == SampleKind::Integer);
      CHECK(info.sourceFormat.speakerMask == testCase.speakerMask);
      CHECK(info.outputFormat.sampleRate == kAacFixtureSampleRate);
      CHECK(info.outputFormat.channels == testCase.channels);
      CHECK(info.outputFormat.speakerMask == testCase.speakerMask);
      CHECK(info.outputFormat.encoding == SampleEncoding::Signed16Le);
      CHECK(info.sourceChannelLayout.origin == testCase.origin);
      CHECK(info.duration == kLayoutPresentationDuration);
    }

    bool isReferenceGoldenSampleWithinOneLsb(std::int16_t actual, std::int16_t expected) noexcept
    {
      // Widen before subtraction: the full int16 difference range fits int32.
      auto const delta = static_cast<std::int32_t>(actual) - static_cast<std::int32_t>(expected);
      return delta >= -1 && delta <= 1;
    }

    bool isAdaptedSampleEqual(SampleEncoding const encoding,
                              std::span<std::byte const> bytes,
                              std::size_t index,
                              std::int16_t baseSample)
    {
      switch (encoding)
      {
        case SampleEncoding::Signed24PackedLe:
          return readSigned24PackedLePcmSample(bytes, index) == static_cast<std::int64_t>(baseSample) * 256;
        case SampleEncoding::Signed24In32Le:
          return readSigned32LePcmSample(bytes, index) == static_cast<std::int64_t>(baseSample) * 256;
        case SampleEncoding::Signed32Le:
          return readSigned32LePcmSample(bytes, index) == static_cast<std::int64_t>(baseSample) * 65536;
        case SampleEncoding::Float32Le:
          return readFloat32LePcmSample(bytes, index) == static_cast<float>(baseSample) / 32768.0F;
        case SampleEncoding::Signed16Le:
        case SampleEncoding::Unknown: break;
      }

      return false;
    }

    void checkAdaptedSamples(SampleEncoding encoding,
                             std::span<std::byte const> bytes,
                             std::span<std::int16_t const> native)
    {
      REQUIRE(bytes.size() == native.size() * bytesPerSample(encoding));

      for (std::size_t index = 0; index < native.size(); ++index)
      {
        if (!isAdaptedSampleEqual(encoding, bytes, index, native[index]))
        {
          CAPTURE(index, native[index]);
          FAIL_CHECK("Output differs from the adapted native signed-16 sample");
          return;
        }
      }
    }
  } // namespace

  TEST_CASE("AacDecoderSession - ready info publishes the final native channel identity before the first read")
  {
    for (auto const& testCase : kAacLayoutCases)
    {
      CAPTURE(testCase.fixtureName);
      auto const testFile = requireAudioFixture(testCase.fixtureName);
      auto const native = decodeNativeFixture(testCase.fixtureName);
      requireNativeFixtureGeometry(native, testCase.channels);

      auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(testFile, SampleEncoding::Signed16Le));
      auto& decoder = *decoderPtr;
      auto const info = decoder.streamInfo();
      checkReadyInfo(info, testCase);

      // Inspection neither consumes nor mutates the first presented block.
      CHECK(decoder.streamInfo() == info);

      auto const expected = firstPresentedSamples(native);
      auto const blockRes = decoder.readNextBlock();
      REQUIRE(blockRes);
      CHECK(blockRes->frames == expected.size() / native.channels);
      CHECK(blockRes->firstFrameIndex == 0);
      CHECK_FALSE(blockRes->endOfStream);
      CHECK(std::ranges::equal(copySigned16LeSamples(blockRes->bytes), expected));

      // An explicit natural request and the factory publish the same identity.
      auto const nulloptPtr = ao::test::requireValue(AacDecoderSession::open(testFile, std::nullopt));
      CHECK(nulloptPtr->streamInfo() == info);
      auto const factoryPtr = ao::test::requireValue(openDecoderSession(testFile, std::nullopt));
      CHECK(factoryPtr->streamInfo() == info);
    }
  }

  TEST_CASE("AacDecoderSession - output encodings adapt the first presented multichannel block exactly")
  {
    constexpr auto kFixture = "aac-layout/back51.m4a";
    auto const testFile = requireAudioFixture(kFixture);
    auto const native = decodeNativeFixture(kFixture);
    requireNativeFixtureGeometry(native, 6);
    auto const expected = firstPresentedSamples(native);
    REQUIRE(std::ranges::any_of(expected, [](auto sample) { return sample != 0; }));

    for (auto const encoding : kAdaptedEncodings)
    {
      CAPTURE(sampleEncodingName(encoding));
      auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(testFile, encoding));
      auto const format = decoderPtr->streamInfo().outputFormat;
      CHECK(format.encoding == encoding);
      CHECK(format.channels == native.channels);
      CHECK(format.speakerMask == 0x3F);

      auto const block = ao::test::requireValue(decoderPtr->readNextBlock());
      CHECK(block.firstFrameIndex == 0);
      CHECK(block.frames == expected.size() / native.channels);
      CHECK_FALSE(block.endOfStream);
      checkAdaptedSamples(encoding, block.bytes, expected);
    }
  }

  TEST_CASE("AacDecoderSession - contiguous edit-less fixture packets match independent native PCM")
  {
    for (auto const& testCase : kAacLayoutCases)
    {
      CAPTURE(testCase.fixtureName);
      auto const rawFile = editLessFixture(testCase.fixtureName);
      auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(rawFile.path, SampleEncoding::Signed16Le));
      auto& decoder = *decoderPtr;
      auto const info = decoder.streamInfo();
      auto const native = decodeNativeFixture(testCase.fixtureName);
      requireNativeFixtureGeometry(native, testCase.channels);

      std::uint64_t totalFrames = 0;

      for (std::uint32_t packetIndex = 0; packetIndex < kAacPacketCount; ++packetIndex)
      {
        CAPTURE(packetIndex);
        auto const blockRes = decoder.readNextBlock();
        REQUIRE(blockRes);
        CHECK(blockRes->frames == kAacFramesPerPacket);
        CHECK(blockRes->firstFrameIndex == static_cast<std::uint64_t>(packetIndex) * kAacFramesPerPacket);
        CHECK(blockRes->endOfStream == (packetIndex + 1U == kAacPacketCount));
        REQUIRE(blockRes->bytes.size() ==
                static_cast<std::size_t>(blockRes->frames) * testCase.channels * sizeof(std::int16_t));
        auto const samples = copySigned16LeSamples(blockRes->bytes);
        CHECK(samples == native.packets[packetIndex]);
        totalFrames += blockRes->frames;
        CHECK(decoder.streamInfo() == info);
      }

      CHECK(totalFrames == kAacTotalFrames);
      checkStableEof(decoder);
      CHECK(decoder.streamInfo() == info);
    }
  }

  TEST_CASE("AacDecoderSession - native-delay-aware reference windows stay within one native signed-16 LSB")
  {
    for (auto const& testCase : kAacLayoutCases)
    {
      CAPTURE(testCase.fixtureName);
      auto const native = decodeNativeFixture(testCase.fixtureName);
      requireNativeFixtureGeometry(native, testCase.channels);
      auto const targetPacketIndex = goldenPacketIndex(native);
      CAPTURE(native.addedDelayFrames, targetPacketIndex);
      auto const rawFile = editLessFixture(testCase.fixtureName);
      auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(rawFile.path, SampleEncoding::Signed16Le));
      auto& decoder = *decoderPtr;
      auto packet0 = std::vector<std::int16_t>{};
      auto goldenSamples = std::vector<std::int16_t>{};

      for (std::uint32_t packetIndex = 0; packetIndex <= targetPacketIndex; ++packetIndex)
      {
        CAPTURE(packetIndex);
        auto const blockRes = decoder.readNextBlock();
        REQUIRE(blockRes);
        CHECK(blockRes->frames == kAacFramesPerPacket);
        CHECK(blockRes->firstFrameIndex == static_cast<std::uint64_t>(packetIndex) * kAacFramesPerPacket);
        CHECK_FALSE(blockRes->endOfStream);
        REQUIRE(blockRes->bytes.size() ==
                static_cast<std::size_t>(kAacFramesPerPacket) * testCase.channels * sizeof(std::int16_t));

        if (packetIndex == 0)
        {
          packet0 = copySigned16LeSamples(blockRes->bytes);
        }

        if (packetIndex == targetPacketIndex)
        {
          goldenSamples = copySigned16LeSamples(blockRes->bytes);
        }
      }

      CHECK(packet0 == native.packets[0]);
      REQUIRE(goldenSamples.size() >= testCase.goldenWindow.size());

      for (std::size_t index = 0; index < testCase.goldenWindow.size(); ++index)
      {
        CAPTURE(index, goldenSamples[index], testCase.goldenWindow[index]);
        CHECK(isReferenceGoldenSampleWithinOneLsb(goldenSamples[index], testCase.goldenWindow[index]));
      }

      CHECK(nonzeroSampleCount(goldenSamples) == testCase.goldenPacketNonzeroSamples);
    }
  }

  TEST_CASE("AacDecoderSession - supported encodings adapt the native-delay-aware golden packet exactly from signed-16")
  {
    for (auto const& testCase : kAacLayoutCases)
    {
      CAPTURE(testCase.fixtureName);

      auto const native = decodeNativeFixture(testCase.fixtureName);
      requireNativeFixtureGeometry(native, testCase.channels);
      auto const targetPacketIndex = goldenPacketIndex(native);
      CAPTURE(native.addedDelayFrames, targetPacketIndex);

      auto const rawFile = editLessFixture(testCase.fixtureName);
      auto const& base = native.packets[targetPacketIndex];
      REQUIRE(base.size() == static_cast<std::size_t>(kAacFramesPerPacket) * testCase.channels);

      for (auto const encoding : kAdaptedEncodings)
      {
        CAPTURE(sampleEncodingName(encoding));
        auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(rawFile.path, encoding));
        auto& decoder = *decoderPtr;
        CHECK(decoder.streamInfo().outputFormat.encoding == encoding);

        for (std::uint32_t packetIndex = 0; packetIndex < targetPacketIndex; ++packetIndex)
        {
          auto const blockRes = decoder.readNextBlock();
          REQUIRE(blockRes);
          REQUIRE(blockRes->frames == kAacFramesPerPacket);
          REQUIRE(blockRes->firstFrameIndex == static_cast<std::uint64_t>(packetIndex) * kAacFramesPerPacket);
          CHECK(blockRes->bytes.size() == base.size() * bytesPerSample(encoding));
        }

        auto const goldenRes = decoder.readNextBlock();
        REQUIRE(goldenRes);
        CHECK(goldenRes->frames == kAacFramesPerPacket);
        CHECK(goldenRes->firstFrameIndex == static_cast<std::uint64_t>(targetPacketIndex) * kAacFramesPerPacket);
        checkAdaptedSamples(encoding, goldenRes->bytes, base);
      }
    }
  }

  TEST_CASE("AacDecoderSession - flush before the first read keeps the pending primed packet")
  {
    auto const native = decodeNativeFixture("aac-layout/stereo.m4a");
    requireNativeFixtureGeometry(native, 2);
    auto const rawFile = editLessFixture("aac-layout/stereo.m4a");
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(rawFile.path, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;
    auto const info = decoder.streamInfo();

    decoder.flush();
    decoder.flush();
    CHECK(decoder.streamInfo() == info);

    auto const blockRes = decoder.readNextBlock();
    REQUIRE(blockRes);
    CHECK(blockRes->frames == kAacFramesPerPacket);
    CHECK(blockRes->firstFrameIndex == 0);
    CHECK_FALSE(blockRes->endOfStream);
    auto const packet0 = copySigned16LeSamples(blockRes->bytes);
    CHECK(packet0 == native.packets[0]);

    // The pending packet was returned, not skipped: the next read continues
    // with packet 1.
    auto const nextRes = decoder.readNextBlock();
    REQUIRE(nextRes);
    CHECK(nextRes->frames == kAacFramesPerPacket);
    CHECK(nextRes->firstFrameIndex == kAacFramesPerPacket);
    CHECK(copySigned16LeSamples(nextRes->bytes) == native.packets[1]);
    CHECK(decoder.streamInfo() == info);
  }

  TEST_CASE("AacDecoderSession - seek returns uninterrupted PCM from the requested raw frame without an edit")
  {
    auto const native = decodeNativeFixture("aac-layout/stereo.m4a");
    requireNativeFixtureGeometry(native, 2);
    auto const rawFile = editLessFixture("aac-layout/stereo.m4a");
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(rawFile.path, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;
    auto const info = decoder.streamInfo();

    // A bounded restart need not reproduce low-level native noise bit for bit.
    // On the stereo tones, preroll measured at most 7 s16 LSB of error; stale
    // history and cold-at-target decode both exceeded 8700 on the forward seek.
    constexpr std::int32_t kSeekToleranceLsb = 16;
    auto const checkSeek = [&](std::chrono::milliseconds offset, std::int32_t toleranceLsb)
    {
      CAPTURE(offset);
      REQUIRE(decoder.seek(offset));
      auto frame = static_cast<std::uint64_t>(offset.count()) * kAacFixtureSampleRate / 1000U;

      // Compare from the very first returned sample, across the delay and overlap
      // windows. The oracle never seeks and does not use the reported position.
      for (std::uint32_t index = 0; index < 3; ++index)
      {
        CAPTURE(index, frame);
        auto const blockRes = decoder.readNextBlock();
        REQUIRE(blockRes);
        CHECK(blockRes->firstFrameIndex == frame);
        REQUIRE(frame < kAacTotalFrames);
        auto const packetOffset = frame % kAacFramesPerPacket;
        REQUIRE(blockRes->frames == kAacFramesPerPacket - packetOffset);
        auto const expected = std::span<std::int16_t const>{native.packets[frame / kAacFramesPerPacket]}.subspan(
          packetOffset * native.channels);
        auto const actual = copySigned16LeSamples(blockRes->bytes);
        REQUIRE(actual.size() == expected.size());
        std::int32_t peakError = 0;

        for (std::size_t sample = 0; sample < actual.size(); ++sample)
        {
          auto const error = static_cast<std::int32_t>(actual[sample]) - expected[sample];
          peakError = std::max(peakError, std::abs(error));
        }

        CHECK(peakError <= toleranceLsb);
        frame += blockRes->frames;
        CHECK(blockRes->endOfStream == (frame == kAacTotalFrames));

        if (frame == kAacTotalFrames)
        {
          auto const eofRes = decoder.readNextBlock();
          REQUIRE(eofRes);
          CHECK(eofRes->endOfStream);
          CHECK(eofRes->bytes.empty());
          break;
        }
      }

      CHECK(decoder.streamInfo() == info);
    };

    SECTION("Initial seek to the start")
    {
      checkSeek(std::chrono::milliseconds{0}, 0);
    }

    SECTION("Initial seek inside the primed block")
    {
      checkSeek(std::chrono::milliseconds{5}, 0);
    }

    SECTION("Initial seek beyond the primed block")
    {
      checkSeek(std::chrono::milliseconds{100}, kSeekToleranceLsb);
    }

    SECTION("Seek forward and backward after decoding active audio")
    {
      for (std::uint32_t index = 0; index < 4; ++index)
      {
        auto const blockRes = decoder.readNextBlock();
        REQUIRE(blockRes);
        REQUIRE(copySigned16LeSamples(blockRes->bytes) == native.packets[index]);
      }

      REQUIRE(nonzeroSampleCount(native.packets[3]) > 0);
      checkSeek(std::chrono::milliseconds{192}, kSeekToleranceLsb); // Packet boundary.
      checkSeek(std::chrono::milliseconds{90}, kSeekToleranceLsb);  // Inside a packet.
      checkSeek(std::chrono::milliseconds{275}, kSeekToleranceLsb); // Inside the final packet.
    }
  }

#ifdef __linux__
  TEST_CASE("AacDecoderSession - a ten-second HE-AAC rewind with read-ahead replays exact PCM without a scan")
  {
    using std::chrono::milliseconds;
    constexpr std::uint64_t kFramesPerMs = 32;
    auto const temp = ao::test::TempFile{heRewindFixture(), ".m4a"};

    auto const open = [&]
    { return ao::test::requireValue(AacDecoderSession::open(temp.path, SampleEncoding::Signed24PackedLe)); };
    auto decoderPtr = open();
    auto const bytesPerFrame = frameBytes(decoderPtr->streamInfo().outputFormat);
    auto reference = std::vector<std::byte>{};
    {
      auto linearPtr = open();

      for (std::uint32_t index = 0; index < kRewindFixturePackets; ++index)
      {
        auto const block = ao::test::requireValue(linearPtr->readNextBlock());
        REQUIRE(block.frames == 1024);
        reference.append_range(block.bytes);
      }
    }
    auto const checkNext = [&](std::uint64_t frame)
    {
      auto const block = ao::test::requireValue(decoderPtr->readNextBlock());
      REQUIRE(block.firstFrameIndex == frame);
      REQUIRE(block.frames == 1024 - (frame % 1024));
      auto const expected =
        std::span<std::byte const>{reference}.subspan(frame * bytesPerFrame, block.frames * bytesPerFrame);
      REQUIRE(std::ranges::equal(block.bytes, expected));
      CHECK(block.endOfStream == (frame + block.frames == kRewindFixturePackets * kAacFramesPerPacket));
      return frame + block.frames;
    };

    SECTION("After uninterrupted playback")
    {
      for (std::uint64_t frame = 0; frame < 600 * kAacFramesPerPacket;)
      {
        frame = checkNext(frame);
      }
    }

    SECTION("Immediately after a cold seek")
    {
      REQUIRE(decoderPtr->needsSeekWorker(milliseconds{19168}));
      REQUIRE(decoderPtr->seek(milliseconds{19168}));
      REQUIRE(checkNext(19168 * kFramesPerMs) == 600 * kAacFramesPerPacket);
    }

    // Producer at 19.2 s; playhead at 17.701 s. Verify both the replay and
    // its handoff to fresh native packets past the previous high-water mark.
    REQUIRE_FALSE(decoderPtr->needsSeekWorker(milliseconds{7701}));
    REQUIRE(decoderPtr->seek(milliseconds{7701}));

    // Cancelling a different target must leave this pending mid-packet replay intact.
    auto stop = std::stop_source{};
    stop.request_stop();
    auto const cancelledRes = decoderPtr->seekInterruptibly(milliseconds{3001}, stop.get_token());
    REQUIRE_FALSE(cancelledRes);
    CHECK(cancelledRes.error().code == Error::Code::Conflict);

    for (std::uint64_t frame = 7701 * kFramesPerMs; frame < 602 * kAacFramesPerPacket;)
    {
      frame = checkNext(frame);
    }

    REQUIRE(decoderPtr->needsSeekWorker(milliseconds{3001}));
    REQUIRE(decoderPtr->seek(milliseconds{3001}));
    checkNext(3001 * kFramesPerMs);
    // Return to PCM behind the displaced decoder, not just its next AU.
    REQUIRE_FALSE(decoderPtr->needsSeekWorker(milliseconds{18333}));
    REQUIRE(decoderPtr->seek(milliseconds{18333}));
    REQUIRE(decoderPtr->seek(milliseconds{26000}));
    CHECK(ao::test::requireValue(decoderPtr->readNextBlock()).bytes.empty());
    REQUIRE_FALSE(decoderPtr->needsSeekWorker(milliseconds{3001}));
    REQUIRE(decoderPtr->seek(milliseconds{3001}));
    checkNext(3001 * kFramesPerMs);
    REQUIRE_FALSE(decoderPtr->needsSeekWorker(milliseconds{18333}));
    REQUIRE(decoderPtr->seek(milliseconds{18333}));

    for (std::uint64_t frame = 18333 * kFramesPerMs; frame < kRewindFixturePackets * kAacFramesPerPacket;)
    {
      frame = checkNext(frame);
    }

    REQUIRE(decoderPtr->seek(milliseconds{26000}));
    auto const eof = ao::test::requireValue(decoderPtr->readNextBlock());
    CHECK(eof.endOfStream);
    CHECK(eof.bytes.empty());
    REQUIRE_FALSE(decoderPtr->needsSeekWorker(milliseconds{25599}));
    REQUIRE(decoderPtr->seek(milliseconds{25599}));
    checkNext(25599 * kFramesPerMs);
  }

  TEST_CASE("AacDecoderSession - borrowed native replay PCM survives replacement of both seek windows")
  {
    using std::chrono::milliseconds;
    auto const temp = ao::test::TempFile{heRewindFixture(), ".m4a"};
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(temp.path, SampleEncoding::Signed16Le));
    REQUIRE(decoderPtr->seek(milliseconds{19168}));
    REQUIRE_FALSE(decoderPtr->needsSeekWorker(milliseconds{8192}));
    REQUIRE(decoderPtr->seek(milliseconds{8192}));
    auto const replay = ao::test::requireValue(decoderPtr->readNextBlock());
    REQUIRE(replay.firstFrameIndex == 256 * kAacFramesPerPacket);
    REQUIRE(std::ranges::any_of(replay.bytes, [](std::byte byte) { return byte != std::byte{0}; }));
    auto const saved = std::vector<std::byte>{replay.bytes.begin(), replay.bytes.end()};

    // The first scan displaces the replay window into the checkpoint. The
    // second target is ahead of the new cursor, but before that checkpoint's window.
    REQUIRE(decoderPtr->seek(milliseconds{3001}));
    REQUIRE(decoderPtr->seek(milliseconds{5001}));
    CHECK(std::ranges::equal(replay.bytes, saved));
  }

  // The upstream FDK provider implements HE-AAC; the native vcpkg profile is LC-only.
  TEST_CASE("AacDecoderSession - single-rate HE-AAC seek preserves the uninterrupted SBR signal")
  {
    using namespace std::string_view_literals;
    constexpr auto kFixture = "aac-seek/he-single-rate.m4a"sv;
    auto const native = decodeNativeFixture(kFixture);
    REQUIRE(native.sampleRate == 32000);
    REQUIRE(native.framesPerPacket == 1024);
    REQUIRE(native.packets.size() == 80);
    auto decoderPtr =
      ao::test::requireValue(AacDecoderSession::open(requireAudioFixture(kFixture), SampleEncoding::Signed16Le));

    // 641 ms starts 32 frames inside packet 20. The core geometry matches LC,
    // but a short LC-style restart cannot reconstruct the SBR signal here.
    auto const offset = std::chrono::milliseconds{641};
    CHECK(decoderPtr->needsSeekWorker(offset));
    CHECK_FALSE(decoderPtr->needsSeekWorker(decoderPtr->streamInfo().duration));
    REQUIRE(decoderPtr->seek(offset));

    for (std::size_t packet = 20; packet < 23; ++packet)
    {
      CAPTURE(packet);
      auto const prefix = packet == 20 ? std::size_t{32} : std::size_t{0};
      auto const expected = std::span<std::int16_t const>{native.packets[packet]}.subspan(prefix * native.channels);
      REQUIRE(std::ranges::any_of(expected, [](auto sample) { return sample > 4096; }));
      auto const blockRes = decoderPtr->readNextBlock();
      REQUIRE(blockRes);
      CHECK(blockRes->firstFrameIndex == (packet * 1024) + prefix);
      CHECK(blockRes->frames == 1024 - prefix);
      CHECK(std::ranges::equal(copySigned16LeSamples(blockRes->bytes), expected));
    }

    // Abandon a pending rewind and resume near the live native cursor.
    REQUIRE(decoderPtr->seek(std::chrono::milliseconds{0}));
    auto const revisitOffset = std::chrono::milliseconds{737};
    CHECK_FALSE(decoderPtr->needsSeekWorker(revisitOffset));
    REQUIRE(decoderPtr->seek(revisitOffset));
    auto const blockRes = decoderPtr->readNextBlock();
    REQUIRE(blockRes);
    CHECK(blockRes->firstFrameIndex == 23584);
    auto const expected = std::span<std::int16_t const>{native.packets[23]}.subspan(std::size_t{32} * native.channels);
    CHECK(std::ranges::equal(copySigned16LeSamples(blockRes->bytes), expected));
  }
#endif

  TEST_CASE("AacDecoderSession - DRC appearing after a short LC restart keeps PCM and changes later seeks")
  {
    constexpr auto kFixture = "aac-seek/lc-drc.m4a";
    auto const native = decodeNativeFixture(kFixture);
    REQUIRE(native.packets.size() == 30);
#ifdef __linux__
    REQUIRE(native.hasDrc);
#endif
    // Keep fixed raw packet coordinates even if the initial LC prefix
    // would admit the original identity edit. The payload still carries DRC.
    auto const rawFile = editLessFixture(kFixture);
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(rawFile.path, SampleEncoding::Signed16Le));
    auto const info = decoderPtr->streamInfo();

    // Start at packet 12 with a nonzero LC restart. Packet 15 introduces DRC
    // metadata, not a different output geometry or a reason to stop playback.
    auto const offset = std::chrono::milliseconds{256};
    REQUIRE_FALSE(decoderPtr->needsSeekWorker(offset));
    REQUIRE(decoderPtr->seek(offset));

    for (std::size_t packet = 12; packet <= 18; ++packet)
    {
      CAPTURE(packet);
      auto const blockRes = decoderPtr->readNextBlock();
      REQUIRE(blockRes);
      CHECK(blockRes->firstFrameIndex == packet * kAacFramesPerPacket);
      CHECK(copySigned16LeSamples(blockRes->bytes) == native.packets[packet]);
    }

    CHECK(decoderPtr->streamInfo() == info);
    // An observed DRC declaration rules out future short restarts, even into
    // the LC prefix. A provider without DRC still plays the entire interval.
    CHECK(decoderPtr->needsSeekWorker(offset) == native.hasDrc);
    REQUIRE(decoderPtr->seek(offset));
    auto const replayRes = decoderPtr->readNextBlock();
    REQUIRE(replayRes);
    CHECK(replayRes->firstFrameIndex == 12288);
    CHECK(copySigned16LeSamples(replayRes->bytes) == native.packets[12]);
  }

  TEST_CASE("AacDecoderSession - edited late-DRC seeks preserve active and saved native history")
  {
    using std::chrono::milliseconds;
    constexpr auto kEarlyOffset = milliseconds{40};
    constexpr auto kUncachedMiddleOffset = milliseconds{160};
    constexpr auto kLateOffset = milliseconds{500};
    constexpr auto kTailOffset = milliseconds{630};
    auto const data = drcFixtureWithExplicitSbrAbsence();
    auto const native = decodeNativeMp4(data, NativeAacExtent::Drained);
    requireEditedDrcGeometry(native, ::AOT_SBR);
    REQUIRE(native.hasDrc);
    auto const temp = ao::test::TempFile{data, ".m4a"};
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(temp.path, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;
    auto const info = decoder.streamInfo();
    CHECK(info.duration == kDrcDuration);
    // Initially the LC prefix permits a bounded restart. After DRC the
    // validated window starts late; a prefix rescan would fill this gap.
    REQUIRE_FALSE(decoder.needsSeekWorker(kUncachedMiddleOffset));

    auto const displaceWithEarlyRead = [&]
    {
      REQUIRE(decoder.needsSeekWorker(kEarlyOffset));
      REQUIRE(decoder.seek(kEarlyOffset));
      auto const early = checkEditedDrcBlock(decoder, native, drcFrameAt(kEarlyOffset));
      REQUIRE(decoder.needsSeekWorker(kUncachedMiddleOffset));
      return early;
    };

    SECTION("The active window replays after an explicit seek to end")
    {
      checkEditedDrcRange(decoder, native, 0);
      REQUIRE_FALSE(decoder.needsSeekWorker(kDrcDuration));
      REQUIRE(decoder.seek(kDrcDuration));
      checkEditedDrcRange(decoder, native, kDrcProgramFrames);
      REQUIRE_FALSE(decoder.needsSeekWorker(kLateOffset));
      REQUIRE(decoder.seek(kLateOffset));
      checkEditedDrcRange(decoder, native, drcFrameAt(kLateOffset));
    }

    SECTION("A fully drained checkpoint replays flush-only output")
    {
      checkEditedDrcRange(decoder, native, 0);
      displaceWithEarlyRead();
      REQUIRE(drcFrameAt(kTailOffset) + native.addedDelayFrames >= kDrcProgramFrames);
      REQUIRE_FALSE(decoder.needsSeekWorker(kTailOffset));
      REQUIRE(decoder.seek(kTailOffset));
      checkEditedDrcRange(decoder, native, drcFrameAt(kTailOffset));
    }

    SECTION("A checkpoint with delayed PCM still pending resumes its remaining flush output")
    {
      // Leave the remaining drain live. Stop after one flush if another is
      // needed, or after the last coded packet on a single-flush provider.
      auto const flushed = native.addedDelayFrames > native.framesPerPacket ? native.framesPerPacket : 0U;
      auto const savedFrame = kDrcProgramFrames + flushed - native.addedDelayFrames;
      auto const resumeOffset = ceilDrcOffset(savedFrame);
      CAPTURE(flushed, savedFrame, resumeOffset);
      REQUIRE(resumeOffset < kDrcDuration);
      checkEditedDrcRange(decoder, native, 0, savedFrame);
      auto const early = displaceWithEarlyRead();
      auto const borrowed = copySigned16LeSamples(early.bytes);
      REQUIRE_FALSE(decoder.needsSeekWorker(resumeOffset));
      REQUIRE(decoder.seek(resumeOffset));
      CHECK(copySigned16LeSamples(early.bytes) == borrowed);
      checkEditedDrcRange(decoder, native, drcFrameAt(resumeOffset));
    }

    SECTION("A forward scan continues from an undrained checkpoint")
    {
      // Leave the producer just past the first two DRC-bearing access units.
      checkEditedDrcRange(decoder, native, 0, kNativeFramePastDrcOnset - native.addedDelayFrames);
      displaceWithEarlyRead();
      REQUIRE(decoder.needsSeekWorker(kLateOffset));
      REQUIRE(decoder.seek(kLateOffset));
      checkEditedDrcRange(decoder, native, drcFrameAt(kLateOffset));
    }

    SECTION("A discarded worker position can advance the live native decoder")
    {
      constexpr auto kWorkerOffset = milliseconds{620};
      checkEditedDrcRange(decoder, native, 0, kNativeFramePastDrcOnset - native.addedDelayFrames);
      REQUIRE(decoder.needsSeekWorker(kWorkerOffset));
      REQUIRE(decoder.seekAfterDiscard(kWorkerOffset, {}));
      checkEditedDrcRange(decoder, native, drcFrameAt(kWorkerOffset));
    }

    // Exact samples alone cannot distinguish a hidden rescan of this tone.
    // Neither replay nor resumption should make the missing prefix a fast seek.
    CHECK(decoder.needsSeekWorker(kUncachedMiddleOffset));
    CHECK(decoder.streamInfo() == info);
  }

#ifdef __linux__
  // On upstream FDK the original bare LC file presents its edit and this
  // damaged AU fails in the native scan.
  TEST_CASE("AacDecoderSession - a failed edited DRC worker seek requires clean recovery")
  {
    constexpr auto kPastFaultOffset = std::chrono::milliseconds{620};
    constexpr std::uint32_t kCorruptPacket = 20;
    auto data = readFileBytes(requireAudioFixture(kDrcFixture));
    auto const native = decodeNativeMp4(data, NativeAacExtent::Drained);
    requireEditedDrcGeometry(native, ::AOT_NULL_OBJECT);
    REQUIRE(native.hasDrc);
    // Only this AU is invalid; the original edit, DRC onset and all earlier
    // packets remain unchanged. FDK encounters the fault during the scan.
    ao::test::mp4::corruptAacPacket(data, kCorruptPacket);
    auto const temp = ao::test::TempFile{data, ".m4a"};
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(temp.path, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;
    checkEditedDrcRange(decoder, native, 0, kNativeFramePastDrcOnset - native.addedDelayFrames);

    auto const checkDecodeFailure = [](auto const& res)
    {
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::DecodeFailed);
    };
    REQUIRE(decoder.needsSeekWorker(kPastFaultOffset));
    checkDecodeFailure(decoder.seekAfterDiscard(kPastFaultOffset, {}));

    SECTION("A superseding worker seek cannot skip the fault")
    {
      REQUIRE(decoder.needsSeekWorker(kPastFaultOffset));
      checkDecodeFailure(decoder.seekAfterDiscard(kPastFaultOffset, {}));
    }

    SECTION("A read before any successful replacement fails defensively")
    {
      // This deliberately violates seekAfterDiscard's recovery precondition.
      // The stale public cursor must not read from the advanced native decoder.
      checkDecodeFailure(decoder.readNextBlock());
    }

    // Recover inside AU 18, among the good AUs scanned by the failed worker.
    constexpr auto kRecoveryNativeFrame = (18 * kAacFramesPerPacket) + 64;
    auto const recoveryOffset = ceilDrcOffset(kRecoveryNativeFrame - native.addedDelayFrames);
    REQUIRE(decoder.needsSeekWorker(recoveryOffset));
    REQUIRE(decoder.seek(recoveryOffset));
    auto const recovered = checkEditedDrcBlock(decoder, native, drcFrameAt(recoveryOffset));
    auto const saved = copySigned16LeSamples(recovered.bytes);

    // A failed transactional seek must instead retain the recovered position
    // and its outstanding PCM borrow. Sequential read should still hit AU 20.
    checkDecodeFailure(decoder.seek(kPastFaultOffset));
    CHECK(copySigned16LeSamples(recovered.bytes) == saved);
    checkEditedDrcRange(decoder,
                        native,
                        drcFrameAt(recoveryOffset) + recovered.frames,
                        (kCorruptPacket * kAacFramesPerPacket) - native.addedDelayFrames);
    checkDecodeFailure(decoder.readNextBlock());
  }
#endif

  TEST_CASE("AacDecoderSession - a packed-24 mid-packet seek drops whole adapted frames")
  {
    constexpr auto kFixture = "aac-layout/stereo.m4a";
    auto const native = decodeNativeFixture(kFixture);
    requireNativeFixtureGeometry(native, 2);
    auto const rawFile = editLessFixture(kFixture);
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(rawFile.path, SampleEncoding::Signed24PackedLe));

    // 50 ms starts 352 frames inside packet 2, with non-silent PCM on both
    // supported providers. The byte prefix is six bytes per stereo frame, not four.
    REQUIRE(decoderPtr->seek(std::chrono::milliseconds{50}));
    auto const blockRes = decoderPtr->readNextBlock();
    REQUIRE(blockRes);
    CHECK(blockRes->firstFrameIndex == 2400);
    CHECK(blockRes->frames == 672);
    auto const expected = std::span<std::int16_t const>{native.packets[2]}.subspan(std::size_t{352} * native.channels);
    REQUIRE(blockRes->bytes.size() == expected.size() * 3);

    for (std::size_t sample = 0; sample < expected.size(); ++sample)
    {
      REQUIRE(readSigned24PackedLePcmSample(blockRes->bytes, sample) ==
              static_cast<std::int32_t>(expected[sample]) * 256);
    }
  }

  TEST_CASE("AacDecoderSession - a coarse MP4 clock does not move native PCM frame boundaries")
  {
    auto const temp = ao::test::TempFile{stereoFixtureWithTiming(true), ".m4a"};
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(temp.path, SampleEncoding::Signed16Le));
    auto const native = decodeNativeFixture("aac-layout/stereo.m4a");

    for (std::uint32_t index = 0; index < 4; ++index)
    {
      auto const blockRes = decoderPtr->readNextBlock();
      REQUIRE(blockRes);
      CHECK(blockRes->firstFrameIndex == index * kAacFramesPerPacket);
      REQUIRE(copySigned16LeSamples(blockRes->bytes) == native.packets[index]);
    }

    REQUIRE(decoderPtr->seek(std::chrono::milliseconds{22}));
    auto const suffixRes = decoderPtr->readNextBlock();
    REQUIRE(suffixRes);
    CHECK(suffixRes->firstFrameIndex == 1056);
    REQUIRE(suffixRes->frames == 992);
    auto const expected = std::span<std::int16_t const>{native.packets[1]}.subspan(std::size_t{32} * native.channels);
    CHECK(std::ranges::equal(copySigned16LeSamples(suffixRes->bytes), expected));
    auto const nextRes = decoderPtr->readNextBlock();
    REQUIRE(nextRes);
    CHECK(nextRes->firstFrameIndex == 2048);
    CHECK(copySigned16LeSamples(nextRes->bytes) == native.packets[2]);
  }

  TEST_CASE("AacDecoderSession - a seek without MP4 timing skips unrelated earlier packets")
  {
    auto data = stereoFixtureWithTiming(false);
    // Reading from zero to find the requested packet would hit this corruption.
    ao::test::mp4::corruptAacPacket(data, 1);
    auto const temp = ao::test::TempFile{data, ".m4a"};
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(temp.path, SampleEncoding::Signed16Le));
    CHECK(decoderPtr->streamInfo().duration == std::chrono::milliseconds{0});
    CHECK_FALSE(decoderPtr->needsSeekWorker(std::chrono::milliseconds{192}));
    REQUIRE(decoderPtr->seek(std::chrono::milliseconds{192}));
    auto const blockRes = decoderPtr->readNextBlock();
    REQUIRE(blockRes);
    CHECK(blockRes->firstFrameIndex == 9216);
    CHECK(blockRes->frames == kAacFramesPerPacket);
    REQUIRE(decoderPtr->seek(std::chrono::milliseconds::max()));
    auto const eofRes = decoderPtr->readNextBlock();
    REQUIRE(eofRes);
    CHECK(eofRes->endOfStream);
    CHECK(eofRes->bytes.empty());
  }

  TEST_CASE("AacDecoderSession - seeking back to the start after end of stream retains the published identity")
  {
    auto const rawFile = editLessFixture("aac-layout/stereo.m4a");
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(rawFile.path, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;
    auto const info = decoder.streamInfo();

    CHECK(readUntilStableEndOfStream(decoder, 32) == kAacTotalFrames);
    CHECK(decoder.streamInfo() == info);

    REQUIRE(decoder.seek(std::chrono::milliseconds{0}));

    auto const blockRes = decoder.readNextBlock();
    REQUIRE(blockRes);
    CHECK(blockRes->frames == kAacFramesPerPacket);
    CHECK(blockRes->firstFrameIndex == 0);
    CHECK_FALSE(blockRes->endOfStream);
    CHECK(copySigned16LeSamples(blockRes->bytes) == decodeNativeFixture("aac-layout/stereo.m4a").packets.front());
    CHECK(decoder.streamInfo() == info);
  }

  TEST_CASE("AacDecoderSession - a single-sample MP4 reports end of stream with its primed block")
  {
    // A real first packet and cookie from the retained stereo fixture, wrapped
    // in a one-sample MP4 table.
    auto const fixturePath = requireAudioFixture("aac-layout/stereo.m4a");
    auto const fileData = readFileBytes(fixturePath);
    auto const demuxerRes =
      media::mp4::Demuxer::parse(utility::bytes::view(std::span<std::uint8_t const>{fileData}), "mp4a");
    REQUIRE(demuxerRes);
    REQUIRE(demuxerRes->sampleCount() >= 1);

    auto const cookie = copyBytes(demuxerRes->magicCookie());
    REQUIRE_FALSE(cookie.empty());

    auto const firstPacket = copyBytes(demuxerRes->samplePayload(0));
    REQUIRE_FALSE(firstPacket.empty());

    auto esdsBody = std::vector<std::uint8_t>{0, 0, 0, 0};
    esdsBody.push_back(0x05);
    esdsBody.push_back(static_cast<std::uint8_t>(cookie.size()));
    esdsBody.insert(esdsBody.end(), cookie.begin(), cookie.end());

    auto data = std::vector<std::uint8_t>{};
    ao::test::mp4::addAtom(data, "mdat", firstPacket);
    auto const track = ao::test::mp4::makeCompleteAudioTrackAtom("mp4a",
                                                                 ao::test::mp4::makeAtom("esds", esdsBody),
                                                                 kAacFixtureSampleRate,
                                                                 kAacFramesPerPacket,
                                                                 static_cast<std::uint32_t>(firstPacket.size()),
                                                                 kAacFramesPerPacket,
                                                                 kMdatPayloadOffset);
    auto const moov = ao::test::mp4::makeAtom("moov", track);
    data.insert(data.end(), moov.begin(), moov.end());

    auto const temp = ao::test::TempFile{data, ".m4a"};
    auto decoderPtr = ao::test::requireValue(AacDecoderSession::open(temp.path, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;
    auto const info = decoder.streamInfo();
    CHECK(info.codec == AudioCodec::Aac);
    CHECK(info.sourceFormat.sampleRate == kAacFixtureSampleRate);
    CHECK(info.sourceFormat.channels == 2);
    CHECK(info.sourceFormat.speakerMask == 0x3);
    CHECK(info.sourceChannelLayout.origin == ChannelLayoutOrigin::Identified);

    // The cached single block is nonempty and already reports end of stream.
    auto const blockRes = decoder.readNextBlock();
    REQUIRE(blockRes);
    CHECK(blockRes->frames == kAacFramesPerPacket);
    CHECK(blockRes->firstFrameIndex == 0);
    CHECK(blockRes->endOfStream);
    REQUIRE(blockRes->bytes.size() ==
            static_cast<std::size_t>(blockRes->frames) * info.outputFormat.channels * sizeof(std::int16_t));

    checkStableEof(decoder);
    CHECK(decoder.streamInfo() == info);
  }
} // namespace ao::audio::test
