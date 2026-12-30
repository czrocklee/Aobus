// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/CommandCompletion.h"

#include "tui/command/Command.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/shell/ShellText.h"
#include <ao/Contract.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/rt/completion/CompletionText.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/utility/String.h>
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
    CommandCompletionItem argumentItem(std::string_view const displayText,
                                       std::string_view const insertText,
                                       std::string_view const detail)
    {
      return CommandCompletionItem{
        .completion =
          {
            .displayText = std::string{displayText},
            .insertText = std::string{insertText},
            .detail = rt::CompletionDetail::makeResolvedText(std::string{detail}),
          },
      };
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

        auto usage = spec.action == CommandAction::QuickFilter ? std::string{kQuickFilterUsage}
                                                               : ":" + std::string{utility::trim(spelling)};
        candidates.push_back(Candidate{
          .action = spec.action,
          .item =
            {
              .completion =
                {
                  .displayText = name,
                  .insertText = std::string{spelling},
                  .detail = rt::CompletionDetail::makeResolvedText(std::move(usage)),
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

        items.push_back(std::move(candidate.item));
      }
    }

    std::string_view skipLeadingWhitespace(std::string_view text) noexcept
    {
      while (!text.empty() && utility::isAsciiWhitespace(text.front()))
      {
        text.remove_prefix(1);
      }

      return text;
    }

    void appendPresentationItems(std::vector<CommandCompletionItem>& items,
                                 i18n::MessageCatalog const& textCatalog,
                                 std::span<rt::CustomTrackPresentationPreset const> const customPresets,
                                 std::string_view const argument,
                                 std::size_t const limit)
    {
      auto const prefix = skipLeadingWhitespace(argument);
      auto const typedKey = utility::trim(prefix);
      auto const labelPrefix = commandSearchKey(prefix);
      std::size_t exactMatches = 0;

      auto const offer = [&](std::string_view key, std::string_view label, std::string_view labelKey)
      {
        auto position = items.size();

        if (key == typedKey)
        {
          if (!items.empty() && items.front().completion.insertText == key)
          {
            return;
          }

          position = 0;
          ++exactMatches;
        }
        else if (!prefix.empty() && labelKey == labelPrefix)
        {
          position = exactMatches++;
        }
        else if (!labelKey.starts_with(labelPrefix) && !rt::startsWithCompletionPrefixInsensitive(key, prefix))
        {
          return;
        }

        if (position >= limit)
        {
          return;
        }

        if (items.size() == limit)
        {
          items.pop_back();
        }

        items.insert(items.begin() + static_cast<std::ptrdiff_t>(position), argumentItem(key, key, label));
      };

      for (auto const& preset : rt::builtinTrackPresentationPresets())
      {
        if (prefix.empty() && items.size() == limit)
        {
          return;
        }

        auto const id = preset.presetId();
        auto const label = uimodel::builtinTrackPresentation(textCatalog, id).label;
        offer(rt::builtinPresetKey(id), label, commandSearchKey(skipLeadingWhitespace(label)));
      }

      auto const autoLabel = i18n::requiredText(textCatalog, i18n::SharedMessageId::TrackPresentationAuto);
      offer("auto", autoLabel, commandSearchKey(skipLeadingWhitespace(autoLabel)));

      for (auto const& preset : customPresets)
      {
        if (prefix.empty() && items.size() == limit)
        {
          return;
        }

        auto const key = rt::trackPresetKey(preset.presetId());

        if (auto const labelKeyRes = utility::makeUtf8CaselessKey(skipLeadingWhitespace(preset.label)); labelKeyRes)
        {
          offer(key, preset.label, *labelKeyRes);
        }
        else
        {
          offer(key, {}, {});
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
        if (items.size() >= limit)
        {
          return;
        }

        auto const id = rt::trackFieldId(column);
        auto const label = uimodel::trackFieldLabel(textCatalog, column);

        if (rt::startsWithCompletionPrefixInsensitive(id, prefix) || commandSearchKey(label).starts_with(key))
        {
          items.push_back(argumentItem(label, id, id));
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

      for (std::size_t index = 0; index < items.size(); ++index)
      {
        items[index].completion.rank = static_cast<std::uint32_t>(index);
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
                                             bool deferQuick,
                                             uimodel::TrackFilterSyntax const syntax)
  {
    auto const source = uimodel::classifyTrackFilter(text, syntax) == uimodel::TrackFilterMode::Expression
                          ? CommandCompletionSource::Expression
                          : CommandCompletionSource::Quick;

    if (!filterCompleter || cursor > text.size() || limit == 0)
    {
      return {.source = source};
    }

    if (deferQuick && source == CommandCompletionSource::Quick)
    {
      return {.status = rt::CompletionStatus::pending(), .source = source};
    }

    auto response = filterCompleter(text, cursor, limit, syntax);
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

    auto const beforeCaret = draft.substr(0, cursor);
    auto const* spec = findCommandPrefix(beforeCaret);
    auto const replaceBegin = spec == nullptr ? 0 : spec->prefix.size();

    if (spec != nullptr && spec->action == CommandAction::QuickFilter)
    {
      auto response = queryFilterDraft(
        draft.substr(replaceBegin), cursor - replaceBegin, context.filterCompleter, limit, context.deferQuick);

      if (response.optResult)
      {
        response.optResult->replaceBegin += replaceBegin;
        response.optResult->replaceEnd += replaceBegin;
      }

      return response;
    }

    auto items = std::vector<CommandCompletionItem>{};
    items.reserve(limit);

    if (spec == nullptr)
    {
      appendCommandItems(items, textCatalog, draft, limit);
    }
    else if (spec->action == CommandAction::SetPresentation)
    {
      appendPresentationItems(items, textCatalog, context.customPresentations, beforeCaret.substr(replaceBegin), limit);

      if (items.empty())
      {
        return {};
      }

      // A leading combining mark can join the separator. Replace that whole grapheme, not just the mark.
      if (auto const boundaryRes = utility::isUtf8GraphemeBoundary(draft, replaceBegin); boundaryRes && !*boundaryRes)
      {
        for (auto& item : items)
        {
          item.completion.insertText.insert(0, 1, ' ');
        }

        return buildResponse(replaceBegin - 1, draft.size(), std::move(items));
      }
    }
    else if (spec->action == CommandAction::SortColumn)
    {
      appendSortColumnItems(items, textCatalog, context.sortableColumns, beforeCaret.substr(replaceBegin), limit);
    }

    return buildResponse(replaceBegin, draft.size(), std::move(items));
  }
} // namespace ao::tui
