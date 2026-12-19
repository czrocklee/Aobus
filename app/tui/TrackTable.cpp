// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "TrackTable.h"

#include "SelectableList.h"
#include "ShellText.h"
#include "Style.h"
#include "TerminalTrackColumnLayout.h"
#include "TerminalTrackColumnProjection.h"
#include "TextCell.h"
#include "TrackSection.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/uimodel/field/TrackRowField.h>
#include <ao/uimodel/library/presentation/TrackColumnDefaults.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>

#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    ftxui::Decorator trackSelectionStyle(bool const focused)
    {
      return focused ? style::selected() : style::accent() | ftxui::bold;
    }

    ftxui::Element fixedCell(std::string value, std::int32_t const width, bool const rightAligned = false)
    {
      return ftxui::text(fitCellText(value, width, rightAligned ? CellAlignment::Right : CellAlignment::Left)) |
             ftxui::size(ftxui::WIDTH, ftxui::EQUAL, width);
    }

    ftxui::Element columnSeparator(std::size_t const index, std::string_view const interColumnSeparator)
    {
      return ftxui::text(index == 0 ? kTrackTableLeadingColumnSeparator : interColumnSeparator) | ftxui::dim;
    }

    ftxui::Element trailingColumnSeparator()
    {
      return ftxui::text(kTrackTableTrailingColumnSeparator) | ftxui::dim;
    }

    // Cell text plus whether the underlying value is missing. Every field
    // formatter renders a missing value as empty text, so only the dash
    // placeholder is dimmed; a value that legitimately reads "-" keeps its own
    // text and full emphasis.
    struct FieldDisplayText final
    {
      std::string text{};
      bool missing = false;
    };

    FieldDisplayText formatFieldDisplayText(i18n::MessageCatalog const& textCatalog,
                                            rt::TrackField const field,
                                            rt::TrackRow const& row)
    {
      auto value = field == rt::TrackField::Title
                     ? trackDisplayTitle(textCatalog, row)
                     : uimodel::formatTrackRowField(textCatalog, row, field, uimodel::TrackRowPathFormat::Native);

      if (value.empty())
      {
        return FieldDisplayText{.text = "-", .missing = true};
      }

      return FieldDisplayText{.text = std::move(value)};
    }

    ftxui::Element playingMarkerCell(bool const playing)
    {
      auto markerPtr = fixedCell(playing ? std::string{">"} : std::string{}, kTrackTablePlayingColumns);

      if (playing)
      {
        markerPtr = std::move(markerPtr) | ftxui::bold | style::success();
      }

      return markerPtr;
    }

    template<typename Region>
    void resetRowRegions(std::vector<Region>* regions, std::size_t count = 0)
    {
      if (regions != nullptr)
      {
        regions->clear();
        regions->reserve(count);
      }
    }

    ftxui::Element interactiveTrackRow(ftxui::Element bodyPtr,
                                       TrackId const trackId,
                                       bool const playing,
                                       TrackTableViewOptions const& options,
                                       std::int32_t const rowIndex)
    {
      auto rowPtr = ftxui::hbox({playingMarkerCell(playing), std::move(bodyPtr)});

      if (options.markedTrackIds != nullptr && options.markedTrackIds->contains(trackId))
      {
        // The interactive surface is applied to the focused row afterwards, so the
        // same reversal flips the terminal's own pair on an unfocused row and the
        // interactive pair on the focused one. Both stay distinguishable without
        // spending a gutter cell.
        rowPtr = std::move(rowPtr) | style::markedSurface();
      }

      if (options.trackRowHitRegions != nullptr)
      {
        options.trackRowHitRegions->push_back(TrackRowHitRegion{.id = trackId, .rowIndex = rowIndex});
        rowPtr = std::move(rowPtr) | ftxui::reflect(options.trackRowHitRegions->back().box);
      }

      return rowPtr;
    }

    // Names the window's track rows to their source before any of them is read.
    void prepareWindowRows(TrackTableRows const& tracks, std::span<TrackTableRowRef const> const rowRefs)
    {
      auto const isTrackRow = [](TrackTableRowRef const& ref) { return !ref.isSectionHeader; };
      auto const first = std::ranges::find_if(rowRefs, isTrackRow);

      if (first == rowRefs.end())
      {
        return;
      }

      // A window's track rows are contiguous in display order.
      auto const last = std::ranges::find_if(rowRefs | std::views::reverse, isTrackRow);
      tracks.prepareRows(first->trackIndex, last->trackIndex + 1);
    }

    std::string sectionDetailText(i18n::MessageCatalog const& textCatalog, TrackSection const& section)
    {
      auto details = std::vector<std::string>{};

      if (!section.secondaryText.empty())
      {
        details.push_back(section.secondaryText);
      }

      if (!section.tertiaryText.empty())
      {
        details.push_back(section.tertiaryText);
      }

      details.push_back(i18n::requiredFormat(textCatalog, i18n::MessageId::TrackCount, {{"count", section.rowCount}}));

      auto result = std::string{};

      for (std::size_t index = 0; index < details.size(); ++index)
      {
        if (index > 0)
        {
          result.append(" · ");
        }

        result.append(details[index]);
      }

      return result;
    }

    ftxui::Element sectionHeaderRow(i18n::MessageCatalog const& textCatalog, TrackSection const& section)
    {
      using namespace ftxui;

      auto const primary = trackSectionDisplayName(textCatalog, section);
      auto const detail = sectionDetailText(textCatalog, section);

      return hbox({
        text("─ ") | dim,
        text(primary) | style::accent() | bold,
        text(detail.empty() ? std::string{} : " · " + detail) | dim,
        // The trailing rule closes the header row so each group reads as a
        // divider across the table rather than a line of loose text.
        text(" "),
        separatorLight() | dim | xflex,
      });
    }

    ftxui::Element emptyTrackTable(i18n::MessageCatalog const& textCatalog, std::string_view const message)
    {
      auto const emptyText =
        message.empty() ? chromeText(textCatalog, i18n::MessageId::TuiLibraryNoTracksFound) : std::string{message};
      return ftxui::paragraph(emptyText) | ftxui::dim | ftxui::flex;
    }

    // A fixed-height, flexible-width empty box standing in for the off-window rows
    // above/below the built window. Preserving the total child height keeps the
    // frame scroll offset and vscroll thumb identical to a full build.
    ftxui::Element fixedHeightSpacer(std::int32_t const rows)
    {
      using namespace ftxui;

      return filler() | size(HEIGHT, EQUAL, rows);
    }
  } // namespace

  std::int32_t trackVisualRow(std::int32_t const trackIndex, std::span<TrackSection const> const sections) noexcept
  {
    if (trackIndex < 0)
    {
      return -1;
    }

    std::int32_t headerCount = 0;

    for (auto const& section : sections)
    {
      if (std::cmp_less_equal(section.rowBegin, trackIndex))
      {
        ++headerCount;
      }
    }

    return trackIndex + headerCount;
  }

  std::int32_t trackIndexForVisualRow(std::int32_t const visualRow,
                                      std::size_t const trackCount,
                                      std::span<TrackSection const> const sections) noexcept
  {
    if (trackCount == 0)
    {
      return 0;
    }

    auto const maxVisualRow = static_cast<std::int32_t>(std::min<std::size_t>(
      trackCount + sections.size() - 1, static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())));
    auto const clampedVisualRow = std::clamp(visualRow, 0, maxVisualRow);
    std::int32_t headersBefore = 0;

    for (auto const& section : sections)
    {
      auto const headerRow = static_cast<std::int32_t>(section.rowBegin) + headersBefore;

      if (clampedVisualRow == headerRow)
      {
        return static_cast<std::int32_t>(std::min(section.rowBegin, trackCount - 1));
      }

      if (clampedVisualRow < headerRow)
      {
        break;
      }

      ++headersBefore;
    }

    auto const trackIndex = clampedVisualRow - headersBefore;
    auto const maxTrackIndex = static_cast<std::int32_t>(
      std::min<std::size_t>(trackCount - 1, static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())));
    return std::clamp(trackIndex, 0, maxTrackIndex);
  }

  TrackTableWindow computeTrackTableWindow(std::int32_t const selectedVisualRow,
                                           std::int32_t const totalVisualRows,
                                           std::int32_t const viewportRows,
                                           std::int32_t const overscanRows) noexcept
  {
    if (totalVisualRows <= 0)
    {
      return TrackTableWindow{};
    }

    if (viewportRows <= 0)
    {
      return TrackTableWindow{
        .startVisualRow = 0,
        .endVisualRow = totalVisualRows,
        .topSpacerRows = 0,
        .bottomSpacerRows = 0,
      };
    }

    // frame keeps the focused row inside the viewport, so the visible area is
    // always a subset of [anchor - viewportRows, anchor + viewportRows]. A window
    // half-height of viewportRows + overscan covers it regardless of the (never
    // read) frame scroll offset. 64-bit intermediates avoid int overflow on huge
    // lists before the clamp back into [0, totalVisualRows].
    auto const half = static_cast<std::int64_t>(viewportRows) + std::max(0, overscanRows);
    auto const anchor = static_cast<std::int64_t>(std::clamp(selectedVisualRow, 0, totalVisualRows - 1));
    auto const total = static_cast<std::int64_t>(totalVisualRows);
    auto const start = static_cast<std::int32_t>(std::clamp<std::int64_t>(anchor - half, 0, total));
    auto const end = static_cast<std::int32_t>(std::clamp<std::int64_t>(anchor + half + 1, 0, total));

    return TrackTableWindow{
      .startVisualRow = start,
      .endVisualRow = end,
      .topSpacerRows = start,
      .bottomSpacerRows = totalVisualRows - end,
    };
  }

  std::vector<TrackTableRowRef> enumerateTrackTableRows(std::span<TrackSection const> const sections,
                                                        std::size_t const trackCount,
                                                        std::int32_t const startVisualRow,
                                                        std::int32_t const endVisualRow)
  {
    auto rows = std::vector<TrackTableRowRef>{};

    if (trackCount == 0)
    {
      return rows;
    }

    auto const start = std::max(0, startVisualRow);

    if (endVisualRow <= start)
    {
      return rows;
    }

    // Section header s occupies visual row (sections[s].rowBegin + s), a value
    // strictly increasing in s. Binary-search the count of headers strictly above
    // the window start; that count is the section cursor and start - it is the
    // track cursor at that point, exactly reproducing trackTableView's loop state.
    std::size_t lo = 0;
    std::size_t hi = sections.size();

    while (lo < hi)
    {
      auto const mid = lo + ((hi - lo) / 2);

      if (auto const headerVisualRow = sections[mid].rowBegin + mid; std::cmp_less(headerVisualRow, start))
      {
        lo = mid + 1;
      }
      else
      {
        hi = mid;
      }
    }

    auto sectionIndex = lo;
    auto trackIndex = static_cast<std::size_t>(start) - sectionIndex;
    auto visualRow = start;
    rows.reserve(static_cast<std::size_t>(endVisualRow - start));

    while (visualRow < endVisualRow && trackIndex < trackCount)
    {
      if (sectionIndex < sections.size() && sections[sectionIndex].rowBegin <= trackIndex)
      {
        rows.push_back(TrackTableRowRef{.isSectionHeader = true, .sectionIndex = sectionIndex, .trackIndex = 0});
        ++sectionIndex;
      }
      else
      {
        rows.push_back(TrackTableRowRef{.isSectionHeader = false, .sectionIndex = 0, .trackIndex = trackIndex});
        ++trackIndex;
      }

      ++visualRow;
    }

    return rows;
  }

  struct TrackTableRowTextCache::RenderHelpers final
  {
    // A value wider than its column says so with an ellipsis instead of being
    // cut silently, which would read as a different, shorter value.
    static ftxui::Element fieldCell(std::string_view const value, Column const& column)
    {
      return ftxui::text(fitCellTextEllipsized(
               value, column.width, column.rightAligned ? CellAlignment::Right : CellAlignment::Left)) |
             ftxui::size(ftxui::WIDTH, ftxui::EQUAL, column.width);
    }

    static std::vector<Column> columnsForLayout(i18n::MessageCatalog const& textCatalog,
                                                TerminalTrackColumnLayout const& layout)
    {
      auto columns = std::vector<Column>{};
      columns.reserve(layout.columns.size());

      for (auto const& terminalColumn : layout.columns)
      {
        columns.push_back(Column{
          .field = terminalColumn.field,
          .label = std::string{uimodel::trackFieldLabel(textCatalog, terminalColumn.field)},
          .width = terminalColumn.columns,
          .rightAligned =
            uimodel::trackColumnDefaults(terminalColumn.field).alignment == uimodel::TrackColumnAlignment::End,
        });
      }

      return columns;
    }

    // Memoizes the resolved column list (with its localized labels) in the row
    // cache; syncInputs() clears both when revision, layout, or locale changes.
    static std::span<Column const> resolveTrackColumns(i18n::MessageCatalog const& textCatalog,
                                                       TerminalTrackColumnLayout const& columnLayout,
                                                       TrackTableRowTextCache* const rowTextCache,
                                                       std::vector<Column>& ownedColumns)
    {
      if (rowTextCache != nullptr)
      {
        if (rowTextCache->_columns.empty())
        {
          rowTextCache->_columns = columnsForLayout(textCatalog, columnLayout);
        }

        return rowTextCache->_columns;
      }

      ownedColumns = columnsForLayout(textCatalog, columnLayout);
      return ownedColumns;
    }

    static ftxui::Element trackHeaderCell(Column const& column, rt::TrackPresentationSpec const& presentation)
    {
      if (auto const& optSort = presentation.optColumnSort; optSort && optSort->column == column.field)
      {
        auto const marker = std::string_view{optSort->ascending ? "↑ " : "↓ "};
        return fieldCell(
          std::string{marker} + ellipsizeToCellWidth(column.label, column.width - cellWidth(marker)), column);
      }

      return fieldCell(column.label, column);
    }

    static ftxui::Element trackHeaderRow(std::span<Column const> const columns,
                                         rt::TrackPresentationSpec const& presentation,
                                         std::int32_t const availableColumns,
                                         std::vector<TrackColumnResizeHandle>* const resizeHandles)
    {
      using namespace ftxui;

      auto cells = Elements{};
      cells.reserve((columns.size() * 2) + 4);
      cells.push_back(fixedCell("", kTrackTablePlayingColumns));

      if (resizeHandles != nullptr)
      {
        resizeHandles->clear();
        resizeHandles->reserve(columns.size());
      }

      for (std::size_t index = 0; index < columns.size(); ++index)
      {
        auto const& column = columns[index];
        cells.push_back(columnSeparator(index, kTrackTableHeaderColumnSeparator));

        auto cellPtr = trackHeaderCell(column, presentation) | style::accent() | bold;

        if (resizeHandles != nullptr)
        {
          resizeHandles->push_back(TrackColumnResizeHandle{
            .field = column.field,
            .nextSortAscending = presentation.nextColumnSort(column.field).ascending,
            .columns = column.width,
            .availableColumns = availableColumns,
          });
          cellPtr = std::move(cellPtr) | ftxui::reflect(resizeHandles->back().box);
        }

        cells.push_back(std::move(cellPtr));
      }

      if (!columns.empty())
      {
        cells.push_back(trailingColumnSeparator());
      }

      cells.push_back(filler());
      cells.push_back(fixedCell("", kTrackTableScrollIndicatorColumns));
      return hbox(std::move(cells));
    }

    // The row body: column cells and separators without the playing marker.
    // Cached per track id so a re-entering row skips both text fitting and
    // FTXUI node allocation; per-frame decorators wrap it fresh every frame.
    static ftxui::Element trackRowBody(i18n::MessageCatalog const& textCatalog,
                                       rt::TrackRow const& track,
                                       std::span<Column const> const columns)
    {
      using namespace ftxui;

      auto cells = Elements{};
      cells.reserve((columns.size() * 2) + 2);

      for (std::size_t index = 0; index < columns.size(); ++index)
      {
        auto const& column = columns[index];
        cells.push_back(columnSeparator(index, kTrackTableRowColumnSeparator));

        auto const display = formatFieldDisplayText(textCatalog, column.field, track);
        auto cellPtr = fieldCell(display.text, column);

        if (display.missing)
        {
          cellPtr = std::move(cellPtr) | ftxui::dim;
        }

        cells.push_back(std::move(cellPtr));
      }

      if (!columns.empty())
      {
        cells.push_back(trailingColumnSeparator());
      }

      cells.push_back(filler());
      return hbox(std::move(cells));
    }

    // Returns the cached row body for one track, building and caching it on a
    // miss. syncInputs() has already aligned the cache with the current frame's
    // revision, column layout, and catalog locale.
    static ftxui::Element trackRowBodyCached(i18n::MessageCatalog const& textCatalog,
                                             rt::TrackRow const& track,
                                             std::span<Column const> const columns,
                                             TrackTableRowTextCache* const rowTextCache)
    {
      if (rowTextCache == nullptr || rowTextCache->_maxCachedRows == 0 || track.id == kInvalidTrackId)
      {
        return trackRowBody(textCatalog, track, columns);
      }

      if (auto const it = rowTextCache->_rowElementsByTrackId.find(track.id);
          it != rowTextCache->_rowElementsByTrackId.end())
      {
        return it->second;
      }

      auto bodyPtr = trackRowBody(textCatalog, track, columns);

      if (rowTextCache->_rowElementsByTrackId.size() >= rowTextCache->_maxCachedRows)
      {
        // Evict rows only: this frame's columns span still points into
        // rowTextCache->_columns, so clearing it here would dangle.
        rowTextCache->evictRows();
      }

      rowTextCache->_rowElementsByTrackId.emplace(track.id, bodyPtr);
      return bodyPtr;
    }
  };

  ftxui::Element trackTableView(i18n::MessageCatalog const& textCatalog,
                                std::span<rt::TrackRow const> const tracks,
                                std::int32_t const selected,
                                TrackId const playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions options)
  {
    return trackTableView(
      textCatalog, tracks, std::span<TrackSection const>{}, selected, playingTrackId, presentation, std::move(options));
  }

  ftxui::Element trackTableView(i18n::MessageCatalog const& textCatalog,
                                TrackTableRows const& tracks,
                                std::int32_t const selected,
                                TrackId const playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions options)
  {
    return trackTableView(
      textCatalog, tracks, std::span<TrackSection const>{}, selected, playingTrackId, presentation, std::move(options));
  }

  ftxui::Element trackTableView(i18n::MessageCatalog const& textCatalog,
                                std::span<rt::TrackRow const> const tracks,
                                std::span<TrackSection const> const sections,
                                std::int32_t const selected,
                                TrackId const playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions options)
  {
    // Rows already held in memory need no preparation.
    class SpanRows final : public TrackTableRows
    {
    public:
      explicit SpanRows(std::span<rt::TrackRow const> const rows) noexcept
        : _rows{rows}
      {
      }

      std::size_t size() const noexcept override { return _rows.size(); }
      void prepareRows(std::size_t /*begin*/, std::size_t /*end*/) const override {}
      rt::TrackRow const& rowAt(std::size_t const index) const override { return _rows[index]; }

    private:
      std::span<rt::TrackRow const> _rows;
    };

    return trackTableView(
      textCatalog, SpanRows{tracks}, sections, selected, playingTrackId, presentation, std::move(options));
  }

  ftxui::Element trackTableView(i18n::MessageCatalog const& textCatalog,
                                TrackTableRows const& tracks,
                                std::span<TrackSection const> const sections,
                                std::int32_t const selected,
                                TrackId const playingTrackId,
                                rt::TrackPresentationSpec const& presentation,
                                TrackTableViewOptions options)
  {
    using namespace ftxui;
    using Helpers = TrackTableRowTextCache::RenderHelpers;

    auto const fallbackLayout = options.columnLayout == nullptr
                                  ? projectTerminalTrackColumnLayout(presentation, {}, options.availableColumns)
                                  : TerminalTrackColumnLayout{};
    auto const& columnLayout = options.columnLayout != nullptr ? *options.columnLayout : fallbackLayout;
    TrackTableRowTextCache* rowTextCache = nullptr;

    if (options.optRowTextCache)
    {
      rowTextCache = &options.optRowTextCache->cache();
      rowTextCache->syncInputs(options.optRowTextCache->rowsRevision(), columnLayout, textCatalog.requestedLocale());
    }

    auto ownedColumns = std::vector<TrackTableRowTextCache::Column>{};
    auto const columns = Helpers::resolveTrackColumns(textCatalog, columnLayout, rowTextCache, ownedColumns);

    resetRowRegions(options.sectionRowHitRegions, sections.size());
    resetRowRegions(options.trackRowHitRegions);

    auto listElementPtr = ftxui::Element{};

    if (tracks.size() == 0)
    {
      listElementPtr = emptyTrackTable(textCatalog, options.emptyText) | vscroll_indicator;
    }
    else
    {
      // Visual-row index equals Y pixel (every row is height 1), so windowing
      // around the selected row while padding the off-window rows with spacers
      // keeps frame/vscroll math and the focused coordinate pixel-identical to a
      // full build.
      auto const totalVisualRows = trackVisualRow(static_cast<std::int32_t>(tracks.size()) - 1, sections) + 1;
      auto const selectedVisualRow = trackVisualRow(selected, sections);
      auto const window =
        computeTrackTableWindow(selectedVisualRow, totalVisualRows, options.viewportRows, kTrackTableOverscanRows);
      auto const rowRefs = enumerateTrackTableRows(sections, tracks.size(), window.startVisualRow, window.endVisualRow);
      prepareWindowRows(tracks, rowRefs);

      auto rows = Elements{};
      rows.reserve(rowRefs.size() + 2);

      resetRowRegions(options.trackRowHitRegions, rowRefs.size());

      if (window.topSpacerRows > 0)
      {
        rows.push_back(fixedHeightSpacer(window.topSpacerRows));
      }

      for (auto const& ref : rowRefs)
      {
        if (ref.isSectionHeader)
        {
          auto rowPtr = sectionHeaderRow(textCatalog, sections[ref.sectionIndex]);

          if (options.sectionRowHitRegions != nullptr)
          {
            // reflect() stores into the vector element during layout, so reserve()
            // above must keep row-box addresses stable while rows are built.
            // Off-window headers are off-screen, so emitting regions only for
            // windowed headers keeps the true sectionIndex for every clickable one.
            options.sectionRowHitRegions->push_back(
              TrackSectionRowHitRegion{.sectionIndex = static_cast<std::int32_t>(ref.sectionIndex)});
            rowPtr = std::move(rowPtr) | ftxui::reflect(options.sectionRowHitRegions->back().box);
          }

          rows.push_back(std::move(rowPtr));
        }
        else
        {
          auto const& track = tracks.rowAt(ref.trackIndex);
          auto bodyPtr = Helpers::trackRowBodyCached(textCatalog, track, columns, rowTextCache);
          auto rowPtr = interactiveTrackRow(std::move(bodyPtr),
                                            track.id,
                                            track.id == playingTrackId,
                                            options,
                                            static_cast<std::int32_t>(ref.trackIndex));

          rows.push_back(std::move(rowPtr));
        }
      }

      if (window.bottomSpacerRows > 0)
      {
        rows.push_back(fixedHeightSpacer(window.bottomSpacerRows));
      }

      // Highlight only when a row is selected; selected == -1 highlights nothing.
      // The selected visual row is always a built track row (never a header),
      // sitting at local offset (selectedVisualRow - startVisualRow) after the
      // optional top spacer.
      if (selected >= 0 && selectedVisualRow >= window.startVisualRow && selectedVisualRow < window.endVisualRow)
      {
        auto const rowIndex = (window.topSpacerRows > 0 ? 1 : 0) + (selectedVisualRow - window.startVisualRow);

        if (rowIndex >= 0 && std::cmp_less(rowIndex, rows.size()))
        {
          auto const index = static_cast<std::size_t>(rowIndex);
          rows[index] = std::move(rows[index]) | trackSelectionStyle(options.focused);
        }
      }

      listElementPtr =
        vbox(std::move(rows)) | focusPosition(0, std::max(0, selectedVisualRow)) | vscroll_indicator | yframe | flex;
    }

    auto tablePtr =
      vbox({
        Helpers::trackHeaderRow(columns, presentation, columnLayout.availableColumns, options.resizeHandles),
        std::move(listElementPtr),
      }) |
      flex;

    if (options.tableBox != nullptr)
    {
      tablePtr = std::move(tablePtr) | reflect(*options.tableBox);
    }

    return tablePtr;
  }

  void TrackTableRowTextCache::syncInputs(std::uint64_t const nextRowsRevision,
                                          TerminalTrackColumnLayout const& nextLayout,
                                          std::string_view const nextLocale)
  {
    if (_initialized && _rowsRevision == nextRowsRevision && _columnLayout == nextLayout && _locale == nextLocale)
    {
      return;
    }

    clear();
    _initialized = true;
    _rowsRevision = nextRowsRevision;
    _columnLayout = nextLayout;
    _locale.assign(nextLocale);
  }

  void TrackTableRowTextCache::clear() noexcept
  {
    _rowElementsByTrackId.clear();
    _columns.clear();
    _initialized = false;
    _rowsRevision = 0;
    _columnLayout = {};
    _locale.clear();
  }

  void TrackTableRowTextCache::evictRows() noexcept
  {
    _rowElementsByTrackId.clear();
  }
} // namespace ao::tui
