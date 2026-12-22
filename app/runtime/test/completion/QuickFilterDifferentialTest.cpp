// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/test/completion/CompletionTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/CompletionVocabulary.h>
#include <ao/rt/completion/QuickFilterMatcher.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace ao::rt::test
{
  TEST_CASE("QuickFilterMatcher - packed prefix collisions agree with linear selection across title edits",
            "[concurrency]")
  {
    constexpr std::uint32_t kSeed = 0xA0B05U;
    constexpr auto kWithNul = std::string_view{"nul\0x", 5};
    auto const numbered = [](std::size_t index) { return std::format("abcdefghijklmnop{:03}--/Live Live", index); };
    auto tags = std::vector<std::string>{
      "abcdefghijklmnoQ",
      "AbCdEfGhIjKlMnOp014--/Live Live",
      "nul",
      "Zhou Direct",
      "Band--/zHou Zhou",
      "周杰倫",
    };

    for (std::size_t index = 0; index < 144; ++index)
    {
      tags.push_back(numbered(index));
    }

    auto seed = std::seed_seq{kSeed};
    auto random = std::mt19937{seed};
    std::ranges::shuffle(tags, random);
    auto const returningTitle = std::string{"abcdefghijklmnop!New--/Live Live"};
    auto const titles = std::array{numbered(142), numbered(143), returningTitle, std::string{"周迅"}, returningTitle};
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack(
      library::test::TrackSpec{.title = std::string{kWithNul}, .artist = "周杰倫", .album = "", .tags = tags});
    auto const target = fixture.addTrack(library::test::TrackSpec{.title = titles.front(), .artist = "", .album = ""});
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, fixture.library());
    auto commands = LibraryCommandsFixture{fixture.library(), changes, executor};
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get(), &commands.runtime()};
    service.enableQuickPreparation(i18n::createIcuCompletionAliasPolicy());
    auto matcher = QuickFilterMatcher{service};
    auto const aliases =
      std::map<std::string, std::vector<std::string>>{{"周杰倫", {"zhoujielun"}}, {"周迅", {"zhouxun"}}};

    for (std::size_t step = 0; step < titles.size(); ++step)
    {
      auto const& title = titles[step];
      CAPTURE(kSeed, step, title);

      if (step != 0)
      {
        REQUIRE(commands.updateMetadata(std::array{target}, MetadataPatch{.optTitle = title}));
      }

      auto ready = matcher.query("zhou", 8);
      REQUIRE(ready.status.isPending());
      auto const subscription = service.onQuickReady([&] { ready = matcher.query("zhou", 8); });
      REQUIRE(executor.tryDrainUntil([&] { return !ready.status.isPending(); }));
      REQUIRE(ready.status.isDefinitive());
      CHECK(std::ranges::contains(ready.items, std::string{"周杰倫"}, &CompletionItem::displayText));

      // Count fixture votes independently. Stable frequency sorting preserves the map's raw byte order on ties.
      auto votes = std::map<std::string, std::uint32_t>{};

      for (auto const& tag : tags)
      {
        ++votes[tag];
      }

      ++votes[std::string{kWithNul}];
      ++votes["周杰倫"];
      ++votes[title];
      auto vocabulary = std::vector<VocabularyEntry>{};

      for (auto const& [text, frequency] : votes)
      {
        auto& entry = vocabulary.emplace_back(VocabularyEntry{.value = text, .frequency = frequency});

        if (auto const it = aliases.find(text); it != aliases.end())
        {
          entry.aliases = it->second;
        }
      }

      std::ranges::stable_sort(vocabulary, std::greater{}, &VocabularyEntry::frequency);

      struct Probe final
      {
        std::string_view prefix;
        std::size_t limit;
      };

      for (auto const& [prefix, limit] : std::to_array<Probe>({
             {"", 8},
             {"abcdefghijklmno", 3},
             {"ABCDEFGHIJKLMNOP", 64},
             {"abcdefghijklmnop0", 65},
             {"abcdefghijklmnop!", 8},
             {"live", 1},
             {"/LiVe", 8},
             {"live live", 8},
             {"nul", 2},
             {kWithNul.substr(0, 4), 1},
             {kWithNul, 2},
             {"zh", 0},
             {"zhou", 8},
             {"zHoU-X", 1},
           }))
      {
        CAPTURE(prefix, prefix.size(), limit);
        auto const expected =
          selectCompletionVocabularyEntries(vocabulary, prefix, std::min(limit, kCompletionResultLimit));
        auto const checkItems = [&](std::string_view source, std::vector<CompletionItem> const& items)
        {
          CAPTURE(source);
          REQUIRE(items.size() == expected.size());

          for (std::size_t index = 0; index < expected.size(); ++index)
          {
            CAPTURE(index);
            auto const& entry = *expected[index];
            auto const insert = entry.value == kWithNul ? R"("nul\x00x")" : std::format("\"{}\"", entry.value);
            checkCompletionItem(items[index],
                                entry.value,
                                insert,
                                CompletionDetailKind::Frequency,
                                entry.frequency,
                                static_cast<std::uint32_t>(index));
          }
        };
        auto const prepared = matcher.query(prefix, limit);
        REQUIRE(prepared.status.isDefinitive());
        checkItems("query", prepared.items);
        checkItems("complete", matcher.complete(prefix, limit));
      }
    }
  }
} // namespace ao::rt::test
