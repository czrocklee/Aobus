// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "TerminalTrackColumnLayout.h"
#include "TrackSection.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>

#include <ftxui/screen/box.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ftxui
{
  class Node;
  using Element = std::shared_ptr<Node>;
} // namespace ftxui

namespace ao::tui
{
  struct TrackColumnResizeHandle final
  {
    rt::TrackField field = rt::TrackField::Title;
    bool nextSortAscending = true;
    // The full header cell, used for sorting as well as to locate its resize edge.
    ftxui::Box box{};
    std::int32_t columns = 0;
    std::int32_t availableColumns = 0;
  };

  struct TrackSectionRowHitRegion final
  {
    std::int32_t sectionIndex = -1;
    ftxui::Box box{};
  };

  struct TrackRowHitRegion final
  {
    TrackId id = kInvalidTrackId;
    std::int32_t rowIndex = -1;
    ftxui::Box box{};
  };

  struct TrackTableViewOptions;

  /// The track rows a track table renders, in display order. A frame reads
  /// only its window: trackTableView() first names the window's contiguous
  /// track-index range through prepareRows(), so an implementation can load it
  /// in one batch, and then reads each row of that range through rowAt().
  /// trackTableView() itself never reads the library.
  class TrackTableRows
  {
  public:
    TrackTableRows(TrackTableRows const&) = delete;
    TrackTableRows(TrackTableRows&&) = delete;
    TrackTableRows& operator=(TrackTableRows const&) = delete;
    TrackTableRows& operator=(TrackTableRows&&) = delete;
    virtual ~TrackTableRows() = default;

    virtual std::size_t size() const noexcept = 0;
    /// Called once per frame whose window contains track rows, before rowAt(),
    /// with the window's rows [begin, end); begin < end <= size().
    virtual void prepareRows(std::size_t begin, std::size_t end) const = 0;
    /// The row at @p index < size(). The reference stays valid for the rest of
    /// the frame that prepared it.
    virtual rt::TrackRow const& rowAt(std::size_t index) const = 0;

  protected:
    TrackTableRows() = default;
  };

  /// Caches each rendered track row's element subtree keyed by track id, so
  /// scrolling reuses the previous frames' formatting, width-fitting, and
  /// FTXUI node allocation for rows that merely re-enter the window instead of
  /// rebuilding them every frame.
  ///
  /// Only the row body (column cells and separators) is cached; the playing
  /// marker, selection/mark styles, and the hit-region reflector depend on
  /// per-frame state and are wrapped around the cached body on every frame.
  ///
  /// `trackTableView()` clears the cache automatically whenever the row
  /// revision, column layout, or catalog locale changes.
  ///
  /// The revision is the controller's row-content revision: it encodes the
  /// view's row data and its per-view URI-path resolution mode, so a cache
  /// must not be shared across views that resolve URI paths differently.
  class TrackTableRowTextCache final
  {
  public:
    // Bound for long scrolls through large lists. Each cached row is a full
    // FTXUI subtree, measured at about 10 KB live heap per default-layout row,
    // so the default caps the cache near 10 MB while still holding many
    // viewports of rows.
    static constexpr std::size_t kDefaultMaxCachedRows = 1U << 10;

    explicit TrackTableRowTextCache(std::size_t const maxCachedRows = kDefaultMaxCachedRows) noexcept
      : _maxCachedRows{maxCachedRows}
    {
    }

    std::size_t cachedRowCount() const noexcept { return _rowElementsByTrackId.size(); }
    std::size_t maxCachedRows() const noexcept { return _maxCachedRows; }

    // Full invalidation: drops both cached row bodies and memoized columns.
    void clear() noexcept;

  private:
    struct Column final
    {
      rt::TrackField field = rt::TrackField::Title;
      std::string label{};
      std::int32_t width = kMinimumTrackColumnWidthColumns;
      bool rightAligned = false;
    };

    struct RenderHelpers;

    void syncInputs(std::uint64_t nextRowsRevision,
                    TerminalTrackColumnLayout const& nextLayout,
                    std::string_view nextLocale);
    // Size-bound eviction only: the current frame may still hold a span into
    // _columns, so _columns must survive until the next frame re-resolves them.
    void evictRows() noexcept;

    friend ftxui::Element trackTableView(i18n::MessageCatalog const& textCatalog,
                                         TrackTableRows const& tracks,
                                         std::span<TrackSection const> sections,
                                         std::int32_t selected,
                                         TrackId playingTrackId,
                                         rt::TrackPresentationSpec const& presentation,
                                         TrackTableViewOptions options);

