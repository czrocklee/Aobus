// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/library/PlayStatsWriter.h>

#include "WriteTransactionAccess.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/PlayStatsLayout.h>
#include <ao/library/PlayStatsStore.h>
#include <ao/library/TrackStore.h>
#include <ao/library/WriteTransaction.h>

#include <format>
#include <optional>

namespace ao::library
{
  PlayStatsWriter::PlayStatsWriter(WriteTransaction& transaction)
    : _transaction{&transaction}
  {
  }

  std::optional<PlayStats> PlayStatsWriter::get(TrackId const id) const
  {
    requireActiveOperation();
    return detail::WriteTransactionAccess::playStatsStoreWriter(*_transaction).get(id);
  }

  Result<> PlayStatsWriter::set(TrackId const id, PlayStats const& stats)
  {
    requireActiveOperation();

    if (!isStorablePlayStats(stats))
    {
      return makeError(Error::Code::InvalidInput,
                       std::format("Play statistics for Track {} need a play count of at least 1 and a last-played "
                                   "time after the Unix epoch",
                                   id.raw()));
    }

    auto const& trackWriter = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);

    if (!trackWriter.get(id, TrackStore::Reader::LoadMode::Hot))
    {
      return makeError(Error::Code::NotFound, std::format("Track {} does not exist", id.raw()));
    }

    return detail::WriteTransactionAccess::playStatsStoreWriter(*_transaction).put(id, stats);
  }

  void PlayStatsWriter::requireActiveOperation() const
  {
    _transaction->requireOperationActive();
  }
} // namespace ao::library
