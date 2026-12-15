// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "CommandCompletion.h"

#include "Command.h"
#include "CommandCompletionResult.h"
#include "ShellText.h"
#include <ao/Contract.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/rt/completion/CompletionText.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/utility/UnicodeText.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    std::string_view commandDisplayText(std::string_view prefix)
    {
      if (!prefix.empty() && prefix.back() == ' ')
      {
        prefix.remove_suffix(1);
      }

      return prefix;
    }

    bool tryAppendItem(std::vector<CommandCompletionItem>& items,
                       std::size_t const limit,
                       std::string displayText,
                       std::string insertText,
                       std::string detail)
    {
      if (items.size() >= limit)
      {
        return false;
      }

      items.push_back(CommandCompletionItem{
        .completion =
          {
            .displayText = std::move(displayText),
            .insertText = std::move(insertText),
            .detail = rt::CompletionDetail::makeResolvedText(std::move(detail)),
            .rank = static_cast<std::uint32_t>(items.size()),
          },
      });
      return true;
    }

    enum class MatchRank : std::uint8_t
    {
      Exact,
      Prefix,
      Substring,
      Subsequence,
      None,
    };

    std::string commandSearchKey(std::string_view const value)
    {
      auto keyRes = utility::makeUtf8CaselessKey(value);
      AO_INVARIANT(keyRes, "Validated command text failed Unicode case folding: {}", keyRes.error().message);
      return std::move(*keyRes);
    }

    MatchRank commandMatchRank(std::string_view const candidate, std::string_view const query)
    {
      auto const key = commandSearchKey(candidate);

      if (key == query || query.empty())
      {
        return MatchRank::Exact;
      }

      if (key.starts_with(query))
      {
        return MatchRank::Prefix;
      }

      if (key.contains(query))
      {
        return MatchRank::Substring;
      }

      // Byte subsequences are meaningful only for ASCII abbreviations. Localized
      // names use complete UTF-8 substring matches, never fragments of scalars.
      if (query.size() > 4 || query.contains(' ') ||
          std::ranges::any_of(query, [](unsigned char byte) { return byte > std::numeric_limits<signed char>::max(); }))
      {
        return MatchRank::None;
      }

      std::size_t position = 0;

      for (auto const letter : query)
      {
        position = key.find(letter, position);

        if (position == std::string::npos)
        {
          return MatchRank::None;
        }

        ++position;
      }

      return MatchRank::Subsequence;
    }

    void appendCommandItems(std::vector<CommandCompletionItem>& items,
                            i18n::MessageCatalog const& textCatalog,
                            std::string_view const query,
                            std::size_t const limit)
    {
      struct Candidate final
      {
        CommandAction action;
        CommandCompletionItem item;
        MatchRank rank;
      };

      auto candidates = std::vector<Candidate>{};
      auto const queryKey = commandSearchKey(query);

      auto const append = [&](auto const& spec, std::string_view spelling)
      {
        auto const name = chromeText(textCatalog, spec.detail);
        auto const rank = std::min(commandMatchRank(spelling, queryKey), commandMatchRank(name, queryKey));
        auto const existing = std::ranges::find(candidates, spec.action, &Candidate::action);

        if (existing != candidates.end())
        {
          existing->rank = std::min(existing->rank, rank);
          return;
        }

        candidates.push_back(Candidate{
          .action = spec.action,
          .item =
            {
              .completion =
                {
                  .displayText = name,
                  .insertText = std::string{spelling},
                  .detail = rt::CompletionDetail::makeResolvedText(":" + std::string{commandDisplayText(spelling)}),
                },
              .command = std::cref(spec),
            },
          .rank = rank,
        });
      };

      for (auto const& spec : commandPrefixSpecs())
      {
        append(spec, spec.prefix);
      }

      for (auto const& spec : commandAliasSpecs())
      {
        append(spec, spec.alias);
      }

      std::ranges::stable_sort(candidates, {}, &Candidate::rank);

      auto const hasStrongMatch = !candidates.empty() && candidates.front().rank < MatchRank::Subsequence;

      for (auto& candidate : candidates)
      {
        if (candidate.rank == MatchRank::None || (hasStrongMatch && candidate.rank == MatchRank::Subsequence) ||
            items.size() >= limit)
        {
          break;
        }

        candidate.item.completion.rank = static_cast<std::uint32_t>(items.size());
        items.push_back(std::move(candidate.item));
      }
    }

    void appendPresentationItems(std::vector<CommandCompletionItem>& items,
                                 i18n::MessageCatalog const& textCatalog,
                                 CommandCompletionContext const& context,
                                 std::string_view const prefix,
                                 std::size_t const limit)
    {
      for (auto const& preset : context.builtinPresentations)
      {
        if (items.size() >= limit)
        {
          return;
        }

        auto const id = preset.presetId();

        if (auto const key = std::string{rt::builtinPresetKey(id)};
            rt::startsWithCompletionPrefixInsensitive(key, prefix))
        {
          auto const text = uimodel::builtinTrackPresentation(textCatalog, id);

          if (!tryAppendItem(items, limit, key, key, std::string{text.label}))
          {
            return;
          }
        }
      }

      for (auto const& preset : context.customPresentations)
      {
        if (items.size() >= limit)
        {
          return;
        }

        if (auto const key = rt::trackPresetKey(preset.presetId());
            rt::startsWithCompletionPrefixInsensitive(key, prefix))
        {
          if (!tryAppendItem(items, limit, key, key, preset.label))
          {
            return;
          }
        }
      }
    }

    void appendSortColumnItems(std::vector<CommandCompletionItem>& items,
                               i18n::MessageCatalog const& textCatalog,
                               std::span<rt::TrackField const> const columns,
                               std::string_view const prefix,
                               std::size_t const limit)
    {
      auto const key = commandSearchKey(prefix);

      for (auto const column : columns)
      {
        auto const id = rt::trackFieldId(column);
        auto const label = uimodel::trackFieldLabel(textCatalog, column);

        if (rt::startsWithCompletionPrefixInsensitive(id, prefix) || commandSearchKey(label).starts_with(key))
        {
          if (!tryAppendItem(items, limit, std::string{label}, std::string{id}, std::string{id}))
          {
            break;
          }
        }
      }
    }

    CommandCompletionResponse buildResponse(std::size_t const replaceBegin,
                                            std::size_t const replaceEnd,
                                            std::vector<CommandCompletionItem> items)
    {
      if (items.empty())
      {
        return {};
      }

      return {
        .optResult =
          CommandCompletionResult{
            .replaceBegin = replaceBegin,
            .replaceEnd = replaceEnd,
            .items = std::move(items),
          },
      };
    }

    std::optional<CommandCompletionResult> toCommandCompletion(std::optional<rt::CompletionResult> optResult)
    {
      if (!optResult)
      {
        return std::nullopt;
      }

      auto result =
        CommandCompletionResult{.replaceBegin = optResult->replaceBegin, .replaceEnd = optResult->replaceEnd};
      result.items.reserve(optResult->items.size());

      for (auto& item : optResult->items)
      {
        result.items.push_back(CommandCompletionItem{.completion = std::move(item)});
      }

      return result;
    }
  } // namespace

  CommandCompletionResponse queryFilterDraft(std::string_view text,
                                             std::size_t cursor,
                                             FilterQuery const& filterCompleter,
                                             std::size_t limit,
                                             bool deferQuick)
  {
    auto const source = !uimodel::isExplicitTrackFilterExpression(text) ? CommandCompletionSource::Quick
                                                                        : CommandCompletionSource::Expression;

    if (!filterCompleter || cursor > text.size() || limit == 0)
    {
      return {.source = source};
    }

    if (deferQuick && source == CommandCompletionSource::Quick)
    {
      return {.status = rt::CompletionStatus::pending(), .source = source};
    }

    auto response = filterCompleter(text, cursor, limit);
    return {
      .optResult = toCommandCompletion(std::move(response.optResult)),
      .status = response.status,
      .source = source,
    };
  }

  CommandCompletionResponse completeCommandDraft(i18n::MessageCatalog const& textCatalog,
                                                 std::string_view const draft,
                                                 std::size_t const cursor,
                                                 CommandCompletionContext const& context,
                                                 std::size_t const limit)
  {
    if (cursor > draft.size() || limit == 0)
    {
      return {};
    }

    for (auto const& spec : commandPrefixSpecs())
    {
      if (cursor >= spec.prefix.size() && rt::startsWithCompletionPrefixInsensitive(draft, spec.prefix))
      {
        auto const replaceBegin = spec.prefix.size();
        auto const argumentPrefix = draft.substr(replaceBegin);

        if (spec.action == CommandAction::QuickFilter)
        {
          auto response =
            queryFilterDraft(argumentPrefix, cursor - replaceBegin, context.filterCompleter, limit, context.deferQuick);

          if (response.optResult)
          {
            response.optResult->replaceBegin += replaceBegin;
            response.optResult->replaceEnd += replaceBegin;
          }

          return response;
        }

        auto const prefix = argumentPrefix.substr(0, cursor - replaceBegin);
        auto items = std::vector<CommandCompletionItem>{};
        items.reserve(limit);

        if (spec.action == CommandAction::SetPresentation)
        {
          appendPresentationItems(items, textCatalog, context, prefix, limit);
        }
        else if (spec.action == CommandAction::SortColumn)
        {
          appendSortColumnItems(items, textCatalog, context.sortableColumns, prefix, limit);
        }

        return buildResponse(replaceBegin, draft.size(), std::move(items));
      }
    }

    auto items = std::vector<CommandCompletionItem>{};
    items.reserve(limit);
    appendCommandItems(items, textCatalog, draft, limit);
    return buildResponse(0, draft.size(), std::move(items));
  }
} // namespace ao::tui