    std::unordered_map<TrackId, ftxui::Element> _rowElementsByTrackId{};
    std::vector<Column> _columns{};
    bool _initialized = false;
    std::uint64_t _rowsRevision = 0;
    TerminalTrackColumnLayout _columnLayout{};
    std::string _locale{};
    std::size_t _maxCachedRows = kDefaultMaxCachedRows;
  };

  /// Couples a row cache with the row-content revision that invalidates it.
  class TrackTableRowCacheBinding final
  {
  public:
    constexpr TrackTableRowCacheBinding(TrackTableRowTextCache& cacheRef, std::uint64_t const rowsRevision) noexcept
      : _cache{&cacheRef}, _rowsRevision{rowsRevision}
    {
    }

    TrackTableRowTextCache& cache() const noexcept { return *_cache; }
    std::uint64_t rowsRevision() const noexcept { return _rowsRevision; }

  private:
    TrackTableRowTextCache* _cache;
    std::uint64_t _rowsRevision;
  };

  struct TrackTableViewOptions final
  {
    TerminalTrackColumnLayout const* columnLayout = nullptr;
    std::vector<TrackColumnResizeHandle>* resizeHandles = nullptr;
    std::vector<TrackSectionRowHitRegion>* sectionRowHitRegions = nullptr;
    ftxui::Box* tableBox = nullptr;
    std::vector<TrackRowHitRegion>* trackRowHitRegions = nullptr;
    std::int32_t availableColumns = 0;
    // Upper bound on the visible viewport height. 0 disables windowing and builds
    // every row for full-build comparisons.
    std::int32_t viewportRows = 0;
    std::unordered_set<TrackId> const* markedTrackIds = nullptr;
    std::optional<TrackTableRowCacheBinding> optRowTextCache{};
    std::string emptyText{};
    bool focused = true;
  };

  // Overscan rows padded onto each side of the virtualized track-table window so
  // off-by-one at the viewport edges never reveals an unbuilt row.
  inline constexpr std::int32_t kTrackTableOverscanRows = 8;

  struct TrackTableWindow final
  {
    std::int32_t startVisualRow = 0;   // inclusive
    std::int32_t endVisualRow = 0;     // exclusive
    std::int32_t topSpacerRows = 0;    // == startVisualRow
    std::int32_t bottomSpacerRows = 0; // == totalVisualRows - endVisualRow
  };

  // Selects the window of visual rows to build around the selected row.
  // viewportRows <= 0 selects the whole range (no windowing).
  TrackTableWindow computeTrackTableWindow(std::int32_t selectedVisualRow,
                                           std::int32_t totalVisualRows,
                                           std::int32_t viewportRows,
                                           std::int32_t overscanRows) noexcept;

  struct TrackTableRowRef final
  {
    bool isSectionHeader = false;
    std::size_t sectionIndex = 0; // valid when isSectionHeader
    std::size_t trackIndex = 0;   // valid otherwise
  };

  // Enumerates the section-header / track rows occupying visual rows
  // [startVisualRow, endVisualRow), reproducing trackTableView's header
  // interleaving exactly but only for the requested range.
  std::vector<TrackTableRowRef> enumerateTrackTableRows(std::span<TrackSection const> sections,
                                                        std::size_t trackCount,
                                                        std::int32_t startVisualRow,
                                                        std::int32_t endVisualRow);

  std::int32_t trackVisualRow(std::int32_t trackIndex, std::span<TrackSection const> sections) noexcept;
  std::int32_t trackIndexForVisualRow(std::int32_t visualRow,
                                      std::size_t trackCount,
                                      std::span<TrackSection const> sections) noexcept;

  ftxui::Element trackTableView(i18n::MessageCatalog const& textCatalog,
                                std::span<rt::TrackRow const> tracks,
                                std::int32_t selected,
                                TrackId playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions options = {});
  ftxui::Element trackTableView(i18n::MessageCatalog const& textCatalog,
                                std::span<rt::TrackRow const> tracks,
                                std::span<TrackSection const> sections,
                                std::int32_t selected,
                                TrackId playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions options = {});
  ftxui::Element trackTableView(i18n::MessageCatalog const& textCatalog,
                                TrackTableRows const& tracks,
                                std::int32_t selected,
                                TrackId playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions options = {});
  ftxui::Element trackTableView(i18n::MessageCatalog const& textCatalog,
                                TrackTableRows const& tracks,
                                std::span<TrackSection const> sections,
                                std::int32_t selected,
                                TrackId playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions options = {});
} // namespace ao::tui
