// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>

#include <gtkmm/enums.h>
#include <gtkmm/widget.h>
#include <sigc++/scoped_connection.h>
#include <sigc++/signal.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ao::rt
{
  class Library;
  class TextOrderingPolicy;
}

namespace ao::gtk
{
  class AddTagTrigger;

  /**
   * @brief TagEditor is a reusable widget for viewing and editing track tags.
   *
   * Current tags, suggested tags, and an inline add trigger are direct children laid out by a
   * custom flow/wrap algorithm (see measure/size_allocate), so each chip keeps its own natural
   * width and they wrap together seamlessly — unlike GtkFlowBox, whose grid columns force chips
   * sharing a column to a common width. Current chips are solid with an explicit remove button;
   * suggested chips are outlined and add their tag on click; the add trigger swaps a lightweight
   * button for an entry on demand.
   */
  class TagEditor final : public Gtk::Widget
  {
  public:
    using TagsChangedSignal = sigc::signal<void(std::span<std::string const>, std::span<std::string const>)>;

    explicit TagEditor(i18n::MessageCatalog textCatalog, rt::TextOrderingPolicy const* textOrderingPolicy = nullptr);
    ~TagEditor() override;

    TagEditor(TagEditor const&) = delete;
    TagEditor& operator=(TagEditor const&) = delete;
    TagEditor(TagEditor&&) = delete;
    TagEditor& operator=(TagEditor&&) = delete;

    void setup(rt::Library const& reads, std::vector<TrackId> const& selectedTrackIds);

    // Signals
    TagsChangedSignal& signalTagsChanged() { return _tagsChanged; }

  protected:
    Gtk::SizeRequestMode get_request_mode_vfunc() const override;
    void measure_vfunc(Gtk::Orientation orientation,
                       int forSize,
                       int& minimum,
                       int& natural,
                       int& minimumBaseline,
                       int& naturalBaseline) const override;
    void size_allocate_vfunc(int width, int height, int baseline) override;

  private:
    enum class ChipUpdateState : std::uint8_t
    {
      Idle,
      Updating,
      RebuildNeeded,
    };

    void buildUi();
    void refreshTagState(rt::Library const& reads, std::span<TrackId const> selectedTrackIds);
    void updateChips(bool rebuild);
    void rebuildChips();
    void finishChipUpdate();
    void insertBeforeTrigger(Gtk::Widget& child);

    void handleTagRemoveClicked(std::string const& tag);
    void handleAvailableTagClicked(std::string const& tag);
    void handleAddSubmitted(std::string const& tag);
    void addDraftTag(std::string const& tag);
    void emitDraftChange();

    // Show/hide chips for the current add/search state (current chips hide while the entry is open;
    // suggested chips live-filter by the entry text), then reflow.
    void applyFilter();

    i18n::MessageCatalog _textCatalog;
    rt::TextOrderingPolicy const* _textOrderingPolicy = nullptr;

    // Chips are direct children inserted before _addTrigger, which is the persistent trailing child.
    AddTagTrigger* _addTrigger = nullptr; // owned by this widget (make_managed + set_parent)

    std::vector<std::string> _currentTags;
    std::vector<std::pair<std::string, std::size_t>> _availableTagsByFrequency;
    std::vector<std::string> _pendingAdds;
    std::vector<std::string> _pendingRemoves;

    TagsChangedSignal _tagsChanged;
    std::vector<sigc::scoped_connection> _chipConnections;
    sigc::scoped_connection _chipRebuildConnection;
    sigc::scoped_connection _submitConnection;
    sigc::scoped_connection _filterConnection;
    ChipUpdateState _chipUpdateState = ChipUpdateState::Idle;
  };
} // namespace ao::gtk
