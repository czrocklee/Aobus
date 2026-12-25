// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/audio/QualityAnalyzer.h>

#include <ao/audio/PcmFormat.h>
#include <ao/audio/Quality.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>
#include <ao/audio/flow/Graph.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ao::audio::test
{
  namespace
  {
    SignalFormat integerSignal(std::uint8_t precisionBits = 16,
                               std::uint32_t sampleRate = 44100,
                               std::uint8_t channels = 2)
    {
      return {
        .sampleRate = sampleRate,
        .channels = channels,
        .precisionBits = precisionBits,
        .sampleKind = SampleKind::Integer,
      };
    }

    PcmFormat pcm(SampleEncoding encoding = SampleEncoding::Signed16Le,
                  std::uint32_t sampleRate = 44100,
                  std::uint8_t channels = 2)
    {
      return {.sampleRate = sampleRate, .channels = channels, .encoding = encoding};
    }

    flow::Graph buildBaseMergedGraph()
    {
      return flow::Graph{
        .nodes =
          {
            {
              .id = "ao-source",
              .type = flow::NodeType::Source,
              .name = "Source",
              .optFormat = integerSignal(),
              .isLossySource = false,
            },
            {.id = "ao-decoder", .type = flow::NodeType::Decoder, .name = "Decoder", .optFormat = pcm()},
            {.id = "ao-engine", .type = flow::NodeType::Engine, .name = "Engine", .optFormat = pcm()},
            {.id = "ao-stream", .type = flow::NodeType::Stream, .name = "Stream", .optFormat = pcm()},
            {.id = "ao-sink", .type = flow::NodeType::Sink, .name = "Sink", .optFormat = pcm()},
          },
        .connections =
          {
            {.sourceId = "ao-source", .destinationId = "ao-decoder", .isActive = true},
            {.sourceId = "ao-decoder", .destinationId = "ao-engine", .isActive = true},
            {.sourceId = "ao-engine", .destinationId = "ao-stream", .isActive = true},
            {.sourceId = "ao-stream", .destinationId = "ao-sink", .isActive = true},
          },
      };
    }

    PcmFormat& pcmAt(flow::Graph& graph, std::size_t index)
    {
      return std::get<PcmFormat>(*graph.nodes[index].optFormat);
    }

    SignalFormat& signalAt(flow::Graph& graph, std::size_t index)
    {
      return std::get<SignalFormat>(*graph.nodes[index].optFormat);
    }

    void setSampleRate(flow::Node& node, std::uint32_t sampleRate)
    {
      std::visit([sampleRate](auto& format) { format.sampleRate = sampleRate; }, *node.optFormat);
    }

    NodeQualityAssessment const* findAssessment(QualityResult const& result, std::string_view id)
    {
      auto const it = std::ranges::find(result.assessments, id, &NodeQualityAssessment::nodeId);
      return it != result.assessments.end() ? &(*it) : nullptr;
    }

    QualityFinding const* findFinding(NodeQualityAssessment const* assessment, QualityFindingKind kind)
    {
      if (assessment == nullptr)
      {
        return nullptr;
      }

      auto const it = std::ranges::find(assessment->findings, kind, &QualityFinding::kind);
      return it != assessment->findings.end() ? &(*it) : nullptr;
    }

    bool hasFinding(NodeQualityAssessment const* assessment, QualityFindingKind kind)
    {
      return findFinding(assessment, kind) != nullptr;
    }
  } // namespace

  TEST_CASE("QualityAnalyzer - unchanged playback path is bitwise perfect")
  {
    auto const result = analyzeAudioQuality(buildBaseMergedGraph());

    CHECK(result.overall == Quality::BitwisePerfect);
    CHECK(result.sourceQuality == Quality::BitwisePerfect);
    CHECK(result.pipelineQuality == Quality::BitwisePerfect);
    CHECK(result.fullyVerified);
    REQUIRE(result.assessments.size() == 5U);

    for (auto const& assessment : result.assessments)
    {
      CHECK(assessment.optFormat);
      CHECK(hasFinding(&assessment, QualityFindingKind::BitPerfect));
    }
  }

  TEST_CASE("QualityAnalyzer - source and pipeline quality remain separate")
  {
    auto graph = buildBaseMergedGraph();
    graph.nodes[0].isLossySource = true;
    setSampleRate(graph.nodes[2], 48000);

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.sourceQuality == Quality::LossySource);
    CHECK(result.pipelineQuality == Quality::LinearIntervention);
    CHECK(result.overall == Quality::LossySource);
    CHECK(hasFinding(findAssessment(result, "ao-source"), QualityFindingKind::LossySource));
    CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::Resampling));
  }

  TEST_CASE("QualityAnalyzer - volume observations retain their intervention class")
  {
    auto graph = buildBaseMergedGraph();

    SECTION("software attenuation")
    {
      graph.nodes[2].softwareVolumeNotUnity = true;
      graph.nodes[2].minSoftwareGain = 0.5F;
      graph.nodes[2].maxSoftwareGain = 0.5F;

      auto const result = analyzeAudioQuality(graph);
      auto const* finding =
        findFinding(findAssessment(result, "ao-engine"), QualityFindingKind::SoftwareVolumeModification);
      REQUIRE(finding != nullptr);
      CHECK(finding->gain == 0.5F);
      CHECK(result.pipelineQuality == Quality::LinearIntervention);
    }

    SECTION("software amplification")
    {
      graph.nodes[2].softwareVolumeNotUnity = true;
      graph.nodes[2].minSoftwareGain = 0.5F;
      graph.nodes[2].maxSoftwareGain = 1.5F;

      auto const result = analyzeAudioQuality(graph);
      auto const* finding = findFinding(findAssessment(result, "ao-engine"), QualityFindingKind::SoftwareAmplification);
      REQUIRE(finding != nullptr);
      CHECK(finding->gain == 1.5F);
      CHECK(result.pipelineQuality == Quality::LinearIntervention);
    }

    SECTION("hardware volume")
    {
      graph.nodes[2].hardwareVolumeNotUnity = true;

      auto const result = analyzeAudioQuality(graph);
      CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::HardwareVolumeModification));
      CHECK(result.pipelineQuality == Quality::BitwisePerfect);
    }

    SECTION("unclassified attenuation carries the positive minimum gain")
    {
      graph.nodes[2].unclassifiedVolumeNotUnity = true;
      graph.nodes[2].minUnclassifiedGain = 0.5F;
      graph.nodes[2].maxUnclassifiedGain = 1.0F;

      auto const result = analyzeAudioQuality(graph);
      auto const* finding =
        findFinding(findAssessment(result, "ao-engine"), QualityFindingKind::UnclassifiedVolumeModification);
      REQUIRE(finding != nullptr);
      CHECK(finding->gain == 0.5F);
      CHECK(result.pipelineQuality == Quality::LinearIntervention);
    }

    SECTION("unclassified amplification keeps its kind and never becomes software amplification")
    {
      graph.nodes[2].unclassifiedVolumeNotUnity = true;
      graph.nodes[2].minUnclassifiedGain = 0.5F;
      graph.nodes[2].maxUnclassifiedGain = 1.5F;

      auto const result = analyzeAudioQuality(graph);
      auto const& assessment = findAssessment(result, "ao-engine");
      auto const* finding = findFinding(assessment, QualityFindingKind::UnclassifiedVolumeModification);
      REQUIRE(finding != nullptr);
      CHECK(finding->gain == 1.5F);
      CHECK_FALSE(hasFinding(assessment, QualityFindingKind::SoftwareAmplification));
      CHECK(result.pipelineQuality == Quality::LinearIntervention);
    }

    SECTION("software and unclassified observations produce independent findings")
    {
      graph.nodes[2].softwareVolumeNotUnity = true;
      graph.nodes[2].minSoftwareGain = 0.5F;
      graph.nodes[2].maxSoftwareGain = 0.5F;
      graph.nodes[2].unclassifiedVolumeNotUnity = true;
      graph.nodes[2].minUnclassifiedGain = 0.5F;
      graph.nodes[2].maxUnclassifiedGain = 1.5F;

      auto const result = analyzeAudioQuality(graph);
      auto const& assessment = findAssessment(result, "ao-engine");
      auto const* softwareFinding = findFinding(assessment, QualityFindingKind::SoftwareVolumeModification);
      auto const* unclassifiedFinding = findFinding(assessment, QualityFindingKind::UnclassifiedVolumeModification);
      REQUIRE(softwareFinding != nullptr);
      REQUIRE(unclassifiedFinding != nullptr);
      CHECK(softwareFinding->gain == 0.5F);
      CHECK(unclassifiedFinding->gain == 1.5F);
      CHECK(result.pipelineQuality == Quality::LinearIntervention);
    }

    SECTION("unclassified observation without a range carries no gain")
    {
      graph.nodes[2].unclassifiedVolumeNotUnity = true;

      auto const result = analyzeAudioQuality(graph);
      auto const* finding =
        findFinding(findAssessment(result, "ao-engine"), QualityFindingKind::UnclassifiedVolumeModification);
      REQUIRE(finding != nullptr);
      CHECK(finding->gain == 0.0F);
      CHECK(result.pipelineQuality == Quality::LinearIntervention);
    }

    SECTION("mute")
    {
      graph.nodes[3].isMuted = true;

      auto const result = analyzeAudioQuality(graph);
      CHECK(hasFinding(findAssessment(result, "ao-stream"), QualityFindingKind::Muted));
      CHECK(result.pipelineQuality == Quality::LinearIntervention);
    }
  }

  TEST_CASE("QualityAnalyzer - external mixing reports shared applications")
  {
    auto graph = buildBaseMergedGraph();
    graph.nodes.push_back(flow::Node{.id = "external-app", .type = flow::NodeType::ExternalSource, .name = "Firefox"});
    graph.connections.push_back(
      flow::Connection{.sourceId = "external-app", .destinationId = "ao-sink", .isActive = true});

    auto const result = analyzeAudioQuality(graph);
    auto const* finding = findFinding(findAssessment(result, "ao-sink"), QualityFindingKind::MixedSources);

    REQUIRE(finding != nullptr);
    CHECK(std::ranges::contains(finding->sharedApps, std::string{"Firefox"}));
    CHECK(result.pipelineQuality == Quality::LinearIntervention);
  }

  TEST_CASE("QualityAnalyzer - wider PCM containers report lossless padding")
  {
    auto graph = buildBaseMergedGraph();
    pcmAt(graph, 1).encoding = GENERATE(SampleEncoding::Signed16Le, SampleEncoding::Signed24PackedLe);

    for (std::size_t index = 2; index < graph.nodes.size(); ++index)
    {
      pcmAt(graph, index).encoding = SampleEncoding::Signed24In32Le;
    }

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.overall == Quality::LosslessPadded);
    CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::LosslessPadding));
    CHECK(hasFinding(findAssessment(result, "ao-stream"), QualityFindingKind::BitPerfect));
  }

  TEST_CASE("QualityAnalyzer - source padding is attributed to the decoder")
  {
    auto graph = buildBaseMergedGraph();

    for (std::size_t index = 1; index < graph.nodes.size(); ++index)
    {
      pcmAt(graph, index).encoding = SampleEncoding::Signed32Le;
    }

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.overall == Quality::LosslessPadded);
    CHECK(hasFinding(findAssessment(result, "ao-decoder"), QualityFindingKind::LosslessPadding));
    CHECK(hasFinding(findAssessment(result, "ao-source"), QualityFindingKind::BitPerfect));
  }

  TEST_CASE("QualityAnalyzer - precision loss reports truncation")
  {
    auto graph = buildBaseMergedGraph();
    signalAt(graph, 0).precisionBits = 32;
    pcmAt(graph, 1) = pcm(SampleEncoding::Signed32Le);

    for (std::size_t index = 2; index < graph.nodes.size(); ++index)
    {
      pcmAt(graph, index) = pcm(SampleEncoding::Signed24PackedLe);
    }

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.overall == Quality::LinearIntervention);
    CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::Truncation));
  }

  TEST_CASE("QualityAnalyzer - channel mapping and truncation remain distinct findings")
  {
    auto graph = buildBaseMergedGraph();
    signalAt(graph, 0).precisionBits = 24;
    pcmAt(graph, 1).encoding = SampleEncoding::Signed24PackedLe;

    for (std::size_t index = 2; index < graph.nodes.size(); ++index)
    {
      pcmAt(graph, index).channels = 1;
      pcmAt(graph, index).encoding = SampleEncoding::Signed16Le;
    }

    auto const result = analyzeAudioQuality(graph);
    auto const* engine = findAssessment(result, "ao-engine");

    CHECK(hasFinding(engine, QualityFindingKind::ChannelMapping));
    CHECK(hasFinding(engine, QualityFindingKind::Truncation));
  }

  TEST_CASE("QualityAnalyzer - integer to float conversion uses retained signal precision")
  {
    auto graph = buildBaseMergedGraph();

    for (std::size_t index = 2; index < graph.nodes.size(); ++index)
    {
      pcmAt(graph, index) = pcm(SampleEncoding::Float32Le);
    }

    SECTION("16-bit integer to float32 is lossless")
    {
      auto const result = analyzeAudioQuality(graph);
      CHECK(result.overall == Quality::LosslessFloat);
      CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::LosslessFloat));
    }

    SECTION("24-bit PCM fits float32 even without upstream proof")
    {
      graph.nodes[0].optFormat.reset();
      pcmAt(graph, 1) = pcm(SampleEncoding::Signed24PackedLe);

      auto const result = analyzeAudioQuality(graph);
      CHECK(result.pipelineQuality == Quality::LosslessFloat);
      CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::LosslessFloat));
    }

    SECTION("signed 25-bit PCM fits float32")
    {
      SECTION("direct input without upstream proof")
      {
        graph.nodes[0].optFormat.reset();
        graph.nodes[1].optFormat = integerSignal(25);
      }

      SECTION("source padded to signed 32-bit PCM")
      {
        signalAt(graph, 0).precisionBits = 25;
        pcmAt(graph, 1) = pcm(SampleEncoding::Signed32Le);
      }

      auto const result = analyzeAudioQuality(graph);
      CHECK(result.pipelineQuality == Quality::LosslessFloat);
      CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::LosslessFloat));
    }

    SECTION("float32 cannot preserve all signed samples wider than 25 bits")
    {
      SECTION("direct 26-bit input without upstream proof")
      {
        graph.nodes[0].optFormat.reset();
        graph.nodes[1].optFormat = integerSignal(26);
      }

      SECTION("26-bit or full-width source in signed 32-bit PCM")
      {
        signalAt(graph, 0).precisionBits = GENERATE(std::uint8_t{26}, std::uint8_t{32});
        pcmAt(graph, 1) = pcm(SampleEncoding::Signed32Le);
      }

      auto const result = analyzeAudioQuality(graph);
      CHECK(result.overall == Quality::LinearIntervention);
      CHECK(result.pipelineQuality == Quality::LinearIntervention);
      CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::Truncation));
    }
  }

  TEST_CASE("QualityAnalyzer - clean float round trip preserves proven integer precision")
  {
    auto graph = buildBaseMergedGraph();
    pcmAt(graph, 2) = pcm(SampleEncoding::Float32Le);
    pcmAt(graph, 3) = pcm(SampleEncoding::Float32Le);

    SECTION("direct 16-bit PCM")
    {
      pcmAt(graph, 1) = pcm(SampleEncoding::Signed16Le);
    }

    SECTION("16-bit source padded to signed 32-bit PCM")
    {
      pcmAt(graph, 1) = pcm(SampleEncoding::Signed32Le);
    }

    SECTION("24-bit source padded to signed 32-bit PCM")
    {
      signalAt(graph, 0).precisionBits = 24;
      pcmAt(graph, 1) = pcm(SampleEncoding::Signed32Le);
      pcmAt(graph, 4) = pcm(SampleEncoding::Signed24PackedLe);
    }

    auto const result = analyzeAudioQuality(graph);
    auto const* sink = findAssessment(result, "ao-sink");
    auto const* roundTrip = findFinding(sink, QualityFindingKind::LosslessRoundTrip);

    CHECK(result.pipelineQuality == Quality::LosslessFloat);
    CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::LosslessFloat));
    REQUIRE(roundTrip != nullptr);
    CHECK(roundTrip->quality == Quality::LosslessFloat);
    CHECK_FALSE(hasFinding(sink, QualityFindingKind::Truncation));
  }

  TEST_CASE("QualityAnalyzer - a float32 sink preserves 24-bit precision through a signed 32-bit PCM path")
  {
    auto graph = buildBaseMergedGraph();
    signalAt(graph, 0).precisionBits = 24;

    for (std::size_t index = 1; index < 4; ++index)
    {
      pcmAt(graph, index) = pcm(SampleEncoding::Signed32Le);
    }

    graph.nodes[4].optFormat =
      SignalFormat{.sampleRate = 44100, .channels = 2, .precisionBits = 32, .sampleKind = SampleKind::FloatingPoint};

    auto const result = analyzeAudioQuality(graph);
    auto const* sink = findAssessment(result, "ao-sink");
    CHECK(result.pipelineQuality == Quality::LosslessFloat);
    CHECK(hasFinding(sink, QualityFindingKind::LosslessFloat));
    CHECK_FALSE(hasFinding(sink, QualityFindingKind::Truncation));
  }

  TEST_CASE("QualityAnalyzer - signed 32-bit PCM needs intact padding proof to fit float32")
  {
    auto graph = buildBaseMergedGraph();
    signalAt(graph, 0).precisionBits = 24;
    pcmAt(graph, 1) = pcm(SampleEncoding::Signed24PackedLe);
    pcmAt(graph, 2) = pcm(SampleEncoding::Signed32Le);
    pcmAt(graph, 3) = pcm(SampleEncoding::Float32Le);
    pcmAt(graph, 4) = pcm(SampleEncoding::Float32Le);

    SECTION("prior gain")
    {
      graph.nodes[2].softwareVolumeNotUnity = true;
    }

    SECTION("mixing at the conversion")
    {
      graph.nodes.push_back({.id = "external-app", .type = flow::NodeType::ExternalSource});
      graph.connections.push_back({.sourceId = "external-app", .destinationId = "ao-stream", .isActive = true});
    }

    SECTION("resampling at the conversion")
    {
      setSampleRate(graph.nodes[3], 48000);
      setSampleRate(graph.nodes[4], 48000);
    }

    SECTION("missing decoder format")
    {
      graph.nodes[1].optFormat.reset();
    }

    SECTION("unknown source precision")
    {
      signalAt(graph, 0).precisionBits = 0;
    }

    SECTION("truncation before padding")
    {
      pcmAt(graph, 1) = pcm(SampleEncoding::Signed16Le);
    }

    auto const result = analyzeAudioQuality(graph);
    auto const* stream = findAssessment(result, "ao-stream");
    CHECK(result.pipelineQuality == Quality::LinearIntervention);
    CHECK(hasFinding(stream, QualityFindingKind::Truncation));
    CHECK_FALSE(hasFinding(stream, QualityFindingKind::LosslessFloat));
  }

  TEST_CASE("QualityAnalyzer - zero source precision leaves direct PCM conversion unverified")
  {
    auto const sourceKind = GENERATE(SampleKind::Integer, SampleKind::FloatingPoint);
    auto const encoding = GENERATE(SampleEncoding::Signed16Le, SampleEncoding::Float32Le);
    CAPTURE(sourceKind, sampleEncodingName(encoding));
    auto graph = buildBaseMergedGraph();
    signalAt(graph, 0).sampleKind = sourceKind;
    signalAt(graph, 0).precisionBits = 0;

    for (std::size_t index = 1; index < graph.nodes.size(); ++index)
    {
      pcmAt(graph, index).encoding = encoding;
    }

    auto const result = analyzeAudioQuality(graph);
    CHECK_FALSE(result.fullyVerified);
    CHECK(result.pipelineQuality == Quality::BitwisePerfect);
    CHECK(hasFinding(findAssessment(result, "ao-decoder"), QualityFindingKind::BitPerfect));
  }

  TEST_CASE("QualityAnalyzer - zero sink precision preserves independent findings")
  {
    auto graph = buildBaseMergedGraph();
    graph.nodes[4].optFormat = integerSignal(0, 48000, 1);
    graph.nodes[4].softwareVolumeNotUnity = true;

    auto const result = analyzeAudioQuality(graph);
    auto const* sink = findAssessment(result, "ao-sink");
    CHECK_FALSE(result.fullyVerified);
    CHECK_FALSE(hasFinding(sink, QualityFindingKind::LosslessPadding));
    CHECK_FALSE(hasFinding(sink, QualityFindingKind::LosslessFloat));
    CHECK_FALSE(hasFinding(sink, QualityFindingKind::LosslessRoundTrip));
    CHECK_FALSE(hasFinding(sink, QualityFindingKind::Truncation));
    CHECK(hasFinding(sink, QualityFindingKind::Resampling));
    CHECK(hasFinding(sink, QualityFindingKind::ChannelMapping));
    CHECK(hasFinding(sink, QualityFindingKind::SoftwareVolumeModification));
  }

  TEST_CASE("QualityAnalyzer - zero intermediate precision breaks integer round-trip proof")
  {
    auto graph = buildBaseMergedGraph();
    pcmAt(graph, 2).encoding = SampleEncoding::Unknown;
    pcmAt(graph, 3).encoding = SampleEncoding::Signed32Le;

    auto const result = analyzeAudioQuality(graph);
    auto const* sink = findAssessment(result, "ao-sink");
    CHECK_FALSE(result.fullyVerified);
    CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::BitPerfect));
    CHECK(hasFinding(findAssessment(result, "ao-stream"), QualityFindingKind::BitPerfect));
    CHECK(hasFinding(sink, QualityFindingKind::Truncation));
    CHECK_FALSE(hasFinding(sink, QualityFindingKind::LosslessRoundTrip));
  }

  TEST_CASE("QualityAnalyzer - zero source precision cannot prove a lossless return to 16-bit PCM")
  {
    for (auto const& [encoding, expectedFinding] : {
           std::pair{SampleEncoding::Signed32Le, QualityFindingKind::LosslessPadding},
           std::pair{SampleEncoding::Float32Le, QualityFindingKind::LosslessFloat},
         })
    {
      CAPTURE(sampleEncodingName(encoding));
      auto graph = buildBaseMergedGraph();
      signalAt(graph, 0).precisionBits = 0;
      pcmAt(graph, 2) = pcm(encoding);
      pcmAt(graph, 3) = pcm(encoding);

      auto const result = analyzeAudioQuality(graph);
      auto const* sink = findAssessment(result, "ao-sink");
      CHECK(result.pipelineQuality == Quality::LinearIntervention);
      CHECK(hasFinding(findAssessment(result, "ao-engine"), expectedFinding));
      CHECK(hasFinding(sink, QualityFindingKind::Truncation));
      CHECK_FALSE(hasFinding(sink, QualityFindingKind::LosslessRoundTrip));
    }
  }

  TEST_CASE("QualityAnalyzer - interventions invalidate float round-trip proof")
  {
    auto graph = buildBaseMergedGraph();
    pcmAt(graph, 2) = pcm(SampleEncoding::Float32Le);
    pcmAt(graph, 3) = pcm(SampleEncoding::Float32Le);
    graph.nodes[3].softwareVolumeNotUnity = true;

    auto const result = analyzeAudioQuality(graph);
    auto const* sink = findAssessment(result, "ao-sink");

    CHECK(result.pipelineQuality == Quality::LinearIntervention);
    CHECK(hasFinding(sink, QualityFindingKind::Truncation));
    CHECK_FALSE(hasFinding(sink, QualityFindingKind::LosslessRoundTrip));
  }

  TEST_CASE("QualityAnalyzer - native float source quantized to integer is truncation")
  {
    auto graph = buildBaseMergedGraph();
    graph.nodes[0].optFormat =
      SignalFormat{.sampleRate = 44100, .channels = 2, .precisionBits = 32, .sampleKind = SampleKind::FloatingPoint};

    for (std::size_t index = 1; index < 4; ++index)
    {
      pcmAt(graph, index) = pcm(SampleEncoding::Float32Le);
    }

    pcmAt(graph, 4) = pcm(SampleEncoding::Signed32Le);

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.pipelineQuality == Quality::LinearIntervention);
    CHECK(hasFinding(findAssessment(result, "ao-sink"), QualityFindingKind::Truncation));
  }

  // The ALSA sink reports the precision its converter resolves, which may be
  // narrower than the container feeding it. Narrowing back to bits that were
  // only padded on the way in returns the original samples.
  TEST_CASE("QualityAnalyzer - narrowing back to proven integer precision is lossless")
  {
    auto graph = buildBaseMergedGraph();
    signalAt(graph, 0).precisionBits = 24;
    pcmAt(graph, 1) = pcm(SampleEncoding::Signed24PackedLe);
    pcmAt(graph, 2) = pcm(SampleEncoding::Signed32Le);
    pcmAt(graph, 3) = pcm(SampleEncoding::Signed32Le);
    graph.nodes[4].optFormat = integerSignal(24);

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.overall == Quality::LosslessPadded);
    CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::LosslessPadding));
    CHECK(hasFinding(findAssessment(result, "ao-sink"), QualityFindingKind::LosslessRoundTrip));
    CHECK_FALSE(hasFinding(findAssessment(result, "ao-sink"), QualityFindingKind::Truncation));
  }

  TEST_CASE("QualityAnalyzer - an endpoint narrower than the source reports truncation")
  {
    // Same 32-bit container, but the source really has 32 bits, so the endpoint discards eight of them.
    auto graph = buildBaseMergedGraph();
    signalAt(graph, 0).precisionBits = 32;
    pcmAt(graph, 1) = pcm(SampleEncoding::Signed32Le);
    pcmAt(graph, 2) = pcm(SampleEncoding::Signed32Le);
    pcmAt(graph, 3) = pcm(SampleEncoding::Signed32Le);
    graph.nodes[4].optFormat = integerSignal(24);

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.overall == Quality::LinearIntervention);
    CHECK(hasFinding(findAssessment(result, "ao-sink"), QualityFindingKind::Truncation));
  }

  TEST_CASE("QualityAnalyzer - a reduced endpoint after full-precision delivery reports truncation")
  {
    // The Jabra shape: a 24-bit source delivered as 16-bit bytes to a 16-bit
    // endpoint. The loss happens upstream of the sink and must be reported.
    auto graph = buildBaseMergedGraph();
    signalAt(graph, 0).precisionBits = 24;
    pcmAt(graph, 1) = pcm(SampleEncoding::Signed24PackedLe);

    for (std::size_t index = 2; index < 4; ++index)
    {
      pcmAt(graph, index) = pcm(SampleEncoding::Signed16Le);
    }

    graph.nodes[4].optFormat = integerSignal(16);

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.overall == Quality::LinearIntervention);
    CHECK(hasFinding(findAssessment(result, "ao-engine"), QualityFindingKind::Truncation));
    // Once precision is genuinely lost, the sink transition must not be
    // excused as a round trip back to proven bits.
    CHECK_FALSE(hasFinding(findAssessment(result, "ao-sink"), QualityFindingKind::LosslessRoundTrip));
  }

  TEST_CASE("QualityAnalyzer - missing format leaves downstream transitions unverified")
  {
    auto graph = buildBaseMergedGraph();
    graph.nodes[3].optFormat.reset();
    setSampleRate(graph.nodes[4], 48000);

    auto const result = analyzeAudioQuality(graph);

    CHECK_FALSE(result.fullyVerified);
    CHECK(result.pipelineQuality == Quality::BitwisePerfect);
    CHECK_FALSE(findAssessment(result, "ao-stream")->optFormat);
    CHECK_FALSE(hasFinding(findAssessment(result, "ao-sink"), QualityFindingKind::Resampling));
  }

  TEST_CASE("QualityAnalyzer - a reachable Sink wins over a duplicated multi-hop dead end regardless of order")
  {
    auto graph = buildBaseMergedGraph();
    graph.nodes.push_back({.id = "monitor-input", .type = flow::NodeType::Intermediary});
    graph.nodes.push_back({.id = "monitor-endpoint", .type = flow::NodeType::Intermediary});
    auto const sideConnections = std::vector<flow::Connection>{
      {.sourceId = "ao-stream", .destinationId = "monitor-input", .isActive = true},
      {.sourceId = "ao-stream", .destinationId = "monitor-input", .isActive = true},
      {.sourceId = "monitor-input", .destinationId = "monitor-endpoint", .isActive = true},
      {.sourceId = "monitor-input", .destinationId = "monitor-endpoint", .isActive = true},
    };

    SECTION("dead-end branch is listed first")
    {
      auto const sinkConnectionIt = std::ranges::find_if(
        graph.connections, [](flow::Connection const& connection) { return connection.destinationId == "ao-sink"; });
      REQUIRE(sinkConnectionIt != graph.connections.end());
      graph.connections.insert(sinkConnectionIt, sideConnections.begin(), sideConnections.end());
    }

    SECTION("Sink branch is listed first")
    {
      graph.connections.insert(graph.connections.end(), sideConnections.begin(), sideConnections.end());
    }

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.fullyVerified);
    CHECK(result.overall == Quality::BitwisePerfect);
    REQUIRE(result.assessments.size() == 5U);
    CHECK(result.assessments[0].nodeId == "ao-source");
    CHECK(result.assessments[1].nodeId == "ao-decoder");
    CHECK(result.assessments[2].nodeId == "ao-engine");
    CHECK(result.assessments[3].nodeId == "ao-stream");
    CHECK(result.assessments[4].nodeId == "ao-sink");
    CHECK(findAssessment(result, "monitor-input") == nullptr);
    CHECK(findAssessment(result, "monitor-endpoint") == nullptr);
  }

  TEST_CASE("QualityAnalyzer - a reachable Sink wins over a cyclic side branch")
  {
    auto graph = buildBaseMergedGraph();
    graph.nodes.push_back({.id = "cycle-a", .type = flow::NodeType::Intermediary});
    graph.nodes.push_back({.id = "cycle-b", .type = flow::NodeType::Intermediary});

    auto const sinkConnectionIt = std::ranges::find_if(
      graph.connections, [](flow::Connection const& connection) { return connection.destinationId == "ao-sink"; });
    REQUIRE(sinkConnectionIt != graph.connections.end());
    graph.connections.insert(sinkConnectionIt,
                             {
                               {.sourceId = "ao-stream", .destinationId = "cycle-a", .isActive = true},
                               {.sourceId = "cycle-a", .destinationId = "cycle-b", .isActive = true},
                               {.sourceId = "cycle-b", .destinationId = "cycle-a", .isActive = true},
                             });

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.fullyVerified);
    REQUIRE(result.assessments.size() == 5U);
    CHECK(result.assessments.back().nodeId == "ao-sink");
    CHECK(findAssessment(result, "cycle-a") == nullptr);
    CHECK(findAssessment(result, "cycle-b") == nullptr);
  }

  TEST_CASE("QualityAnalyzer - an inactive Sink connection cannot verify the output")
  {
    auto graph = buildBaseMergedGraph();
    auto const sinkConnectionIt = std::ranges::find_if(
      graph.connections, [](flow::Connection const& connection) { return connection.destinationId == "ao-sink"; });
    REQUIRE(sinkConnectionIt != graph.connections.end());
    sinkConnectionIt->isActive = false;

    auto const result = analyzeAudioQuality(graph);

    CHECK_FALSE(result.fullyVerified);
    REQUIRE(result.assessments.size() == 4U);
    CHECK(result.assessments.back().nodeId == "ao-stream");
    CHECK(findAssessment(result, "ao-sink") == nullptr);
  }

  TEST_CASE("QualityAnalyzer - the first stored Sink-reaching branch breaks ties between output paths")
  {
    auto graph = buildBaseMergedGraph();
    graph.nodes.push_back(
      {.id = "alternate-sink", .type = flow::NodeType::Sink, .name = "Alternate Sink", .optFormat = pcm()});
    auto const alternateConnection =
      flow::Connection{.sourceId = "ao-stream", .destinationId = "alternate-sink", .isActive = true};
    auto expectedSinkId = std::string_view{"ao-sink"};

    SECTION("alternate Sink is listed first")
    {
      auto const primaryConnectionIt = std::ranges::find_if(
        graph.connections, [](flow::Connection const& connection) { return connection.destinationId == "ao-sink"; });
      REQUIRE(primaryConnectionIt != graph.connections.end());
      graph.connections.insert(primaryConnectionIt, alternateConnection);
      expectedSinkId = "alternate-sink";
    }

    SECTION("primary Sink is listed first")
    {
      graph.connections.push_back(alternateConnection);
    }

    auto const result = analyzeAudioQuality(graph);

    CHECK(result.fullyVerified);
    REQUIRE(result.assessments.size() == 5U);
    CHECK(result.assessments.back().nodeId == expectedSinkId);
  }

  TEST_CASE("QualityAnalyzer - incomplete and absent playback paths are not verified")
  {
    SECTION("path without sink")
    {
      auto graph = buildBaseMergedGraph();
      graph.nodes.resize(3);
      graph.connections.resize(2);

      auto const result = analyzeAudioQuality(graph);
      CHECK_FALSE(result.fullyVerified);
      CHECK(result.overall == Quality::BitwisePerfect);
    }

    SECTION("cycle without sink")
    {
      auto graph = buildBaseMergedGraph();
      graph.nodes.resize(4);
      graph.connections.resize(3);
      graph.connections.push_back({.sourceId = "ao-stream", .destinationId = "ao-decoder", .isActive = true});

      auto const result = analyzeAudioQuality(graph);
      CHECK_FALSE(result.fullyVerified);
      CHECK(result.overall == Quality::BitwisePerfect);
      REQUIRE(result.assessments.size() == 4U);
      CHECK(result.assessments.back().nodeId == "ao-stream");
    }

    SECTION("empty graph")
    {
      auto const result = analyzeAudioQuality({});
      CHECK(result.overall == Quality::Unknown);
      CHECK(result.assessments.empty());
    }

    SECTION("no Aobus source")
    {
      auto graph = flow::Graph{};
      graph.nodes.push_back(flow::Node{.id = "external", .type = flow::NodeType::ExternalSource});

      auto const result = analyzeAudioQuality(graph);
      CHECK(result.overall == Quality::Unknown);
      CHECK(result.assessments.empty());
    }
  }
} // namespace ao::audio::test
