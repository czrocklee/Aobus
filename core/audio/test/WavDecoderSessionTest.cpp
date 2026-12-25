// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/WavDecoderSession.h"

#include "audio/test/DecoderTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "media/testing/wav/TestWav.h"
#include "testing/TestFixtureSupport.h"
#include <ao/AudioCodec.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>
#include <ao/media/wav/Riff.h>
#include <ao/utility/ByteView.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    std::span<std::byte const> asBytes(std::vector<std::uint8_t> const& bytes) noexcept
    {
      return utility::bytes::view(std::span<std::uint8_t const>{bytes});
    }

    struct ParsedWaveFixture final
    {
      std::vector<std::uint8_t> bytes;
      media::wav::ParsedWave wave = {};
    };

    ParsedWaveFixture requireParsedWave(std::filesystem::path const& path)
    {
      auto fixture = ParsedWaveFixture{.bytes = readFileBytes(path)};
      auto res = media::wav::parseWave(asBytes(fixture.bytes));
      REQUIRE(res);
      fixture.wave = *res;
      return fixture;
    }

    std::vector<std::uint8_t> floatSamples(std::span<float const> samples)
    {
      auto data = std::vector<std::uint8_t>{};

      for (float const sample : samples)
      {
        auto const bits = std::bit_cast<std::uint32_t>(sample);
        data.push_back(static_cast<std::uint8_t>(bits & 0xFFU));
        data.push_back(static_cast<std::uint8_t>((bits >> 8U) & 0xFFU));
        data.push_back(static_cast<std::uint8_t>((bits >> 16U) & 0xFFU));
        data.push_back(static_cast<std::uint8_t>((bits >> 24U) & 0xFFU));
      }

      return data;
    }
  } // namespace

  TEST_CASE("WavDecoderSession - decodes real 16-bit PCM without rewriting bytes")
  {
    auto const fixture = requireAudioFixture("basic_metadata.wav");
    auto decoderPtr = ao::test::requireValue(WavDecoderSession::open(fixture, std::nullopt));
    auto& decoder = *decoderPtr;
    auto const info = decoder.streamInfo();
    CHECK(info.codec == AudioCodec::Wav);
    CHECK_FALSE(info.isLossy);
    CHECK(info.sourceFormat.sampleRate == 44100);
    CHECK(info.sourceFormat.channels == 2);
    CHECK(info.sourceFormat.precisionBits == 16);
    CHECK(signalFormat(info.outputFormat) == info.sourceFormat);
    CHECK(info.outputFormat.encoding == SampleEncoding::Signed16Le);

    auto const parsed = requireParsedWave(fixture);
    auto blockRes = decoder.readNextBlock();
    REQUIRE(blockRes);
    auto const& block = *blockRes;
    REQUIRE(block.bytes.size() <= parsed.wave.data.size());
    CHECK(block.firstFrameIndex == 0);
    REQUIRE(block.frames > 0);
    REQUIRE_FALSE(block.bytes.empty());
    CHECK(std::ranges::equal(block.bytes, parsed.wave.data.first(block.bytes.size())));
  }

  TEST_CASE("WavDecoderSession - decodes real extensible 24-bit PCM")
  {
    auto const fixture = requireAudioFixture("hires.wav");
    auto decoderPtr = ao::test::requireValue(WavDecoderSession::open(fixture, SampleEncoding::Signed24PackedLe));
    auto& decoder = *decoderPtr;
    auto const info = decoder.streamInfo();
    CHECK(info.codec == AudioCodec::Wav);
    CHECK(info.sourceFormat.sampleRate == 96000);
    CHECK(info.sourceFormat.channels == 2);
    CHECK(info.sourceFormat.precisionBits == 24);
    CHECK(encodingContainerBits(info.outputFormat.encoding) == 24);

    auto const parsed = requireParsedWave(fixture);
    auto blockRes = decoder.readNextBlock();
    REQUIRE(blockRes);
    auto const& block = *blockRes;
    CHECK(info.outputFormat.encoding == SampleEncoding::Signed24PackedLe);
    REQUIRE(block.frames > 0);
    REQUIRE_FALSE(block.bytes.empty());
    REQUIRE(block.bytes.size() <= parsed.wave.data.size());
    CHECK(std::ranges::equal(block.bytes, parsed.wave.data.first(block.bytes.size())));
  }

  TEST_CASE("WavDecoderSession - preserves signed integer PCM extrema and byte order")
  {
    struct PcmCase final
    {
      std::uint16_t bits;
      SampleEncoding encoding;
      std::vector<std::uint8_t> bytes;
    };
    auto const pcm = GENERATE(
      PcmCase{16, SampleEncoding::Signed16Le, {0x00, 0x00, 0xFF, 0x7F, 0x00, 0x80, 0x78, 0x56}},
      PcmCase{
        24, SampleEncoding::Signed24PackedLe, {0x00, 0x00, 0x00, 0xFF, 0xFF, 0x7F, 0x00, 0x00, 0x80, 0x78, 0x56, 0x34}},
      PcmCase{32,
              SampleEncoding::Signed32Le,
              {0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x7F, 0x00, 0x00, 0x00, 0x80, 0x78, 0x56, 0x34, 0x12}});
    CAPTURE(pcm.bits);

    auto const data = ao::test::wav::makeWav({.bitsPerSample = pcm.bits, .audioData = pcm.bytes});
    auto const temp = ao::test::TempFile{data, ".wav"};
    auto decoderPtr = ao::test::requireValue(WavDecoderSession::open(temp.path, pcm.encoding));
    auto const block = ao::test::requireValue(decoderPtr->readNextBlock());
    CHECK(block.frames == 4);
    CHECK(block.endOfStream);
    CHECK(std::ranges::equal(block.bytes, asBytes(pcm.bytes)));
  }

  TEST_CASE("WavDecoderSession - sign extends packed 24-bit extrema for requested 32-bit containers")
  {
    auto const data = ao::test::wav::makeWav({.bitsPerSample = 24, .audioData = {0xFF, 0xFF, 0x7F, 0x00, 0x00, 0x80}});
    auto const temp = ao::test::TempFile{data, ".wav"};
    auto decoderPtr = ao::test::requireValue(WavDecoderSession::open(temp.path, SampleEncoding::Signed24In32Le));
    auto const block = ao::test::requireValue(decoderPtr->readNextBlock());
    auto const expected = std::vector<std::uint8_t>{0xFF, 0xFF, 0x7F, 0x00, 0x00, 0x00, 0x80, 0xFF};
    CHECK(std::ranges::equal(block.bytes, asBytes(expected)));
  }

  TEST_CASE("WavDecoderSession - rejects precision-losing integer output")
  {
    auto const audioData = std::vector<std::uint8_t>{
      0xFF,
      0xFF,
      0x7F,
      0x00,
      0x00,
      0x80,
      0x00,
      0x00,
      0x00,
    };
    auto data = ao::test::wav::makeWav({.bitsPerSample = 24, .audioData = audioData});
    auto const temp = ao::test::TempFile{data, ".wav"};
    auto const res = WavDecoderSession::open(temp.path, SampleEncoding::Signed16Le);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotSupported);
  }

  TEST_CASE("WavDecoderSession - preserves a partial final passthrough block")
  {
    constexpr std::size_t kFrameCount = 4097;
    auto audioData = std::vector<std::uint8_t>(kFrameCount * sizeof(std::int16_t));

    for (std::size_t index = 0; index < audioData.size(); ++index)
    {
      audioData[index] = static_cast<std::uint8_t>(index % 251U);
    }

    auto data = ao::test::wav::makeWav({.bitsPerSample = 16, .audioData = audioData});
    auto const temp = ao::test::TempFile{data, ".wav"};
    auto decoderPtr = ao::test::requireValue(WavDecoderSession::open(temp.path, SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;

    auto firstRes = decoder.readNextBlock();
    REQUIRE(firstRes);
    CHECK(firstRes->frames == 4096);
    CHECK_FALSE(firstRes->endOfStream);
    CHECK(std::ranges::equal(firstRes->bytes, asBytes(audioData).first(4096 * sizeof(std::int16_t))));

    auto finalRes = decoder.readNextBlock();
    REQUIRE(finalRes);
    CHECK(finalRes->frames == 1);
    CHECK(finalRes->endOfStream);
    CHECK(std::ranges::equal(finalRes->bytes, asBytes(audioData).last(sizeof(std::int16_t))));
  }

  TEST_CASE("WavDecoderSession - preserves real 32-bit float PCM")
  {
    auto const fixture = requireAudioFixture("float32.wav");
    auto decoderPtr = ao::test::requireValue(WavDecoderSession::open(fixture, std::nullopt));
    auto& decoder = *decoderPtr;
    auto const info = decoder.streamInfo();
    CHECK(info.codec == AudioCodec::Wav);
    CHECK(info.sourceFormat.sampleRate == 48000);
    CHECK(info.sourceFormat.sampleKind == SampleKind::FloatingPoint);
    CHECK(isFloatEncoding(info.outputFormat.encoding));
    CHECK(encodingContainerBits(info.outputFormat.encoding) == 32);

    auto const parsed = requireParsedWave(fixture);
    auto blockRes = decoder.readNextBlock();
    REQUIRE(blockRes);
    auto const& block = *blockRes;
    REQUIRE(block.frames > 0);
    REQUIRE_FALSE(block.bytes.empty());
    REQUIRE(block.bytes.size() <= parsed.wave.data.size());
    CHECK(std::ranges::equal(block.bytes, parsed.wave.data.first(block.bytes.size())));
  }

  TEST_CASE("WavDecoderSession - rejects float-to-integer output")
  {
    auto const samples = std::vector<float>{-1.0F, 0.0F, 1.0F, 0.5F};
    auto data = ao::test::wav::makeWav({
      .sampleFormat = ao::test::wav::SampleFormat::IeeeFloat,
      .bitsPerSample = 32,
      .validBitsPerSample = 32,
      .audioData = floatSamples(std::span<float const>{samples}),
    });
    auto const temp = ao::test::TempFile{data, ".wav"};
    auto const res = WavDecoderSession::open(temp.path, SampleEncoding::Signed16Le);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotSupported);
  }

  TEST_CASE("WavDecoderSession - converts real unsigned 8-bit PCM to signed 16-bit output")
  {
    auto const fixture = requireAudioFixture("u8.wav");
    auto decoderPtr = ao::test::requireValue(WavDecoderSession::open(fixture, std::nullopt));
    auto& decoder = *decoderPtr;
    auto const info = decoder.streamInfo();
    CHECK(info.sourceFormat.precisionBits == 8);
    CHECK(encodingContainerBits(info.outputFormat.encoding) == 16);

    auto const parsed = requireParsedWave(fixture);
    auto blockRes = decoder.readNextBlock();
    REQUIRE(blockRes);
    auto const& block = *blockRes;
    REQUIRE(block.frames > 8);
    REQUIRE(block.bytes.size() >= 16);

    for (std::size_t index = 0; index < 8; ++index)
    {
      auto const unsignedSample = static_cast<std::int16_t>(std::to_integer<std::uint8_t>(parsed.wave.data[index]));
      auto const expected = static_cast<std::int16_t>((unsignedSample - 128) << 8U);
      CHECK(readSigned16LePcmSample(block.bytes, index) == expected);
    }
  }

  TEST_CASE("WavDecoderSession - widens unsigned 8-bit extrema and midpoint to requested packed 24-bit PCM")
  {
    auto const data = ao::test::wav::makeWav({.bitsPerSample = 8, .audioData = {0x00, 0x7F, 0x80, 0xFF}});
    auto const temp = ao::test::TempFile{data, ".wav"};
    auto decoderPtr = ao::test::requireValue(WavDecoderSession::open(temp.path, SampleEncoding::Signed24PackedLe));
    auto const block = ao::test::requireValue(decoderPtr->readNextBlock());
    auto const expected =
      std::vector<std::uint8_t>{0x00, 0x00, 0x80, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F};
    CHECK(std::ranges::equal(block.bytes, asBytes(expected)));
  }

  TEST_CASE("WavDecoderSession - ignores malformed chunks after required audio data")
  {
    auto data = ao::test::wav::makeWav({});
    ao::test::wav::appendTruncatedChunk(data, "JUNK", 100);
    auto const temp = ao::test::TempFile{data, ".wav"};
    auto decoderPtr = ao::test::requireValue(WavDecoderSession::open(temp.path, std::nullopt));
    auto& decoder = *decoderPtr;
    CHECK(decoder.streamInfo().codec == AudioCodec::Wav);
    auto blockRes = decoder.readNextBlock();
    REQUIRE(blockRes);
    CHECK(blockRes->frames > 0);
  }

  TEST_CASE("WavDecoderSession - seek and end-of-stream are stable")
  {
    auto decoderPtr = ao::test::requireValue(
      WavDecoderSession::open(requireAudioFixture("basic_metadata.wav"), SampleEncoding::Signed16Le));
    auto& decoder = *decoderPtr;
    REQUIRE(decoder.streamInfo().optTotalFrames == 44100);
    REQUIRE(decoder.seek(std::chrono::milliseconds{500}));
    auto const block = ao::test::requireValue(decoder.readNextBlock());
    REQUIRE(block.frames > 0);
    CHECK(block.firstFrameIndex == 22050);
    CHECK(block.frames + readUntilStableEndOfStream(decoder, 512) == 22050);

    REQUIRE(decoder.seekFrame(0));
    auto const first = ao::test::requireValue(decoder.readNextBlock());
    CHECK(first.firstFrameIndex == 0);
    REQUIRE(first.frames > 0);

    REQUIRE(decoder.seekFrame(44100));
    CHECK(readUntilStableEndOfStream(decoder, 1) == 0);
  }

  TEST_CASE("WavDecoderSession - seek and flush preserve the last borrowed PCM")
  {
    auto const encoding = GENERATE(SampleEncoding::Signed16Le, SampleEncoding::Float32Le);
    auto decoderPtr =
      ao::test::requireValue(WavDecoderSession::open(requireAudioFixture("basic_metadata.wav"), encoding));
    auto const first = ao::test::requireValue(decoderPtr->readNextBlock());
    REQUIRE_FALSE(first.bytes.empty());
    auto const saved = std::vector<std::byte>{first.bytes.begin(), first.bytes.end()};

    SECTION("seek")
    {
      REQUIRE(decoderPtr->seekFrame(44100));
    }

    SECTION("flush")
    {
      decoderPtr->flush();
    }

    // Checks for overwrites; ASan vector annotations also catch a clear()
    // that ends the elements' lifetimes but retains their storage.
    CHECK(std::ranges::equal(first.bytes, saved));
  }

  TEST_CASE("WavDecoderSession - supports integer-to-float output")
  {
    auto const integerFixture = requireAudioFixture("basic_metadata.wav");
    auto decoderPtr = ao::test::requireValue(WavDecoderSession::open(integerFixture, SampleEncoding::Float32Le));
    CHECK(decoderPtr->streamInfo().outputFormat.encoding == SampleEncoding::Float32Le);
    CHECK(decoderPtr->streamInfo().outputFormat.channels == 2);

    auto const blockRes = decoderPtr->readNextBlock();
    REQUIRE(blockRes);
    REQUIRE(blockRes->frames > 0);
    CHECK(blockRes->bytes.size() == static_cast<std::size_t>(blockRes->frames) * 2U * 4U);
  }

  TEST_CASE("WavDecoderSession - rejects missing input")
  {
    auto const tempDir = ao::test::TempDir{};
    CHECK_FALSE(WavDecoderSession::open(tempDir.path() / "missing.wav", SampleEncoding::Signed16Le));
  }
} // namespace ao::audio::test
