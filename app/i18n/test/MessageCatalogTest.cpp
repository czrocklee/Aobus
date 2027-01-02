// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/i18n/MessageCatalog.h>

#include "i18n/SystemLocale.h"
#include <ao/Error.h>
#include <ao/i18n/AppKitMessageId.h>
#include <ao/i18n/GtkMessageId.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/i18n/WinUiMessageId.h>
#include <ao/utility/ScopedRegistration.h>
#include <ao/utility/UnicodeText.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#ifndef _WIN32
#include <gsl-lite/gsl-lite.hpp>
#include <unicode/uloc.h>
#include <unicode/utypes.h>
#endif

#ifdef __APPLE__
#include <ao/utility/Raii.h>

#include <CoreFoundation/CFArray.h>
#include <CoreFoundation/CFBase.h>
#include <CoreFoundation/CFLocale.h>
#include <CoreFoundation/CFString.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ao::i18n::test
{
  static_assert(std::constructible_from<MessageArgument, std::string_view, std::string_view>);
  static_assert(std::constructible_from<MessageArgument, std::string_view, std::int32_t>);
  static_assert(std::constructible_from<MessageArgument, std::string_view, std::size_t>);
  static_assert(std::constructible_from<MessageArgument, std::string_view, double>);
  static_assert(!std::constructible_from<MessageArgument, std::string_view, bool>);
  static_assert(!std::constructible_from<MessageArgument, std::string_view, SharedMessageId>);
  static_assert(!std::constructible_from<MessageRef, std::uint16_t>);

  TEST_CASE("MessageCatalog - CUE property labels and scan reasons are authored in every maintained locale")
  {
    auto const reasons = std::array{
      SharedMessageId::LibraryScanCueInvalidEncoding,
      SharedMessageId::LibraryScanCueUnreadable,
      SharedMessageId::LibraryScanCueAmbiguous,
      SharedMessageId::LibraryScanCueUnsupported,
      SharedMessageId::LibraryScanCueNoMatchingAudio,
      SharedMessageId::LibraryScanCueWholeFile,
      SharedMessageId::LibraryScanCueMissing,
      SharedMessageId::LibraryScanCueLayoutMismatch,
      SharedMessageId::LibraryScanCueCarrierMismatch,
    };

    for (auto const* const locale : {"en", "de", "es", "fr", "ja", "zh-Hans", "zh-Hant"})
    {
      INFO(locale);
      auto catalogRes = MessageCatalog::create(locale);
      REQUIRE(catalogRes);

      for (auto const id : reasons)
      {
        auto messageRes = catalogRes->format(id, {{"uri", "外部/image.flac"}});
        REQUIRE(messageRes);
        CHECK(messageRes->locale == locale);
        CHECK(messageRes->text.contains("外部/image.flac"));
      }

      for (auto const id :
           {SharedMessageId::TrackCueNumber, SharedMessageId::TrackSegmentStart, SharedMessageId::TrackSegmentEnd})
      {
        auto messageRes = catalogRes->format(id, {});
        REQUIRE(messageRes);
        CHECK(messageRes->locale == locale);
        CHECK_FALSE(messageRes->text.empty());
      }

      auto detailRes = catalogRes->format(SharedMessageId::LibraryScanCueDetail, {{"detail", "INDEX 01"}});
      REQUIRE(detailRes);
      CHECK(detailRes->locale == locale);
      CHECK(detailRes->text.contains("INDEX 01"));

      for (auto const count : {1, 2})
      {
        auto additionalRes = catalogRes->format(SharedMessageId::LibraryScanCueAdditionalIssues, {{"count", count}});
        REQUIRE(additionalRes);
        CHECK(additionalRes->locale == locale);
        CHECK(additionalRes->text.contains(std::to_string(count)));
      }
    }
  }

  TEST_CASE("MessageCatalog - output chooser messages resolve in every maintained locale")
  {
    auto const* const device = "USB DAC {01}";
    auto const fixedMessages = std::array{
      SharedMessageId::OutputDevicePendingSummary,
      SharedMessageId::OutputDevicePendingStatus,
      SharedMessageId::OutputDeviceInvalidPipeWireStatus,
      SharedMessageId::OutputDeviceInvalidAlsaStatus,
      SharedMessageId::OutputDeviceRoutingPolicyToggle,
      SharedMessageId::OutputDeviceRoutingPolicyFixed,
      SharedMessageId::OutputDeviceRoutingPolicyAllowed,
      SharedMessageId::OutputDeviceRerouteStatus,
    };

    for (auto const& locale : availableCatalogLocales())
    {
      INFO(locale.tag);
      auto catalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(catalogRes);

      for (auto const id : fixedMessages)
      {
        CAPTURE(static_cast<std::size_t>(id));
        auto const messageRes = catalogRes->format(id);
        REQUIRE(messageRes);
        CHECK(messageRes->locale == locale.tag);
        CHECK_FALSE(messageRes->text.empty());
      }

      auto const fixedExclusiveRes =
        catalogRes->format(SharedMessageId::OutputDeviceRoutingPolicyExclusive, {{"rerouting", "fixed"}});
      auto const allowedExclusiveRes =
        catalogRes->format(SharedMessageId::OutputDeviceRoutingPolicyExclusive, {{"rerouting", "allowed"}});
      REQUIRE(fixedExclusiveRes);
      REQUIRE(allowedExclusiveRes);
      CHECK(fixedExclusiveRes->locale == locale.tag);
      CHECK(allowedExclusiveRes->locale == locale.tag);
      CHECK_FALSE(fixedExclusiveRes->text.empty());
      CHECK_FALSE(allowedExclusiveRes->text.empty());
      CHECK(fixedExclusiveRes->text != allowedExclusiveRes->text);

      auto const namedStatusRes =
        catalogRes->format(SharedMessageId::OutputDevicePendingNamedStatus, {{"device", device}});
      REQUIRE(namedStatusRes);
      CHECK(namedStatusRes->locale == locale.tag);
      CHECK(namedStatusRes->text.contains(device));

      auto const preferredStatusRes =
        catalogRes->format(SharedMessageId::OutputDevicePreferredStatus, {{"route", device}});
      REQUIRE(preferredStatusRes);
      CHECK(preferredStatusRes->locale == locale.tag);
      CHECK(preferredStatusRes->text.contains(device));
    }
  }

  TEST_CASE("MessageCatalog - notification navigation names the movement action even with focus offscreen")
  {
    struct MovementHint final
    {
      std::string_view locale;
      std::string_view hint;
    };

    for (auto const& [locale, hint] : std::array{
           MovementHint{"en", "↑↓ or j/k move"},
           MovementHint{"de", "↑↓ oder j/k bewegen"},
           MovementHint{"es", "↑↓ o j/k mover"},
           MovementHint{"fr", "↑↓ ou j/k déplacer"},
           MovementHint{"ja", "↑↓ または j/k 移動"},
           MovementHint{"zh-Hans", "↑↓ 或 j/k 移动"},
           MovementHint{"zh-Hant", "↑↓ 或 j/k 移動"},
         })
    {
      auto const catalogRes = MessageCatalog::create(locale);
      REQUIRE(catalogRes);

      for (auto const* target : {"compact", "detail", "offscreen"})
      {
        CAPTURE(locale, target);
        auto const footer = requiredFormat(*catalogRes,
                                           TuiMessageId::ShellNotificationFooter,
                                           {{"target", target}, {"hideKey", "<hide>"}, {"closeKey", "Esc"}});
        CHECK(footer.contains(hint));
        CHECK(footer.contains("<hide>") == (std::string_view{target} != "offscreen"));
        CHECK(footer.contains("Esc"));
      }
    }
  }

  TEST_CASE("MessageCatalog - Settings steps use singular and plural forms")
  {
    struct Forms final
    {
      std::string_view locale;
      std::string_view oneTrack;
      std::string_view twoTracks;
      std::string_view oneSecond;
      std::string_view twoSeconds;
    };

    for (auto const& forms : std::array{
           Forms{"en", "1 track", "2 tracks", "1 second", "2 seconds"},
           Forms{"de", "1 Titel", "2 Titel", "1 Sekunde", "2 Sekunden"},
           Forms{"es", "1 pista", "2 pistas", "1 segundo", "2 segundos"},
           Forms{"fr", "1 morceau", "2 morceaux", "1 seconde", "2 secondes"},
         })
    {
      INFO(forms.locale);
      auto catalogRes = MessageCatalog::create(forms.locale);
      REQUIRE(catalogRes);
      CHECK(requiredFormat(*catalogRes, SharedMessageId::SettingsTracks, {{"count", 1}}) == forms.oneTrack);
      CHECK(requiredFormat(*catalogRes, SharedMessageId::SettingsTracks, {{"count", 2}}) == forms.twoTracks);
      CHECK(requiredFormat(*catalogRes, SharedMessageId::SettingsSeconds, {{"count", 1}}) == forms.oneSecond);
      CHECK(requiredFormat(*catalogRes, SharedMessageId::SettingsSeconds, {{"count", 2}}) == forms.twoSeconds);
    }
  }

  TEST_CASE("MessageCatalog - scalar editing hints resolve without fallback")
  {
    for (auto const& locale : availableCatalogLocales())
    {
      INFO(locale.tag);
      auto const catalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(catalogRes);

      auto const dateRes = catalogRes->format(SharedMessageId::TrackRecordingDateInvalid);
      auto const numberRes = catalogRes->format(SharedMessageId::TrackNumberInvalid);
      REQUIRE(dateRes);
      REQUIRE(numberRes);
      CHECK(dateRes->locale == locale.tag);
      CHECK(numberRes->locale == locale.tag);
      CHECK(dateRes->text.contains("YYYY-MM-DD"));
      CHECK(numberRes->text.contains("65535"));

      if (locale.tag == "en")
      {
        CHECK(dateRes->text == "Enter a valid date as YYYY, YYYY-MM, or YYYY-MM-DD.");
        CHECK(numberRes->text == "Enter a whole number from 0 to 65535.");
      }
    }
  }

  TEST_CASE("MessageCatalog - TUI recovery separates CLI initialization from the optional TUI scan")
  {
    for (auto const& locale : availableCatalogLocales())
    {
      INFO(locale.tag);
      auto const catalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(catalogRes);
      auto const recoveryRes = catalogRes->format(
        TuiMessageId::StartupMissingSchema, {{"root", "/music"}, {"database", "/db"}, {"command", "COMMAND"}});
      REQUIRE(recoveryRes);
      CHECK(recoveryRes->locale == locale.tag);
      CHECK(recoveryRes->text.contains("\nCOMMAND\n"));
      CHECK(recoveryRes->text.contains(":scan"));

      auto const customRes = catalogRes->format(TuiMessageId::StartupMissingCustomSchema, {{"database", "/custom"}});
      REQUIRE(customRes);
      CHECK(customRes->locale == locale.tag);
      CHECK(customRes->text.contains("--database"));
      CHECK_FALSE(customRes->text.contains("aobus -C"));
    }
  }

  TEST_CASE("MessageCatalog - layout save errors localize the reason and preserve the preference diagnostic")
  {
    for (auto const& locale : availableCatalogLocales())
    {
      INFO(locale.tag);
      auto const catalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(catalogRes);
      auto const newerRes = catalogRes->format(GtkMessageId::LayoutPreferencesNewer);
      auto const invalidRes =
        catalogRes->format(GtkMessageId::LayoutPreferencesUnreadable, {{"detail", "runtime: E42"}});
      REQUIRE(newerRes);
      REQUIRE(invalidRes);
      CHECK(newerRes->locale == locale.tag);
      CHECK(invalidRes->locale == locale.tag);
      CHECK(invalidRes->text.contains("runtime: E42"));
    }
  }

  TEST_CASE("MessageCatalog - field clear names the field and track count in every maintained locale")
  {
    for (auto const& locale : availableCatalogLocales())
    {
      INFO(locale.tag);
      auto const catalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(catalogRes);
      auto const field = requiredText(*catalogRes, SharedMessageId::TrackFieldRecordingDate);

      for (auto const count : {1, 2})
      {
        CAPTURE(count);
        auto const messageRes =
          catalogRes->format(SharedMessageId::TrackClearFieldForTracks, {{"field", field}, {"count", count}});
        REQUIRE(messageRes);
        CHECK(messageRes->locale == locale.tag);
        CHECK(messageRes->text.contains(field));
        CHECK(messageRes->text.contains(std::to_string(count)));

        if (locale.tag == "en")
        {
          auto const* const expected =
            count == 1 ? "Clear Recording Date for 1 track" : "Clear Recording Date for 2 tracks";
          CHECK(messageRes->text == expected);
        }
      }
    }
  }

  TEST_CASE("MessageCatalog - selectable locales resolve packaged translations without fallback")
  {
    auto const locales = availableCatalogLocales();
    REQUIRE_FALSE(locales.empty());
    CHECK(locales.front().tag == "en");

    for (auto const& locale : locales)
    {
      INFO(locale.tag);
      CHECK_FALSE(locale.tag.empty());
      CHECK(locale.tag != "qps-ploc");
      CHECK_FALSE(locale.selfName.empty());
      CHECK(std::ranges::count(locales, locale.tag, &CatalogLocale::tag) == 1);
      auto catalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(catalogRes);
      auto titleRes = catalogRes->format(SharedMessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(titleRes->locale == locale.tag);
    }
  }

  TEST_CASE("MessageCatalog - Credits copy resolves in every maintained locale without English fallback")
  {
    // Maintained locales are sparse by policy, but the Credits feature is
    // translated as one unit. A missing override would fall back silently.
    struct CreditMessage final
    {
      MessageRef id;
      std::vector<MessageArgument> arguments;
    };

    auto const messages = std::vector<CreditMessage>{
      {SharedMessageId::TrackFieldRecordingDate, {}},
      {SharedMessageId::TrackCreditsHeading, {}},
      {SharedMessageId::TrackCreditPerformer, {}},
      {SharedMessageId::TrackCreditLyricist, {}},
      {SharedMessageId::TrackCreditArranger, {}},
      {SharedMessageId::TrackCreditWriter, {}},
      {SharedMessageId::TrackCreditProducer, {}},
      {SharedMessageId::TrackCreditEngineer, {}},
      {SharedMessageId::TrackCreditMixer, {}},
      {SharedMessageId::TrackCreditDjMixer, {}},
      {SharedMessageId::TrackCreditRemixer, {}},
      {SharedMessageId::TrackCreditName, {}},
      {SharedMessageId::TrackCreditRole, {}},
      {SharedMessageId::TrackCreditKind, {}},
      {SharedMessageId::TrackCreditsAdd, {}},
      {SharedMessageId::TrackCreditsReplace, {}},
      {SharedMessageId::TrackCreditsReplaceScope, {}},
      {SharedMessageId::TrackCreditsClear, {}},
      {SharedMessageId::TrackCreditsCleared, {}},
      {SharedMessageId::TrackCreditsCommit, {}},
      {SharedMessageId::CommonCancel, {}},
      {SharedMessageId::TrackCreditsAllKinds, {}},
      {SharedMessageId::TrackCreditDelete, {}},
      {SharedMessageId::TrackCreditMoveUp, {}},
      {SharedMessageId::TrackCreditMoveDown, {}},
      {SharedMessageId::TrackCreditBlankName, {{"row", 2}}},
      {SharedMessageId::TrackCreditInvalidNameText, {{"row", 2}}},
      {SharedMessageId::TrackCreditInvalidRoleText, {{"row", 2}}},
      {SharedMessageId::TrackCreditInvalidKind, {{"row", 2}}},
      {SharedMessageId::TrackCreditRowMoveUp, {{"row", 2}}},
      {SharedMessageId::TrackCreditRowMoveDown, {{"row", 2}}},
      {SharedMessageId::TrackCreditRowDelete, {{"row", 2}}},
      {SharedMessageId::TrackCreditRowPosition, {{"row", 2}, {"count", 3}}},
      {SharedMessageId::TrackCreditsSummary, {{"first", "A"}, {"count", 2}}},
      {SharedMessageId::TrackCreditsScope, {{"scope", "S"}}},
      {SharedMessageId::TrackCreditKindSummary, {{"kind", "K"}, {"summary", "S"}}},
      {SharedMessageId::TrackCreditKindValue, {{"kind", "K"}}},
      {SharedMessageId::TrackCreditNameRole, {{"name", "N"}, {"role", "R"}}},
      {GtkMessageId::TrackCreditsDiscardTitle, {}},
      {GtkMessageId::TrackCreditsDiscardMessage, {}},
      {SharedMessageId::TrackPropertiesReload, {}},
      {SharedMessageId::DiscardQuestion, {}},
      {SharedMessageId::CommonDiscardChanges, {}},
      {SharedMessageId::CommonKeepEditing, {}},
    };

    for (auto const& locale : availableCatalogLocales())
    {
      if (locale.tag == "en")
      {
        continue;
      }

      INFO(locale.tag);
      auto catalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(catalogRes);

      for (auto const& message : messages)
      {
        CAPTURE(message.id.domain(), message.id.localIndex());
        auto const res = catalogRes->format(message.id, message.arguments);
        REQUIRE(res);
        CHECK(res->locale == locale.tag);
      }
    }
  }

  TEST_CASE("MessageCatalog - admits canonical locale tags and applies explicit fallback")
  {
    auto englishRes = MessageCatalog::create("en-GB");
    REQUIRE(englishRes);
    CHECK(englishRes->requestedLocale() == "en-GB");
    auto englishMessageRes = englishRes->format(SharedMessageId::PilotLibraryTitle);
    REQUIRE(englishMessageRes);
    CHECK(*englishMessageRes == ResolvedMessage{.text = "Music library", .locale = "en"});

    auto englishTextRes = englishRes->text(SharedMessageId::PilotLibraryTitle);
    REQUIRE(englishTextRes);
    CHECK(*englishTextRes == "Music library");
    CHECK(requiredText(*englishRes, SharedMessageId::PilotLibraryTitle) == "Music library");
    CHECK(requiredFormat(*englishRes, SharedMessageId::PilotGreeting, {{"name", "Ada"}}) == "Welcome, Ada");

    for (auto const* const request : {"de-DE", "de-AT"})
    {
      auto germanRes = MessageCatalog::create(request);
      REQUIRE(germanRes);
      auto titleRes = germanRes->format(SharedMessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(*titleRes == ResolvedMessage{.text = "Musikbibliothek", .locale = "de"});

      auto fallbackRes = germanRes->format(SharedMessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});
    }

    for (auto const* const request : {"zh-CN", "zh-Hans", "zh-Hans-CN", "zh"})
    {
      auto chineseRes = MessageCatalog::create(request);
      REQUIRE(chineseRes);
      auto titleRes = chineseRes->format(SharedMessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(titleRes->text == "音乐库");

      auto fallbackRes = chineseRes->format(SharedMessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});

      auto simplifiedOnlyRes = chineseRes->format(SharedMessageId::PilotSimplifiedOnlyProbe);
      REQUIRE(simplifiedOnlyRes);
      CHECK(*simplifiedOnlyRes == ResolvedMessage{.text = "仅简体中文探针", .locale = "zh-Hans"});
    }

    for (auto const* const request : {"zh-TW", "zh-HK", "zh-Hant", "zh-Hant-TW"})
    {
      auto traditionalRes = MessageCatalog::create(request);
      REQUIRE(traditionalRes);
      auto titleRes = traditionalRes->format(SharedMessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(titleRes->text == "音樂庫");

      auto fallbackRes = traditionalRes->format(SharedMessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});

      auto simplifiedOnlyRes = traditionalRes->format(SharedMessageId::PilotSimplifiedOnlyProbe);
      REQUIRE(simplifiedOnlyRes);
      CHECK(*simplifiedOnlyRes == ResolvedMessage{.text = "Simplified only probe", .locale = "en"});
    }

    for (auto const* const request : {"ja-JP", "ja"})
    {
      auto japaneseRes = MessageCatalog::create(request);
      REQUIRE(japaneseRes);
      auto titleRes = japaneseRes->format(SharedMessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(*titleRes == ResolvedMessage{.text = "音楽ライブラリ", .locale = "ja"});

      auto fallbackRes = japaneseRes->format(SharedMessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});
    }

    for (auto const* const request : {"es-ES", "es"})
    {
      auto spanishRes = MessageCatalog::create(request);
      REQUIRE(spanishRes);
      auto titleRes = spanishRes->format(SharedMessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(*titleRes == ResolvedMessage{.text = "Biblioteca de música", .locale = "es"});

      auto fallbackRes = spanishRes->format(SharedMessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});
    }

    for (auto const* const request : {"fr-FR", "fr"})
    {
      auto frenchRes = MessageCatalog::create(request);
      REQUIRE(frenchRes);
      auto titleRes = frenchRes->format(SharedMessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(*titleRes == ResolvedMessage{.text = "Bibliothèque musicale", .locale = "fr"});

      auto fallbackRes = frenchRes->format(SharedMessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});
    }

    auto unsupportedRes = MessageCatalog::create("sv-SE");
    REQUIRE(unsupportedRes);
    auto unsupportedTitleRes = unsupportedRes->format(SharedMessageId::PilotLibraryTitle);
    REQUIRE(unsupportedTitleRes);
    CHECK(*unsupportedTitleRes == ResolvedMessage{.text = "Music library", .locale = "en"});

    auto invalidRes = MessageCatalog::create("not a locale");
    REQUIRE_FALSE(invalidRes);
    CHECK(invalidRes.error().code == Error::Code::InvalidInput);
  }

  TEST_CASE("MessageCatalog - exposes the internal root resource as English")
  {
    auto rootRes = MessageCatalog::create("root");
    REQUIRE(rootRes);
    CHECK(rootRes->requestedLocale() == "en");

    auto rootCountRes = rootRes->format(SharedMessageId::PilotTrackCount, {{"count", std::size_t{1}}});
    REQUIRE(rootCountRes);
    CHECK(*rootCountRes == ResolvedMessage{.text = "1 track", .locale = "en"});

    auto undeterminedRes = MessageCatalog::create("und");
    REQUIRE(undeterminedRes);
    CHECK(undeterminedRes->requestedLocale() == "und");

    auto fallbackCountRes = undeterminedRes->format(SharedMessageId::PilotTrackCount, {{"count", std::size_t{1}}});
    REQUIRE(fallbackCountRes);
    CHECK(*fallbackCountRes == ResolvedMessage{.text = "1 track", .locale = "en"});
  }

  TEST_CASE("MessageCatalog - an inadmissible or unavailable system locale selects English")
  {
    auto const systemLocaleRes = GENERATE(Result<std::string>{"12345"},
                                          Result<std::string>{"en_US"},
                                          Result<std::string>{makeFailure(Error::Code::NotFound, "No system locale")});
    CAPTURE(systemLocaleRes.value_or("<error>"));

    auto catalogRes = detail::createCatalogForSystemLocale(systemLocaleRes);
    REQUIRE(catalogRes);
    CHECK(catalogRes->requestedLocale() == "en");

    auto titleRes = catalogRes->format(SharedMessageId::PilotLibraryTitle);
    REQUIRE(titleRes);
    CHECK(*titleRes == ResolvedMessage{.text = "Music library", .locale = "en"});
  }

  TEST_CASE("MessageCatalog - an admissible system locale is requested as reported")
  {
    auto catalogRes = detail::createCatalogForSystemLocale(std::string{"de-AT"});
    REQUIRE(catalogRes);
    CHECK(catalogRes->requestedLocale() == "de-AT");
  }

#if !defined(_WIN32) && !defined(__APPLE__)

  TEST_CASE("MessageCatalog - malformed operating-system locale falls back to English")
  {
    auto const originalLocale = std::string{::uloc_getDefault()};
    auto const restoreLocale = gsl_lite::finally(
      [&originalLocale]
      {
        auto restoreStatus = U_ZERO_ERROR;
        ::uloc_setDefault(originalLocale.c_str(), &restoreStatus);
      });

    auto status = U_ZERO_ERROR;
    ::uloc_setDefault("12345", &status);
    REQUIRE(U_SUCCESS(status));

    auto catalogRes = MessageCatalog::createForSystemLocale();
    REQUIRE(catalogRes);
    CHECK(catalogRes->requestedLocale() == "en");

    auto titleRes = catalogRes->format(SharedMessageId::PilotLibraryTitle);
    REQUIRE(titleRes);
    CHECK(*titleRes == ResolvedMessage{.text = "Music library", .locale = "en"});
  }
#endif

#ifdef __APPLE__

  TEST_CASE("MessageCatalog - macOS requests the first preferred language rather than the ICU default")
  {
    auto const originalLocale = std::string{::uloc_getDefault()};
    auto const restoreLocale = gsl_lite::finally(
      [&originalLocale]
      {
        auto restoreStatus = U_ZERO_ERROR;
        ::uloc_setDefault(originalLocale.c_str(), &restoreStatus);
      });

    auto const languagesPtr = utility::makeUniquePtr<::CFRelease>(::CFLocaleCopyPreferredLanguages());
    REQUIRE(languagesPtr != nullptr);
    REQUIRE(::CFArrayGetCount(languagesPtr.get()) > 0);

    auto preferred = std::array<char, ULOC_FULLNAME_CAPACITY>{};
    REQUIRE(::CFStringGetCString(static_cast<::CFStringRef>(::CFArrayGetValueAtIndex(languagesPtr.get(), 0)),
                                 preferred.data(),
                                 static_cast<::CFIndex>(preferred.size()),
                                 ::kCFStringEncodingUTF8) != 0U);

    auto preferredRes = MessageCatalog::create(preferred.data());
    REQUIRE(preferredRes);
    CAPTURE(preferredRes->requestedLocale());

    // A valid ICU default other than the preferred language separates the two
    // sources even on a machine whose preferred language is plain English.
    auto const* const icuDefault = preferredRes->requestedLocale() == "en" ? "de" : "en";
    auto status = U_ZERO_ERROR;
    ::uloc_setDefault(icuDefault, &status);
    REQUIRE(U_SUCCESS(status));

    auto catalogRes = MessageCatalog::createForSystemLocale();
    REQUIRE(catalogRes);
    CHECK(catalogRes->requestedLocale() == preferredRes->requestedLocale());
  }
#endif

  TEST_CASE("MessageCatalog - formats reordered, plural, and select arguments")
  {
    auto catalogRes = MessageCatalog::create("de-DE");
    REQUIRE(catalogRes);

    auto const copyArguments = std::array{
      MessageArgument{"count", std::size_t{2}},
      MessageArgument{"destination", "Archiv"},
    };
    auto copyRes = catalogRes->format(SharedMessageId::PilotCopySummary, copyArguments);
    REQUIRE(copyRes);
    CHECK(copyRes->text == "Nach Archiv wurden 2 Titel kopiert");

    auto const oneArgument = std::array{MessageArgument{"count", std::int32_t{1}}};
    auto oneRes = catalogRes->format(SharedMessageId::PilotTrackCount, oneArgument);
    REQUIRE(oneRes);
    CHECK(oneRes->text == "1 Titel");

    auto manyRes = catalogRes->format(SharedMessageId::PilotTrackCount, {{"count", std::size_t{2}}});
    REQUIRE(manyRes);
    CHECK(manyRes->text == "2 Titel");

    auto const stateArguments = std::array{MessageArgument{"state", "paused"}};
    auto stateRes = catalogRes->format(SharedMessageId::PilotPlaybackState, stateArguments);
    REQUIRE(stateRes);
    CHECK(stateRes->text == "Pausiert");

    auto chineseCatalogRes = MessageCatalog::create("zh-CN");
    REQUIRE(chineseCatalogRes);
    auto zhOneRes = chineseCatalogRes->format(SharedMessageId::PilotTrackCount, oneArgument);
    REQUIRE(zhOneRes);
    CHECK(zhOneRes->text == "1 首曲目");
    auto zhStateRes = chineseCatalogRes->format(SharedMessageId::PilotPlaybackState, stateArguments);
    REQUIRE(zhStateRes);
    CHECK(zhStateRes->text == "已暂停");

    auto traditionalCatalogRes = MessageCatalog::create("zh-TW");
    REQUIRE(traditionalCatalogRes);
    auto zhHantOneRes = traditionalCatalogRes->format(SharedMessageId::PilotTrackCount, oneArgument);
    REQUIRE(zhHantOneRes);
    CHECK(zhHantOneRes->text == "1 首曲目");
    auto zhHantStateRes = traditionalCatalogRes->format(SharedMessageId::PilotPlaybackState, stateArguments);
    REQUIRE(zhHantStateRes);
    CHECK(zhHantStateRes->text == "已暫停");

    auto japaneseCatalogRes = MessageCatalog::create("ja-JP");
    REQUIRE(japaneseCatalogRes);
    auto jaOneRes = japaneseCatalogRes->format(SharedMessageId::PilotTrackCount, oneArgument);
    REQUIRE(jaOneRes);
    CHECK(jaOneRes->text == "1 曲");
    auto jaStateRes = japaneseCatalogRes->format(SharedMessageId::PilotPlaybackState, stateArguments);
    REQUIRE(jaStateRes);
    CHECK(jaStateRes->text == "一時停止");

    auto spanishCatalogRes = MessageCatalog::create("es-ES");
    REQUIRE(spanishCatalogRes);
    auto esOneRes = spanishCatalogRes->format(SharedMessageId::PilotTrackCount, oneArgument);
    REQUIRE(esOneRes);
    CHECK(esOneRes->text == "1 pista");
    auto esManyRes = spanishCatalogRes->format(SharedMessageId::PilotTrackCount, {{"count", std::size_t{2}}});
    REQUIRE(esManyRes);
    CHECK(esManyRes->text == "2 pistas");
    auto esStateRes = spanishCatalogRes->format(SharedMessageId::PilotPlaybackState, stateArguments);
    REQUIRE(esStateRes);
    CHECK(esStateRes->text == "Pausado");

    auto frenchCatalogRes = MessageCatalog::create("fr-FR");
    REQUIRE(frenchCatalogRes);
    auto frOneRes = frenchCatalogRes->format(SharedMessageId::PilotTrackCount, oneArgument);
    REQUIRE(frOneRes);
    CHECK(frOneRes->text == "1 morceau");
    auto frManyRes = frenchCatalogRes->format(SharedMessageId::PilotTrackCount, {{"count", std::size_t{2}}});
    REQUIRE(frManyRes);
    CHECK(frManyRes->text == "2 morceaux");
    auto frStateRes = frenchCatalogRes->format(SharedMessageId::PilotPlaybackState, stateArguments);
    REQUIRE(frStateRes);
    CHECK(frStateRes->text == "En pause");
  }

  TEST_CASE("MessageCatalog - pseudo output expands literals but preserves argument values")
  {
    auto catalogRes = MessageCatalog::create("qps-ploc");
    REQUIRE(catalogRes);
    CHECK(catalogRes->requestedLocale() == "qps-ploc");

    auto const arguments = std::array{MessageArgument{"application", "Aobus"}};
    auto messageRes = catalogRes->format(SharedMessageId::PilotPseudoProbe, arguments);
    REQUIRE(messageRes);
    CHECK(messageRes->locale == "qps-ploc");
    CHECK(messageRes->text.starts_with("[!! "));
    CHECK(messageRes->text.ends_with(" !!]"));
    CHECK(messageRes->text.contains("Aobus"));
    CHECK(messageRes->text.size() > std::string_view{"Open Aobus music library"}.size());
  }

  TEST_CASE("MessageCatalog - final frontend slice resolves localized wrappers and accessibility copy")
  {
    auto englishRes = MessageCatalog::create("en");
    REQUIRE(englishRes);
    auto selectedTitleRes = englishRes->format(SharedMessageId::TrackPropertiesSelectedTitle, {{"count", 2}});
    REQUIRE(selectedTitleRes);
    CHECK(selectedTitleRes->text == "Properties — 2 tracks selected");

    auto catalogRes = MessageCatalog::create("de-DE");
    REQUIRE(catalogRes);

    auto editTextRes = catalogRes->text(SharedMessageId::EditValue);
    REQUIRE(editTextRes);
    CHECK(*editTextRes == "Wert bearbeiten");

    auto confirmationRes = catalogRes->format(GtkMessageId::SaveLayoutDefaultsMessage, {{"preset", "modern"}});
    REQUIRE(confirmationRes);
    CHECK(confirmationRes->text.contains("„modern“"));
    CHECK(confirmationRes->text.contains("Bereichsgrößen"));

    auto startupRes = catalogRes->format(SharedMessageId::StartupOpenLibraryFailed, {{"detail", "E42"}});
    REQUIRE(startupRes);
    CHECK(startupRes->text == "Aobus konnte die Bibliothek nicht öffnen: E42");

    auto moveColumnRes = catalogRes->text(SharedMessageId::TrackMoveColumnLeft);
    REQUIRE(moveColumnRes);
    CHECK(*moveColumnRes == "Nach links verschieben");

    struct TagMutationExpectation final
    {
      std::string_view locale;
      std::string_view addedAndRemoved;
      std::string_view addedOnly;
      std::string_view removedOnly;
    };

    constexpr auto kTagMutationExpectations = std::to_array<TagMutationExpectation>({
      {
        .locale = "en",
        .addedAndRemoved = "Added 1 tag and removed 2 tags for 3 tracks",
        .addedOnly = "Added 1 tag for 3 tracks",
        .removedOnly = "Removed 2 tags for 3 tracks",
      },
      {
        .locale = "de",
        .addedAndRemoved = "1 Tag hinzugefügt und 2 Tags entfernt für 3 Titel",
        .addedOnly = "1 Tag hinzugefügt für 3 Titel",
        .removedOnly = "2 Tags entfernt für 3 Titel",
      },
      {
        .locale = "es",
        .addedAndRemoved = "Se añadió 1 etiqueta y se eliminaron 2 etiquetas en 3 pistas",
        .addedOnly = "Se añadió 1 etiqueta en 3 pistas",
        .removedOnly = "Se eliminaron 2 etiquetas en 3 pistas",
      },
      {
        .locale = "fr",
        .addedAndRemoved = "1 tag ajouté et 2 tags supprimés pour 3 morceaux",
        .addedOnly = "1 tag ajouté pour 3 morceaux",
        .removedOnly = "2 tags supprimés pour 3 morceaux",
      },
      {
        .locale = "ja",
        .addedAndRemoved = "3 曲のタグを 1 件追加し、2 件削除しました",
        .addedOnly = "3 曲のタグを 1 件追加しました",
        .removedOnly = "3 曲のタグを 2 件削除しました",
      },
      {
        .locale = "zh-Hans",
        .addedAndRemoved = "已为 3 首曲目添加 1 个标签并移除了 2 个标签",
        .addedOnly = "已为 3 首曲目添加 1 个标签",
        .removedOnly = "已为 3 首曲目移除 2 个标签",
      },
      {
        .locale = "zh-Hant",
        .addedAndRemoved = "已為 3 首曲目新增 1 個標籤並移除了 2 個標籤",
        .addedOnly = "已為 3 首曲目新增 1 個標籤",
        .removedOnly = "已為 3 首曲目移除 2 個標籤",
      },
    });

    for (auto const& locale : availableCatalogLocales())
    {
      INFO(locale.tag);
      auto const localeCatalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(localeCatalogRes);

      for (auto const id : {SharedMessageId::TrackNoVisibleColumns, SharedMessageId::TrackOneVisibleColumnRequired})
      {
        auto const columnMsgRes = localeCatalogRes->format(id);
        REQUIRE(columnMsgRes);
        CHECK(columnMsgRes->locale == locale.tag);
        CHECK_FALSE(columnMsgRes->text.empty());
      }
    }

    for (auto const& expected : kTagMutationExpectations)
    {
      INFO(expected.locale);
      auto const localeCatalogRes = MessageCatalog::create(expected.locale);
      REQUIRE(localeCatalogRes);

      auto const bothRes = localeCatalogRes->format(
        SharedMessageId::TrackTagsChanged,
        {{"hasAdded", "yes"}, {"hasRemoved", "yes"}, {"addedCount", 1}, {"removedCount", 2}, {"trackCount", 3}});
      REQUIRE(bothRes);
      CHECK(bothRes->locale == expected.locale);
      CHECK(bothRes->text == expected.addedAndRemoved);

      auto const addOnlyRes = localeCatalogRes->format(
        SharedMessageId::TrackTagsChanged,
        {{"hasAdded", "yes"}, {"hasRemoved", "no"}, {"addedCount", 1}, {"removedCount", 0}, {"trackCount", 3}});
      REQUIRE(addOnlyRes);
      CHECK(addOnlyRes->locale == expected.locale);
      CHECK(addOnlyRes->text == expected.addedOnly);

      auto const removeOnlyRes = localeCatalogRes->format(
        SharedMessageId::TrackTagsChanged,
        {{"hasAdded", "no"}, {"hasRemoved", "yes"}, {"addedCount", 0}, {"removedCount", 2}, {"trackCount", 3}});
      REQUIRE(removeOnlyRes);
      CHECK(removeOnlyRes->locale == expected.locale);
      CHECK(removeOnlyRes->text == expected.removedOnly);
    }
  }

  TEST_CASE("MessageCatalog - custom view copy labels preserve localized placement and punctuation")
  {
    struct Example final
    {
      std::string_view locale;
      std::string_view label;
      std::string_view expected;
    };

    constexpr auto kExamples = std::to_array<Example>({
      {"de-DE", "Alben", "Kopie von Alben"},
      {"zh-CN", "专辑", "专辑 副本"},
      {"zh-TW", "專輯", "專輯 複本"},
      {"ja-JP", "アルバム", "アルバム のコピー"},
      {"es-ES", "Álbumes", "Copia de Álbumes"},
      {"fr-FR", "Albums", "Copie de « Albums »"},
    });

    for (auto const& example : kExamples)
    {
      CAPTURE(example.locale);
      auto const catalogRes = MessageCatalog::create(example.locale);
      REQUIRE(catalogRes);
      CHECK(requiredFormat(*catalogRes, SharedMessageId::PresentationCopyLabel, {{"label", example.label}}) ==
            example.expected);
    }
  }

  TEST_CASE("MessageCatalog - mixed references resolve in their own message domains")
  {
    auto const catalogRes = MessageCatalog::create("en");
    REQUIRE(catalogRes);

    CHECK(requiredText(*catalogRes, SharedMessageId::PilotLibraryTitle) == "Music library");
    CHECK(requiredText(*catalogRes, GtkMessageId::ShellQuit) == "Quit");
    CHECK(requiredFormat(
            *catalogRes, GtkMessageId::ShortcutConflictMessage, {{"chord", "Ctrl+P"}, {"owner", "Play/Pause"}}) ==
          "Ctrl+P is already assigned to \"Play/Pause\". Reassign it to this action?");
    CHECK(requiredText(*catalogRes, WinUiMessageId::ShellReloadTheme) == "Reload Theme");
    CHECK(requiredText(*catalogRes, AppKitMessageId::FieldActions) == "Field actions");
    CHECK(requiredFormat(*catalogRes, TuiMessageId::StartupCreateLibrary, {{"root", "/foo"}, {"database", "/bar"}}) ==
          "Music folder: /foo\nDatabase: /bar\nCreate an Aobus library using these paths? [y/N]");
  }

  TEST_CASE("MessageCatalog - unmapped IDs never resolve to another domain's messages")
  {
    auto const catalogRes = MessageCatalog::create("en");
    REQUIRE(catalogRes);

    auto const id = GENERATE(MessageRef{SharedMessageId::Count},
                             MessageRef{GtkMessageId::Count},
                             MessageRef{TuiMessageId::Count},
                             MessageRef{AppKitMessageId::Count},
                             MessageRef{WinUiMessageId::Count},
                             MessageRef{static_cast<TuiMessageId>(std::numeric_limits<std::uint16_t>::max())});
    CAPTURE(id.domain(), id.localIndex());
    auto const textRes = catalogRes->text(id);
    REQUIRE_FALSE(textRes);
    CHECK(textRes.error().code == Error::Code::NotFound);

    auto const formattedRes = catalogRes->format(id);
    REQUIRE_FALSE(formattedRes);
    CHECK(formattedRes.error().code == Error::Code::NotFound);
  }

  TEST_CASE("MessageCatalog - rejects missing, duplicate, unexpected, and mistyped arguments")
  {
    auto catalogRes = MessageCatalog::create("en");
    REQUIRE(catalogRes);

    auto missingRes = catalogRes->format(SharedMessageId::PilotGreeting);
    REQUIRE_FALSE(missingRes);
    CHECK(missingRes.error().code == Error::Code::InvalidInput);

    auto const duplicate = std::array{
      MessageArgument{"name", "A"},
      MessageArgument{"name", "B"},
    };
    auto duplicateRes = catalogRes->format(SharedMessageId::PilotGreeting, duplicate);
    REQUIRE_FALSE(duplicateRes);

    auto const unexpected = std::array{MessageArgument{"other", "A"}};
    auto unexpectedRes = catalogRes->format(SharedMessageId::PilotGreeting, unexpected);
    REQUIRE_FALSE(unexpectedRes);

    auto const wrongType = std::array{MessageArgument{"count", "two"}};
    auto wrongTypeRes = catalogRes->format(SharedMessageId::PilotTrackCount, wrongType);
    REQUIRE_FALSE(wrongTypeRes);

    auto parameterizedTextRes = catalogRes->text(SharedMessageId::PilotGreeting);
    REQUIRE_FALSE(parameterizedTextRes);
    CHECK(parameterizedTextRes.error().code == Error::Code::InvalidInput);

    auto oversizedRes =
      catalogRes->format(SharedMessageId::PilotTrackCount, {{"count", std::numeric_limits<std::uint64_t>::max()}});
    REQUIRE_FALSE(oversizedRes);
    CHECK(oversizedRes.error().code == Error::Code::InvalidInput);
  }

  TEST_CASE("MessageCatalog - malformed UTF-8 arguments retain the validator's location")
  {
    auto const catalogRes = MessageCatalog::create("en");
    REQUIRE(catalogRes);

    constexpr auto kInvalid = std::string_view{"\xFF"};
    auto const validationRes = utility::validateUtf8(kInvalid);
    REQUIRE_FALSE(validationRes);
    auto const origin = validationRes.error().location;

    auto const nameRes = catalogRes->format(SharedMessageId::PilotGreeting, {{kInvalid, "A"}});
    REQUIRE_FALSE(nameRes);
    CHECK(nameRes.error().code == Error::Code::InvalidInput);
    CHECK(nameRes.error().message == "Message argument name is not valid UTF-8");
    CHECK(std::string_view{nameRes.error().location.file_name()} == origin.file_name());
    CHECK(nameRes.error().location.line() == origin.line());

    auto const textRes = catalogRes->format(SharedMessageId::PilotGreeting, {{"name", kInvalid}});
    REQUIRE_FALSE(textRes);
    CHECK(textRes.error().code == Error::Code::InvalidInput);
    CHECK(textRes.error().message == "Message argument 'name' is not valid UTF-8");
    CHECK(std::string_view{textRes.error().location.file_name()} == origin.file_name());
    CHECK(textRes.error().location.line() == origin.line());
  }

  TEST_CASE("MessageCatalog - one published catalog formats concurrently", "[concurrency]")
  {
    auto catalogRes = MessageCatalog::create("de-DE");
    REQUIRE(catalogRes);
    auto const catalog = *catalogRes;

    constexpr std::size_t kThreadCount = 8;
    auto ready = std::latch{static_cast<std::ptrdiff_t>(kThreadCount)};
    auto start = std::latch{1};
    auto succeeded = std::atomic<bool>{true};
    auto threads = std::vector<std::jthread>{};
    threads.reserve(kThreadCount);
    auto releaseWorkers = utility::ScopedRegistration{[&start] { start.count_down(); }};

    for (std::size_t threadIndex = 0; threadIndex < kThreadCount; ++threadIndex)
    {
      threads.emplace_back(
        [catalog, &ready, &start, &succeeded, threadIndex]
        {
          ready.count_down();
          start.wait();
          constexpr auto kExpectedCounts = std::to_array({"1 Titel", "2 Titel", "3 Titel"});

          for (std::size_t iteration = 0; iteration < 200; ++iteration)
          {
            auto const count = ((threadIndex + iteration) % 3) + 1;
            auto const arguments = std::array{MessageArgument{"count", count}};
            auto messageRes = catalog.format(SharedMessageId::PilotTrackCount, arguments);

            if (!messageRes || messageRes->locale != "de" || messageRes->text != kExpectedCounts[count - 1])
            {
              succeeded.store(false, std::memory_order_relaxed);
              return;
            }
          }
        });
    }

    ready.wait();
    releaseWorkers.reset();
    threads.clear();
    CHECK(succeeded.load(std::memory_order_relaxed));
  }

  TEST_CASE("MessageCatalog - resolves German and pseudo shell copy")
  {
    auto germanRes = MessageCatalog::create("de-DE");
    REQUIRE(germanRes);
    auto const& german = *germanRes;
    CHECK(requiredText(german, SharedMessageId::ShellMenuFile) == "Datei");
    CHECK(requiredText(german, SharedMessageId::ShellOpenLibrary) == "Bibliothek öffnen…");
    CHECK(requiredText(german, GtkMessageId::ShellApplicationMenu) == "Anwendungsmenü");
    CHECK(requiredText(german, TuiMessageId::ShellCommandPaletteTitle) == "Befehlspalette");
    CHECK(requiredText(german, SharedMessageId::ShellQuickFilterTitle) == "Schnellfilter");
    CHECK(requiredText(german, TuiMessageId::ShellOverlayViews) == "Ansichten");
    CHECK(requiredText(german, TuiMessageId::LibraryNoSections) == "Keine Abschnitte in dieser Ansicht");
    CHECK(requiredFormat(german,
                         TuiMessageId::ShellQuickFilterFooter,
                         {{"acceptKey", "Enter"}, {"completeKey", "Tab"}, {"keepKey", "Esc"}})
            .contains("Enter übernehmen"));
    CHECK(requiredText(german, SharedMessageId::LibraryQuickFilterPlaceholder) ==
          "Titel, Interpreten, Alben und Tags filtern…");
    CHECK(requiredText(german, SharedMessageId::ListFieldPreview) == "Vorschau");
    CHECK(requiredText(german, SharedMessageId::LibraryEditingUnavailable) ==
          "Die Bibliothek kann derzeit nicht bearbeitet werden.");
    CHECK(requiredText(german, SharedMessageId::ListManualOrder) == "Manuelle Reihenfolge");
    CHECK(requiredText(german, SharedMessageId::ListMoveToTopAction) ==
          "An den Anfang der manuellen Reihenfolge verschieben");

    auto pseudoRes = MessageCatalog::create("qps-ploc");
    REQUIRE(pseudoRes);
    auto const& pseudo = *pseudoRes;
    CHECK(requiredText(pseudo, SharedMessageId::ShellMenuFile) != "File");
    CHECK(requiredText(pseudo, SharedMessageId::ShellOpenLibrary).contains("…"));
    CHECK(requiredText(pseudo, SharedMessageId::ListEditorNewTitle) != "New List");
    CHECK(requiredText(pseudo, TuiMessageId::ShellCommandPaletteTitle) != "Command Palette");
    CHECK(requiredText(pseudo, SharedMessageId::ShellQuickFilterTitle) != "Quick Filter");
    CHECK(requiredText(pseudo, SharedMessageId::LibraryNoTracksFound) !=
          "This List has no tracks. Choose another List to browse.");
  }
} // namespace ao::i18n::test
