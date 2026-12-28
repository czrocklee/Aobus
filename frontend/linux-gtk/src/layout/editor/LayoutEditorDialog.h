// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#pragma once

#include "linux-gtk/app/AppDialog.h"
#include "linux-gtk/common/ActionMapRegistration.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>

#include <giomm/simpleactiongroup.h>
#include <glibmm/refptr.h>
#include <glibmm/ustring.h>
#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/comboboxtext.h>
#include <gtkmm/entry.h>
#include <gtkmm/enums.h>
#include <gtkmm/label.h>
#include <gtkmm/menubutton.h>
#include <gtkmm/paned.h>
#include <gtkmm/popovermenu.h>
#include <gtkmm/scrolledwindow.h>
#include <gtkmm/treemodel.h>
#include <gtkmm/treemodelcolumn.h>
#include <gtkmm/treestore.h>
#include <gtkmm/treeview.h>
#include <gtkmm/widget.h>
#include <gtkmm/window.h>
#include <sigc++/connection.h>
#include <sigc++/scoped_connection.h>
#include <sigc++/signal.h>

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace ao::gtk::layout
{
  class ActionRegistry;
  class ComponentRegistry;
}

namespace ao::gtk::layout::editor
{
  struct LayoutSaveResult final
  {
    std::map<std::string, uimodel::LayoutDocument, std::less<>> modified;
    std::set<std::string> stateResets;
    std::string activePresetId;
    uimodel::LayoutDocument activeDocument;
  };

  using LayoutLoaderFn = std::function<uimodel::LayoutDocument(std::string_view presetId)>;
  using PreviewSchedulerFn = std::function<sigc::connection(std::function<bool()>)>;

  class LayoutEditorDialog final : public AppDialog
  {
  public:
    LayoutEditorDialog(Gtk::Window& parent,
                       ComponentRegistry const& registry,
                       ActionRegistry const& actionRegistry,
                       i18n::MessageCatalog textCatalog,
                       uimodel::LayoutDocument initialLayout,
                       std::string initialPresetId,
                       std::string initialThemeId,
                       LayoutLoaderFn layoutLoader,
                       PreviewSchedulerFn previewScheduler = {},
                       uimodel::LayoutDocumentLimits limits = uimodel::LayoutDocumentLimits{});
    ~LayoutEditorDialog() override;

    LayoutEditorDialog(LayoutEditorDialog const&) = delete;
    LayoutEditorDialog& operator=(LayoutEditorDialog const&) = delete;
    LayoutEditorDialog(LayoutEditorDialog&&) = delete;
    LayoutEditorDialog& operator=(LayoutEditorDialog&&) = delete;

    uimodel::LayoutDocument const& document() const { return _document; }
    std::string selectedPresetId() const { return _currentPresetId; }
    bool isResetPending() const { return _session.at(_currentPresetId).resetPending; }
    void showPreviewResult(Result<> const& previewRes);
    std::string selectedThemeId() const { return _comboThemePresets.get_active_id(); }
    void setSelectedThemeId(std::string_view themeId) { _comboThemePresets.set_active_id(std::string{themeId}); }

    sigc::signal<void(uimodel::LayoutDocument const&)>& signalApplyPreview() { return _signalApplyPreview; }
    sigc::signal<void(std::string_view)>& signalThemePreview() { return _signalThemePreview; }
    sigc::signal<Result<>(LayoutSaveResult const&)>& signalSaveRequest() { return _signalSaveRequest; }

  protected:
    void on_hide() override;

  private:
    struct ModelColumns : Gtk::TreeModel::ColumnRecord
    {
      ModelColumns();

      Gtk::TreeModelColumn<Glib::ustring> displayName;
      Gtk::TreeModelColumn<Glib::ustring> type;
      Gtk::TreeModelColumn<uimodel::LayoutNode*> nodePtr;
    };

    void buildUi();

    /**
     * Rebuilds the tree store from the document.
     *
     * optSelectedNodePath is a child-index path from the document root (an empty path is the root node).
     * When present, the matching row is re-expanded and selected after the rebuild, because node
     * pointers do not survive it.
     */
    void populateTree(std::optional<std::vector<std::size_t>> optSelectedNodePath = std::nullopt);
    void selectRowByDocumentPath(std::vector<std::size_t> const& documentPath);
    void appendNodeToTree(Gtk::TreeModel::Row parentRow, uimodel::LayoutNode* node);
    void handleSelectionChanged();
    void updatePropertiesPanel(uimodel::LayoutNode* node);
    void applyPropertyChange(uimodel::LayoutNode* node,
                             std::string_view propName,
                             uimodel::LayoutValue const& value,
                             bool isLayoutProp);
    void notifyPreview();
    void scheduleDebouncedPreview();

