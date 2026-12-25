// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "i18n/MessageIds.h"
#include <ao/i18n/AppKitMessageId.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

namespace ao::i18n::test
{
  TEST_CASE("AppKit messages - every message resolves in every maintained locale without English fallback")
  {
    // Maintained locales are sparse by policy, but the AppKit desktop is
    // translated as one unit. A missing override would fall back silently, and
    // a new message with arguments fails here until it gains a sample.
    struct ArgumentSample final
    {
      MessageRef id;
      std::vector<MessageArgument> arguments;
    };

    auto const samples = std::vector<ArgumentSample>{
      {SharedMessageId::EditTracks, {{"count", 2}}},
      {SharedMessageId::UpdatingTracks, {{"count", 2}}},
      {SharedMessageId::DeletingLists, {{"count", 2}}},
      {AppKitMessageId::FieldActionsFor, {{"field", "F"}}},
      {SharedMessageId::PropertiesSelection, {{"count", 2}}},
      {SharedMessageId::PlaybackPositionValue, {{"elapsed", "1:23"}, {"duration", "5:00"}}},
      {SharedMessageId::PlaybackPositionUnknownDurationValue, {{"elapsed", "0:17"}}},
      {SharedMessageId::SelectionTotal, {{"selected", 1}, {"total", 2}}},
      {SharedMessageId::TracksSelected, {{"count", 2}}},
      {SharedMessageId::TrackOfTotal, {{"track", 1}, {"total", 2}}},
      {SharedMessageId::RecentUnavailable, {{"path", "/P"}}},
      {SharedMessageId::ActivityDetailLabel, {{"severity", "S"}, {"message", "M"}}},
    };

    auto messages = std::views::filter(detail::kMessageDefinitions,
                                       [](detail::MessageDefinition const& message)
                                       {
                                         return message.id.domain() == MessageRef::Domain::AppKit ||
                                                message.key.starts_with("appkit_") ||
                                                message.id == SharedMessageId::ListEdit ||
                                                message.id == SharedMessageId::TrackPropertiesCommand;
                                       });
    REQUIRE_FALSE(messages.empty());

    for (auto const& locale : availableCatalogLocales())
    {
      if (locale.tag == "en")
      {
        continue;
      }

      INFO(locale.tag);
      auto catalogRes = MessageCatalog::create(locale.tag);
      REQUIRE(catalogRes);

      for (auto const& [id, key] : messages)
      {
        CAPTURE(key);
        auto const sample = std::ranges::find(samples, id, &ArgumentSample::id);
        auto const arguments = sample != samples.end() ? std::span<MessageArgument const>{sample->arguments}
                                                       : std::span<MessageArgument const>{};
        auto const res = catalogRes->format(id, arguments);
        REQUIRE(res);
        CHECK(res->locale == locale.tag);
      }
    }
  }

  TEST_CASE("AppKit messages - editor counts use singular and grouped plural forms")
  {
    auto catalogRes = MessageCatalog::create("en");
    REQUIRE(catalogRes);

    struct Example final
    {
      SharedMessageId message;
      std::uint64_t count;
      std::string_view expected;
    };

    auto const examples = std::array{
      Example{SharedMessageId::EditTracks, 1, "Edit 1 Track"},
      Example{SharedMessageId::EditTracks, 50000, "Edit 50,000 Tracks"},
      Example{SharedMessageId::UpdatingTracks, 1, "Updating 1 selected track"},
      Example{SharedMessageId::UpdatingTracks, 2, "Updating 2 selected tracks"},
      Example{SharedMessageId::DeletingLists, 1, "1 list will be removed"},
      Example{SharedMessageId::DeletingLists, 2, "2 lists will be removed"},
      Example{SharedMessageId::PropertiesSelection, 1, "Properties — 1 selected track"},
      Example{SharedMessageId::PropertiesSelection, 0, "Properties — 0 selected tracks"},
      Example{SharedMessageId::TracksSelected, 1, "1 track selected"},
      Example{SharedMessageId::TracksSelected, 50000, "50,000 tracks selected"},
    };

    for (auto const& example : examples)
    {
      CHECK(requiredFormat(*catalogRes, example.message, {{"count", example.count}}) == example.expected);
    }
  }

  TEST_CASE("AppKit messages - selection status preserves selected and total counts")
  {
    auto catalogRes = MessageCatalog::create("en");
    REQUIRE(catalogRes);
    CHECK(requiredFormat(*catalogRes, SharedMessageId::SelectionTotal, {{"selected", 1}, {"total", 1}}) ==
          "1 selected / 1 track");
    CHECK(requiredFormat(*catalogRes, SharedMessageId::SelectionTotal, {{"selected", 1000}, {"total", 50000}}) ==
          "1,000 selected / 50,000 tracks");
  }

  TEST_CASE("AppKit messages - seek accessibility describes known and unknown durations")
  {
    auto catalogRes = MessageCatalog::create("en");
    REQUIRE(catalogRes);
    CHECK(requiredFormat(*catalogRes,
                         SharedMessageId::PlaybackPositionValue,
                         {{"elapsed", "1:23"}, {"duration", "5:00"}}) == "1:23 of 5:00");
    CHECK(requiredFormat(*catalogRes, SharedMessageId::PlaybackPositionUnknownDurationValue, {{"elapsed", "0:17"}}) ==
          "0:17 elapsed, duration unknown");
  }

  TEST_CASE("AppKit messages - repeat modes expose distinct accessibility descriptions")
  {
    auto catalogRes = MessageCatalog::create("en");
    REQUIRE(catalogRes);
    CHECK(requiredText(*catalogRes, SharedMessageId::RepeatOff) == "Repeat Off");
    CHECK(requiredText(*catalogRes, SharedMessageId::RepeatAll) == "Repeat All");
    CHECK(requiredText(*catalogRes, SharedMessageId::RepeatOne) == "Repeat One");
  }

  TEST_CASE("AppKit messages - an unsupported locale retains English message grammar")
  {
    // Korean selects the other plural form for one, so the English singular
    // proves that fallback text keeps English grammar.
    auto catalogRes = MessageCatalog::create("ko-KR");
    REQUIRE(catalogRes);
    auto messageRes = catalogRes->format(SharedMessageId::DeletingLists, {{"count", 1}});
    REQUIRE(messageRes);
    CHECK(messageRes->text == "1 list will be removed");
    CHECK(messageRes->locale == "en");

    CHECK(requiredFormat(*catalogRes, AppKitMessageId::FieldActionsFor, {{"field", "作品 {title}"}}) ==
          "Actions for 作品 {title}");
  }

  TEST_CASE("AppKit messages - Japanese uses its own plural form and keeps argument text")
  {
    auto catalogRes = MessageCatalog::create("ja-JP");
    REQUIRE(catalogRes);
    auto messageRes = catalogRes->format(SharedMessageId::DeletingLists, {{"count", 1}});
    REQUIRE(messageRes);
    CHECK(messageRes->text == "1 件のリストが削除されます");
    CHECK(messageRes->locale == "ja");

    CHECK(requiredFormat(*catalogRes, AppKitMessageId::FieldActionsFor, {{"field", "作品 {title}"}}) ==
          "作品 {title} の操作");
  }
} // namespace ao::i18n::test
