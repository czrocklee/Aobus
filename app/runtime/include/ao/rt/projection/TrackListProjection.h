// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/async/ChunkRunner.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/source/TrackSourceLease.h>

#include <boost/container/small_vector.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  namespace detail
  {
    class RuntimeOperationProbe;
  }

  class TextOrderingPolicy;

  struct TrackRowRange final
  {
    std::size_t start = 0;
    std::size_t count = 0;
  };

  enum class MissingTrackValueKind : std::uint8_t
  {
    Artist,
    Album,
    Year,
    Genre,
    Composer,
    Conductor,
    Ensemble,
    Work,
  };

  constexpr auto kMissingTrackValueKindCount = static_cast<std::size_t>(MissingTrackValueKind::Work) + 1;

  // The artist slot of an Album group without an album artist when no track
  // artist is named by more than half of the tracks that name one; tracks
  // without an artist do not count. When no track names an artist, the slot
  // holds MissingTrackValueKind::Artist instead.
  struct VariousArtists final
  {
    bool operator==(VariousArtists const&) const = default;
  };

  using TrackGroupHeadingValue =
    std::variant<std::monostate, std::string, std::uint16_t, MissingTrackValueKind, VariousArtists>;

  struct TrackGroupHeading final
  {
    TrackGroupHeadingValue primary{};
    TrackGroupHeadingValue secondary{};
    TrackGroupHeadingValue tertiary{};

    bool operator==(TrackGroupHeading const&) const = default;
  };

  struct TrackGroupSectionSnapshot final
  {
    TrackRowRange rows{};
    TrackGroupHeading heading{};
    ResourceId imageId{kInvalidResourceId};
  };

  struct ProjectionReset final
  {
    // A section change still replaces all row coordinates. When its source edit
    // is known, only inserted or updated IDs can need fresh row data. No value
    // means the reset cannot narrow that set; an empty vector means no such IDs.
    std::optional<std::vector<TrackId>> optAffectedTrackIds{};
  };

  struct ProjectionInsertRange final
  {
    TrackRowRange range{};
  };

  struct ProjectionRemoveRange final
  {
    TrackRowRange range{};
  };

  struct ProjectionUpdateRange final
  {
    TrackRowRange range{};
  };

  struct ProjectionSourceInvalidated final
  {};

  using TrackListProjectionDelta = std::variant<ProjectionReset,
                                                ProjectionInsertRange,
                                                ProjectionRemoveRange,
                                                ProjectionUpdateRange,
                                                ProjectionSourceInvalidated>;

  struct TrackListProjectionDeltaBatch final
  {
    // Nearly every publish carries exactly one delta, so a small_vector with inline
    // capacity for one element keeps the common case allocation-free. Larger batches
    // (rare) spill to the heap transparently.
    boost::container::small_vector<TrackListProjectionDelta, 1> deltas{};
  };

  /**
   * Validates sequential projection coordinates against an initial row count.
   *
   * Reset and source invalidation are valid only as singleton batches. Regular
   * ranges are sequential: removes have descending starts, followed by inserts
   * and then updates, each in ascending non-overlapping ranges. Insert and
   * update coordinates also refer to the final state; remove coordinates do not.
   */
  bool isValidTrackListProjectionDeltaBatch(TrackListProjectionDeltaBatch const& batch, std::size_t initialSize);

  class TrackListProjection final
  {
  public:
    TrackListProjection(ViewId viewId,
                        TrackSourceLease sourceLease,
                        library::MusicLibrary const& library,
                        TextOrderingPolicy const* textOrderingPolicy = nullptr);
    /**
     * Constructs with the full presentation already applied, so the initial
     * order index is built once instead of once per empty sort plus a
     * setPresentation rebuild. The spec is normalized like setPresentation.
     *
     * Real views pass their ViewId. Detached (transient) projections pass
     * kInvalidViewId; that convention is owned by the creating call site
     * (ViewService::createTransientTrackListProjection).
     *
     * @p rebuildChunks, when parallel (`isParallel()`), lets full order-index
     * rebuilds split the per-track load/sort-key phase and the final sort
     * across its worker pool. A default runner keeps rebuilds serial on the
     * calling thread.
     */
    TrackListProjection(ViewId viewId,
                        TrackSourceLease sourceLease,
                        library::MusicLibrary const& library,
                        TrackPresentationSpec const& presentation,
                        TextOrderingPolicy const* textOrderingPolicy = nullptr,
                        async::ChunkRunner rebuildChunks = {});
    ~TrackListProjection();

    TrackListProjection(TrackListProjection const&) = delete;
    TrackListProjection& operator=(TrackListProjection const&) = delete;
    TrackListProjection(TrackListProjection&&) = delete;
    TrackListProjection& operator=(TrackListProjection&&) = delete;

    ViewId viewId() const noexcept;

    TrackPresentationSpec presentation() const;
    std::size_t groupCount() const noexcept;
    TrackGroupSectionSnapshot groupAt(std::size_t groupIndex) const;
    std::optional<std::size_t> groupIndexAt(std::size_t rowIndex) const;
    std::optional<TrackRowRange> groupRangeAt(std::size_t rowIndex) const noexcept;

    std::size_t size() const noexcept;
    TrackId trackIdAt(std::size_t index) const;
    std::optional<std::size_t> indexOf(TrackId trackId) const noexcept;

    void setPresentation(TrackPresentationSpec const& presentation);

    /// Defer changes to this projection while a regular batch or reset is being broadcast.
    /// A live projection sends its initial reset only to the newly connected observer.
    async::Subscription subscribe(compat::MoveOnlyFunction<void(TrackListProjectionDeltaBatch const&)> handler) const;

    /// Rebuilds this projection with the retained ordering policy on its executor.
    void setTextOrderingPolicy(std::shared_ptr<TextOrderingPolicy const> policyPtr);

  private:
    struct Impl;
    std::unique_ptr<Impl> _implPtr;

    friend class detail::RuntimeOperationProbe;
  };
} // namespace ao::rt
