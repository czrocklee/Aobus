// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/i18n/MessageCatalog.h>

#include "app/i18n/SystemLocale.h"
#include <ao/Error.h>
#include <ao/utility/ScopedRegistration.h>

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
  static_assert(!std::constructible_from<MessageArgument, std::string_view, MessageId>);

  TEST_CASE("MessageCatalog - CUE property labels and scan reasons are authored in every maintained locale")
  {
    auto const reasons = std::array{
      MessageId::LibraryScanCueInvalidEncoding,
      MessageId::LibraryScanCueUnreadable,
      MessageId::LibraryScanCueAmbiguous,
      MessageId::LibraryScanCueUnsupported,
      MessageId::LibraryScanCueNoMatchingAudio,
      MessageId::LibraryScanCueWholeFile,
      MessageId::LibraryScanCueMissing,
      MessageId::LibraryScanCueLayoutMismatch,
      MessageId::LibraryScanCueCarrierMismatch,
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

      for (auto const id : {MessageId::TrackCueNumber, MessageId::TrackSegmentStart, MessageId::TrackSegmentEnd})
      {
        auto messageRes = catalogRes->format(id, {});
        REQUIRE(messageRes);
        CHECK(messageRes->locale == locale);
        CHECK_FALSE(messageRes->text.empty());
      }

      auto detailRes = catalogRes->format(MessageId::LibraryScanCueDetail, {{"detail", "INDEX 01"}});
      REQUIRE(detailRes);
      CHECK(detailRes->locale == locale);
      CHECK(detailRes->text.contains("INDEX 01"));

      for (auto const count : {1, 2})
      {
        auto additionalRes = catalogRes->format(MessageId::LibraryScanCueAdditionalIssues, {{"count", count}});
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
      MessageId::OutputDevicePendingSummary,
      MessageId::OutputDevicePendingStatus,
      MessageId::OutputDeviceInvalidPipeWireStatus,
      MessageId::OutputDeviceInvalidAlsaStatus,
      MessageId::OutputDeviceRoutingPolicyToggle,
      MessageId::OutputDeviceRoutingPolicyFixed,
      MessageId::OutputDeviceRoutingPolicyAllowed,
      MessageId::OutputDeviceRerouteStatus,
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
        catalogRes->format(MessageId::OutputDeviceRoutingPolicyExclusive, {{"rerouting", "fixed"}});
      auto const allowedExclusiveRes =
        catalogRes->format(MessageId::OutputDeviceRoutingPolicyExclusive, {{"rerouting", "allowed"}});
      REQUIRE(fixedExclusiveRes);
      REQUIRE(allowedExclusiveRes);
      CHECK(fixedExclusiveRes->locale == locale.tag);
      CHECK(allowedExclusiveRes->locale == locale.tag);
      CHECK_FALSE(fixedExclusiveRes->text.empty());
      CHECK_FALSE(allowedExclusiveRes->text.empty());
      CHECK(fixedExclusiveRes->text != allowedExclusiveRes->text);

      auto const namedStatusRes = catalogRes->format(MessageId::OutputDevicePendingNamedStatus, {{"device", device}});
      REQUIRE(namedStatusRes);
      CHECK(namedStatusRes->locale == locale.tag);
      CHECK(namedStatusRes->text.contains(device));

      auto const preferredStatusRes = catalogRes->format(MessageId::OutputDevicePreferredStatus, {{"route", device}});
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
                                           MessageId::TuiShellNotificationFooter,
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
      CHECK(requiredFormat(*catalogRes, MessageId::TuiSettingsTracks, {{"count", 1}}) == forms.oneTrack);
      CHECK(requiredFormat(*catalogRes, MessageId::TuiSettingsTracks, {{"count", 2}}) == forms.twoTracks);
      CHECK(requiredFormat(*catalogRes, MessageId::TuiSettingsSeconds, {{"count", 1}}) == forms.oneSecond);
      CHECK(requiredFormat(*catalogRes, MessageId::TuiSettingsSeconds, {{"count", 2}}) == forms.twoSeconds);
    }
  }

  TEST_CASE("MessageCatalog - scalar editing hints resolve without fallback")
  {
    for (auto const& locale : availableCatalogLocales())
    {
      INFO(locale.tag);
      auto const catalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(catalogRes);

      auto const dateRes = catalogRes->format(MessageId::TrackRecordingDateInvalid);
      auto const numberRes = catalogRes->format(MessageId::TrackNumberInvalid);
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

  TEST_CASE("MessageCatalog - field clear names the field and track count in every maintained locale")
  {
    for (auto const& locale : availableCatalogLocales())
    {
      INFO(locale.tag);
      auto const catalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(catalogRes);
      auto const field = requiredText(*catalogRes, MessageId::TrackFieldRecordingDate);

      for (auto const count : {1, 2})
      {
        CAPTURE(count);
        auto const messageRes =
          catalogRes->format(MessageId::TrackClearFieldForTracks, {{"field", field}, {"count", count}});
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
      auto titleRes = catalogRes->format(MessageId::PilotLibraryTitle);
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
      MessageId id;
      std::vector<MessageArgument> arguments;
    };

    auto const messages = std::vector<CreditMessage>{
      {MessageId::TrackFieldRecordingDate, {}},
      {MessageId::TrackCreditsHeading, {}},
      {MessageId::TrackCreditPerformer, {}},
      {MessageId::TrackCreditLyricist, {}},
      {MessageId::TrackCreditArranger, {}},
      {MessageId::TrackCreditWriter, {}},
      {MessageId::TrackCreditProducer, {}},
      {MessageId::TrackCreditEngineer, {}},
      {MessageId::TrackCreditMixer, {}},
      {MessageId::TrackCreditDjMixer, {}},
      {MessageId::TrackCreditRemixer, {}},
      {MessageId::TrackCreditName, {}},
      {MessageId::TrackCreditRole, {}},
      {MessageId::TrackCreditKind, {}},
      {MessageId::TrackCreditsAdd, {}},
      {MessageId::TrackCreditsReplace, {}},
      {MessageId::TrackCreditsReplaceScope, {}},
      {MessageId::TrackCreditsClear, {}},
      {MessageId::TrackCreditsCleared, {}},
      {MessageId::TrackCreditsCommit, {}},
      {MessageId::CommonCancel, {}},
      {MessageId::TrackCreditsAllKinds, {}},
      {MessageId::TrackCreditDelete, {}},
      {MessageId::TrackCreditMoveUp, {}},
      {MessageId::TrackCreditMoveDown, {}},
      {MessageId::TrackCreditBlankName, {{"row", 2}}},
      {MessageId::TrackCreditInvalidNameText, {{"row", 2}}},
      {MessageId::TrackCreditInvalidRoleText, {{"row", 2}}},
      {MessageId::TrackCreditInvalidKind, {{"row", 2}}},
      {MessageId::TrackCreditRowMoveUp, {{"row", 2}}},
      {MessageId::TrackCreditRowMoveDown, {{"row", 2}}},
      {MessageId::TrackCreditRowDelete, {{"row", 2}}},
      {MessageId::TrackCreditRowPosition, {{"row", 2}, {"count", 3}}},
      {MessageId::TrackCreditsSummary, {{"first", "A"}, {"count", 2}}},
      {MessageId::TrackCreditsScope, {{"scope", "S"}}},
      {MessageId::TrackCreditKindSummary, {{"kind", "K"}, {"summary", "S"}}},
      {MessageId::TrackCreditKindValue, {{"kind", "K"}}},
      {MessageId::TrackCreditNameRole, {{"name", "N"}, {"role", "R"}}},
      {MessageId::GtkTrackCreditsDiscardTitle, {}},
      {MessageId::GtkTrackCreditsDiscardMessage, {}},
      {MessageId::CommonDiscardChanges, {}},
      {MessageId::CommonKeepEditing, {}},
      {MessageId::WinUiTrackPropertiesReload, {}},
      {MessageId::WinUiTrackPropertiesDiscardQuestion, {}},
      {MessageId::CommonDiscardChanges, {}},
      {MessageId::CommonKeepEditing, {}},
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
        CAPTURE(static_cast<std::size_t>(message.id));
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
    auto englishMessageRes = englishRes->format(MessageId::PilotLibraryTitle);
    REQUIRE(englishMessageRes);
    CHECK(*englishMessageRes == ResolvedMessage{.text = "Music library", .locale = "en"});

    auto englishTextRes = englishRes->text(MessageId::PilotLibraryTitle);
    REQUIRE(englishTextRes);
    CHECK(*englishTextRes == "Music library");
    CHECK(requiredText(*englishRes, MessageId::PilotLibraryTitle) == "Music library");
    CHECK(requiredFormat(*englishRes, MessageId::PilotGreeting, {{"name", "Ada"}}) == "Welcome, Ada");

    for (auto const* const request : {"de-DE", "de-AT"})
    {
      auto germanRes = MessageCatalog::create(request);
      REQUIRE(germanRes);
      auto titleRes = germanRes->format(MessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(*titleRes == ResolvedMessage{.text = "Musikbibliothek", .locale = "de"});

      auto fallbackRes = germanRes->format(MessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});
    }

    for (auto const* const request : {"zh-CN", "zh-Hans", "zh-Hans-CN", "zh"})
    {
      auto chineseRes = MessageCatalog::create(request);
      REQUIRE(chineseRes);
      auto titleRes = chineseRes->format(MessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(titleRes->text == "音乐库");

      auto fallbackRes = chineseRes->format(MessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});

      auto simplifiedOnlyRes = chineseRes->format(MessageId::PilotSimplifiedOnlyProbe);
      REQUIRE(simplifiedOnlyRes);
      CHECK(*simplifiedOnlyRes == ResolvedMessage{.text = "仅简体中文探针", .locale = "zh-Hans"});
    }

    for (auto const* const request : {"zh-TW", "zh-HK", "zh-Hant", "zh-Hant-TW"})
    {
      auto traditionalRes = MessageCatalog::create(request);
      REQUIRE(traditionalRes);
      auto titleRes = traditionalRes->format(MessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(titleRes->text == "音樂庫");

      auto fallbackRes = traditionalRes->format(MessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});

      auto simplifiedOnlyRes = traditionalRes->format(MessageId::PilotSimplifiedOnlyProbe);
      REQUIRE(simplifiedOnlyRes);
      CHECK(*simplifiedOnlyRes == ResolvedMessage{.text = "Simplified only probe", .locale = "en"});
    }

    for (auto const* const request : {"ja-JP", "ja"})
    {
      auto japaneseRes = MessageCatalog::create(request);
      REQUIRE(japaneseRes);
      auto titleRes = japaneseRes->format(MessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(*titleRes == ResolvedMessage{.text = "音楽ライブラリ", .locale = "ja"});

      auto fallbackRes = japaneseRes->format(MessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});
    }

    for (auto const* const request : {"es-ES", "es"})
    {
      auto spanishRes = MessageCatalog::create(request);
      REQUIRE(spanishRes);
      auto titleRes = spanishRes->format(MessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(*titleRes == ResolvedMessage{.text = "Biblioteca de música", .locale = "es"});

      auto fallbackRes = spanishRes->format(MessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});
    }

    for (auto const* const request : {"fr-FR", "fr"})
    {
      auto frenchRes = MessageCatalog::create(request);
      REQUIRE(frenchRes);
      auto titleRes = frenchRes->format(MessageId::PilotLibraryTitle);
      REQUIRE(titleRes);
      CHECK(*titleRes == ResolvedMessage{.text = "Bibliothèque musicale", .locale = "fr"});

      auto fallbackRes = frenchRes->format(MessageId::PilotEnglishFallback);
      REQUIRE(fallbackRes);
      CHECK(*fallbackRes == ResolvedMessage{.text = "English message fallback", .locale = "en"});
    }

    auto unsupportedRes = MessageCatalog::create("sv-SE");
    REQUIRE(unsupportedRes);
    auto unsupportedTitleRes = unsupportedRes->format(MessageId::PilotLibraryTitle);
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

    auto rootCountRes = rootRes->format(MessageId::PilotTrackCount, {{"count", std::size_t{1}}});
    REQUIRE(rootCountRes);
    CHECK(*rootCountRes == ResolvedMessage{.text = "1 track", .locale = "en"});

    auto undeterminedRes = MessageCatalog::create("und");
    REQUIRE(undeterminedRes);
    CHECK(undeterminedRes->requestedLocale() == "und");

    auto fallbackCountRes = undeterminedRes->format(MessageId::PilotTrackCount, {{"count", std::size_t{1}}});
    REQUIRE(fallbackCountRes);
    CHECK(*fallbackCountRes == ResolvedMessage{.text = "1 track", .locale = "en"});
  }

  TEST_CASE("MessageCatalog - an inadmissible or unavailable system locale selects English")
  {
    auto const systemLocaleRes = GENERATE(Result<std::string>{"12345"},
                                          Result<std::string>{"en_US"},
                                          Result<std::string>{makeError(Error::Code::NotFound, "No system locale")});
    CAPTURE(systemLocaleRes.value_or("<error>"));

    auto catalogRes = detail::createCatalogForSystemLocale(systemLocaleRes);
    REQUIRE(catalogRes);
    CHECK(catalogRes->requestedLocale() == "en");

    auto titleRes = catalogRes->format(MessageId::PilotLibraryTitle);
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

    auto titleRes = catalogRes->format(MessageId::PilotLibraryTitle);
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
    auto copyRes = catalogRes->format(MessageId::PilotCopySummary, copyArguments);
    REQUIRE(copyRes);
    CHECK(copyRes->text == "Nach Archiv wurden 2 Titel kopiert");

    auto const oneArgument = std::array{MessageArgument{"count", std::int32_t{1}}};
    auto oneRes = catalogRes->format(MessageId::PilotTrackCount, oneArgument);
    REQUIRE(oneRes);
    CHECK(oneRes->text == "1 Titel");

    auto manyRes = catalogRes->format(MessageId::PilotTrackCount, {{"count", std::size_t{2}}});
    REQUIRE(manyRes);
    CHECK(manyRes->text == "2 Titel");

    auto const stateArguments = std::array{MessageArgument{"state", "paused"}};
    auto stateRes = catalogRes->format(MessageId::PilotPlaybackState, stateArguments);
    REQUIRE(stateRes);
    CHECK(stateRes->text == "Pausiert");

    auto chineseCatalogRes = MessageCatalog::create("zh-CN");
    REQUIRE(chineseCatalogRes);
    auto zhOneRes = chineseCatalogRes->format(MessageId::PilotTrackCount, oneArgument);
    REQUIRE(zhOneRes);
    CHECK(zhOneRes->text == "1 首曲目");
    auto zhStateRes = chineseCatalogRes->format(MessageId::PilotPlaybackState, stateArguments);
    REQUIRE(zhStateRes);
    CHECK(zhStateRes->text == "已暂停");

    auto traditionalCatalogRes = MessageCatalog::create("zh-TW");
    REQUIRE(traditionalCatalogRes);
    auto zhHantOneRes = traditionalCatalogRes->format(MessageId::PilotTrackCount, oneArgument);
    REQUIRE(zhHantOneRes);
    CHECK(zhHantOneRes->text == "1 首曲目");
    auto zhHantStateRes = traditionalCatalogRes->format(MessageId::PilotPlaybackState, stateArguments);
    REQUIRE(zhHantStateRes);
    CHECK(zhHantStateRes->text == "已暫停");

    auto japaneseCatalogRes = MessageCatalog::create("ja-JP");
    REQUIRE(japaneseCatalogRes);
    auto jaOneRes = japaneseCatalogRes->format(MessageId::PilotTrackCount, oneArgument);
    REQUIRE(jaOneRes);
    CHECK(jaOneRes->text == "1 曲");
    auto jaStateRes = japaneseCatalogRes->format(MessageId::PilotPlaybackState, stateArguments);
    REQUIRE(jaStateRes);
    CHECK(jaStateRes->text == "一時停止");

    auto spanishCatalogRes = MessageCatalog::create("es-ES");
    REQUIRE(spanishCatalogRes);
    auto esOneRes = spanishCatalogRes->format(MessageId::PilotTrackCount, oneArgument);
    REQUIRE(esOneRes);
    CHECK(esOneRes->text == "1 pista");
    auto esManyRes = spanishCatalogRes->format(MessageId::PilotTrackCount, {{"count", std::size_t{2}}});
    REQUIRE(esManyRes);
    CHECK(esManyRes->text == "2 pistas");
    auto esStateRes = spanishCatalogRes->format(MessageId::PilotPlaybackState, stateArguments);
    REQUIRE(esStateRes);
    CHECK(esStateRes->text == "Pausado");

    auto frenchCatalogRes = MessageCatalog::create("fr-FR");
    REQUIRE(frenchCatalogRes);
    auto frOneRes = frenchCatalogRes->format(MessageId::PilotTrackCount, oneArgument);
    REQUIRE(frOneRes);
    CHECK(frOneRes->text == "1 morceau");
    auto frManyRes = frenchCatalogRes->format(MessageId::PilotTrackCount, {{"count", std::size_t{2}}});
    REQUIRE(frManyRes);
    CHECK(frManyRes->text == "2 morceaux");
    auto frStateRes = frenchCatalogRes->format(MessageId::PilotPlaybackState, stateArguments);
    REQUIRE(frStateRes);
    CHECK(frStateRes->text == "En pause");
  }

  TEST_CASE("MessageCatalog - pseudo output expands literals but preserves argument values")
  {
    auto catalogRes = MessageCatalog::create("qps-ploc");
    REQUIRE(catalogRes);
    CHECK(catalogRes->requestedLocale() == "qps-ploc");

    auto const arguments = std::array{MessageArgument{"application", "Aobus"}};
    auto messageRes = catalogRes->format(MessageId::PilotPseudoProbe, arguments);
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
    auto selectedTitleRes = englishRes->format(MessageId::TrackPropertiesSelectedTitle, {{"count", 2}});
    REQUIRE(selectedTitleRes);
    CHECK(selectedTitleRes->text == "Properties — 2 tracks selected");

    auto catalogRes = MessageCatalog::create("de-DE");
    REQUIRE(catalogRes);

    auto editTextRes = catalogRes->text(MessageId::GtkEditValue);
    REQUIRE(editTextRes);
    CHECK(*editTextRes == "Wert bearbeiten");

    auto confirmationRes = catalogRes->format(MessageId::GtkSaveLayoutDefaultsMessage, {{"preset", "modern"}});
    REQUIRE(confirmationRes);
    CHECK(confirmationRes->text.contains("'modern'"));
    CHECK(confirmationRes->text.contains("Bereichsgrößen"));

    auto startupRes = catalogRes->format(MessageId::GtkStartupOpenLibraryFailed, {{"detail", "E42"}});
    REQUIRE(startupRes);
    CHECK(startupRes->text == "Aobus konnte die Bibliothek nicht öffnen: E42");

    auto moveColumnRes = catalogRes->text(MessageId::WinUiTrackMoveColumnLeft);
    REQUIRE(moveColumnRes);
    CHECK(*moveColumnRes == "Nach links verschieben");
  }

  TEST_CASE("MessageCatalog - rejects missing, duplicate, unexpected, and mistyped arguments")
  {
    auto catalogRes = MessageCatalog::create("en");
    REQUIRE(catalogRes);

    auto missingRes = catalogRes->format(MessageId::PilotGreeting);
    REQUIRE_FALSE(missingRes);
    CHECK(missingRes.error().code == Error::Code::InvalidInput);

    auto const duplicate = std::array{
      MessageArgument{"name", "A"},
      MessageArgument{"name", "B"},
    };
    auto duplicateRes = catalogRes->format(MessageId::PilotGreeting, duplicate);
    REQUIRE_FALSE(duplicateRes);

    auto const unexpected = std::array{MessageArgument{"other", "A"}};
    auto unexpectedRes = catalogRes->format(MessageId::PilotGreeting, unexpected);
    REQUIRE_FALSE(unexpectedRes);

    auto const wrongType = std::array{MessageArgument{"count", "two"}};
    auto wrongTypeRes = catalogRes->format(MessageId::PilotTrackCount, wrongType);
    REQUIRE_FALSE(wrongTypeRes);

    auto unknownRes = catalogRes->format(MessageId::Count);
    REQUIRE_FALSE(unknownRes);
    CHECK(unknownRes.error().code == Error::Code::NotFound);

    auto parameterizedTextRes = catalogRes->text(MessageId::PilotGreeting);
    REQUIRE_FALSE(parameterizedTextRes);
    CHECK(parameterizedTextRes.error().code == Error::Code::InvalidInput);

    auto oversizedRes =
      catalogRes->format(MessageId::PilotTrackCount, {{"count", std::numeric_limits<std::uint64_t>::max()}});
    REQUIRE_FALSE(oversizedRes);
    CHECK(oversizedRes.error().code == Error::Code::InvalidInput);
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
            auto messageRes = catalog.format(MessageId::PilotTrackCount, arguments);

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
    CHECK(requiredText(german, MessageId::ShellMenuFile) == "Datei");
    CHECK(requiredText(german, MessageId::ShellOpenLibrary) == "Bibliothek öffnen…");
    CHECK(requiredText(german, MessageId::GtkShellApplicationMenu) == "Anwendungsmenü");
    CHECK(requiredText(german, MessageId::GtkLibraryQuickFilterPlaceholder) ==
          "Titel, Interpreten, Alben und Tags filtern…");
    CHECK(requiredText(german, MessageId::ListFieldPreview) == "Vorschau");
    CHECK(requiredText(german, MessageId::ListManualOrder) == "Manuelle Reihenfolge");
    CHECK(requiredText(german, MessageId::GtkListMoveToTopAction) ==
          "An den Anfang der manuellen Reihenfolge verschieben");

    auto pseudoRes = MessageCatalog::create("qps-ploc");
    REQUIRE(pseudoRes);
    auto const& pseudo = *pseudoRes;
    CHECK(requiredText(pseudo, MessageId::ShellMenuFile) != "File");
    CHECK(requiredText(pseudo, MessageId::ShellOpenLibrary).contains("…"));
    CHECK(requiredText(pseudo, MessageId::ListEditorNewTitle) != "New List");
  }
} // namespace ao::i18n::test
