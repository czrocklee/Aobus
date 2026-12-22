// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/detail/Mp4PacketSource.h"

#include "audio/test/AlacFrameTestSupport.h"
#include "media/testing/mp4/TestAtoms.h"
#include "testing/TestFixtureSupport.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <span>
#include <vector>

namespace ao::audio::detail::test
{
  namespace
  {
    std::vector<std::uint8_t> makeMp4(std::uint32_t timescale = 44100)
    {
      auto data = std::vector<std::uint8_t>{};
      auto const payload = std::vector<std::uint8_t>{1, 2, 3, 4};
      ao::test::mp4::addAtom(data, "mdat", payload);

      auto const config = ao::test::mp4::makeAtom("alac", {9, 8, 7});
      auto const track = ao::test::mp4::makeCompleteAudioTrackAtom(
        "alac", config, timescale, 88200, static_cast<std::uint32_t>(payload.size()), 1024, 8);
      auto const moov = ao::test::mp4::makeAtom("moov", track);
      data.insert(data.end(), moov.begin(), moov.end());
      return data;
    }
  } // namespace

  TEST_CASE("Mp4PacketSource - exposes selected track packets and timing")
  {
    auto const temp = ao::test::TempFile{makeMp4(), ".m4a"};
    auto source = Mp4PacketSource{};

    REQUIRE(source.open(temp.path, "alac"));
    CHECK(source.isOpen());
    CHECK_FALSE(source.isAtEnd());
    CHECK(source.sampleIndex() == 0);
    auto const expectedPacket = std::to_array<std::uint8_t>({1, 2, 3, 4});
    auto const expectedCookie = ao::test::mp4::makeAtom("alac", {9, 8, 7});
    CHECK(std::ranges::equal(source.packet(), std::as_bytes(std::span<std::uint8_t const>{expectedPacket})));
    CHECK(std::ranges::equal(source.magicCookie(), std::as_bytes(std::span<std::uint8_t const>{expectedCookie})));
    CHECK(source.timescale() == 44100);
    CHECK(source.duration() == std::chrono::seconds{2});
    CHECK(source.firstFrameIndex(44100, 4096) == 0);

    source.advance();
    CHECK(source.isAtEnd());
    CHECK(source.packet().empty());
    CHECK(source.firstFrameIndex(44100, 4096) == 0);

    source.close();
    CHECK_FALSE(source.isOpen());
    CHECK(source.isAtEnd());
    CHECK(!source.seek(std::chrono::milliseconds{10}));
  }

  TEST_CASE("Mp4PacketSource - indexes the second packet in PCM frames")
  {
    constexpr std::uint32_t kSampleRate = 48000;
    constexpr std::uint32_t kFallbackFramesPerPacket = 32;
    auto options = ao::audio::test::AlacFrameTestOptions{.packetCount = 2, .packetDurationTicks = 8};
    std::uint64_t expectedSecondFrame = 16;

    SECTION("Media timescale differs from the sample rate")
    {
      options.mediaTimescale = 24000;
    }

    SECTION("Zero media timescale uses the fallback packet length")
    {
      options.mediaTimescale = 0;
      expectedSecondFrame = 32;
    }

    auto const temp = ao::test::TempFile{ao::audio::test::buildAlacUncompressedFileBytes(options), ".m4a"};
    auto source = Mp4PacketSource{};
    REQUIRE(source.open(temp.path, "alac"));
    REQUIRE(source.sampleCount() == 2);
    CHECK(source.timescale() == options.mediaTimescale);
    CHECK(source.firstFrameIndex(kSampleRate, kFallbackFramesPerPacket) == 0);

    source.advance();
    CHECK(source.firstFrameIndex(kSampleRate, kFallbackFramesPerPacket) == expectedSecondFrame);

    source.advance();
    CHECK(source.isAtEnd());
    CHECK(source.firstFrameIndex(kSampleRate, kFallbackFramesPerPacket) == 0);
  }

  TEST_CASE("Mp4PacketSource - handles selection failures and timescale fallback")
  {
    SECTION("Wrong sample entry closes the source")
    {
      auto const temp = ao::test::TempFile{makeMp4(), ".m4a"};
      auto source = Mp4PacketSource{};
      auto const expectedPacket = std::to_array<std::uint8_t>({1, 2, 3, 4});
      auto const expectedCookie = ao::test::mp4::makeAtom("alac", {9, 8, 7});

      REQUIRE(source.open(temp.path, "alac"));
      CHECK(std::ranges::equal(source.packet(), std::as_bytes(std::span<std::uint8_t const>{expectedPacket})));
      CHECK(std::ranges::equal(source.magicCookie(), std::as_bytes(std::span<std::uint8_t const>{expectedCookie})));

      CHECK_FALSE(source.open(temp.path, "mp4a"));
      CHECK_FALSE(source.isOpen());
      CHECK(source.isAtEnd());
      CHECK(source.sampleIndex() == 0);
      CHECK(source.packet().empty());
      CHECK(source.magicCookie().empty());
      CHECK(source.timescale() == 0);
      CHECK(source.duration() == std::chrono::milliseconds{0});

      REQUIRE(source.open(temp.path, "alac"));
      CHECK(source.isOpen());
      CHECK_FALSE(source.isAtEnd());
      CHECK(source.sampleIndex() == 0);
      CHECK(std::ranges::equal(source.packet(), std::as_bytes(std::span<std::uint8_t const>{expectedPacket})));
      CHECK(std::ranges::equal(source.magicCookie(), std::as_bytes(std::span<std::uint8_t const>{expectedCookie})));
    }

    SECTION("Zero media timescale uses the codec fallback")
    {
      auto const temp = ao::test::TempFile{makeMp4(0), ".m4a"};
      auto source = Mp4PacketSource{};

      REQUIRE(source.open(temp.path, "alac"));
      CHECK(source.timescale() == 0);
      CHECK(source.timescale(44100) == 44100);
      CHECK(source.duration() == std::chrono::milliseconds{0});
      CHECK(source.duration(44100) == std::chrono::seconds{2});
      CHECK(!source.seek(std::chrono::seconds{1}));
      CHECK(source.seek(std::chrono::seconds{1}, 44100));
      CHECK(source.isAtEnd());
    }
  }
} // namespace ao::audio::detail::test
