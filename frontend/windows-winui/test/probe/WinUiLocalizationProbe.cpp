// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "platform/ResourceLanguage.h"
#include "platform/StringResourceFormat.h"
#include "platform/StringResources.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/WinUiMessageId.h>

#include <unknwn.h>
#include <winrt/base.h>

#include <array>
#include <cstdint>
#include <exception>
#include <iomanip>
#include <iostream>
#include <string_view>

namespace
{
  struct ProbeCase final
  {
    std::string_view requestedLocale;
    ao::i18n::MessageRef messageId;
    std::string_view resourceId;
    std::string_view argumentName{};
    std::string_view argumentValue{};
  };

  struct LegacyProbeCase final
  {
    std::string_view requestedLocale;
    std::string_view resourceId;
    std::string_view expectedText;
  };

  std::int32_t run()
  {
    auto systemCatalogRes = ao::i18n::MessageCatalog::createForSystemLocale();

    if (!systemCatalogRes)
    {
      std::cerr << "Could not construct the ICU catalog for the preferred Windows UI language: "
                << systemCatalogRes.error().message << '\n';
      return 1;
    }

    constexpr auto kCases = std::to_array<ProbeCase>({
      {
        .requestedLocale = "en-GB",
        .messageId = ao::i18n::SharedMessageId::PilotLibraryTitle,
        .resourceId = "pilot_library_title",
      },
      {
        .requestedLocale = "de-DE",
        .messageId = ao::i18n::SharedMessageId::PilotRegionalFallback,
        .resourceId = "pilot_regional_fallback",
      },
      {
        .requestedLocale = "de-AT",
        .messageId = ao::i18n::SharedMessageId::PilotEnglishFallback,
        .resourceId = "pilot_english_fallback",
      },
      {
        .requestedLocale = "sv-SE",
        .messageId = ao::i18n::SharedMessageId::PilotLibraryTitle,
        .resourceId = "pilot_library_title",
      },
      {
        .requestedLocale = "qps-ploc",
        .messageId = ao::i18n::SharedMessageId::PilotLibraryTitle,
        .resourceId = "pilot_library_title",
      },
      {
        .requestedLocale = "de-DE",
        .messageId = ao::i18n::SharedMessageId::TrackFieldTitle,
        .resourceId = "track_field_title",
      },
      {
        .requestedLocale = "de-AT",
        .messageId = ao::i18n::SharedMessageId::TrackPresentationLibrary,
        .resourceId = "track_presentation_library",
      },
      {
        .requestedLocale = "de-DE",
        .messageId = ao::i18n::SharedMessageId::TrackPresentationPickerLabel,
        .resourceId = "track_presentation_picker_label",
      },
      {
        .requestedLocale = "en-GB",
        .messageId = ao::i18n::SharedMessageId::TrackFieldChannels,
        .resourceId = "track_field_channels",
      },
      {
        .requestedLocale = "qps-ploc",
        .messageId = ao::i18n::SharedMessageId::TrackPresentationTechnical,
        .resourceId = "track_presentation_technical",
      },
      {
        .requestedLocale = "de-DE",
        .messageId = ao::i18n::SharedMessageId::ShellOpenLibrary,
        .resourceId = "shell_open_library",
      },
      {
        .requestedLocale = "de-AT",
        .messageId = ao::i18n::SharedMessageId::PlaybackVolume,
        .resourceId = "playback_volume",
      },
      {
        .requestedLocale = "de-DE",
        .messageId = ao::i18n::SharedMessageId::PlaybackOutputDevice,
        .resourceId = "playback_output_device",
      },
      {
        .requestedLocale = "qps-ploc",
        .messageId = ao::i18n::SharedMessageId::PlaybackNoOutputDevices,
        .resourceId = "winui_playback_no_output_devices",
      },
      {
        .requestedLocale = "de-DE",
        .messageId = ao::i18n::SharedMessageId::LibraryNavigationPaneTitle,
        .resourceId = "winui_library_navigation_pane_title",
      },
      {
        .requestedLocale = "de-AT",
        .messageId = ao::i18n::SharedMessageId::LibraryFilterPlaceholder,
        .resourceId = "library_filter_placeholder",
      },
      {
        .requestedLocale = "qps-ploc",
        .messageId = ao::i18n::WinUiMessageId::LibraryNavigationPaneResize,
        .resourceId = "winui_library_navigation_pane_resize",
      },
      {
        .requestedLocale = "de-DE",
        .messageId = ao::i18n::SharedMessageId::TrackMoveColumnLeft,
        .resourceId = "winui_track_move_column_left_button/Text",
      },
      {
        .requestedLocale = "qps-ploc",
        .messageId = ao::i18n::SharedMessageId::TrackMoveColumnRight,
        .resourceId = "winui_track_move_column_right_button/Text",
      },
      {.requestedLocale = "de-DE", .messageId = ao::i18n::WinUiMessageId::MoreMenu, .resourceId = "winui_more_menu"},
      {
        .requestedLocale = "qps-ploc",
        .messageId = ao::i18n::SharedMessageId::UnavailableTrack,
        .resourceId = "winui_unavailable_track",
      },
      {
        .requestedLocale = "de-DE",
        .messageId = ao::i18n::SharedMessageId::ErrorWithDetail,
        .resourceId = "winui_error",
        .argumentName = "detail",
        .argumentValue = "Datei fehlt",
      },
      {
        .requestedLocale = "de-AT",
        .messageId = ao::i18n::SharedMessageId::TrackSortColumnUnavailable,
        .resourceId = "track_sort_column_unavailable",
        .argumentName = "column",
        .argumentValue = "Album",
      },
      {
        .requestedLocale = "zh-CN",
        .messageId = ao::i18n::SharedMessageId::TrackSortFailed,
        .resourceId = "track_sort_failed",
        .argumentName = "detail",
        .argumentValue = "视图已关闭",
      },
      {
        .requestedLocale = "zh-CN",
        .messageId = ao::i18n::SharedMessageId::PilotLibraryTitle,
        .resourceId = "pilot_library_title",
      },
      {
        .requestedLocale = "zh-CN",
        .messageId = ao::i18n::SharedMessageId::TrackFieldTitle,
        .resourceId = "track_field_title",
      },
      {
        .requestedLocale = "zh-CN",
        .messageId = ao::i18n::SharedMessageId::ShellOpenLibrary,
        .resourceId = "shell_open_library",
      },
      {
        .requestedLocale = "zh-Hans",
        .messageId = ao::i18n::SharedMessageId::TrackPresentationLibrary,
        .resourceId = "track_presentation_library",
      },
      {
        .requestedLocale = "zh-Hans",
        .messageId = ao::i18n::SharedMessageId::PilotEnglishFallback,
        .resourceId = "pilot_english_fallback",
      },
      {
        .requestedLocale = "zh-TW",
        .messageId = ao::i18n::SharedMessageId::PilotLibraryTitle,
        .resourceId = "pilot_library_title",
      },
      {
        .requestedLocale = "zh-TW",
        .messageId = ao::i18n::SharedMessageId::TrackFieldTitle,
        .resourceId = "track_field_title",
      },
      {
        .requestedLocale = "zh-TW",
        .messageId = ao::i18n::SharedMessageId::ShellOpenLibrary,
        .resourceId = "shell_open_library",
      },
      {
        .requestedLocale = "zh-Hant",
        .messageId = ao::i18n::SharedMessageId::TrackPresentationLibrary,
        .resourceId = "track_presentation_library",
      },
      {
        .requestedLocale = "zh-Hant",
        .messageId = ao::i18n::SharedMessageId::PilotEnglishFallback,
        .resourceId = "pilot_english_fallback",
      },
      {
        .requestedLocale = "zh-Hant",
        .messageId = ao::i18n::SharedMessageId::PilotSimplifiedOnlyProbe,
        .resourceId = "pilot_simplified_only_probe",
      },
      {
        .requestedLocale = "ja-JP",
        .messageId = ao::i18n::SharedMessageId::PilotLibraryTitle,
        .resourceId = "pilot_library_title",
      },
      {
        .requestedLocale = "ja-JP",
        .messageId = ao::i18n::SharedMessageId::TrackFieldTitle,
        .resourceId = "track_field_title",
      },
      {
        .requestedLocale = "ja-JP",
        .messageId = ao::i18n::SharedMessageId::ShellOpenLibrary,
        .resourceId = "shell_open_library",
      },
      {
        .requestedLocale = "ja-JP",
        .messageId = ao::i18n::SharedMessageId::PilotEnglishFallback,
        .resourceId = "pilot_english_fallback",
      },
      {
        .requestedLocale = "es-ES",
        .messageId = ao::i18n::SharedMessageId::PilotLibraryTitle,
        .resourceId = "pilot_library_title",
      },
      {
        .requestedLocale = "es-ES",
        .messageId = ao::i18n::SharedMessageId::TrackFieldTitle,
        .resourceId = "track_field_title",
      },
      {
        .requestedLocale = "es-ES",
        .messageId = ao::i18n::SharedMessageId::ShellOpenLibrary,
        .resourceId = "shell_open_library",
      },
      {
        .requestedLocale = "es-ES",
        .messageId = ao::i18n::SharedMessageId::PilotEnglishFallback,
        .resourceId = "pilot_english_fallback",
      },
      {
        .requestedLocale = "fr-FR",
        .messageId = ao::i18n::SharedMessageId::PilotLibraryTitle,
        .resourceId = "pilot_library_title",
      },
      {
        .requestedLocale = "fr-FR",
        .messageId = ao::i18n::SharedMessageId::TrackFieldTitle,
        .resourceId = "track_field_title",
      },
      {
        .requestedLocale = "fr-FR",
        .messageId = ao::i18n::SharedMessageId::ShellOpenLibrary,
        .resourceId = "shell_open_library",
      },
      {
        .requestedLocale = "fr-FR",
        .messageId = ao::i18n::SharedMessageId::PilotEnglishFallback,
        .resourceId = "pilot_english_fallback",
      },
    });

    for (auto const& probe : kCases)
    {
      auto catalogRes = ao::i18n::MessageCatalog::create(probe.requestedLocale);

      if (!catalogRes)
      {
        std::cerr << "Could not construct the ICU catalog for " << probe.requestedLocale << ": "
                  << catalogRes.error().message << '\n';
        return 2;
      }

      auto configureRes = ao::winui::configureResourceLanguage(catalogRes->requestedLocale());

      if (!configureRes)
      {
        std::cerr << "Could not configure MRT for " << probe.requestedLocale << ": " << configureRes.error().message
                  << '\n';
        return 3;
      }

      auto messageRes = probe.argumentName.empty()
                          ? catalogRes->format(probe.messageId)
                          : catalogRes->format(probe.messageId, {{probe.argumentName, probe.argumentValue}});
      auto const mrtText = probe.argumentName.empty()
                             ? ao::winui::resourceString(probe.resourceId)
                             : ao::winui::formatResource(probe.resourceId, probe.argumentValue);
      ao::winui::resetResourceLanguage();

      if (!messageRes)
      {
        std::cerr << "Could not format the ICU message for " << probe.requestedLocale << ": "
                  << messageRes.error().message << '\n';
        return 4;
      }

      if (mrtText != messageRes->text)
      {
        std::cerr << "MRT and ICU selected different text for " << probe.requestedLocale << " and " << probe.resourceId
                  << "\n  MRT: " << std::quoted(mrtText) << "\n  ICU: " << std::quoted(messageRes->text) << '\n';
        return 5;
      }
    }

    constexpr auto kLegacyCases = std::to_array<LegacyProbeCase>({
      {.requestedLocale = "en-GB", .resourceId = "AppTitleValue", .expectedText = "Aobus"},
      {.requestedLocale = "de-DE", .resourceId = "SoulWindowTitle", .expectedText = "Aobus Soul"},
      {.requestedLocale = "qps-ploc", .resourceId = "AppTitleValue", .expectedText = "Aobus"},
    });

    for (auto const& probe : kLegacyCases)
    {
      auto catalogRes = ao::i18n::MessageCatalog::create(probe.requestedLocale);

      if (!catalogRes)
      {
        std::cerr << "Could not construct the ICU catalog for legacy resource " << probe.resourceId << ": "
                  << catalogRes.error().message << '\n';
        return 6;
      }

      auto configureRes = ao::winui::configureResourceLanguage(catalogRes->requestedLocale());

      if (!configureRes)
      {
        std::cerr << "Could not configure MRT for legacy resource " << probe.resourceId << ": "
                  << configureRes.error().message << '\n';
        return 7;
      }

      auto const text = ao::winui::resourceString(probe.resourceId);
      ao::winui::resetResourceLanguage();

      if (text != probe.expectedText)
      {
        std::cerr << "MRT did not resolve neutral-English legacy resource " << probe.resourceId << " for "
                  << probe.requestedLocale << "\n  actual: " << std::quoted(text)
                  << "\n  expected: " << std::quoted(probe.expectedText) << '\n';
        return 8;
      }
    }

    return 0;
  }
} // namespace

int main()
{
  try
  {
    winrt::init_apartment();
    return run();
  }
  catch (std::exception const& error)
  {
    std::cerr << "WinUI localization probe failed: " << error.what() << '\n';
    return 9;
  }
}
