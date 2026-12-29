// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/TrackSelection.h"

#include "cli/CliRuntime.h"
#include "cli/CommandError.h"
#include "cli/QueryHelp.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/query/ExecutionPlan.h>
#include <ao/query/Field.h>
#include <ao/query/Parser.h>
#include <ao/query/PlanEvaluator.h>
#include <ao/query/QueryCompilation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibrarySnapshot.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::cli
{
  std::vector<TrackId> allTrackIds(library::MusicLibrary const& library)
  {
    auto const transaction = library.readTransaction();
    auto const reader = library.tracks().reader(transaction);
    auto ids = std::vector<TrackId>{};

    for (auto const& [id, view] : reader.hot())
    {
      std::ignore = view;
      ids.push_back(id);
    }

    return ids;
  }

  namespace
  {
    std::vector<TrackId> queryMatchingTrackIds(CliRuntime& cli, std::string_view filter)
    {
      auto const exprRes = query::parse(filter);

      if (!exprRes)
      {
        auto const& error = exprRes.error();
        throwCommandError(error, "filter error: {}{}", error.message, queryFilterUsageHint());
      }

      auto const planRes = query::compileQuery(*exprRes);

      if (!planRes)
      {
        auto const& error = planRes.error();
        throwCommandError(error, "filter error: {}{}", error.message, queryFilterUsageHint());
      }

      auto const& library = cli.musicLibrary();
      auto const transaction = library.readTransaction();
      auto const reader = library.tracks().reader(transaction);
      auto ids = std::vector<TrackId>{};
      auto const evaluator = query::PlanEvaluator{};
      auto const dictionaryContext = library::DictionaryReadContext{library.dictionary()};
      auto const binding = query::PlanBinding{*planRes, dictionaryContext};
      auto const profile = query::accessProfile(*planRes);

      for (auto const& [id, view] : reader)
      {
        if (!query::hasRequiredTrackData(profile, view))
        {
          throwCommandError(Error::Code::CorruptData, "track {} contains invalid data required by the filter", id);
        }

        if (evaluator.matches(binding, view))
        {
          ids.push_back(id);
        }
      }

      return ids;
    }

    std::vector<TrackId> requireTrackIds(rt::LibrarySnapshot const& snapshot, std::vector<std::uint32_t> const& rawIds)
    {
      auto ids = std::vector<TrackId>{};
      ids.reserve(rawIds.size());

      for (auto const rawId : rawIds)
      {
        auto const id = TrackId{rawId};

        if (!snapshot.containsTrack(id))
        {
          throwCommandError(Error::Code::NotFound, "track not found: {}", id);
        }

        if (!std::ranges::contains(ids, id))
        {
          ids.push_back(id);
        }
      }

      return ids;
    }
  } // namespace

  std::vector<TrackId> resolveRequiredTrackIds(CliRuntime& cli,
                                               std::string_view command,
                                               std::vector<std::uint32_t> const& rawIds,
                                               std::optional<std::string> const& optFilter)
  {
    if (!rawIds.empty() && optFilter)
    {
      throwCommandError(Error::Code::InvalidInput, "{} accepts either explicit ids or --filter, not both", command);
    }

    if (!rawIds.empty())
    {
      return requireTrackIds(cli.library().snapshot(), rawIds);
    }

    if (!optFilter)
    {
      throwCommandError(Error::Code::InvalidInput, "{} requires track ids or --filter", command);
    }

    if (optFilter->empty())
    {
      throwCommandError(Error::Code::InvalidInput, "{} requires a non-empty --filter expression", command);
    }

    return queryMatchingTrackIds(cli, *optFilter);
  }
} // namespace ao::cli
