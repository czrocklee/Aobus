// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/PlayStatsLayout.h>

#include <optional>

namespace ao::library
{
  class WriteTransaction;

  /**
   * Transaction-scoped logical mutation port for play statistics.
   * Every operation belongs inside the owning WriteTransaction::apply() root.
   * The writer borrows that transaction and must not outlive it.
   *
   * Deleting a Track through TrackWriter deletes its statistics, so no
   * operation here removes a row.
   */
  class PlayStatsWriter final
  {
  public:
    ~PlayStatsWriter() = default;

    PlayStatsWriter(PlayStatsWriter const&) = delete;
    PlayStatsWriter& operator=(PlayStatsWriter const&) = delete;
    PlayStatsWriter(PlayStatsWriter&&) noexcept = default;
    PlayStatsWriter& operator=(PlayStatsWriter&&) noexcept = default;

    /** The Track's statistics as this transaction sees them, or nullopt if it was never played. */
    std::optional<PlayStats> get(TrackId id) const;

    /**
     * Stores @p stats exactly for an existing Track, including one created
     * earlier in this transaction. Returns InvalidInput for values that break
     * the stored-row rules and NotFound for a missing Track.
     */
    Result<> set(TrackId id, PlayStats const& stats);

  private:
    explicit PlayStatsWriter(WriteTransaction& transaction);
    void requireActiveOperation() const;

    WriteTransaction* _transaction;

    friend class WriteTransaction;
  };
} // namespace ao::library
