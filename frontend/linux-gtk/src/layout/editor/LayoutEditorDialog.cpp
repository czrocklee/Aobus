// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include "linux-gtk/layout/editor/LayoutEditorDialog.h"

#include "linux-gtk/app/AppDialog.h"
#include "linux-gtk/common/AccessibleLabel.h"
#include "linux-gtk/common/ActionMapRegistration.h"
#include "linux-gtk/i18n/GtkText.h"
#include "linux-gtk/layout/document/LayoutDialect.h"
#include "linux-gtk/layout/document/LayoutPresets.h"
#include "linux-gtk/layout/editor/LayoutEditorText.h"
#include "linux-gtk/layout/runtime/ActionRegistry.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include <ao/Error.h>
#include <ao/i18n/GtkMessageId.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/Log.h>
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutNodeId.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/uimodel/layout/document/LayoutValidation.h>

#include <giomm/menu.h>
#include <giomm/simpleaction.h>
#include <giomm/simpleactiongroup.h>
#include <glibmm/main.h>
#include <glibmm/markup.h>
#include <glibmm/refptr.h>
#include <glibmm/ustring.h>
#include <gtkmm/adjustment.h>
#include <gtkmm/box.h>
#include <gtkmm/comboboxtext.h>
#include <gtkmm/dialog.h>
#include <gtkmm/entry.h>
#include <gtkmm/enums.h>
#include <gtkmm/label.h>
#include <gtkmm/listbox.h>
#include <gtkmm/listboxrow.h>
#include <gtkmm/menubutton.h>
#include <gtkmm/object.h>
#include <gtkmm/paned.h>
#include <gtkmm/scrolledwindow.h>
#include <gtkmm/separator.h>
#include <gtkmm/spinbutton.h>
#include <gtkmm/switch.h>
#include <gtkmm/treestore.h>
#include <gtkmm/treeview.h>
#include <gtkmm/widget.h>
#include <gtkmm/window.h>
#include <pangomm/layout.h>
#include <sigc++/functors/mem_fun.h>
#include <sigc++/scoped_connection.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::gtk::layout::editor
{
  using namespace uimodel;
  using i18n::GtkMessageId;
  using i18n::SharedMessageId;
  namespace
  {
    // Blocks a scoped_connection for its lifetime so an exception between
    // block() and unblock() cannot leave it blocked.
    class ScopedConnectionBlock final
    {
    public:
      explicit ScopedConnectionBlock(sigc::scoped_connection& connection)
        : _connection{connection}
      {
        _connection.block();
      }

      ~ScopedConnectionBlock() { _connection.unblock(); }

      ScopedConnectionBlock(ScopedConnectionBlock const&) = delete;
      ScopedConnectionBlock& operator=(ScopedConnectionBlock const&) = delete;
      ScopedConnectionBlock(ScopedConnectionBlock&&) = delete;
      ScopedConnectionBlock& operator=(ScopedConnectionBlock&&) = delete;

    private:
      sigc::scoped_connection& _connection;
    };

    constexpr int kTreeMinContentWidth = 220;
    constexpr int kTreeMinContentHeight = 460;
    constexpr int kPropertiesMinContentWidth = 420;
    constexpr int kPropertiesMaxContentWidth = 560;
    constexpr int kPropertiesMaxContentHeight = 560;
    constexpr int kPreviewErrorLines = 6;
  } // namespace

  LayoutEditorDialog::ModelColumns::ModelColumns()
  {
    add(displayName);
    add(type);
    add(nodePtr);
  }

  LayoutEditorDialog::LayoutEditorDialog(Gtk::Window& parent,
                                         ComponentRegistry const& registry,
                                         ActionRegistry const& actionRegistry,
                                         i18n::MessageCatalog textCatalog,
                                         LayoutDocument initialLayout,
                                         std::string initialPresetId,
                                         std::string initialThemeId,
                                         LayoutLoaderFn layoutLoader,
                                         PreviewSchedulerFn previewScheduler,
                                         LayoutDocumentLimits limits)
    : AppDialog{}
    , _registry{registry}
    , _actionRegistry{actionRegistry}
    , _textCatalog{std::move(textCatalog)}
    , _document{std::move(initialLayout)}
    , _columns{}
    , _treeStorePtr{Gtk::TreeStore::create(_columns)}
    , _actionGroupPtr{Gio::SimpleActionGroup::create()}
    , _layoutLoader{std::move(layoutLoader)}
    , _previewScheduler{std::move(previewScheduler)}
    , _limits{limits}
    , _currentPresetId{initialPresetId}
  {
    if (!_previewScheduler)
    {
      _previewScheduler = [](std::function<bool()> callback)
      {
        constexpr auto kDebounceInterval = std::chrono::milliseconds{500};
        return Glib::signal_timeout().connect(std::move(callback), kDebounceInterval.count());
      };
    }

    set_title(gtkText(_textCatalog, GtkMessageId::LayoutEditorTitle));
    configureForParent(parent);
    set_default_size(-1, -1);

    addCancelAction(gtkText(_textCatalog, SharedMessageId::CommonCancel), Gtk::ResponseType::CANCEL);
    setCloseResponse(Gtk::ResponseType::CANCEL);
    addPrimaryAction(gtkText(_textCatalog, SharedMessageId::CommonApply), Gtk::ResponseType::APPLY);
    addPrimaryAction(gtkText(_textCatalog, SharedMessageId::CommonSave), Gtk::ResponseType::OK);

    buildUi();

    _session[initialPresetId] = SessionEntry{.doc = _document, .dirty = false, .resetPending = false};

    signal_response().connect(
      [this](std::int32_t responseId)
      {
        if (responseId == Gtk::ResponseType::APPLY)
        {
          notifyPreview();
        }
        else if (responseId == Gtk::ResponseType::OK)
        {
          stashCurrentDocument();

          if (tryValidateAllDirtyDocuments())
          {
            auto result = LayoutSaveResult{};

            for (auto const& [id, entry] : _session)
            {
              if (entry.dirty)
              {
                result.modified[id] = entry.doc;
              }

              if (entry.resetPending)
              {
                result.stateResets.insert(id);
              }
            }

            result.activePresetId = _currentPresetId;
            result.activeDocument = _document;

            if (auto savedRes = _signalSaveRequest.emit(result); !savedRes)
            {
              presentErrorDialog(
                gtkText(_textCatalog, SharedMessageId::LayoutUnableToSave), diagnosticText(savedRes.error().message));
              return;
            }

            _previewDebounceConn.disconnect();
            set_visible(false);
          }
        }
        else
        {
          _previewDebounceConn.disconnect();
          set_visible(false);
        }
      });

    _comboPresets.set_active_id(initialPresetId);
    _comboThemePresets.set_active_id(initialThemeId);

    _comboPresets.signal_changed().connect(sigc::mem_fun(*this, &LayoutEditorDialog::handlePresetChanged));

    _comboThemePresets.signal_changed().connect(
      [this]
      {
        if (auto const id = _comboThemePresets.get_active_id(); !id.empty())
        {
          _signalThemePreview.emit(id.raw());
        }
      });

    populateTree();
  }

  LayoutEditorDialog::~LayoutEditorDialog()
  {
    _selectionChangedConn.disconnect();
    _previewDebounceConn.disconnect();
    _actionRegistration.reset();
    remove_action_group("editor");
    _actionGroupPtr.reset();
    headerBar().remove(_comboPresets);
    headerBar().remove(_comboThemePresets);
    headerBar().remove(_btnReset);
  }

  void LayoutEditorDialog::on_hide()
  {
    _previewDebounceConn.disconnect();
    AppDialog::on_hide();
  }

  void LayoutEditorDialog::buildUi()
  {
    _treeStorePtr = Gtk::TreeStore::create(_columns);
    _treeView.set_model(_treeStorePtr);

    _treeView.append_column(gtkText(_textCatalog, SharedMessageId::LayoutTreeNode), _columns.displayName);
    _treeView.append_column(gtkText(_textCatalog, SharedMessageId::LayoutTreeType), _columns.type);

    _selectionChangedConn = _treeView.get_selection()->signal_changed().connect(
      sigc::mem_fun(*this, &LayoutEditorDialog::handleSelectionChanged));

    _treeScroll.set_child(_treeView);
    _treeScroll.set_policy(Gtk::PolicyType::AUTOMATIC, Gtk::PolicyType::AUTOMATIC);
    _treeScroll.set_propagate_natural_width(true);
    _treeScroll.set_propagate_natural_height(true);
    _treeScroll.set_min_content_width(kTreeMinContentWidth);
    _treeScroll.set_min_content_height(kTreeMinContentHeight);
    _treeScroll.set_vexpand(true);

    _toolbar.set_spacing(2);
    _toolbar.add_css_class("ao-editor-toolbar");
    _toolbar.append(_btnAdd);
    _toolbar.append(_btnWrap);
    _toolbar.append(_btnRemove);
    _toolbar.append(_btnUp);
    _toolbar.append(_btnDown);

    headerBar().pack_end(_comboPresets);
    headerBar().pack_end(_comboThemePresets);
    headerBar().pack_end(_btnReset);

    _comboPresets.append("classic", gtkText(_textCatalog, SharedMessageId::LayoutClassicPreset));
    _comboPresets.append("modern", gtkText(_textCatalog, SharedMessageId::LayoutModernPreset));

    _comboThemePresets.append("classic", gtkText(_textCatalog, SharedMessageId::LayoutClassicTheme));
    _comboThemePresets.append("modern", gtkText(_textCatalog, SharedMessageId::LayoutModernTheme));

    _btnReset.set_icon_name("view-refresh-symbolic");
    setTooltipAndAccessibleLabel(_btnReset, gtkText(_textCatalog, GtkMessageId::LayoutResetPreset));
    _btnReset.add_css_class("flat");

    _actionGroupPtr = Gio::SimpleActionGroup::create();
    auto const componentCount = _registry.schema().components().size();
    _actionRegistration = ActionMapRegistration{*_actionGroupPtr, componentCount * 2};
    insert_action_group("editor", _actionGroupPtr);

    auto const addMenuPtr = Gio::Menu::create();
    auto const wrapMenuPtr = Gio::Menu::create();
    auto categoryMenus = std::map<std::string, Glib::RefPtr<Gio::Menu>>{};

    for (auto const& componentSchema : _registry.schema().components())
    {
      auto const categoryLabel = layoutEditorVocabularyText(_textCatalog, uimodel::toString(componentSchema.category));

      if (!categoryMenus.contains(categoryLabel))
      {
        categoryMenus[categoryLabel] = Gio::Menu::create();
        addMenuPtr->append_submenu(categoryLabel, categoryMenus[categoryLabel]);
      }

      auto actionName = "add_" + componentSchema.id;
      std::ranges::replace(actionName, '.', '_');

      categoryMenus[categoryLabel]->append(
        layoutEditorVocabularyText(_textCatalog, componentSchema.displayName), "editor." + actionName);

      auto const addActionPtr = Gio::SimpleAction::create(actionName);
      _actionRegistration.add(
        addActionPtr, [this, type = componentSchema.id](Glib::VariantBase const&) { addComponent(type); });

      if (uimodel::isContainer(componentSchema))
      {
        auto wrapActionName = "wrap_" + componentSchema.id;
        std::ranges::replace(wrapActionName, '.', '_');
        wrapMenuPtr->append(
          layoutEditorVocabularyText(_textCatalog, componentSchema.displayName), "editor." + wrapActionName);
        auto const wrapActionPtr = Gio::SimpleAction::create(wrapActionName);
        _actionRegistration.add(
          wrapActionPtr, [this, type = componentSchema.id](Glib::VariantBase const&) { wrapNode(type); });
      }
    }

    _btnAdd.set_icon_name("list-add-symbolic");
    setTooltipAndAccessibleLabel(_btnAdd, gtkText(_textCatalog, GtkMessageId::LayoutAddChild));
    _btnAdd.set_menu_model(addMenuPtr);

    _btnWrap.set_icon_name("object-group-symbolic");
    setTooltipAndAccessibleLabel(_btnWrap, gtkText(_textCatalog, GtkMessageId::LayoutWrapNode));
    _btnWrap.set_menu_model(wrapMenuPtr);

    _btnRemove.set_icon_name("user-trash-symbolic");
    setTooltipAndAccessibleLabel(_btnRemove, gtkText(_textCatalog, GtkMessageId::LayoutRemoveNode));
    _btnRemove.signal_clicked().connect(sigc::mem_fun(*this, &LayoutEditorDialog::handleRemoveNodeClicked));

    _btnUp.set_icon_name("go-up-symbolic");
    setTooltipAndAccessibleLabel(_btnUp, gtkText(_textCatalog, GtkMessageId::LayoutMoveUp));
    _btnUp.signal_clicked().connect(sigc::mem_fun(*this, &LayoutEditorDialog::handleMoveUpClicked));

    _btnDown.set_icon_name("go-down-symbolic");
    setTooltipAndAccessibleLabel(_btnDown, gtkText(_textCatalog, GtkMessageId::LayoutMoveDown));
    _btnDown.signal_clicked().connect(sigc::mem_fun(*this, &LayoutEditorDialog::handleMoveDownClicked));

    _btnReset.signal_clicked().connect(sigc::mem_fun(*this, &LayoutEditorDialog::handleResetDefaultClicked));

    _treeBox.append(_toolbar);
    _treeBox.append(_treeScroll);
    _previewError.add_css_class("error");
    _previewError.set_visible(false);
    _previewError.set_wrap(true);
    _previewError.set_wrap_mode(Pango::WrapMode::WORD_CHAR);
    _previewError.set_max_width_chars(32);
    _previewError.set_lines(kPreviewErrorLines);
    _previewError.set_ellipsize(Pango::EllipsizeMode::END);
    _treeBox.append(_previewError);

    _propertiesBox.add_css_class("ao-layout-editor-properties");

    int const spacing = 6;
    _propertiesBox.set_spacing(spacing);

    _propertiesScroll.set_child(_propertiesBox);
    _propertiesScroll.set_policy(Gtk::PolicyType::NEVER, Gtk::PolicyType::AUTOMATIC);
    _propertiesScroll.set_propagate_natural_width(true);
    _propertiesScroll.set_propagate_natural_height(true);
    _propertiesScroll.set_min_content_width(kPropertiesMinContentWidth);
    _propertiesScroll.set_max_content_width(kPropertiesMaxContentWidth);
    _propertiesScroll.set_max_content_height(kPropertiesMaxContentHeight);

    _paned.set_start_child(_treeBox);
    _paned.set_end_child(_propertiesScroll);

    int const panedPosition = 220;
    _paned.set_position(panedPosition);

    _paned.set_vexpand(true);
    setContentWidget(_paned);
  }

  void LayoutEditorDialog::populateTree(std::optional<std::vector<std::size_t>> optSelectedNodePath)
  {
    // Block selection-changed while clearing and rebuilding so clear() and the
    // follow-up select do not each rebuild the properties panel; the scoped
    // blocker unblocks on any exit. The final panel state is applied exactly
    // once below from the resulting selection.
    {
      auto const selectionBlock = ScopedConnectionBlock{_selectionChangedConn};

      _treeStorePtr->clear();

      auto row = *_treeStorePtr->append();
      auto const optComponentSchema = _registry.schema().component(_document.root.type);

      auto displayName = _document.root.id;

      if (displayName.empty())
      {
        displayName = optComponentSchema ? layoutEditorVocabularyText(_textCatalog, optComponentSchema->displayName)
                                         : _document.root.type;
      }

      if (_document.root.type == "template")
      {
        if (auto const templateId = _document.root.propertyOr<std::string>("templateId", ""); !templateId.empty())
        {
          displayName += " [" + templateId + "]";
        }
      }

      row[_columns.displayName] = displayName;
      row[_columns.type] = _document.root.type;
      row[_columns.nodePtr] = &_document.root;

      for (auto& child : _document.root.children)
      {
        appendNodeToTree(row, &child);
      }

      _treeView.expand_all();

      if (optSelectedNodePath)
      {
        selectRowByDocumentPath(*optSelectedNodePath);
      }
    }

    // Apply the final selection state once: the selected node's panel when a row
    // is selected, otherwise the no-selection panel (constructor/reset/preset).
    if (auto const selectedRow = _treeView.get_selection()->get_selected(); selectedRow)
    {
      updatePropertiesPanel(selectedRow->get_value(_columns.nodePtr));
    }
    else
    {
      updatePropertiesPanel(nullptr);
    }
  }

  void LayoutEditorDialog::selectRowByDocumentPath(std::vector<std::size_t> const& documentPath)
  {
    // The store mirrors the document tree, with the document root as the only top-level row.
    auto rowPath = Gtk::TreeModel::Path{};
    rowPath.push_back(std::int32_t{0});

    for (auto const childIndex : documentPath)
    {
      // Gtk::TreeModel::Path indices are int32; a document path this deep
      // cannot be expressed, so bail out rather than narrowing a wrapped value.
      if (childIndex > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
      {
        APP_LOG_WARN("LayoutEditorDialog: document child index {} exceeds the tree row index range", childIndex);
        return;
      }

      rowPath.push_back(static_cast<std::int32_t>(childIndex));
    }

    if (auto const rowIt = _treeStorePtr->get_iter(rowPath); rowIt)
    {
      // expand_all() in populateTree has already exposed every row, so an
      // additional expand_to_path here is redundant for the only caller.
      _treeView.get_selection()->select(rowIt);

      if (_treeView.get_mapped())
      {
        _treeView.scroll_to_row(rowPath);
      }
    }
    else
    {
      // The store mirrors the document the caller just mutated, so a missing
      // row means the rebuild and the path computation drifted.
      APP_LOG_WARN("LayoutEditorDialog: no tree row matches the document child-index path");
    }
  }

  void LayoutEditorDialog::appendNodeToTree(Gtk::TreeModel::Row parentRow, LayoutNode* node)
  {
    auto row = *_treeStorePtr->append(parentRow.children());
    auto const optComponentSchema = _registry.schema().component(node->type);
    auto displayName = node->id;

    if (displayName.empty())
    {
      displayName =
        optComponentSchema ? layoutEditorVocabularyText(_textCatalog, optComponentSchema->displayName) : node->type;
    }

    if (node->type == "template")
    {
      if (auto const templateId = node->propertyOr<std::string>("templateId", ""); !templateId.empty())
      {
        displayName += " [" + templateId + "]";
      }
    }

    row[_columns.displayName] = displayName;
    row[_columns.type] = node->type;
    row[_columns.nodePtr] = node;

    for (auto& child : node->children)
    {
      appendNodeToTree(row, &child);
    }
  }

  LayoutNode* LayoutEditorDialog::findParentOf(LayoutNode* root, LayoutNode* target)
  {
    for (auto& child : root->children)
    {
      if (&child == target)
      {
        return root;
      }

      if (auto* parent = findParentOf(&child, target); parent != nullptr)
      {
        return parent;
      }
    }

    return nullptr;
  }

  namespace
  {
    // Appends child indices top-down, avoiding O(depth^2) insert-at-front work; true once target is reached.
    bool tryAppendNodePath(LayoutNode const& root, LayoutNode const& target, std::vector<std::size_t>& path)
    {
      if (&root == &target)
      {
        return true;
      }

      for (std::size_t index = 0; index < root.children.size(); ++index)
      {
        path.push_back(index);

        if (tryAppendNodePath(root.children[index], target, path))
        {
          return true;
        }

        path.pop_back();
      }

      return false;
    }

    std::optional<std::vector<std::size_t>> findNodePath(LayoutNode const& root, LayoutNode const& target)
    {
      if (auto path = std::vector<std::size_t>{}; tryAppendNodePath(root, target, path))
      {
        return path;
      }

      return std::nullopt;
    }

    LayoutNode const& effectiveNode(LayoutDocument& document,
                                    Result<PreparedLayout> const& preparedRes,
                                    LayoutNode const& node)
    {
      auto const* result = &node;

      if (preparedRes)
      {
        visitLayoutInstances(document,
                             *preparedRes,
                             [&](LayoutNode& source, LayoutNode const& effective)
                             {
                               if (&source == &node)
                               {
                                 result = &effective;
                               }
                             });
      }

      return *result;
    }

    bool canAddChild(std::optional<ComponentSchema> const& optSchema, LayoutNode const& parent)
    {
      return optSchema && (!optSchema->optMaxChildren || parent.children.size() < *optSchema->optMaxChildren);
    }

    void placeNewChild(LayoutNode const& parent, LayoutNode& child)
    {
      if (parent.type != "centerBox")
      {
        return;
      }

      for (auto const* slot : {"center", "start", "end"})
      {
        if (std::ranges::none_of(parent.children,
                                 [slot](LayoutNode const& sibling)
                                 { return sibling.layoutOr<std::string>("slot", "") == slot; }))
        {
          child.layout["slot"] = LayoutValue{std::string{slot}};
          return;
        }
      }
    }

    bool hasChildPlacement(std::string_view type)
    {
      return type == "centerBox" || type == "tabs";
    }
  } // namespace

  void LayoutEditorDialog::addComponent(std::string type)
  {
    auto const row = _treeView.get_selection()->get_selected();

    if (!row)
    {
      return;
    }

    auto* const parentNode = row->get_value(_columns.nodePtr);

    if (parentNode == nullptr)
    {
      return;
    }

    auto const preparedRes = prepareLayout(_document, _limits);

    if (!preparedRes)
    {
      showPreviewResult(std::unexpected{preparedRes.error()});
      return;
    }

    auto const& parent = effectiveNode(_document, preparedRes, *parentNode);

    if (!canAddChild(_registry.schema().component(parent.type), parent))
    {
      return;
    }

    auto newNode = LayoutNode{};
    newNode.type = std::move(type);
    newNode.id = uimodel::makeUniqueLayoutNodeId(_document, newNode.type, "new");
    placeNewChild(parent, newNode);

    auto replacement = *parentNode;
    replacement.children.push_back(std::move(newNode));
    auto optSelectedNodePath = findNodePath(_document.root, *parentNode);

    if (optSelectedNodePath)
    {
      optSelectedNodePath->push_back(parentNode->children.size());
    }

    replaceNode(*parentNode, std::move(replacement), std::move(optSelectedNodePath));
  }

  void LayoutEditorDialog::wrapNode(std::string containerType)
  {
    auto* const target = selectedNonRootNode();

    if (target == nullptr)
    {
      return;
    }

    auto const* const parent = findParentOf(&_document.root, target);

    if (parent == nullptr)
    {
      return;
    }

    auto const preparedRes = prepareLayout(_document, _limits);

    if (!preparedRes)
    {
      showPreviewResult(std::unexpected{preparedRes.error()});
      return;
    }

    auto const& parentType = effectiveNode(_document, preparedRes, *parent).type;
    auto child = *target;
    auto wrapper = LayoutNode{.type = std::move(containerType)};
    wrapper.id = makeUniqueLayoutNodeId(_document, wrapper.type, "wrap");

    if (hasChildPlacement(parentType))
    {
      auto const optSchema = _registry.schema().component(parentType);

      if (!optSchema)
      {
        return;
      }

      auto const& effective = effectiveNode(_document, preparedRes, *target);

      if (target->type == "template")
      {
        // A reference cannot unset a placement field inherited from its definition.
        auto overrides = std::exchange(target->layout, {});
        auto const strippedRes = prepareLayout(_document, _limits);
        target->layout = std::move(overrides);

        if (!strippedRes)
        {
          showPreviewResult(std::unexpected{strippedRes.error()});
          return;
        }

        auto const& stripped = effectiveNode(_document, strippedRes, *target);

        if (std::ranges::any_of(
              optSchema->layoutProperties, [&](auto const& prop) { return stripped.layout.contains(prop.name); }))
        {
          child = effective;
          // Only the appended suffix and explicit tooltip belong to this use, not its inherited expansion.
          std::ranges::copy_backward(target->children, child.children.end());

          if (target->optTooltip && target->optTooltip->nodePtr)
          {
            child.optTooltip = target->optTooltip;
          }
        }
      }

      for (auto const& prop : optSchema->layoutProperties)
      {
        if (auto const it = effective.layout.find(prop.name); it != effective.layout.end())
        {
          wrapper.layout.emplace(*it);
        }

        child.layout.erase(prop.name);
      }

      if (parentType == "tabs")
      {
        wrapper.layout.try_emplace("title", defaultTabTitle(effective.id));
      }
    }

    placeNewChild(wrapper, child);
    wrapper.children.push_back(std::move(child));
    replaceNode(*target, std::move(wrapper), findNodePath(_document.root, *target));
  }

  void LayoutEditorDialog::replaceNode(LayoutNode& node,
                                       LayoutNode replacement,
                                       std::optional<std::vector<std::size_t>> optSelectedNodePath)
  {
    std::swap(node, replacement);

    if (auto const preparedRes = prepareLayout(_document, _limits); !preparedRes)
    {
      std::swap(node, replacement);

      if (_previewDebounceConn.connected())
      {
        notifyPreview();
      }

      showPreviewResult(std::unexpected{preparedRes.error()});
      return;
    }

    markEdited();
    populateTree(std::move(optSelectedNodePath));
    notifyPreview();
  }

  LayoutNode* LayoutEditorDialog::selectedNonRootNode() const
  {
    auto const row = _treeView.get_selection()->get_selected();

    if (!row)
    {
      return nullptr;
    }

    auto* const node = row->get_value(_columns.nodePtr);

    if (node == nullptr || node == &_document.root)
    {
      return nullptr;
    }

    return node;
  }

  void LayoutEditorDialog::handleRemoveNodeClicked()
  {
    auto* const targetNode = selectedNonRootNode();

    if (targetNode == nullptr)
    {
      return;
    }

    auto* const parentNode = findParentOf(&_document.root, targetNode);

    if (parentNode != nullptr)
    {
      auto const it =
        std::ranges::find_if(parentNode->children, [targetNode](auto const& child) { return &child == targetNode; });

      if (it != parentNode->children.end())
      {
        markEdited();
        auto const targetIndex = static_cast<std::size_t>(std::distance(parentNode->children.begin(), it));
        auto const optParentNodePath = findNodePath(_document.root, *parentNode);
        parentNode->children.erase(it);

        // Select the neighbor that took the removed slot, else the previous sibling, else the parent.
        auto optSelectedNodePath = optParentNodePath;

        if (optSelectedNodePath && targetIndex < parentNode->children.size())
        {
          optSelectedNodePath->push_back(targetIndex);
        }
        else if (optSelectedNodePath && targetIndex > 0)
        {
          optSelectedNodePath->push_back(targetIndex - 1);
        }

        populateTree(std::move(optSelectedNodePath));
        notifyPreview();
      }
    }
  }

  void LayoutEditorDialog::handleMoveUpClicked()
  {
    auto* const targetNode = selectedNonRootNode();

    if (targetNode == nullptr)
    {
      return;
    }

    auto* const parentNode = findParentOf(&_document.root, targetNode);

    if (parentNode != nullptr)
    {
      auto const it =
        std::ranges::find_if(parentNode->children, [targetNode](auto const& child) { return &child == targetNode; });

      if (it != parentNode->children.end() && it != parentNode->children.begin())
      {
        markEdited();
        auto const optParentNodePath = findNodePath(_document.root, *parentNode);
        auto const targetIndex = static_cast<std::size_t>(std::distance(parentNode->children.begin(), it));
        std::iter_swap(it, it - 1);

        auto optSelectedNodePath = optParentNodePath;

        if (optSelectedNodePath)
        {
          optSelectedNodePath->push_back(targetIndex - 1);
        }

        populateTree(std::move(optSelectedNodePath));
        notifyPreview();
      }
    }
  }

  void LayoutEditorDialog::handleMoveDownClicked()
  {
    auto* const targetNode = selectedNonRootNode();

    if (targetNode == nullptr)
    {
      return;
    }

    auto* const parentNode = findParentOf(&_document.root, targetNode);

    if (parentNode != nullptr)
    {
      auto const it =
        std::ranges::find_if(parentNode->children, [targetNode](auto const& child) { return &child == targetNode; });

      if (it != parentNode->children.end() && (it + 1) != parentNode->children.end())
      {
        markEdited();
        auto const optParentNodePath = findNodePath(_document.root, *parentNode);
        auto const targetIndex = static_cast<std::size_t>(std::distance(parentNode->children.begin(), it));
        std::iter_swap(it, it + 1);

        auto optSelectedNodePath = optParentNodePath;

        if (optSelectedNodePath)
        {
          optSelectedNodePath->push_back(targetIndex + 1);
        }

        populateTree(std::move(optSelectedNodePath));
        notifyPreview();
      }
    }
  }

  void LayoutEditorDialog::handleResetDefaultClicked()
  {
    _document = makeBuiltInLayout(presetIdFromString(_currentPresetId));
    auto& entry = _session.at(_currentPresetId);
    entry.dirty = false;
    entry.resetPending = true;

    populateTree();
    notifyPreview();
  }

  void LayoutEditorDialog::handlePresetChanged()
  {
    auto const id = _comboPresets.get_active_id();

    if (id.empty() || id.raw() == _currentPresetId)
    {
      return;
    }

    stashCurrentDocument();

    if (auto const it = _session.find(id.raw()); it != _session.end())
    {
      _document = it->second.doc;
    }
    else
    {
      _document = _layoutLoader(id.raw());
      _session.emplace(id.raw(), SessionEntry{.doc = _document, .dirty = false, .resetPending = false});
    }

    _currentPresetId = id.raw();
    populateTree();
    notifyPreview();
  }

  void LayoutEditorDialog::markEdited()
  {
    _session.at(_currentPresetId).dirty = true;
  }

  void LayoutEditorDialog::stashCurrentDocument()
  {
    _session.at(_currentPresetId).doc = _document;
  }

  bool LayoutEditorDialog::tryValidateAllDirtyDocuments()
  {
    for (auto& [presetId, entry] : _session)
    {
      if (entry.dirty || presetId == _currentPresetId)
      {
        auto preparedRes = uimodel::prepareLayout(entry.doc, _limits);

        if (!preparedRes)
        {
          presentErrorDialog(gtkText(_textCatalog, SharedMessageId::LayoutInvalidDocument),
                             presetDiagnostic(_textCatalog, presetId, preparedRes.error().message));
          return false;
        }

        auto const idDiagnostics = uimodel::validateStatefulLayoutNodeIds(*preparedRes, _registry.schema());

        if (uimodel::hasLayoutNodeIdErrors(idDiagnostics))
        {
          auto const firstErrorIt =
            std::ranges::find_if(idDiagnostics,
                                 [](uimodel::LayoutNodeIdDiagnostic const& diagnostic)
                                 { return diagnostic.severity == uimodel::LayoutNodeIdDiagnosticSeverity::Error; });
          auto const& firstError = *firstErrorIt;
          presentErrorDialog(gtkText(_textCatalog, SharedMessageId::LayoutInvalidComponentIds),
                             i18n::requiredFormat(_textCatalog,
                                                  SharedMessageId::LayoutValidationComponent,
                                                  {
                                                    {"preset", diagnosticText(presetId)},
                                                    {"component", diagnosticText(firstError.componentId)},
                                                    {"type", diagnosticText(firstError.componentType)},
                                                    {"detail", diagnosticText(firstError.message)},
                                                  }));
          return false;
        }

        if (auto const optRejection = uimodel::validateLayout(*preparedRes, _registry.schema(), layoutDialect());
            optRejection)
        {
          presentErrorDialog(
            gtkText(_textCatalog, SharedMessageId::LayoutInvalidDocument),
            presetDiagnostic(_textCatalog, presetId, uimodel::describeLayoutRejection(layoutDialect(), *optRejection)));
          return false;
        }
      }
    }

    return true;
  }

  void LayoutEditorDialog::presentErrorDialog(std::string const& title, std::string const& message)
  {
    AppDialog::presentMessage(*this,
                              title,
                              message,
                              {
                                AppDialogAction{
                                  .label = gtkText(_textCatalog, SharedMessageId::CommonOk),
                                  .responseId = Gtk::ResponseType::OK,
                                  .role = AppDialogActionRole::Primary,
                                },
                              },
                              Gtk::ResponseType::OK);
  }

  void LayoutEditorDialog::handleSelectionChanged()
  {
    if (auto const row = _treeView.get_selection()->get_selected(); row)
    {
      updatePropertiesPanel(row->get_value(_columns.nodePtr));
    }
    else
    {
      updatePropertiesPanel(nullptr);
    }
  }

  void LayoutEditorDialog::showPreviewResult(Result<> const& previewRes)
  {
    if (!previewRes)
    {
      auto const message = presetDiagnostic(_textCatalog, _currentPresetId, previewRes.error().message);
      _previewError.set_text(message);
      _previewError.set_tooltip_text(message);
    }

    _previewError.set_visible(!previewRes);
  }

  void LayoutEditorDialog::notifyPreview()
  {
    _previewDebounceConn.disconnect();
    _signalApplyPreview.emit(_document);
  }

  void LayoutEditorDialog::applyPropertyChange(LayoutNode* node,
                                               std::string_view propName,
                                               LayoutValue const& value,
                                               bool isLayoutProp)
  {
    if (isLayoutProp)
    {
      node->layout[std::string{propName}] = value;
    }
    else
    {
      node->props[std::string{propName}] = value;
    }

    markEdited();
    scheduleDebouncedPreview();
  }

  void LayoutEditorDialog::scheduleDebouncedPreview()
  {
    _previewDebounceConn.disconnect();
    _previewDebounceConn = _previewScheduler(
      [this] -> bool
      {
        _signalApplyPreview.emit(_document);
        return false;
      });
  }

  namespace
  {
    Gtk::Box* createPropertyRow(std::string const& label, Gtk::Widget& editor)
    {
      auto* const hbox = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 10);
      auto* const labelWidget = Gtk::make_managed<Gtk::Label>(label);
      labelWidget->set_halign(Gtk::Align::START);
      labelWidget->set_size_request(100, -1);

      editor.set_valign(Gtk::Align::CENTER);

      hbox->append(*labelWidget);

      if (dynamic_cast<Gtk::Entry*>(&editor) != nullptr)
      {
        editor.set_hexpand(true);
      }

      hbox->append(editor);
      return hbox;
    }
  } // namespace

  void LayoutEditorDialog::addSectionTitle(std::string_view text)
  {
    auto* const label = Gtk::make_managed<Gtk::Label>(std::format("<b>{}</b>", text));
    label->set_use_markup(true);
    label->set_halign(Gtk::Align::START);
    label->add_css_class("ao-layout-editor-section-title");
    _propertiesBox.append(*label);
  }

  Gtk::Widget* LayoutEditorDialog::renderIdSection(LayoutNode* node)
  {
    auto* const hbox = Gtk::make_managed<Gtk::Box>(Gtk::Orientation::HORIZONTAL, 10);

    auto* const label = Gtk::make_managed<Gtk::Label>(gtkText(_textCatalog, SharedMessageId::LayoutId));
    label->set_halign(Gtk::Align::START);
    label->set_size_request(100, -1);

    auto* const entry = Gtk::make_managed<Gtk::Entry>();
    entry->set_text(node->id);
    entry->set_hexpand(true);
    entry->add_css_class("flat-entry");

    entry->signal_changed().connect(
      [this, node, entry]
      {
        auto const newId = std::string{entry->get_text().raw()};

        if (node->id == newId)
        {
          return;
        }

        node->id = newId;
        markEdited();

        if (_tabTitleWithFallback != nullptr)
        {
          auto id = newId;

          if (id.empty() && node->type == "template")
          {
            auto const preparedRes = prepareLayout(_document, _limits);
            id = effectiveNode(_document, preparedRes, *node).id;
          }

          _tabTitleWithFallback->set_placeholder_text(defaultTabTitle(id));
        }

        if (auto const row = _treeView.get_selection()->get_selected(); row)
        {
          auto const optComponentSchema = _registry.schema().component(node->type);
          auto displayName = Glib::ustring{node->id};

          if (displayName.empty())
          {
            displayName = optComponentSchema ? layoutEditorVocabularyText(_textCatalog, optComponentSchema->displayName)
                                             : node->type;
          }

          row->set_value(_columns.displayName, displayName);
        }

        scheduleDebouncedPreview();
      });

    hbox->append(*label);
    hbox->append(*entry);
    return hbox;
  }

  Gtk::Widget* LayoutEditorDialog::renderBoolEditor(LayoutNode* node,
                                                    PropertySchema const& prop,
                                                    LayoutValue const& currentVal,
                                                    bool isLayoutProp)
  {
    auto* const check = Gtk::make_managed<Gtk::Switch>();
    check->set_halign(Gtk::Align::END);
    check->set_hexpand(true);
    check->set_active(currentVal.asBool());
    check->property_active().signal_changed().connect(
      [this, node, prop, check, isLayoutProp]
      { applyPropertyChange(node, prop.name, LayoutValue{check->get_active()}, isLayoutProp); });
    return createPropertyRow(layoutEditorVocabularyText(_textCatalog, prop.label), *check);
  }

  Gtk::Widget* LayoutEditorDialog::renderIntEditor(LayoutNode* node,
                                                   PropertySchema const& prop,
                                                   LayoutValue const& currentVal,
                                                   bool isLayoutProp)
  {
    auto* const spin = Gtk::make_managed<Gtk::SpinButton>(
      Gtk::Adjustment::create(static_cast<double>(currentVal.asInt()), -9999, 9999, 1));
    spin->set_halign(Gtk::Align::END);
    spin->set_hexpand(true);
    spin->signal_value_changed().connect(
      [this, node, prop, spin, isLayoutProp]
      {
        applyPropertyChange(
          node, prop.name, LayoutValue{static_cast<std::int64_t>(spin->get_value_as_int())}, isLayoutProp);
      });
    return createPropertyRow(layoutEditorVocabularyText(_textCatalog, prop.label), *spin);
  }

  void LayoutEditorDialog::populateActionComboBox(Gtk::ComboBoxText* combo)
  {
    combo->append("none", gtkText(_textCatalog, SharedMessageId::LayoutNone));

    for (auto const& actionSchema : _actionRegistry.actions())
    {
      auto label = std::string{actionSchema.id};
      auto caps = std::vector<std::string>{};

      if (actionSchema.supports(ActionCapability::RequiresAnchor))
      {
        caps.emplace_back(gtkText(_textCatalog, SharedMessageId::LayoutCapabilityAnchor));
      }

      if (actionSchema.supports(ActionCapability::PresentsMenu))
      {
        caps.emplace_back(gtkText(_textCatalog, SharedMessageId::LayoutCapabilityMenu));
      }

      if (!caps.empty())
      {
        label += " [";

        for (std::size_t i = 0; i < caps.size(); ++i)
        {
          label += caps[i];

          if (i + 1 < caps.size())
          {
            label += ", ";
          }
        }

        label += ']';
      }

      combo->append(actionSchema.id, label);
    }
  }

  Gtk::Widget* LayoutEditorDialog::renderEnumEditor(LayoutNode* node,
                                                    PropertySchema const& prop,
                                                    LayoutValue const& currentVal,
                                                    bool isLayoutProp)
  {
    auto* const combo = Gtk::make_managed<Gtk::ComboBoxText>();
    combo->set_halign(Gtk::Align::END);
    combo->set_hexpand(true);

    if (prop.optActionSlot)
    {
      populateActionComboBox(combo);
    }
    else
    {
      for (auto const& val : prop.enumValues)
      {
        combo->append(val, layoutEditorVocabularyText(_textCatalog, val));
      }
    }

    auto const currentStr = currentVal.asString();
    combo->set_active_id(currentStr);

    bool const isUnknown = (combo->get_active_row_number() == -1);

    combo->signal_changed().connect(
      [this, node, prop, combo, isLayoutProp]
      { applyPropertyChange(node, prop.name, LayoutValue{combo->get_active_id().raw()}, isLayoutProp); });

    auto* const rowBox = createPropertyRow(layoutEditorVocabularyText(_textCatalog, prop.label), *combo);

    if (isUnknown && prop.optActionSlot && currentStr != "none" && !currentStr.empty())
    {
      auto* const warning = Gtk::make_managed<Gtk::Label>();
      warning->add_css_class("error");

      auto const message =
        i18n::requiredFormat(_textCatalog, GtkMessageId::LayoutUnknownId, {{"id", diagnosticText(currentStr)}});
      warning->set_markup(
        std::format("<span color='red' weight='bold'>{}</span>", Glib::Markup::escape_text(message).raw()));
      rowBox->append(*warning);
    }

    return rowBox;
  }

  Gtk::Widget* LayoutEditorDialog::renderStringEditor(LayoutNode* node,
                                                      LayoutNode const& effective,
                                                      PropertySchema const& prop,
                                                      LayoutValue const& currentVal,
                                                      bool isLayoutProp)
  {
    auto* const entry = Gtk::make_managed<Gtk::Entry>();
    entry->set_text(currentVal.asString());
    entry->set_hexpand(true);
    entry->add_css_class("flat-entry");

    if (isLayoutProp && prop.name == "title" && !effective.layout.contains(prop.name))
    {
      _tabTitleWithFallback = entry;
      entry->set_placeholder_text(defaultTabTitle(effective.id));
    }

    entry->signal_changed().connect(
      [this, node, prop, entry, isLayoutProp]
      {
        if (entry == _tabTitleWithFallback)
        {
          _tabTitleWithFallback = nullptr;
          entry->set_placeholder_text("");
        }

        applyPropertyChange(node, prop.name, LayoutValue{entry->get_text().raw()}, isLayoutProp);
      });

    return createPropertyRow(layoutEditorVocabularyText(_textCatalog, prop.label), *entry);
  }

  Gtk::Widget* LayoutEditorDialog::renderPropertyEditor(LayoutNode* node,
                                                        LayoutNode const& effective,
                                                        PropertySchema const& prop,
                                                        bool isLayoutProp)
  {
    auto const& propertyMap = isLayoutProp ? effective.layout : effective.props;
    auto const it = propertyMap.find(prop.name);
    auto const& currentVal = it == propertyMap.end() ? prop.defaultValue : it->second;

    switch (prop.kind)
    {
      case PropertyKind::Bool: return renderBoolEditor(node, prop, currentVal, isLayoutProp);
      case PropertyKind::Int: return renderIntEditor(node, prop, currentVal, isLayoutProp);
      case PropertyKind::Enum: return renderEnumEditor(node, prop, currentVal, isLayoutProp);
      case PropertyKind::String: return renderStringEditor(node, effective, prop, currentVal, isLayoutProp);
      default:
      {
        auto* const placeholder =
          Gtk::make_managed<Gtk::Label>(gtkText(_textCatalog, GtkMessageId::LayoutUnsupportedEditor));
        return createPropertyRow(layoutEditorVocabularyText(_textCatalog, prop.label), *placeholder);
      }
    }
  }

  void LayoutEditorDialog::updatePropertiesPanel(LayoutNode* node)
  {
    _tabTitleWithFallback = nullptr;

    while (auto* child = _propertiesBox.get_first_child())
    {
      _propertiesBox.remove(*child);
    }

    _btnWrap.set_sensitive(node != nullptr && node != &_document.root);

    if (node == nullptr)
    {
      _btnAdd.set_sensitive(false);
      auto* const label = Gtk::make_managed<Gtk::Label>(gtkText(_textCatalog, GtkMessageId::LayoutNoSelection));
      _propertiesBox.append(*label);
      return;
    }

    auto const preparedRes = prepareLayout(_document, _limits);
    auto const& effective = effectiveNode(_document, preparedRes, *node);
    auto* const titleLabel = Gtk::make_managed<Gtk::Label>(
      std::format("<b>{}</b>", Glib::Markup::escape_text(diagnosticText(effective.type)).raw()));
    titleLabel->set_use_markup(true);
    titleLabel->set_halign(Gtk::Align::START);
    _propertiesBox.append(*titleLabel);

    _propertiesBox.append(*Gtk::make_managed<Gtk::Separator>());

    auto const optComponentSchema = _registry.schema().component(effective.type);
    _btnAdd.set_sensitive(canAddChild(optComponentSchema, effective));

    auto const appendToListBox = [&](Gtk::ListBox* list, Gtk::Widget* rowContent)
    {
      if (!rowContent)
      {
        return;
      }

      auto* row = Gtk::make_managed<Gtk::ListBoxRow>();
      rowContent->set_margin(4);
      row->set_child(*rowContent);
      row->set_activatable(false);
      row->set_selectable(false);
      list->append(*row);
    };

    addSectionTitle(gtkText(_textCatalog, GtkMessageId::LayoutGeneral));
    auto* const generalList = Gtk::make_managed<Gtk::ListBox>();
    generalList->add_css_class("ao-boxed-list");

    appendToListBox(generalList, renderIdSection(node));

    if (optComponentSchema && !optComponentSchema->properties.empty())
    {
      for (auto const& prop : optComponentSchema->properties)
      {
        appendToListBox(generalList, renderPropertyEditor(node, effective, prop, false));
      }
    }

    _propertiesBox.append(*generalList);

    {
      auto layoutProps = optComponentSchema && !hasChildPlacement(effective.type) ? optComponentSchema->layoutProperties
                                                                                  : std::vector<PropertySchema>{};

      if (auto const* parent = findParentOf(&_document.root, node); parent != nullptr)
      {
        auto const& parentType = effectiveNode(_document, preparedRes, *parent).type;

        auto const optParent = hasChildPlacement(parentType) ? _registry.schema().component(parentType) : std::nullopt;

        if (optParent)
        {
          layoutProps.append_range(optParent->layoutProperties);
        }
      }

      auto const addCommon = [&](PropertySchema prop)
      {
        if (!std::ranges::contains(layoutProps, prop.name, &PropertySchema::name))
        {
          layoutProps.push_back(prop);
        }
      };

      addCommon({
        .name = "hexpand",
        .kind = PropertyKind::Bool,
        .label = "Expand Horizontal",
        .defaultValue = LayoutValue{false},
      });
      addCommon({
        .name = "vexpand",
        .kind = PropertyKind::Bool,
        .label = "Expand Vertical",
        .defaultValue = LayoutValue{false},
      });
      addCommon({
        .name = "halign",
        .kind = PropertyKind::Enum,
        .label = "Horizontal Align",
        .defaultValue = LayoutValue{std::string{"fill"}},
        .enumValues = {"fill", "start", "end", "center"},
      });
      addCommon({
        .name = "valign",
        .kind = PropertyKind::Enum,
        .label = "Vertical Align",
        .defaultValue = LayoutValue{std::string{"fill"}},
        .enumValues = {"fill", "start", "end", "center"},
      });
      addCommon({
        .name = "widthRequest",
        .kind = PropertyKind::Int,
        .label = "Width Request",
        .defaultValue = LayoutValue{static_cast<std::int64_t>(-1)},
      });
      addCommon({
        .name = "heightRequest",
        .kind = PropertyKind::Int,
        .label = "Height Request",
        .defaultValue = LayoutValue{static_cast<std::int64_t>(-1)},
      });

      addSectionTitle(gtkText(_textCatalog, SharedMessageId::LayoutProperties));
      auto* const layoutList = Gtk::make_managed<Gtk::ListBox>();
      layoutList->add_css_class("ao-boxed-list");

      for (auto const& prop : layoutProps)
      {
        appendToListBox(layoutList, renderPropertyEditor(node, effective, prop, true));
      }

      _propertiesBox.append(*layoutList);
    }

    if (!optComponentSchema)
    {
      auto* const label = Gtk::make_managed<Gtk::Label>(
        std::format("<i>{}</i>",
                    Glib::Markup::escape_text(Glib::ustring{gtkText(_textCatalog, GtkMessageId::LayoutNoDescriptor)})));
      label->set_use_markup(true);
      label->set_halign(Gtk::Align::START);
      label->add_css_class("ao-layout-editor-section-title");
      _propertiesBox.append(*label);
    }
  }
} // namespace ao::gtk::layout::editor
