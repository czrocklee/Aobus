// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/library/PlayStatsStore.h>

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/PlayStatsLayout.h>
#include <ao/library/ReadTransaction.h>
#include <ao/library/WriteTransaction.h>
#include <ao/utility/ByteView.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace ao::library
{
  PlayStatsStore::Reader PlayStatsStore::reader(ReadTransaction const& transaction) const
  {
    return Reader{_database.reader(transaction.native(*_identity))};
  }

  PlayStatsStore::Writer PlayStatsStore::writer(WriteTransaction& transaction) const
  {
    return Writer{_database.writer(transaction.native(*_identity))};
  }

  namespace
  {
    /// The open gate admits only rows that parse, so a row that does not parse
    /// after that point is a storage fault rather than a caller error.
    std::optional<PlayStats> validatedStats(std::optional<std::span<std::byte const>> const optRow,
                                            std::uint32_t const rawId)
    {
      if (!optRow)
      {
        return std::nullopt;
      }

      auto const optStats = parsePlayStatsRecord(*optRow);
      AO_INVARIANT(optStats, "Play statistics for Track {} are invalid after library validation", rawId);
      return optStats;
    }
  } // namespace

  std::optional<PlayStats> PlayStatsStore::Reader::get(TrackId const id) const
  {
    return validatedStats(_reader.get(id.raw()), id.raw());
  }

  std::size_t PlayStatsStore::Reader::entryCount() const
  {
    return _reader.entryCount();
  }

  std::optional<PlayStats> PlayStatsStore::Writer::get(TrackId const id) const
  {
    return validatedStats(_writer.get(id.raw()), id.raw());
  }

  Result<> PlayStatsStore::Writer::put(TrackId const id, PlayStats const& stats)
  {
    AO_EXPECTS(isStorablePlayStats(stats), "Play statistics for Track {} break the stored-row rules", id.raw());
    auto const record = makePlayStatsRecord(stats);
    return _writer.update(id.raw(), utility::bytes::view(record));
  }
} // namespace ao::library
