// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/rt/TrackEditScript.h>

#include <ao/CoreIds.h>
#include <ao/Error.h>

#include <boost/unordered/unordered_flat_map.hpp>
#include <boost/unordered/unordered_flat_set.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <functional>
#include <limits>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt::delta
{
  namespace
  {
    constexpr RangeEditKind rangeEditKindOf(RemoveRange const& /*range*/) noexcept
    {
      return RangeEditKind::Remove;
    }
    constexpr RangeEditKind rangeEditKindOf(InsertRange const& /*range*/) noexcept
    {
      return RangeEditKind::Insert;
    }
    constexpr RangeEditKind rangeEditKindOf(UpdateRange const& /*range*/) noexcept
    {
      return RangeEditKind::Update;
    }

    bool tryAdd(std::size_t& value, std::size_t amount) noexcept
    {
      if (amount > std::numeric_limits<std::size_t>::max() - value)
      {
        return false;
      }

      value += amount;
      return true;
    }

    template<typename Range>
    void appendCoalesced(std::vector<RegularTrackEdit>& edits,
                         std::size_t const start,
                         std::span<TrackId const> trackIds)
    {
      if (trackIds.empty())
      {
        return;
      }

      if (auto* const previous = edits.empty() ? nullptr : std::get_if<Range>(&edits.back());
          previous != nullptr && previous->start + previous->trackIds.size() == start)
      {
        previous->trackIds.append_range(trackIds);
        return;
      }

      edits.emplace_back(Range{.start = start, .trackIds = {trackIds.begin(), trackIds.end()}});
    }

    using TrackIdSet = boost::unordered_flat_set<TrackId, std::hash<TrackId>>;

    TrackIdSet retainedTrackIds(std::span<TrackId const> from,
                                std::span<TrackId const> to,
                                std::span<TrackId const> preferredMovedIds)
    {
      auto const preferredMoved = TrackIdSet{preferredMovedIds.begin(), preferredMovedIds.end()};
      auto toIndex = boost::unordered_flat_map<TrackId, std::size_t, std::hash<TrackId>>{};
      // Preferred moves may be absent from a filtered destination; grow for any extra candidates.
      toIndex.reserve(to.size() - std::min(to.size(), preferredMoved.size()));

      for (std::size_t index = 0; index < to.size(); ++index)
      {
        if (!preferredMoved.contains(to[index]))
        {
          toIndex.emplace(to[index], index);
        }
      }

      struct Candidate final
      {
        TrackId trackId{};
        std::size_t toIndex = 0;
      };
      auto candidates = std::vector<Candidate>{};
      candidates.reserve(std::min(from.size(), toIndex.size()));

      for (auto const trackId : from)
      {
        if (auto const it = toIndex.find(trackId); it != toIndex.end())
        {
          candidates.push_back(Candidate{.trackId = trackId, .toIndex = it->second});
        }
      }

      auto tails = std::vector<std::size_t>{};
      auto predecessors = std::vector<std::size_t>(candidates.size(), candidates.size());
      tails.reserve(candidates.size());

      for (std::size_t index = 0; index < candidates.size(); ++index)
      {
        auto const position =
          static_cast<std::size_t>(std::ranges::lower_bound(tails,
                                                            candidates[index].toIndex,
                                                            {},
                                                            [&candidates](std::size_t candidateIndex)
                                                            { return candidates[candidateIndex].toIndex; }) -
                                   tails.begin());

        if (position != 0)
        {
          predecessors[index] = tails[position - 1];
        }

        if (position == tails.size())
        {
          tails.push_back(index);
        }
        else
        {
          tails[position] = index;
        }
      }

      // The diff needs membership in the longest common subsequence, not a copy of its order.
      auto retained = TrackIdSet{};
      retained.reserve(tails.size());

      if (!tails.empty())
      {
        for (auto index = tails.back(); index != candidates.size(); index = predecessors[index])
        {
          retained.insert(candidates[index].trackId);
        }
      }

      return retained;
    }
  } // namespace

  bool RangeEditValidator::tryAccept(RangeEditKind const kind,
                                     std::size_t const start,
                                     std::size_t const count) noexcept
  {
    if (count == 0)
    {
      return false;
    }

    if (kind < _stage)
    {
      return false;
    }

    switch (kind)
    {
      case RangeEditKind::Remove:
      {
        if (start >= _previousRemoveStart || count > _previousRemoveStart - start)
        {
          return false;
        }

        _previousRemoveStart = start;
        _size -= count;
        return true;
      }

      case RangeEditKind::Insert:
      {
        if (start < _previousInsertEnd || start > _size || !tryAdd(_size, count))
        {
          return false;
        }

        _stage = RangeEditKind::Insert;
        _previousInsertEnd = start + count;
        return true;
      }

      case RangeEditKind::Update:
      {
        if (start < _previousUpdateEnd || start > _size || count > _size - start)
        {
          return false;
        }

        _stage = RangeEditKind::Update;
        _previousUpdateEnd = start + count;
        return true;
      }
    }

    return false;
  }

  bool isValid(RegularTrackEditScript const& script, std::size_t const initialSize) noexcept
  {
    auto validator = RangeEditValidator{initialSize};

    for (auto const& edit : script.edits)
    {
      auto const accepted =
        std::visit([&validator](auto const& range)
                   { return validator.tryAccept(rangeEditKindOf(range), range.start, range.trackIds.size()); },
                   edit);

      if (!accepted)
      {
        return false;
      }
    }

    return true;
  }

  Result<std::vector<TrackId>> apply(std::vector<TrackId> initial, RegularTrackEditScript const& script)
  {
    if (!isValid(script, initial.size()))
    {
      return std::unexpected{makeError(Error::Code::InvalidInput, "Invalid regular track edit script")};
    }

    auto removed = std::vector<bool>(initial.size());

    for (auto const& edit : script.edits)
    {
      auto const* removal = std::get_if<RemoveRange>(&edit);

      if (removal == nullptr)
      {
        break;
      }

      for (std::size_t offset = 0; offset < removal->trackIds.size(); ++offset)
      {
        auto const index = removal->start + offset;

        if (initial[index] != removal->trackIds[offset])
        {
          return std::unexpected{makeError(Error::Code::InvalidInput, "Track removal identity mismatch")};
        }

        removed[index] = true;
      }
    }

    std::size_t retainedSize = 0;

    for (std::size_t index = 0; index < initial.size(); ++index)
    {
      if (!removed[index])
      {
        initial[retainedSize++] = initial[index];
      }
    }

    initial.resize(retainedSize);
    auto finalSize = retainedSize;

    for (auto const& edit : script.edits)
    {
      if (auto const* insertion = std::get_if<InsertRange>(&edit); insertion != nullptr)
      {
        finalSize += insertion->trackIds.size();
      }
    }

    auto result = std::vector<TrackId>{};
    result.reserve(finalSize);
    std::size_t retainedIndex = 0;

    for (auto const& edit : script.edits)
    {
      auto const* insertion = std::get_if<InsertRange>(&edit);

      if (insertion == nullptr)
      {
        continue;
      }

      while (result.size() < insertion->start)
      {
        result.push_back(initial[retainedIndex++]);
      }

      result.append_range(insertion->trackIds);
    }

    result.append_range(std::span{initial}.subspan(retainedIndex));

    for (auto const& edit : script.edits)
    {
      auto const* update = std::get_if<UpdateRange>(&edit);

      if (update == nullptr)
      {
        continue;
      }

      if (!std::ranges::equal(update->trackIds, std::span{result}.subspan(update->start, update->trackIds.size())))
      {
        return std::unexpected{makeError(Error::Code::InvalidInput, "Track update identity mismatch")};
      }
    }

    return result;
  }

  RegularTrackEditScript diff(std::span<TrackId const> from,
                              std::span<TrackId const> to,
                              std::span<TrackId const> updatedIds,
                              std::span<TrackId const> preferredMovedIds)
  {
    auto const retained = retainedTrackIds(from, to, preferredMovedIds);
    auto coalescer = Coalescer{};

    auto removalStart = from.size();

    while (removalStart != 0)
    {
      --removalStart;

      if (retained.contains(from[removalStart]))
      {
        continue;
      }

      auto start = removalStart;

      while (start != 0 && !retained.contains(from[start - 1]))
      {
        --start;
      }

      coalescer.appendRemove(start, from.subspan(start, removalStart - start + 1));
      removalStart = start;
    }

    for (std::size_t index = 0; index < to.size();)
    {
      if (retained.contains(to[index]))
      {
        ++index;
        continue;
      }

      auto const start = index;

      while (index < to.size() && !retained.contains(to[index]))
      {
        ++index;
      }

      coalescer.appendInsert(start, to.subspan(start, index - start));
    }

    auto const updated = TrackIdSet{updatedIds.begin(), updatedIds.end()};

    for (std::size_t index = 0; index < to.size();)
    {
      if (!retained.contains(to[index]) || !updated.contains(to[index]))
      {
        ++index;
        continue;
      }

      auto const start = index;

      while (index < to.size() && retained.contains(to[index]) && updated.contains(to[index]))
      {
        ++index;
      }

      coalescer.appendUpdate(start, to.subspan(start, index - start));
    }

    return coalescer.take();
  }

  void Coalescer::appendRemove(std::size_t start, std::span<TrackId const> trackIds)
  {
    if (trackIds.empty())
    {
      return;
    }

    // Removals arrive right to left. Append in that order and restore each range's
    // forward payload once in take(), rather than repeatedly prepending to a vector.
    if (auto* const previous = _script.edits.empty() ? nullptr : std::get_if<RemoveRange>(&_script.edits.back());
        previous != nullptr && start <= previous->start && previous->start - start == trackIds.size())
    {
      previous->trackIds.append_range(trackIds | std::views::reverse);
      previous->start = start;
      return;
    }

    _script.edits.emplace_back(RemoveRange{.start = start, .trackIds = {trackIds.rbegin(), trackIds.rend()}});
  }

  void Coalescer::appendInsert(std::size_t start, std::span<TrackId const> trackIds)
  {
    appendCoalesced<InsertRange>(_script.edits, start, trackIds);
  }

  void Coalescer::appendUpdate(std::size_t start, std::span<TrackId const> trackIds)
  {
    appendCoalesced<UpdateRange>(_script.edits, start, trackIds);
  }

  RegularTrackEditScript Coalescer::take()
  {
    for (auto& edit : _script.edits)
    {
      if (auto* const removal = std::get_if<RemoveRange>(&edit); removal != nullptr)
      {
        std::ranges::reverse(removal->trackIds);
      }
    }

    return std::exchange(_script, {});
  }
} // namespace ao::rt::delta