    Gtk::Widget* renderIdSection(uimodel::LayoutNode* node);
    void addSectionTitle(std::string_view text);
    Gtk::Widget* renderBoolEditor(uimodel::LayoutNode* node,
                                  uimodel::PropertySchema const& prop,
                                  uimodel::LayoutValue const& currentVal,
                                  bool isLayoutProp);
    Gtk::Widget* renderIntEditor(uimodel::LayoutNode* node,
                                 uimodel::PropertySchema const& prop,
                                 uimodel::LayoutValue const& currentVal,
                                 bool isLayoutProp);
    Gtk::Widget* renderEnumEditor(uimodel::LayoutNode* node,
                                  uimodel::PropertySchema const& prop,
                                  uimodel::LayoutValue const& currentVal,
                                  bool isLayoutProp);
    void populateActionComboBox(Gtk::ComboBoxText* combo);
    Gtk::Widget* renderStringEditor(uimodel::LayoutNode* node,
                                    uimodel::LayoutNode const& effective,
                                    uimodel::PropertySchema const& prop,
                                    uimodel::LayoutValue const& currentVal,
                                    bool isLayoutProp);
    Gtk::Widget* renderPropertyEditor(uimodel::LayoutNode* node,
                                      uimodel::LayoutNode const& effective,
                                      uimodel::PropertySchema const& prop,
                                      bool isLayoutProp);

    void addComponent(std::string type);
    void wrapNode(std::string containerType);
    void replaceNode(uimodel::LayoutNode& node,
                     uimodel::LayoutNode replacement,
                     std::optional<std::vector<std::size_t>> optSelectedNodePath);

    void handleRemoveNodeClicked();
    void handleMoveUpClicked();
    void handleMoveDownClicked();
    void handleResetDefaultClicked();
    void handlePresetChanged();

    bool tryValidateAllDirtyDocuments();
    void presentErrorDialog(std::string const& title, std::string const& message);

    uimodel::LayoutNode* findParentOf(uimodel::LayoutNode* root, uimodel::LayoutNode* target);
    uimodel::LayoutNode* selectedNonRootNode() const;

    void markEdited();
    void stashCurrentDocument();

    struct SessionEntry final
    {
      uimodel::LayoutDocument doc;
      bool dirty = false;
      bool resetPending = false;
    };

    ComponentRegistry const& _registry;
    ActionRegistry const& _actionRegistry;
    i18n::MessageCatalog _textCatalog;

    uimodel::LayoutDocument _document;

    ModelColumns _columns;
    Glib::RefPtr<Gtk::TreeStore> _treeStorePtr;
    Gtk::TreeView _treeView;
    // Disconnected at the start of ~LayoutEditorDialog: the callback reaches
    // members declared after this connection, so a selection change during
    // teardown must not rely on member declaration order.
    sigc::scoped_connection _selectionChangedConn;
    Gtk::ScrolledWindow _treeScroll;

    Gtk::Box _treeBox{Gtk::Orientation::VERTICAL};
    Gtk::Label _previewError;
    Gtk::Box _toolbar{Gtk::Orientation::HORIZONTAL};
    Gtk::MenuButton _btnAdd;
    Gtk::MenuButton _btnWrap;
    Gtk::Button _btnRemove;
    Gtk::Button _btnUp;
    Gtk::Button _btnDown;
    Gtk::Button _btnReset;
    Gtk::ComboBoxText _comboPresets;
    Gtk::ComboBoxText _comboThemePresets;

    Gtk::PopoverMenu _addPopover;
    Gtk::PopoverMenu _wrapPopover;

    Glib::RefPtr<Gio::SimpleActionGroup> _actionGroupPtr;
    ActionMapRegistration _actionRegistration;

    Gtk::Box _propertiesBox{Gtk::Orientation::VERTICAL};
    Gtk::Entry* _tabTitleWithFallback = nullptr;
    Gtk::ScrolledWindow _propertiesScroll;

    Gtk::Paned _paned{Gtk::Orientation::HORIZONTAL};

    LayoutLoaderFn _layoutLoader;
    PreviewSchedulerFn _previewScheduler;
    uimodel::LayoutDocumentLimits _limits;
    std::map<std::string, SessionEntry, std::less<>> _session;
    std::string _currentPresetId;
    sigc::scoped_connection _previewDebounceConn;

    sigc::signal<void(uimodel::LayoutDocument const&)> _signalApplyPreview;
    sigc::signal<void(std::string_view)> _signalThemePreview;
    sigc::signal<Result<>(LayoutSaveResult const&)> _signalSaveRequest;
  };
} // namespace ao::gtk::layout::editor
