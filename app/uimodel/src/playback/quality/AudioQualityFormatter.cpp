// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/playback/quality/AudioQualityFormatter.h>

#include <ao/Contract.h>
#include <ao/audio/ChannelDeliveryEvidence.h>
#include <ao/audio/NodeFormat.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/Quality.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/audio/SampleEncoding.h>
#include <ao/audio/SignalFormat.h>
#include <ao/audio/flow/Graph.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ao::uimodel
{
  namespace
  {
    using i18n::MessageArgument;
    using i18n::MessageCatalog;
    using i18n::SharedMessageId;

    std::string requiredMessage(MessageCatalog const& catalog,
                                SharedMessageId const id,
                                std::span<MessageArgument const> const arguments = {})
    {
      auto res = catalog.format(id, arguments);

      if (!res)
      {
        AO_FATAL("Could not format required audio-quality message: {}", res.error().message);
      }

      return std::move(res->text);
    }

    std::string joinSharedApps(std::vector<std::string> const& apps)
    {
      auto text = std::string{};

      for (auto const& app : apps)
      {
        if (!text.empty())
        {
          text += ", ";
        }

        text += app;
      }

      return text;
    }

    std::string precisionLabel(audio::NodeFormat const& format)
    {
      auto const signal = audio::signalFormat(format);
      return std::format(
        "{}{}", signal.precisionBits, signal.sampleKind == audio::SampleKind::FloatingPoint ? "f" : "b");
    }

    constexpr std::uint32_t kFrontCenterSpeakerMask = 0x4U;
    constexpr std::uint32_t kFrontLeftRightSpeakerMask = 0x3U;

    struct SpeakerRole final
    {
      std::uint32_t bit;
      std::string_view token;
    };

    // UI role tokens follow the shared assigned-WAVE universe in ascending
    // bit order. Native mapping tables retain their own platform semantics.
    constexpr auto kSpeakerRoles = std::array{
      SpeakerRole{.bit = 0x1, .token = "FL"},
      SpeakerRole{.bit = 0x2, .token = "FR"},
      SpeakerRole{.bit = 0x4, .token = "FC"},
      SpeakerRole{.bit = 0x8, .token = "LFE"},
      SpeakerRole{.bit = 0x10, .token = "BL"},
      SpeakerRole{.bit = 0x20, .token = "BR"},
      SpeakerRole{.bit = 0x40, .token = "FLC"},
      SpeakerRole{.bit = 0x80, .token = "FRC"},
      SpeakerRole{.bit = 0x100, .token = "BC"},
      SpeakerRole{.bit = 0x200, .token = "SL"},
      SpeakerRole{.bit = 0x400, .token = "SR"},
      SpeakerRole{.bit = 0x800, .token = "TC"},
      SpeakerRole{.bit = 0x1000, .token = "TFL"},
      SpeakerRole{.bit = 0x2000, .token = "TFC"},
      SpeakerRole{.bit = 0x4000, .token = "TFR"},
      SpeakerRole{.bit = 0x8000, .token = "TBL"},
      SpeakerRole{.bit = 0x10000, .token = "TBC"},
      SpeakerRole{.bit = 0x20000, .token = "TBR"},
    };

    static_assert(
      []
      {
        std::uint32_t mask = 0;

        for (auto const& role : kSpeakerRoles)
        {
          mask |= role.bit;
        }

        return mask;
      }() == audio::kWaveSpeakerMask);

    std::string speakerRoleText(std::uint32_t const speakerMask)
    {
      // Reserved and wildcard bits require whole-mask fallback, never a
      // partial role list that would silently discard the unknown positions.
      if ((speakerMask & ~audio::kWaveSpeakerMask) != 0)
      {
        return {};
      }

      auto roles = std::string{};

      for (auto const& role : kSpeakerRoles)
      {
        if ((speakerMask & role.bit) == 0)
        {
          continue;
        }

        if (!roles.empty())
        {
          roles += ' ';
        }

        roles += role.token;
      }

      return roles;
    }

    // Only the FC mono and FL-FR stereo sets carry the localized Mono/Stereo words;
    // a zero mask never guesses roles from the channel count.
    std::string channelText(MessageCatalog const& catalog, std::uint8_t const channels, std::uint32_t const speakerMask)
    {
      if (channels == 1 && speakerMask == kFrontCenterSpeakerMask)
      {
        return requiredMessage(catalog, SharedMessageId::TrackChannelMono);
      }

      if (channels == 2 && speakerMask == kFrontLeftRightSpeakerMask)
      {
        return requiredMessage(catalog, SharedMessageId::TrackChannelStereo);
      }

      auto const channelCount = std::to_string(channels);

      if (speakerMask == 0)
      {
        auto const arguments = std::array{MessageArgument{"count", channelCount}};
        return requiredMessage(catalog, SharedMessageId::AudioChannelsCompact, arguments);
      }

      auto const roles = speakerRoleText(speakerMask);
      auto const layout = roles.empty() ? std::format("0x{:X}", speakerMask) : roles;
      auto const arguments = std::array{
        MessageArgument{"count", channelCount},
        MessageArgument{"layout", layout},
      };
      return requiredMessage(catalog, SharedMessageId::AudioChannelsIdentified, arguments);
    }

    std::string channelMappingFindingLabel(MessageCatalog const& catalog, audio::QualityFinding const& finding)
    {
      auto const hasFormats = finding.optFromFormat && finding.optToFormat;

      // A same-count layout change is exactly what count-only text hides;
      // present each side's effective identity instead of a bare 2 → 2.
      if (hasFormats)
      {
        auto const& fromSignal = audio::signalFormat(*finding.optFromFormat);
        auto const& toSignal = audio::signalFormat(*finding.optToFormat);

        auto const fromMask = finding.optFromSpeakerMask.value_or(fromSignal.speakerMask);
        auto const toMask = finding.optToSpeakerMask.value_or(toSignal.speakerMask);

        if (fromSignal.channels == toSignal.channels && fromMask != toMask)
        {
          // Finding roles may come from native observations without changing the
          // endpoint format's storage-order promise. Catalog arguments borrow
          // these owning strings until formatting finishes.
          auto const fromLayout = channelText(catalog, fromSignal.channels, fromMask);
          auto const toLayout = channelText(catalog, toSignal.channels, toMask);
          auto const layoutArguments = std::array{
            MessageArgument{"fromLayout", fromLayout},
            MessageArgument{"toLayout", toLayout},
          };
          return requiredMessage(catalog, SharedMessageId::AudioFindingChannelLayout, layoutArguments);
        }
      }

      auto const fromChannels = hasFormats ? audio::signalFormat(*finding.optFromFormat).channels : 0;
      auto const toChannels = hasFormats ? audio::signalFormat(*finding.optToFormat).channels : 0;
      auto const fromChannelsText = std::to_string(fromChannels);
      auto const toChannelsText = std::to_string(toChannels);
      auto const arguments = std::array{
        MessageArgument{"hasFormats", hasFormats && fromChannels != toChannels ? "yes" : "no"},
        MessageArgument{"fromChannels", fromChannelsText},
        MessageArgument{"toChannels", toChannelsText},
      };
      return requiredMessage(catalog, SharedMessageId::AudioFindingChannelMapping, arguments);
    }

    bool hasVisibleFinding(audio::QualityResult const& state)
    {
      return std::ranges::any_of(state.assessments,
                                 [](auto const& assessment)
                                 {
                                   return std::ranges::any_of(
                                     assessment.findings,
                                     [](audio::QualityFinding const& finding)
                                     {
                                       return finding.kind != audio::QualityFindingKind::BitPerfect &&
                                              finding.kind != audio::QualityFindingKind::HardwareVolumeModification;
                                     });
                                 });
    }

    bool hasFinding(audio::QualityResult const& state, audio::QualityFindingKind const kind)
    {
      return std::ranges::any_of(
        state.assessments,
        [kind](auto const& assessment)
        { return std::ranges::contains(assessment.findings, kind, &audio::QualityFinding::kind); });
    }

    std::string gainDecibelLabel(float const gain)
    {
      if (gain <= 0.0F || !std::isfinite(gain))
      {
        return {};
      }

      auto const decibels = 20.0 * std::log10(static_cast<double>(gain));
      return std::format("{:+.1f} dB", decibels);
    }

    std::string gainFindingLabel(MessageCatalog const& catalog, SharedMessageId const id, float const gainValue)
    {
      auto const gain = gainDecibelLabel(gainValue);
      auto const arguments = std::array{
        MessageArgument{"hasGain", gain.empty() ? "no" : "yes"},
        MessageArgument{"gain", gain},
      };
      return requiredMessage(catalog, id, arguments);
    }

    AudioQualityPresentation withChannelNote(MessageCatalog const& catalog,
                                             audio::ChannelConfidence const confidence,
                                             AudioQualityPresentation presentation)
    {
      switch (confidence)
      {
        case audio::ChannelConfidence::Unknown:
          presentation.channelNote = requiredMessage(catalog, SharedMessageId::AudioQualityUnknownChannelLayout);
          break;
        case audio::ChannelConfidence::Unverified:
          presentation.channelNote = requiredMessage(catalog, SharedMessageId::AudioQualityUnverifiedChannelDelivery);
          break;
        case audio::ChannelConfidence::Inferred:
          presentation.channelNote = requiredMessage(catalog, SharedMessageId::AudioQualityInferredChannelLayout);
          break;
        case audio::ChannelConfidence::Verified: break;
      }

      return presentation;
    }
  } // namespace

  AudioQualityFormatter::AudioQualityFormatter(MessageCatalog catalog)
    : _catalog{std::move(catalog)}
  {
  }

  std::string AudioQualityFormatter::nodeTypeLabel(audio::flow::NodeType const type) const
  {
    using Type = audio::flow::NodeType;

    auto id = SharedMessageId::AudioNodeUnknown;

    switch (type)
    {
      case Type::Source: id = SharedMessageId::AudioNodeSource; break;
      case Type::Decoder: id = SharedMessageId::AudioNodeDecoder; break;
      case Type::Engine: id = SharedMessageId::AudioNodeEngine; break;
      case Type::Stream: id = SharedMessageId::AudioNodeStream; break;
      case Type::Intermediary: id = SharedMessageId::AudioNodeFilter; break;
      case Type::Sink: id = SharedMessageId::AudioNodeDevice; break;
      case Type::ExternalSource: id = SharedMessageId::AudioNodeOtherSource; break;
    }

    return requiredMessage(_catalog, id);
  }

  std::string AudioQualityFormatter::formatLabel(audio::NodeFormat const& format) const
  {
    constexpr double kKhzMultiplier = 1000.0;
    auto const signal = audio::signalFormat(format);
    auto const channelsText = channelText(_catalog, signal.channels, signal.speakerMask);

    auto bits = signal.precisionBits;

    if (auto const* pcmFormat = std::get_if<audio::PcmFormat>(&format); pcmFormat != nullptr)
    {
      bits = audio::encodingContainerBits(pcmFormat->encoding);
    }

    auto const sampleRate = std::format("{:.1f}", signal.sampleRate / kKhzMultiplier);
    auto const bitsText = std::to_string(bits);
    auto const arguments = std::array{
      MessageArgument{"sampleRate", sampleRate},
      MessageArgument{"bits", bitsText},
      MessageArgument{"channels", channelsText},
    };
    return requiredMessage(_catalog, SharedMessageId::AudioFormat, arguments);
  }

  std::string AudioQualityFormatter::findingLabel(audio::QualityFinding const& finding) const
  {
    switch (finding.kind)
    {
      case audio::QualityFindingKind::BitPerfect: return "";
      case audio::QualityFindingKind::LossySource:
        return requiredMessage(_catalog, SharedMessageId::AudioFindingLossySource);
      case audio::QualityFindingKind::SoftwareVolumeModification:
        return gainFindingLabel(_catalog, SharedMessageId::AudioFindingSoftwareVolumeAttenuation, finding.gain);
      case audio::QualityFindingKind::SoftwareAmplification:
        return gainFindingLabel(_catalog, SharedMessageId::AudioFindingSoftwareAmplification, finding.gain);
      case audio::QualityFindingKind::HardwareVolumeModification:
        return requiredMessage(_catalog, SharedMessageId::AudioFindingHardwareVolumeModification);
      case audio::QualityFindingKind::UnclassifiedVolumeModification:
        return gainFindingLabel(_catalog, SharedMessageId::AudioFindingUnclassifiedVolumeModification, finding.gain);
      case audio::QualityFindingKind::Muted: return requiredMessage(_catalog, SharedMessageId::AudioFindingMuted);
      case audio::QualityFindingKind::Resampling:
      {
        auto const hasFormats = finding.optFromFormat && finding.optToFormat;
        auto const fromRate = std::to_string(hasFormats ? audio::signalFormat(*finding.optFromFormat).sampleRate : 0);
        auto const toRate = std::to_string(hasFormats ? audio::signalFormat(*finding.optToFormat).sampleRate : 0);
        auto const arguments = std::array{
          MessageArgument{"hasFormats", hasFormats ? "yes" : "no"},
          MessageArgument{"fromRate", fromRate},
          MessageArgument{"toRate", toRate},
        };
        return requiredMessage(_catalog, SharedMessageId::AudioFindingResampling, arguments);
      }
      case audio::QualityFindingKind::ChannelMapping: return channelMappingFindingLabel(_catalog, finding);
      case audio::QualityFindingKind::LosslessPadding:
        return requiredMessage(_catalog, SharedMessageId::AudioFindingLosslessPadding);
      case audio::QualityFindingKind::LosslessFloat:
        return requiredMessage(_catalog, SharedMessageId::AudioFindingLosslessFloat);
      case audio::QualityFindingKind::LosslessRoundTrip:
        return requiredMessage(_catalog, SharedMessageId::AudioFindingLosslessRoundTrip);
      case audio::QualityFindingKind::Truncation:
      {
        auto kind = std::string_view{"other"};
        auto fromPrecision = std::string{};
        auto toPrecision = std::string{};

        if (finding.optFromFormat && finding.optToFormat)
        {
          auto const fromSignal = audio::signalFormat(*finding.optFromFormat);
          auto const toSignal = audio::signalFormat(*finding.optToFormat);
          fromPrecision = precisionLabel(*finding.optFromFormat);
          toPrecision = precisionLabel(*finding.optToFormat);
          kind = "precision";

          if (fromSignal.sampleKind != toSignal.sampleKind)
          {
            kind = fromSignal.sampleKind == audio::SampleKind::FloatingPoint ? "floatToInteger" : "integerToFloat";
          }
        }

        auto const arguments = std::array{
          MessageArgument{"kind", kind},
          MessageArgument{"fromPrecision", fromPrecision},
          MessageArgument{"toPrecision", toPrecision},
        };
        return requiredMessage(_catalog, SharedMessageId::AudioFindingTruncation, arguments);
      }
      case audio::QualityFindingKind::MixedSources:
      {
        auto const apps = joinSharedApps(finding.sharedApps);
        auto const arguments = std::array{
          MessageArgument{"hasApps", apps.empty() ? "no" : "yes"},
          MessageArgument{"apps", apps},
        };
        return requiredMessage(_catalog, SharedMessageId::AudioFindingMixedSources, arguments);
      }
      case audio::QualityFindingKind::Unknown: return "";
    }

    return "";
  }

  std::string AudioQualityFormatter::qualityConclusion(audio::Quality const quality) const
  {
    using audio::Quality;

    switch (quality)
    {
      case Quality::BitwisePerfect: return requiredMessage(_catalog, SharedMessageId::AudioQualityBitPerfectPlayback);
      case Quality::LosslessPadded:
      case Quality::LosslessFloat: return requiredMessage(_catalog, SharedMessageId::AudioQualitySignalPreserved);
      case Quality::LinearIntervention:
        return requiredMessage(_catalog, SharedMessageId::AudioQualityPipelineIntervention);
      case Quality::LossySource: return requiredMessage(_catalog, SharedMessageId::AudioFindingLossySource);
      case Quality::Clipped: return requiredMessage(_catalog, SharedMessageId::AudioQualitySignalClippingDetected);
      case Quality::Unknown: return "";
    }

    return "";
  }

  AudioQualityCategory audioFindingCategory(audio::QualityFinding const& finding) noexcept
  {
    if (finding.kind == audio::QualityFindingKind::SoftwareAmplification)
    {
      return AudioQualityCategory::Warning;
    }

    return audioQualityCategory(finding.quality);
  }

  AudioQualityCategory audioQualityCategory(audio::Quality const quality) noexcept
  {
    using audio::Quality;

    switch (quality)
    {
      case Quality::BitwisePerfect: return AudioQualityCategory::Medal;
      case Quality::LosslessPadded:
      case Quality::LosslessFloat: return AudioQualityCategory::Positive;
      case Quality::LinearIntervention: return AudioQualityCategory::Diagnostic;
      case Quality::LossySource: return AudioQualityCategory::Informational;
      case Quality::Clipped: return AudioQualityCategory::Clipped;
      case Quality::Unknown: return AudioQualityCategory::Unknown;
    }

    return AudioQualityCategory::Unknown;
  }

  AudioQualityPresentation AudioQualityFormatter::presentation(audio::QualityResult const& state) const
  {
    auto const numericalPresentation = [this, &state]
    {
      if (state.overall == audio::Quality::Unknown)
      {
        return AudioQualityPresentation{
          .headline = requiredMessage(_catalog, SharedMessageId::AudioQualityUnknownPipeline),
          .category = AudioQualityCategory::Unknown,
        };
      }

      if (hasFinding(state, audio::QualityFindingKind::SoftwareAmplification))
      {
        return AudioQualityPresentation{
          .headline = requiredMessage(_catalog, SharedMessageId::AudioQualityClippingRisk),
          .category = AudioQualityCategory::Warning,
        };
      }

      if (hasFinding(state, audio::QualityFindingKind::Muted) ||
          hasFinding(state, audio::QualityFindingKind::Truncation) ||
          hasFinding(state, audio::QualityFindingKind::Resampling) ||
          hasFinding(state, audio::QualityFindingKind::SoftwareVolumeModification) ||
          hasFinding(state, audio::QualityFindingKind::UnclassifiedVolumeModification) ||
          hasFinding(state, audio::QualityFindingKind::MixedSources) ||
          hasFinding(state, audio::QualityFindingKind::ChannelMapping))
      {
        return AudioQualityPresentation{
          .headline = qualityConclusion(audio::Quality::LinearIntervention),
          .category = AudioQualityCategory::Diagnostic,
        };
      }

      if (!state.fullyVerified)
      {
        return AudioQualityPresentation{
          .headline = requiredMessage(_catalog, SharedMessageId::AudioQualityPartiallyVerifiedPath),
          .category = AudioQualityCategory::Informational,
        };
      }

      if (hasFinding(state, audio::QualityFindingKind::LosslessPadding) ||
          hasFinding(state, audio::QualityFindingKind::LosslessRoundTrip) ||
          hasFinding(state, audio::QualityFindingKind::LosslessFloat))
      {
        return AudioQualityPresentation{
          .headline = qualityConclusion(audio::Quality::LosslessFloat),
          .category = AudioQualityCategory::Positive,
        };
      }

      if (state.sourceQuality == audio::Quality::LossySource)
      {
        return AudioQualityPresentation{
          .headline = requiredMessage(_catalog, SharedMessageId::AudioQualityCleanLossyDelivery),
          .category = AudioQualityCategory::Informational,
        };
      }

      // The medal describes numerical PCM evidence at the observed software
      // boundary, not proof of speaker routing.
      if (state.sourceQuality == audio::Quality::BitwisePerfect && !hasVisibleFinding(state))
      {
        return AudioQualityPresentation{
          .headline = qualityConclusion(audio::Quality::BitwisePerfect),
          .category = AudioQualityCategory::Medal,
        };
      }

      return AudioQualityPresentation{
        .headline = requiredMessage(_catalog, SharedMessageId::AudioQualityCleanDelivery),
        .category = AudioQualityCategory::Positive,
      };
    };

    if (state.assessments.empty())
    {
      return numericalPresentation();
    }

    return withChannelNote(_catalog, state.channelConfidence, numericalPresentation());
  }
} // namespace ao::uimodel
