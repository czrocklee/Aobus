// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/playback/QualityPanel.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/common/TextCell.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/audio/BackendIds.h>
#include <ao/audio/ChannelDeliveryEvidence.h>
#include <ao/audio/Device.h>
#include <ao/audio/OutputCatalog.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/audio/Quality.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/audio/SignalFormat.h>
#include <ao/audio/flow/Graph.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/playback/quality/AudioQualityFormatter.h>
#include <ao/uimodel/playback/soul/AobusSoulViewModel.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    QualityPanelView englishQualityPanel(rt::PlaybackTransportSnapshot const& state,
                                         std::int32_t const terminalColumns = 0)
    {
      return qualityPanel(ao::test::englishMessageCatalog(), state, defaultKeymapPlan(), terminalColumns);
    }

    audio::SignalFormat cdFormat()
    {
      return audio::SignalFormat{.sampleRate = 44100, .channels = 2, .precisionBits = 16};
    }

    std::optional<ftxui::Box> findParagraphCells(ftxui::Screen const& screen, std::string_view const text)
    {
      // Include wide-glyph continuation cells instead of treating UTF-8 bytes as terminal columns.
      auto const glyphs = ftxui::Utf8ToGlyphs(text);

      if (glyphs.empty() || glyphs.size() > static_cast<std::size_t>(screen.dimx()))
      {
        return std::nullopt;
      }

      auto const columns = static_cast<std::int32_t>(glyphs.size());

      for (std::int32_t row = 0; row < screen.dimy(); ++row)
      {
        for (std::int32_t column = 0; column <= screen.dimx() - columns; ++column)
        {
          bool matches = true;

          for (std::int32_t offset = 0; offset < columns; ++offset)
          {
            auto const& expected = glyphs[static_cast<std::size_t>(offset)];
            auto const& actual = screen.PixelAt(column + offset, row).character;
            // Paragraph word separators may be unpainted cells; each still occupies one column.
            if (actual != expected && !(actual.empty() && expected == " "))
            {
              matches = false;
              break;
            }
          }

          if (matches)
          {
            return ftxui::Box{.x_min = column, .x_max = column + columns - 1, .y_min = row, .y_max = row};
          }
        }
      }

      return std::nullopt;
    }
  } // namespace

  TEST_CASE("QualityPanel - renders empty pipeline state")
  {
    auto const state =
      rt::PlaybackTransportSnapshot{.quality = audio::QualityResult{.overall = audio::Quality::Unknown}};

    auto const text = renderText(englishQualityPanel(state).elementPtr, 96);
    auto const titleLine = std::string_view{text}.substr(0, text.find('\n'));

    // Titled like every other popover even before a device is selected.
    CHECK(titleLine.contains("─ Pipeline "));
    CHECK_FALSE(text.contains("Quality"));
    CHECK_FALSE(text.contains("Audio Pipeline"));
    CHECK(text.contains("No audio pipeline yet"));
    CHECK_FALSE(text.contains("Channel layout not identified"));
    CHECK_FALSE(text.contains("toggle"));
    CHECK(text.contains("Esc close"));
  }

  TEST_CASE("QualityPanel - renders selected device pipeline and findings")
  {
    auto const state =
      rt::PlaybackTransportSnapshot{
        .output =
          rt::OutputState{
            .selectedDevice =
              audio::OutputDeviceSelection{
                .backendId = audio::BackendId{"mock_backend"},
                .deviceId = audio::DeviceId{"dac"},
              },
            .availableBackends =
              std::vector{
                audio::OutputCatalogEntry{
                  .descriptor = {.id = audio::BackendId{"mock_backend"}},
                  .devices =
                    std::vector{
                      audio::Device{.id = audio::DeviceId{"dac"}, .displayName = "Studio DAC"},
                    },
                },
              },
          },
        .quality =
          audio::QualityResult{
            .sourceQuality = audio::Quality::BitwisePerfect,
            .pipelineQuality = audio::Quality::LinearIntervention,
            .overall = audio::Quality::LinearIntervention,
            .assessments =
              std::vector{
                audio::NodeQualityAssessment{
                  .nodeId = "ao-source",
                  .nodeName = "FLAC",
                  .nodeType = audio::flow::NodeType::Source,
                  .optFormat = cdFormat(),
                  .worstQuality = audio::Quality::BitwisePerfect,
                  .findings =
                    std::vector{
                      audio::QualityFinding{
                        .kind = audio::QualityFindingKind::BitPerfect,
                        .quality = audio::Quality::BitwisePerfect,
                      },
                    },
                },
                audio::NodeQualityAssessment{
                  .nodeId = "ao-sink",
                  .nodeName = "DAC",
                  .nodeType = audio::flow::NodeType::Sink,
                  .optFormat = cdFormat(),
                  .worstQuality = audio::Quality::LinearIntervention,
                  .findings =
                    std::vector{
                      audio::QualityFinding{
                        .kind = audio::QualityFindingKind::BitPerfect,
                        .quality = audio::Quality::BitwisePerfect,
                      },
                      audio::QualityFinding{
                        .kind = audio::QualityFindingKind::SoftwareVolumeModification,
                        .quality = audio::Quality::LinearIntervention,
                      },
                    },
                },
              },
          },
    };

    auto const text = renderText(englishQualityPanel(state).elementPtr, 96);
    auto const titleLine = std::string_view{text}.substr(0, text.find('\n'));

    // The device is the popover's context, not its title.
    CHECK(titleLine.contains("─ Pipeline ─ Studio DAC "));
    CHECK_FALSE(text.contains("Quality"));
    CHECK(text.contains("[Source] FLAC"));
    CHECK(text.contains("44.1 kHz"));
    CHECK(text.contains("[Device] DAC"));
    CHECK(text.contains("Software volume attenuation"));
    CHECK(text.contains("Pipeline intervention"));
  }

  TEST_CASE("QualityPanel - shows the device from the selected backend when IDs collide")
  {
    auto const state = rt::PlaybackTransportSnapshot{
      .output =
        rt::OutputState{
          .selectedDevice = {.backendId = audio::kBackendPipeWire, .deviceId = audio::DeviceId{"dac"}},
          .availableBackends =
            {
              {
                .descriptor = {.id = audio::kBackendAlsa},
                .devices = {{.id = audio::DeviceId{"dac"}, .displayName = "Other DAC"}},
              },
              {
                .descriptor = {.id = audio::kBackendPipeWire},
                .devices = {{.id = audio::DeviceId{"dac"}, .displayName = "Selected Studio Digital Audio Converter"}},
              },
            },
        },
    };

    auto const text = renderText(englishQualityPanel(state).elementPtr, 96);
    auto const titleLine = std::string_view{text}.substr(0, text.find('\n'));

    CHECK(titleLine.contains("─ Pipeline ─ Selected Studio Digital Audio Converter "));
    CHECK_FALSE(titleLine.contains("Other DAC"));
  }

  TEST_CASE("QualityPanel - localizes the selected unnamed system default")
  {
    auto const textCatalog = ao::test::messageCatalog("de-DE");
    auto const state = rt::PlaybackTransportSnapshot{
      .output =
        rt::OutputState{
          .selectedDevice = {.backendId = audio::kBackendPipeWire},
          .availableBackends = {{.descriptor = {.id = audio::kBackendPipeWire}, .devices = {{.isDefault = true}}}},
        },
    };

    auto const text = renderText(qualityPanel(textCatalog, state, defaultKeymapPlan(), 0).elementPtr, 96);
    auto const titleLine = std::string_view{text}.substr(0, text.find('\n'));

    CHECK(titleLine.contains("─ Audiokette ─ Systemstandard "));
  }

  TEST_CASE("QualityPanel - does not show another backend's default for a missing route")
  {
    auto state = rt::PlaybackTransportSnapshot{
      .output =
        rt::OutputState{
          .availableBackends =
            {
              {
                .descriptor = {.id = audio::kBackendCoreAudio},
                .devices = {{.displayName = "Other backend default", .isDefault = true}},
              },
            },
        },
    };

    SECTION("disabled output")
    {
      state.output.selectedDevice.backendId = audio::kBackendNone;
    }

    SECTION("unavailable selected backend")
    {
      state.output.selectedDevice.backendId = audio::kBackendPipeWire;
    }

    auto const text = renderText(englishQualityPanel(state).elementPtr, 96);
    auto const titleLine = std::string_view{text}.substr(0, text.find('\n'));

    CHECK(titleLine.contains("─ Pipeline ──"));
    CHECK_FALSE(titleLine.contains("Other backend default"));
    CHECK_FALSE(titleLine.contains("System Default"));
  }

  TEST_CASE("QualityPanel - localizes semantic copy and preserves external names")
  {
    auto const textCatalog = ao::test::messageCatalog("de-DE");
    auto
      state =
        rt::PlaybackTransportSnapshot{
          .output =
            rt::OutputState{
              .selectedDevice =
                audio::OutputDeviceSelection{
                  .backendId = audio::BackendId{"mock_backend"},
                  .deviceId = audio::DeviceId{"dac"},
                },
              .availableBackends =
                {
                  audio::OutputCatalogEntry{
                    .descriptor = {.id = audio::BackendId{"mock_backend"}},
                    .devices = {audio::Device{.id = audio::DeviceId{"dac"}, .displayName = "Dvořák DAC"}},
                  },
                },
            },
          .quality =
            audio::QualityResult{
              .sourceQuality = audio::Quality::BitwisePerfect,
              .pipelineQuality = audio::Quality::LinearIntervention,
              .overall = audio::Quality::LinearIntervention,
              .assessments =
                {
                  audio::NodeQualityAssessment{
                    .nodeName = "誰か",
                    .nodeType = audio::flow::NodeType::Source,
                    .optFormat = cdFormat(),
                    .findings =
                      {
                        audio::QualityFinding{
                          .kind = audio::QualityFindingKind::Resampling,
                          .quality = audio::Quality::LinearIntervention,
                          .optFromFormat = cdFormat(),
                          .optToFormat = audio::SignalFormat{.sampleRate = 48000, .channels = 2, .precisionBits = 16},
                        },
                      },
                  },
                },
            },
    };

    auto const text = renderText(qualityPanel(textCatalog, state, defaultKeymapPlan(), 0).elementPtr, 96);

    CHECK(text.contains("Dvořák DAC"));
    CHECK(text.contains("[Quelle] 誰か"));
    CHECK(text.contains("Neuabtastung: 44100 Hz → 48000 Hz"));
    CHECK(text.contains("Signalverarbeitung in der Audiokette"));

    state.quality.assessments.clear();
    auto const emptyText = renderText(qualityPanel(textCatalog, state, defaultKeymapPlan(), 0).elementPtr, 96);
    CHECK(emptyText.contains("Noch keine Audiokette"));
  }

  TEST_CASE("QualityPanel - width follows content and terminal bounds")
  {
    auto state = rt::PlaybackTransportSnapshot{.quality = audio::QualityResult{.overall = audio::Quality::Unknown}};
    auto const narrowColumns = englishQualityPanel(state, 120).columns;

    state.quality.assessments = std::vector{
      audio::NodeQualityAssessment{
        .nodeName = "Extremely Long Decoder Stage Name",
        .nodeType = audio::flow::NodeType::Source,
        .optFormat = cdFormat(),
      },
    };

    CHECK(englishQualityPanel(state, 120).columns > narrowColumns);
    CHECK(englishQualityPanel(state, 32).columns == 32);
  }

  TEST_CASE("QualityPanel - renders layout uncertainty separately from the numerical headline")
  {
    auto state = rt::PlaybackTransportSnapshot{
      .quality =
        audio::QualityResult{
          .sourceQuality = audio::Quality::BitwisePerfect,
          .pipelineQuality = audio::Quality::BitwisePerfect,
          .overall = audio::Quality::BitwisePerfect,
          .assessments = {{.nodeType = audio::flow::NodeType::Source, .optFormat = cdFormat()}},
        },
    };

    auto const unknown = renderText(englishQualityPanel(state).elementPtr, 96);
    CHECK(unknown.contains("Bit-perfect PCM (observed software path)"));
    CHECK(unknown.contains("Channel layout not identified"));
    CHECK(unknown.contains("2 ch"));
    CHECK_FALSE(unknown.contains("Stereo"));

    state.quality.channelConfidence = audio::ChannelConfidence::Unverified;
    auto const unverified = renderText(englishQualityPanel(state).elementPtr, 96);
    CHECK(unverified.contains("Bit-perfect PCM (observed software path)"));
    CHECK(unverified.contains("Channel delivery not proved"));

    state.quality.channelConfidence = audio::ChannelConfidence::Inferred;
    CHECK(renderText(englishQualityPanel(state).elementPtr, 96).contains("Source channel layout inferred"));

    state.quality.channelConfidence = audio::ChannelConfidence::Verified;
    auto const verified = renderText(englishQualityPanel(state).elementPtr, 96);
    CHECK(verified.contains("Bit-perfect PCM (observed software path)"));
    CHECK_FALSE(verified.contains("Channel layout not identified"));
    CHECK_FALSE(verified.contains("Source channel layout inferred"));
    CHECK_FALSE(verified.contains("Channel delivery not proved"));
  }

  TEST_CASE("QualityPanel - narrow terminal cells retain wrapped headlines and independent notes")
  {
    struct Case final
    {
      std::string_view locale;
      audio::ChannelConfidence confidence;
      std::vector<std::string_view> headlineChunks;
      std::vector<std::string_view> noteChunks;
      bool noteWraps = false;
    };

    auto const cases = std::vector<Case>{
      {
        .locale = "en-US",
        .confidence = audio::ChannelConfidence::Unknown,
        .headlineChunks = {"Bit-perfect PCM", "(observed", "software", "path)"},
        .noteChunks = {"Channel layout", "not", "identified"},
        .noteWraps = true,
      },
      {
        .locale = "en-US",
        .confidence = audio::ChannelConfidence::Unverified,
        .headlineChunks = {"Bit-perfect PCM", "(observed", "software", "path)"},
        .noteChunks = {"Channel delivery", "not", "proved"},
      },
      {
        .locale = "zh-CN",
        .confidence = audio::ChannelConfidence::Unknown,
        .headlineChunks = {"Bit-Perfect", "PCM", "（已观测的软件链路）"},
        .noteChunks = {"声道布局未识别"},
      },
      {
        .locale = "zh-CN",
        .confidence = audio::ChannelConfidence::Unverified,
        .headlineChunks = {"Bit-Perfect", "PCM", "（已观测的软件链路）"},
        .noteChunks = {"声道传递尚未证实"},
      },
    };
    // A 32-cell constrained popup has room for its border and body gutters.
    // The English Unknown note must wrap; the shorter CJK notes fit in cells,
    // not UTF-8 bytes. The longer numerical headline must wrap in both locales.
    constexpr std::int32_t kNarrowColumns = 32;
    constexpr std::int32_t kWideColumns = 96;

    for (auto const& testCase : cases)
    {
      CAPTURE(testCase.locale, testCase.confidence);
      auto const catalog = ao::test::messageCatalog(testCase.locale);
      auto const state = rt::PlaybackTransportSnapshot{
        .quality =
          {
            .sourceQuality = audio::Quality::BitwisePerfect,
            .pipelineQuality = audio::Quality::BitwisePerfect,
            .overall = audio::Quality::BitwisePerfect,
            .channelConfidence = testCase.confidence,
            .assessments = {{.nodeType = audio::flow::NodeType::Source}},
          },
      };
      auto const presentation = uimodel::AudioQualityFormatter{catalog}.presentation(state.quality);
      auto const wide =
        renderElementFit(qualityPanel(catalog, state, defaultKeymapPlan(), kWideColumns).elementPtr, kWideColumns);
      INFO(wide.text);
      REQUIRE(findParagraphCells(wide.screen, presentation.headline));
      REQUIRE(findParagraphCells(wide.screen, presentation.channelNote));
      auto const wideRows = wide.screen.dimy();
      auto const narrow =
        renderElementFit(qualityPanel(catalog, state, defaultKeymapPlan(), kNarrowColumns).elementPtr, kNarrowColumns);
      INFO(narrow.text);
      CHECK(narrow.screen.PixelAt(kNarrowColumns - 1, 1).character == "│");
      CHECK(narrow.screen.dimy() > wideRows);
      CHECK_FALSE(findParagraphCells(narrow.screen, presentation.headline));
      CHECK(findParagraphCells(narrow.screen, presentation.channelNote).has_value() == !testCase.noteWraps);
      std::int32_t lastHeadlineRow = -1;

      for (bool const isNote : {false, true})
      {
        auto const& chunks = isNote ? testCase.noteChunks : testCase.headlineChunks;
        std::int32_t firstRow = -1;
        std::int32_t previousRow = -1;
        std::int32_t previousColumn = -1;

        for (auto const chunk : chunks)
        {
          CAPTURE(chunk);
          // Inspect actual screen glyphs, including CJK continuation cells,
          // rather than joining or slicing flattened rendered lines.
          auto const optCells = findParagraphCells(narrow.screen, chunk);
          REQUIRE(optCells);
          CHECK(optCells->x_min >= 2);
          CHECK(optCells->x_min + cellWidth(chunk) <= kNarrowColumns - 2);
          CHECK(
            (optCells->y_min > previousRow || (optCells->y_min == previousRow && optCells->x_min > previousColumn)));
          checkSecondaryText(narrow.screen.PixelAt(optCells->x_min, optCells->y_min));

          if (firstRow < 0)
          {
            firstRow = optCells->y_min;
          }

          previousRow = optCells->y_min;
          previousColumn = optCells->x_min;
        }

        if (isNote)
        {
          CHECK(firstRow > lastHeadlineRow);
          CHECK((previousRow > firstRow) == testCase.noteWraps);
        }
        else
        {
          CHECK(previousRow > firstRow);
          lastHeadlineRow = previousRow;
        }
      }
    }
  }

  TEST_CASE("QualityPanel - categories pair monochrome symbols with Soul colors")
  {
    using uimodel::AudioQualityCategory;
    auto const check =
      [](AudioQualityCategory const category, std::string_view const symbol, uimodel::AobusSoulRgb const color)
    {
      CAPTURE(category);
      auto const indicator = qualityIndicatorStyle(category);
      CHECK(indicator.symbol == symbol);
      CHECK(indicator.color == color);
    };

    check(AudioQualityCategory::Medal, "*", uimodel::kAobusSoulRadiant);
    check(AudioQualityCategory::Positive, "+", uimodel::kAobusSoulFlowing);
    check(AudioQualityCategory::Diagnostic, "~", uimodel::kAobusSoulTurbulent);
    check(AudioQualityCategory::Warning, "!", uimodel::kAobusSoulTurbulent);
    check(AudioQualityCategory::Clipped, "X", uimodel::kAobusSoulBurning);
    check(AudioQualityCategory::Informational, "i", uimodel::kAobusSoulVeiled);
    check(AudioQualityCategory::Unknown, "?", uimodel::kAobusSoulVeiled);
  }

  TEST_CASE("QualityPanel - monochrome distinguishes findings without moving the headline")
  {
    auto const state = rt::PlaybackTransportSnapshot{
      .quality =
        {
          .sourceQuality = audio::Quality::LossySource,
          .pipelineQuality = audio::Quality::LinearIntervention,
          .overall = audio::Quality::LossySource,
          .assessments =
            {
              {
                .nodeType = audio::flow::NodeType::Source,
                .findings = {{.kind = audio::QualityFindingKind::LossySource, .quality = audio::Quality::LossySource}},
              },
              {
                .nodeType = audio::flow::NodeType::Sink,
                .findings =
                  {
                    {
                      .kind = audio::QualityFindingKind::Truncation,
                      .quality = audio::Quality::LinearIntervention,
                    },
                  },
              },
            },
        },
    };

    auto const render = [&]
    {
      auto const panel = englishQualityPanel(state, 96);
      return renderElementFit(panel.elementPtr, panel.columns);
    };
    auto const restorePalette = usePalette(ftxui::Terminal::Color::Palette1);
    auto const mono = render();
    auto const restoreMono = usePalette(ftxui::Terminal::Color::TrueColor);
    auto const color = render();
    REQUIRE(mono.screen.dimx() == color.screen.dimx());
    REQUIRE(mono.screen.dimy() == color.screen.dimy());

    auto const checkIndicator =
      [&](std::string_view const label, uimodel::AudioQualityCategory const category, std::int32_t const column)
    {
      CAPTURE(label);
      auto const [symbol, rgb] = qualityIndicatorStyle(category);
      auto const optCells = findParagraphCells(mono.screen, label);
      REQUIRE(optCells);
      auto const optColorCells = findParagraphCells(color.screen, label);
      REQUIRE(optColorCells);
      CHECK(optCells->x_min == optColorCells->x_min);
      CHECK(optCells->y_min == optColorCells->y_min);
      checkSecondaryText(mono.screen.PixelAt(optCells->x_min, optCells->y_min));
      checkSecondaryText(color.screen.PixelAt(optColorCells->x_min, optColorCells->y_min));
      auto const& indicator = mono.screen.PixelAt(column, optCells->y_min);
      CHECK(indicator.character == symbol);
      checkSecondaryText(indicator);
      auto const& dot = color.screen.PixelAt(column, optColorCells->y_min);
      CHECK(dot.character == "●");
      CHECK(dot.foreground_color == ftxui::Color::RGB(rgb.red, rgb.green, rgb.blue));
    };

    checkIndicator("Lossy source", uimodel::AudioQualityCategory::Informational, 4);
    checkIndicator("Precision truncated", uimodel::AudioQualityCategory::Diagnostic, 4);
    checkIndicator("Pipeline intervention", uimodel::AudioQualityCategory::Diagnostic, 2);
  }
} // namespace ao::tui::test
