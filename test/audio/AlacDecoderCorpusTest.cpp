// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lib/audio/AlacDecoderSession.h"
#include "test/TestFixtureSupport.h"
#include "test/audio/DecoderTestSupport.h"
#include <ao/Error.h>
#include <ao/audio/SampleEncoding.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    struct CorpusStream final
    {
      std::string_view name;
      SampleEncoding encoding;
    };

    constexpr auto kValidStreams = std::to_array<CorpusStream>({
      {.name = "ref-16-mono-walk", .encoding = SampleEncoding::Signed16Le},
      {.name = "ref-16-stereo-corr", .encoding = SampleEncoding::Signed16Le},
      {.name = "ref-20-stereo-lowbits", .encoding = SampleEncoding::Signed24PackedLe},
      {.name = "ref-24-stereo-walk", .encoding = SampleEncoding::Signed24PackedLe},
      {.name = "ref-24-6ch-walk", .encoding = SampleEncoding::Signed24PackedLe},
      {.name = "ref-32-stereo-walk", .encoding = SampleEncoding::Signed32Le},
      {.name = "ref-16-8ch-square-fast", .encoding = SampleEncoding::Signed16Le},
      {.name = "ref-24-stereo-noise", .encoding = SampleEncoding::Signed24PackedLe},
      {.name = "ref-16-stereo-clamp-edge", .encoding = SampleEncoding::Signed16Le},
      {.name = "ff-16-stereo-level0", .encoding = SampleEncoding::Signed16Le},
      {.name = "ff-16-stereo-order30", .encoding = SampleEncoding::Signed16Le},
      {.name = "ff-24-mono-order12", .encoding = SampleEncoding::Signed24PackedLe},
      {.name = "ff-16-stereo-clamp-edge", .encoding = SampleEncoding::Signed16Le},
      {.name = "syn-16-stereo", .encoding = SampleEncoding::Signed16Le},
      {.name = "syn-20-3ch", .encoding = SampleEncoding::Signed24PackedLe},
      {.name = "syn-24-stereo", .encoding = SampleEncoding::Signed24PackedLe},
      {.name = "syn-32-3ch", .encoding = SampleEncoding::Signed32Le},
    });

    constexpr auto kMalformedStreams = std::to_array<std::string_view>({
      "bad-read-past-end",
      "bad-sample-count-range",
      "bad-sample-count-mismatch",
      "bad-end-before-last-slot",
      "bad-channel-overflow",
      "bad-shift-at-16-bit",
      "bad-shift-in-uncompressed",
      "bad-32-bit-pair-without-shift",
      "bad-mix-shift",
      "bad-residual-wrap",
      "bad-zero-den-shift",
      "bad-zero-run-history",
      "bad-rice-limit-0",
      "bad-rice-limit-17",
      "bad-reserved-bits",
      "bad-shift-bytes-3",
      "bad-zero-run-past-end",
      "bad-cce",
      "bad-pce",
    });

    struct NativePcmFile final
    {
      std::string_view extension;
      std::size_t sampleBytes = 0;
    };

    NativePcmFile nativePcmFile(SampleEncoding encoding)
    {
      if (encoding == SampleEncoding::Signed16Le)
      {
        return {.extension = ".s16le", .sampleBytes = 2};
      }

      if (encoding == SampleEncoding::Signed24PackedLe)
      {
        return {.extension = ".s24le", .sampleBytes = 3};
      }

      return {.extension = ".s32le", .sampleBytes = 4};
    }

    std::filesystem::path corpusPath(std::string_view name, std::string_view extension)
    {
      auto relativePath = std::string{"test/data/audio/alac/corpus/"};
      relativePath.append(name).append(extension);
      return ao::test::testInputPath(relativePath);
    }

    bool isFileByte(std::byte actual, char expected)
    {
      return actual == static_cast<std::byte>(expected);
    }
  } // namespace

  TEST_CASE("AlacDecoderSession - corpus streams decode to their expected native PCM")
  {
    for (auto const& stream : kValidStreams)
    {
      CAPTURE(stream.name);
      auto const pcmFile = nativePcmFile(stream.encoding);
      auto decoderPtr = ao::test::requireValue(AlacDecoderSession::open(corpusPath(stream.name, ".m4a"), std::nullopt));
      auto const& outputFormat = decoderPtr->streamInfo().outputFormat;
      REQUIRE(outputFormat.encoding == stream.encoding);

      auto const pcm = readAllPcm(*decoderPtr);
      auto const expected = ao::test::readFile(corpusPath(stream.name, pcmFile.extension));
      REQUIRE(pcm.size() == expected.size());

      auto const [pcmIt, expectedIt] = std::ranges::mismatch(pcm, expected, isFileByte);

      if (pcmIt != pcm.end())
      {
        auto const offset = static_cast<std::size_t>(pcmIt - pcm.begin());
        auto const frameBytes = outputFormat.channels * pcmFile.sampleBytes;
        FAIL_CHECK("first mismatch at frame " << (offset / frameBytes) << ", channel "
                                              << ((offset % frameBytes) / pcmFile.sampleBytes));
      }
    }
  }

  TEST_CASE("AlacDecoderSession - malformed corpus streams fail the first read with DecodeFailed")
  {
    for (auto const name : kMalformedStreams)
    {
      CAPTURE(name);
      auto decoderPtr = ao::test::requireValue(AlacDecoderSession::open(corpusPath(name, ".m4a"), std::nullopt));

      auto const blockRes = decoderPtr->readNextBlock();

      CHECK_FALSE(blockRes);

      if (!blockRes)
      {
        CHECK(blockRes.error().code == Error::Code::DecodeFailed);
      }
    }
  }

  TEST_CASE("AlacDecoderSession - a malformed later packet fails its read after the first packet decodes")
  {
    auto decoderPtr =
      ao::test::requireValue(AlacDecoderSession::open(corpusPath("cut-16-mono-second-packet", ".m4a"), std::nullopt));

    auto const firstRes = decoderPtr->readNextBlock();
    REQUIRE(firstRes);
    CHECK_FALSE(firstRes->endOfStream);
    auto const expected = ao::test::readFile(corpusPath("cut-16-mono-second-packet", ".s16le"));
    CHECK(std::ranges::equal(firstRes->bytes, expected, isFileByte));

    auto const secondRes = decoderPtr->readNextBlock();
    REQUIRE_FALSE(secondRes);
    CHECK(secondRes.error().code == Error::Code::DecodeFailed);
  }
} // namespace ao::audio::test
