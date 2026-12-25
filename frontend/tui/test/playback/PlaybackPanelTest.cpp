// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/playback/PlaybackPanel.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/audio/Quality.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/audio/Transport.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>
#include <ao/uimodel/playback/soul/AobusSoulViewModel.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ao::tui::test
{
  namespace
  {
    ftxui::Element englishPlaybackBar(PlaybackBarViewState const& view)
    {
      return playbackBar(ao::test::englishMessageCatalog(), view);
    }

    bool isBrailleGlyph(std::string const& character)
    {
      return character.size() == 3 && static_cast<unsigned char>(character[0]) == 0xE2 &&
             (static_cast<unsigned char>(character[1]) & 0xFC) == 0xA0;
    }

    bool containsBrailleGlyph(std::string const& text)
    {
      for (std::size_t index = 0; index + 1 < text.size(); ++index)
      {
        if (static_cast<unsigned char>(text[index]) == 0xE2 &&
            (static_cast<unsigned char>(text[index + 1]) & 0xFC) == 0xA0)
        {
          return true;
        }
      }

      return false;
    }

    std::int32_t cellIndexOf(ftxui::Screen const& screen, std::string const& needle, std::int32_t const row = 0)
    {
      auto const needleColumns = static_cast<std::int32_t>(needle.size());

      for (std::int32_t column = 0; column <= screen.dimx() - needleColumns; ++column)
      {
        bool matches = true;

        for (std::int32_t offset = 0; offset < needleColumns; ++offset)
        {
          auto const needleCell = std::string(1, needle[static_cast<std::size_t>(offset)]);

          if (screen.PixelAt(column + offset, row).character != needleCell)
          {
            matches = false;
            break;
          }
        }

        if (matches)
        {
          return column;
        }
      }

      return -1;
    }
  } // namespace

  TEST_CASE("PlaybackPanel - playback bar renders idle fallback state")
  {
    auto const restore = usePalette(ftxui::Terminal::Color::TrueColor);
    auto const state = rt::PlaybackTransportSnapshot{.duration = std::chrono::seconds{125}};

    auto seekRailBox = ftxui::Box{.x_min = 30, .x_max = 53, .y_min = 0, .y_max = 0};
    auto const text = renderText(englishPlaybackBar(PlaybackBarViewState{
                                   .playbackState = &state,
                                   .displayElapsed = std::chrono::seconds{65},
                                   .seekRailBox = &seekRailBox,
                                 }),
                                 96);

    CHECK_FALSE(text.contains("Aobus"));
    CHECK_FALSE(text.contains("Library"));
    CHECK_FALSE(text.contains("view:"));
    CHECK(containsBrailleGlyph(text));
    CHECK(text.contains("No active track"));
    CHECK(text.contains('-'));
    CHECK(text.contains("0:00 ─"));
    CHECK_FALSE(text.contains("1:05"));
    CHECK(text.contains("--:--"));
    CHECK_FALSE(text.contains("2:05"));
    CHECK(text.contains("Vol 100%"));
    CHECK(seekRailBox.IsEmpty());
  }

  TEST_CASE("PlaybackPanel - playback bar uses localized copy without changing track data")
  {
    auto const german = ao::test::messageCatalog("de-DE");
    auto state = rt::PlaybackTransportSnapshot{
      .nowPlaying = rt::NowPlayingInfo{.trackId = TrackId{42}, .title = "誰か、海を。"},
      .volume = rt::VolumeState{.level = 0.42F},
    };
    auto text = renderText(playbackBar(german, {.playbackState = &state}), 96);

    CHECK(text.contains("誰か、海を。"));
    CHECK(text.contains("Lautst. 42%"));

    state.nowPlaying.title.clear();
    text = renderText(playbackBar(german, {.playbackState = &state}), 96);
    CHECK(text.contains("Titel 42"));
    CHECK_FALSE(text.contains("Kein aktiver Titel"));

    state.nowPlaying.trackId = kInvalidTrackId;
    text = renderText(playbackBar(german, {.playbackState = &state}), 96);
    CHECK(text.contains("Kein aktiver Titel"));
  }

  TEST_CASE("PlaybackPanel - muted volume remains visible as a mouse target")
  {
    auto const state = rt::PlaybackTransportSnapshot{.volume = rt::VolumeState{.level = 0.42F, .muted = true}};
    auto box = ftxui::Box{};
    auto screen = ftxui::Screen{100, 8};
    ftxui::Render(screen, englishPlaybackBar(PlaybackBarViewState{.playbackState = &state, .volumeBox = &box}));
    CHECK(screen.ToString().contains("Muted"));
    CHECK_FALSE(screen.ToString().contains("42%"));
    CHECK_FALSE(box.IsEmpty());
    auto const optRenderedMutedBox = findTextCells(screen, "Muted");
    REQUIRE(optRenderedMutedBox);
    CHECK(box.x_min <= optRenderedMutedBox->x_min);
    CHECK(box.x_max == optRenderedMutedBox->x_max);
    CHECK(box.y_min == optRenderedMutedBox->y_min);
    CHECK(box.y_max >= optRenderedMutedBox->y_max);
    CHECK(box.y_max < screen.dimy());
  }

  TEST_CASE("PlaybackPanel - playback bar renders current track timing and volume")
  {
    auto const restore = usePalette(ftxui::Terminal::Color::TrueColor);
    auto const state = rt::PlaybackTransportSnapshot{
      .transport = audio::Transport::Playing,
      .occurrenceId = rt::PlaybackOccurrenceId{7},
      .duration = std::chrono::seconds{125},
      .nowPlaying = rt::NowPlayingInfo{.trackId = TrackId{42}, .title = "Signal Path", .artist = "Artist"},
      .volume = rt::VolumeState{.level = 0.42F},
      .quality = audio::QualityResult{.overall = audio::Quality::LosslessFloat},
    };

    auto const text = renderText(
      englishPlaybackBar(PlaybackBarViewState{.playbackState = &state, .displayElapsed = std::chrono::seconds{65}}),
      96);

    CHECK_FALSE(text.contains("view:"));
    CHECK(text.contains("Signal Path"));
    CHECK(text.contains("Artist"));
    CHECK_FALSE(text.contains("Aobus"));
    CHECK(containsBrailleGlyph(text));
    CHECK(text.contains("1:05"));
    CHECK(text.contains("2:05"));
    CHECK(text.contains("Vol 42%"));
  }

  TEST_CASE("PlaybackPanel - current track of unknown duration shows elapsed with a disabled rail")
  {
    for (auto const transport : {audio::Transport::Playing, audio::Transport::Paused, audio::Transport::Idle})
    {
      CAPTURE(transport);
      auto const state = rt::PlaybackTransportSnapshot{
        .transport = transport,
        .ready = transport != audio::Transport::Idle,
        .hasDeferredResume = transport == audio::Transport::Idle,
        .occurrenceId = rt::PlaybackOccurrenceId{7},
        .elapsed = std::chrono::seconds{65},
        .nowPlaying = rt::NowPlayingInfo{.trackId = TrackId{42}, .title = "Signal Path"},
      };
      auto seekRailBox = ftxui::Box{.x_min = 30, .x_max = 53, .y_min = 0, .y_max = 0};
      auto const text = renderText(englishPlaybackBar(PlaybackBarViewState{
                                     .playbackState = &state,
                                     .displayElapsed = state.elapsed,
                                     .seekRailBox = &seekRailBox,
                                   }),
                                   96);

      CHECK(text.contains("Signal Path"));
      CHECK(text.contains("1:05"));
      CHECK(text.contains("──────────────────────── --:--"));
      CHECK_FALSE(text.contains("●"));
      CHECK_FALSE(text.contains("━"));
      CHECK(seekRailBox.IsEmpty());
    }
  }

  TEST_CASE("PlaybackPanel - retained track without an occurrence keeps timing with a disabled rail")
  {
    auto state = rt::PlaybackTransportSnapshot{
      .transport = audio::Transport::Playing,
      .occurrenceId = rt::PlaybackOccurrenceId{7},
      .elapsed = std::chrono::seconds{65},
      .duration = std::chrono::seconds{125},
      .nowPlaying = {.trackId = TrackId{42}, .title = "Signal Path"},
    };
    auto seekRailBox = ftxui::Box{};
    auto const view = PlaybackBarViewState{
      .playbackState = &state,
      .displayElapsed = state.elapsed,
      .seekRailBox = &seekRailBox,
    };

    CHECK(renderText(englishPlaybackBar(view), 96).contains("●"));
    REQUIRE_FALSE(seekRailBox.IsEmpty());

    state.transport = audio::Transport::Idle;
    state.occurrenceId = {};
    auto const text = renderText(englishPlaybackBar(view), 96);

    CHECK(text.contains("Signal Path"));
    CHECK(text.contains("1:05"));
    CHECK(text.contains("──────────────────────── 2:05"));
    CHECK_FALSE(text.contains("●"));
    CHECK(seekRailBox.IsEmpty());
  }

  TEST_CASE("PlaybackPanel - a narrow dock shows elapsed beyond the unknown clock reservation")
  {
    constexpr std::int32_t kColumns = 48;
    auto const state = rt::PlaybackTransportSnapshot{
      .transport = audio::Transport::Playing,
      .occurrenceId = rt::PlaybackOccurrenceId{7},
      .nowPlaying = rt::NowPlayingInfo{.trackId = TrackId{42}, .title = "Signal Path"},
    };
    auto const text = renderText(englishPlaybackBar(PlaybackBarViewState{
                                   .playbackState = &state,
                                   .displayElapsed = std::chrono::hours{100},
                                   .terminalColumns = kColumns,
                                 }),
                                 kColumns);

    CHECK(text.contains("100:00:00"));
    CHECK(text.contains("--:--"));
    CHECK(text.contains("Vol 100%"));
  }

  TEST_CASE("PlaybackPanel - paused soul draws the supplied visual frame at any animation time")
  {
    auto const restore = usePalette(ftxui::Terminal::Color::TrueColor);
    auto const state = rt::PlaybackTransportSnapshot{.transport = audio::Transport::Paused, .ready = true};
    auto const motion = uimodel::aobusSoulMotionAt(std::chrono::milliseconds{2080});
    auto const renderAt =
      [&state](std::chrono::milliseconds const animationElapsed, uimodel::AobusSoulVisualFrame const& soulVisual)
    {
      auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(96), ftxui::Dimension::Fixed(1));
      ftxui::Render(screen,
                    englishPlaybackBar(PlaybackBarViewState{
                      .playbackState = &state,
                      .animationElapsed = animationElapsed,
                      .soulVisual = soulVisual,
                    }));
      return screen;
    };

    auto const radiant = uimodel::aobusSoulVisualFrame(uimodel::kAobusSoulRadiant, motion);
    auto const early = renderAt(std::chrono::milliseconds{0}, radiant);
    auto const late = renderAt(std::chrono::milliseconds{5120}, radiant);
    CHECK(early.PixelAt(0, 0).character == "⢤");
    CHECK(early.PixelAt(1, 0).character == "⣀");
    CHECK(early.PixelAt(2, 0).character == "⡠");
    CHECK(late.PixelAt(0, 0).character == early.PixelAt(0, 0).character);
    CHECK(late.PixelAt(1, 0).character == early.PixelAt(1, 0).character);
    CHECK(late.PixelAt(2, 0).character == early.PixelAt(2, 0).character);
    CHECK(late.PixelAt(1, 0).foreground_color == early.PixelAt(1, 0).foreground_color);

    auto const changed =
      renderAt(std::chrono::milliseconds{5120}, uimodel::aobusSoulVisualFrame(uimodel::kAobusSoulTurbulent, motion));

    CHECK(changed.PixelAt(0, 0).character == early.PixelAt(0, 0).character);
    CHECK(changed.PixelAt(1, 0).character == early.PixelAt(1, 0).character);
    CHECK(changed.PixelAt(2, 0).character == early.PixelAt(2, 0).character);
    CHECK_FALSE(changed.PixelAt(1, 0).foreground_color == early.PixelAt(1, 0).foreground_color);
  }

  TEST_CASE("PlaybackPanel - playback bar anchors the soul button at the far left")
  {
    using ftxui::Terminal::Color;
    auto const state = rt::PlaybackTransportSnapshot{};

    for (auto const palette : {Color::Palette1, Color::Palette16, Color::Palette256, Color::TrueColor})
    {
      CAPTURE(palette);
      auto const restore = usePalette(palette);
      auto soulButtonBox = ftxui::Box{};
      auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(96), ftxui::Dimension::Fixed(1));
      ftxui::Render(
        screen, englishPlaybackBar(PlaybackBarViewState{.playbackState = &state, .soulButtonBox = &soulButtonBox}));

      if (palette == Color::Palette1)
      {
        CHECK(cellIndexOf(screen, "[ ]") == 0);
      }
      else
      {
        CHECK(isBrailleGlyph(screen.PixelAt(1, 0).character));
      }

      CHECK(soulButtonBox.x_min == 0);
      CHECK(soulButtonBox.x_max == 2);
      CHECK(soulButtonBox.y_min == 0);
    }
  }

  TEST_CASE("PlaybackPanel - playback bar previews seek position without percent text")
  {
    auto const state = rt::PlaybackTransportSnapshot{
      .transport = audio::Transport::Playing,
      .occurrenceId = rt::PlaybackOccurrenceId{7},
      .duration = std::chrono::seconds{100},
      .nowPlaying = rt::NowPlayingInfo{.trackId = TrackId{42}, .title = "Signal Path"},
    };

    auto const text = renderText(
      englishPlaybackBar(PlaybackBarViewState{.playbackState = &state, .displayElapsed = std::chrono::seconds{50}}),
      96);

    CHECK_FALSE(text.contains("50%"));
    CHECK(text.contains("●"));
    CHECK(text.contains("1:40"));
  }

  TEST_CASE("PlaybackPanel - playback bar reflects only the seek rail")
  {
    auto const state = rt::PlaybackTransportSnapshot{
      .transport = audio::Transport::Playing,
      .occurrenceId = rt::PlaybackOccurrenceId{7},
      .duration = std::chrono::seconds{100},
      .nowPlaying = rt::NowPlayingInfo{.trackId = TrackId{42}, .title = "Signal Path"},
    };
    auto seekRailBox = ftxui::Box{};

    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(96), ftxui::Dimension::Fixed(1));
    ftxui::Render(screen,
                  englishPlaybackBar(PlaybackBarViewState{
                    .playbackState = &state,
                    .displayElapsed = std::chrono::seconds{50},
                    .seekRailBox = &seekRailBox,
                  }));

    CHECK(screen.ToString().contains("0:50"));
    CHECK(seekRailBox.y_min == 0);
    CHECK(seekRailBox.y_max == 0);
    CHECK(seekRailBox.x_min < seekRailBox.x_max);
    CHECK(seekRailBox.x_min > 0);
  }

  TEST_CASE("PlaybackPanel - playback bar places output selector before elapsed time")
  {
    auto const state = rt::PlaybackTransportSnapshot{
      .occurrenceId = rt::PlaybackOccurrenceId{7},
      .duration = std::chrono::seconds{100},
      .nowPlaying = rt::NowPlayingInfo{.trackId = TrackId{42}, .title = "Signal Path"},
    };
    auto const output = uimodel::OutputDeviceViewState{
      .outputBackendSummary = "PW",
      .outputDeviceStatus = "PipeWire: Studio DAC",
      .hasActiveOutputDevice = true,
    };
    auto outputDeviceBox = ftxui::Box{};
    auto seekRailBox = ftxui::Box{};

    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(120), ftxui::Dimension::Fixed(1));
    ftxui::Render(screen,
                  englishPlaybackBar(PlaybackBarViewState{
                    .playbackState = &state,
                    .outputView = &output,
                    .outputDeviceBox = &outputDeviceBox,
                    .seekRailBox = &seekRailBox,
                    .terminalColumns = 120,
                  }));

    auto const elapsedColumn = cellIndexOf(screen, "0:00");
    REQUIRE(elapsedColumn >= 0);
    CHECK(outputDeviceBox.x_max + 1 == elapsedColumn);
    CHECK(elapsedColumn < seekRailBox.x_min);
    CHECK(outputDeviceBox.y_min == seekRailBox.y_min);
  }

  TEST_CASE("PlaybackPanel - playback bar expands seek rail on wide terminals")
  {
    auto const state = rt::PlaybackTransportSnapshot{
      .occurrenceId = rt::PlaybackOccurrenceId{7},
      .duration = std::chrono::seconds{100},
      .nowPlaying = rt::NowPlayingInfo{.trackId = TrackId{42}, .title = "Signal Path"},
    };
    auto narrowRailBox = ftxui::Box{};
    auto wideRailBox = ftxui::Box{};

    auto narrowScreen = ftxui::Screen::Create(ftxui::Dimension::Fixed(120), ftxui::Dimension::Fixed(1));
    ftxui::Render(narrowScreen,
                  englishPlaybackBar(PlaybackBarViewState{
                    .playbackState = &state,
                    .seekRailBox = &narrowRailBox,
                    .terminalColumns = 72,
                  }));

    auto wideScreen = ftxui::Screen::Create(ftxui::Dimension::Fixed(160), ftxui::Dimension::Fixed(1));
    ftxui::Render(wideScreen,
                  englishPlaybackBar(PlaybackBarViewState{
                    .playbackState = &state,
                    .seekRailBox = &wideRailBox,
                    .terminalColumns = 150,
                  }));

    REQUIRE_FALSE(narrowRailBox.IsEmpty());
    CHECK(narrowRailBox.x_max - narrowRailBox.x_min + 1 == 24);
    CHECK(wideRailBox.x_max - wideRailBox.x_min + 1 == 48);
  }

  TEST_CASE("PlaybackPanel - playback dock stays on one row")
  {
    auto const state = rt::PlaybackTransportSnapshot{
      .transport = audio::Transport::Playing,
      .occurrenceId = rt::PlaybackOccurrenceId{7},
      .duration = std::chrono::seconds{100},
      .nowPlaying = rt::NowPlayingInfo{.trackId = TrackId{42}, .title = "Signal Path"},
    };
    auto seekRailBox = ftxui::Box{};

    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(120), ftxui::Dimension::Fixed(1));
    ftxui::Render(screen,
                  englishPlaybackBar(PlaybackBarViewState{
                    .playbackState = &state,
                    .displayElapsed = std::chrono::seconds{50},
                    .seekRailBox = &seekRailBox,
                  }));

    CHECK(playbackBarRows(20) == 1);
    CHECK(playbackBarRows(24) == 1);
    CHECK(screen.ToString().contains("Signal Path"));
    CHECK(screen.ToString().contains("0:50"));
    CHECK(screen.ToString().contains("1:40"));
    CHECK(seekRailBox.y_min == 0);
    CHECK(seekRailBox.y_max == 0);
  }

  TEST_CASE("PlaybackPanel - playback bar renders output backend badge")
  {
    auto const state = rt::PlaybackTransportSnapshot{};
    auto const output = uimodel::OutputDeviceViewState{
      .outputBackendSummary = "PW",
      .outputDeviceStatus = "PipeWire: Studio DAC",
      .hasActiveOutputDevice = true,
    };

    auto const text =
      renderText(englishPlaybackBar(PlaybackBarViewState{.playbackState = &state, .outputView = &output}), 96);

    CHECK(text.contains("PW"));
    CHECK(text.contains("No active track"));
  }

  TEST_CASE("PlaybackPanel - hovered output selector uses the interactive surface")
  {
    auto const state = rt::PlaybackTransportSnapshot{};
    auto const output = uimodel::OutputDeviceViewState{
      .outputBackendSummary = "PW",
      .outputDeviceStatus = "PipeWire: Studio DAC",
      .hasActiveOutputDevice = true,
    };
    auto outputDeviceBox = ftxui::Box{};

    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(96), ftxui::Dimension::Fixed(1));
    ftxui::Render(screen,
                  englishPlaybackBar(PlaybackBarViewState{
                    .playbackState = &state,
                    .outputView = &output,
                    .outputDeviceBox = &outputDeviceBox,
                    .outputDeviceHovered = true,
                  }));

    auto const pixel = screen.PixelAt(outputDeviceBox.x_min, outputDeviceBox.y_min);
    checkInteractiveSurface(pixel);
  }
} // namespace ao::tui::test
