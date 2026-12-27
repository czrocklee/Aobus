// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "linux-gtk/app/ShellLayoutCollaborators.h"
#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/document/LayoutPresets.h"
#include "linux-gtk/layout/editor/LayoutEditorDialog.h"
#include "linux-gtk/layout/runtime/ActionRegistry.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutRuntime.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include "linux-gtk/test/layout/LayoutTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/uimodel/playback/output/OutputDeviceIntent.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <gtkmm/application.h>
#include <gtkmm/button.h>
#include <gtkmm/comboboxtext.h>
#include <gtkmm/dialog.h>
#include <gtkmm/entry.h>
#include <gtkmm/label.h>
#include <gtkmm/spinbutton.h>
#include <gtkmm/treeview.h>
#include <gtkmm/widget.h>
#include <gtkmm/window.h>
#include <sigc++/signal.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::gtk::layout::editor::test
{
  using namespace uimodel;
  using ao::gtk::layout::test::encodedLayout;
  using ao::gtk::layout::test::preparedLayout;
  using ao::gtk::test::collectAll;
  using ao::gtk::test::emitClicked;
  using ao::gtk::test::findLabelByText;
  using ao::gtk::test::findWidget;

  namespace
  {
    void selectPath(LayoutEditorDialog& dialog, char const* path)
    {
      CAPTURE(path);
      auto* const tree = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(tree != nullptr);
      auto const selectionPtr = tree->get_selection();
      auto const row = Gtk::TreeModel::Path{path};
      selectionPtr->select(row);
      REQUIRE(selectionPtr->is_selected(row));
    }

    template<typename Editor>
    Editor& requirePropertyEditor(LayoutEditorDialog& dialog, char const* name)
    {
      CAPTURE(name);
      auto* const label = findLabelByText(dialog, name);
      REQUIRE(label != nullptr);
      auto* const editor = dynamic_cast<Editor*>(label->get_next_sibling());
      REQUIRE(editor != nullptr);
      return *editor;
    }
  } // namespace

  TEST_CASE("LayoutEditorDialog - renders and edits the current layout document")
  {
    auto const appPtr = Gtk::Application::create("io.github.aobus.layout_editor_test");

    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = ao::gtk::test::makeRuntime(tempDir);
    auto const& textCatalog = ao::test::englishMessageCatalog();

    auto registry = ComponentRegistry{};
    registerStandardComponents(registry,
                               ownerPtr->runtime(),
                               uimodel::LibraryEditing{ownerPtr->libraryCommands()},
                               ShellLayoutCollaborators{
                                 .textCatalog = textCatalog,
                                 .outputDeviceIntent = uimodel::OutputDeviceIntent::discarded(),
                               });
    auto const actionRegistry = ActionRegistry{registry.schema()};

    auto window = Gtk::Window{};
    auto const doc = makeDefaultLayout();
    auto const stubLoader = [](std::string_view) { return uimodel::LayoutDocument{}; };

    SECTION("Dialog initializes selectors and tree")
    {
      auto dialogPtr = std::make_unique<LayoutEditorDialog>(
        window, registry, actionRegistry, textCatalog, doc, "classic", "modern", stubLoader);

      CHECK(dialogPtr->selectedPresetId() == "classic");
      CHECK(dialogPtr->selectedThemeId() == "modern");

      auto* const treeView = findWidget<Gtk::TreeView>(*dialogPtr);
      REQUIRE(treeView != nullptr);
      auto const modelPtr = treeView->get_model();
      REQUIRE(modelPtr);
      REQUIRE(!modelPtr->children().empty());
      dialogPtr->close();
    }

    SECTION("document returns the initial document on construction")
    {
      auto dialogPtr = std::make_unique<LayoutEditorDialog>(
        window, registry, actionRegistry, textCatalog, doc, "classic", "modern", stubLoader);
      auto const& returned = dialogPtr->document();
      auto const optExpected = encodedLayout(doc);
      auto const optActual = encodedLayout(returned);

      REQUIRE(optExpected);
      REQUIRE(optActual);
      CHECK(*optActual == *optExpected);

      dialogPtr->close();
    }

    SECTION("invalid save does not emit save request")
    {
      auto invalidDoc = LayoutDocument{};
      invalidDoc.root.type = "actionButton";
      invalidDoc.root.props["primaryAction"] = LayoutValue{std::string{"this.does.not.exist"}};

      auto dialog =
        LayoutEditorDialog{window, registry, actionRegistry, textCatalog, invalidDoc, "classic", "modern", stubLoader};

      std::int32_t saveCount = 0;
      dialog.signalSaveRequest().connect(
        [&](LayoutSaveResult const&)
        {
          ++saveCount;
          return Result<>{};
        });

      dialog.response(Gtk::ResponseType::OK);

      CHECK(saveCount == 0);
      dialog.close();
    }

    SECTION("over-budget save does not emit save request")
    {
      auto overBudget = LayoutDocument{};
      overBudget.root.type = "box";
      overBudget.root.children.push_back(LayoutNode{.type = "spacer"});
      auto limits = LayoutDocumentLimits{};
      limits.authored.maxEntries = 1;

      auto dialog = LayoutEditorDialog{window,
                                       registry,
                                       actionRegistry,
                                       textCatalog,
                                       overBudget,
                                       "classic",
                                       "modern",
                                       stubLoader,
                                       PreviewSchedulerFn{},
                                       limits};
      std::int32_t saveCount = 0;
      dialog.signalSaveRequest().connect(
        [&](LayoutSaveResult const&)
        {
          ++saveCount;
          return Result<>{};
        });

      dialog.response(Gtk::ResponseType::OK);

      CHECK(saveCount == 0);
      dialog.close();
    }

    SECTION("signalApplyPreview is emitted on document changes")
    {
      auto dialogPtr = std::make_unique<LayoutEditorDialog>(
        window, registry, actionRegistry, textCatalog, doc, "classic", "modern", stubLoader);
      auto previews = std::vector<LayoutDocument>{};

      dialogPtr->signalApplyPreview().connect([&](LayoutDocument const& preview) { previews.push_back(preview); });

      auto* const treeView = findWidget<Gtk::TreeView>(*dialogPtr);
      REQUIRE(treeView != nullptr);

      if (auto const modelPtr = treeView->get_model(); modelPtr && !modelPtr->children().empty())
      {
        treeView->get_selection()->select(modelPtr->children().begin());
      }

      CHECK(dialogPtr->activate_action("editor.add_spacer"));

      REQUIRE(previews.size() == 1);
      auto const optExpected = encodedLayout(dialogPtr->document());
      auto const optActual = encodedLayout(previews.front());
      REQUIRE(optExpected);
      REQUIRE(optActual);
      CHECK(*optActual == *optExpected);

      dialogPtr->close();
    }

    SECTION("setting Position to -1 clears the fixed split size without losing its percentage")
    {
      auto split = LayoutDocument{};
      split.root.type = "split";
      split.root.props["initialPositionPercent"] = LayoutValue{0.25};
      split.root.props["position"] = LayoutValue{std::int64_t{200}};
      split.root.children = {LayoutNode{.type = "spacer"}, LayoutNode{.type = "spacer"}};
      auto dialog =
        LayoutEditorDialog{window, registry, actionRegistry, textCatalog, split, "classic", "modern", stubLoader};
      selectPath(dialog, "0");
      auto& position = requirePropertyEditor<Gtk::SpinButton>(dialog, "Position");
      REQUIRE(position.get_value_as_int() == 200);
      position.set_value(-1);
      CHECK(dialog.document().root.propertyOr<std::int64_t>("position", 0) == -1);
      CHECK(dialog.document().root.propertyOr<double>("initialPositionPercent", 0.0) == 0.25);
      dialog.close();
    }

    SECTION("added components receive unique ids")
    {
      auto dialog =
        LayoutEditorDialog{window, registry, actionRegistry, textCatalog, doc, "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);

      auto const selectRoot = [treeView]
      {
        if (auto const modelPtr = treeView->get_model(); modelPtr && !modelPtr->children().empty())
        {
          treeView->get_selection()->select(modelPtr->children().begin());
        }
      };

      auto const initialCount = dialog.document().root.children.size();

      selectRoot();
      CHECK(dialog.activate_action("editor.add_spacer"));
      selectRoot();
      CHECK(dialog.activate_action("editor.add_spacer"));

      REQUIRE(dialog.document().root.children.size() == initialCount + 2);
      auto const& firstAdded = dialog.document().root.children[initialCount];
      auto const& secondAdded = dialog.document().root.children[initialCount + 1];
      CHECK(firstAdded.id == "spacer-new");
      CHECK(secondAdded.id == "spacer-new-2");

      dialog.close();
    }

    SECTION("duplicate stateful ids prevent save")
    {
      auto duplicateDoc = LayoutDocument{};
      duplicateDoc.root.type = "box";
      duplicateDoc.root.children = {
        LayoutNode{.id = "shared-split", .type = "split"},
        LayoutNode{.id = "shared-split", .type = "collapsibleSplit"},
      };

      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, duplicateDoc, "classic", "modern", stubLoader};

      std::int32_t saveCount = 0;
      dialog.signalSaveRequest().connect(
        [&](LayoutSaveResult const&)
        {
          ++saveCount;
          return Result<>{};
        });

      dialog.response(Gtk::ResponseType::OK);

      CHECK(saveCount == 0);
      dialog.close();
    }

    SECTION("the Classic split already has both children from its template")
    {
      auto dialog =
        LayoutEditorDialog{window, registry, actionRegistry, textCatalog, doc, "classic", "modern", stubLoader};
      selectPath(dialog, "0:3");
      auto const& split = dialog.document().root.children.at(3);
      REQUIRE(split.id == "main-paned");
      REQUIRE(split.type == "template");
      REQUIRE(dialog.activate_action("editor.add_spacer"));
      CHECK(split.children.empty());
      CHECK(findLabelByText(dialog, "split") != nullptr);
      auto& orientation = requirePropertyEditor<Gtk::ComboBoxText>(dialog, "Orientation");
      REQUIRE(orientation.get_active_id() == "horizontal");
      orientation.set_active_id("vertical");
      CHECK(split.propertyOr<std::string>("orientation", "") == "vertical");
      auto const& definition = dialog.document().templates.at("app.defaultMainPaned");
      CHECK(definition.propertyOr<std::string>("orientation", "") == "horizontal");
    }

    SECTION("wrapping an inherited slot keeps appended templates and the explicit tooltip editable within budget")
    {
      auto const reference = [](std::string id)
      { return LayoutNode{.type = "template", .props = {{"templateId", LayoutValue{std::move(id)}}}}; };
      auto layout = LayoutDocument{.root = LayoutNode{.type = "centerBox"}};
      auto& panel = layout.templates["panel"];
      panel.type = "box";
      panel.layout["slot"] = LayoutValue{"center"};
      panel.children.push_back(reference("header"));
      layout.templates["header"].type = "separator";
      layout.templates["tip"].type = "playback.image";
      auto& shared = layout.templates["shared"];
      shared.type = "box";
      constexpr auto kLabelBytes = std::size_t{8} * 1024;
      constexpr auto kUses = (LayoutDocumentLimits::kDefaultMaxAuthoredValueBytes / kLabelBytes) + 1;
      shared.children.emplace_back(LayoutNode{.type = "label"}).props["text"] =
        LayoutValue{std::string(kLabelBytes, 'x')};
      auto& use = layout.root.children.emplace_back(reference("panel"));
      use.children.assign(kUses, reference("shared"));
      use.optTooltip = BoxedLayoutNode{reference("tip")};
      REQUIRE(prepareLayout(layout));
      auto dialog =
        LayoutEditorDialog{window, registry, actionRegistry, textCatalog, layout, "classic", "modern", stubLoader};
      selectPath(dialog, "0:0");
      REQUIRE(dialog.activate_action("editor.wrap_box"));
      auto const& wrapper = dialog.document().root.children.at(0);
      REQUIRE(wrapper.type == "box");
      CHECK(wrapper.layoutOr<std::string>("slot", "") == "center");
      REQUIRE(wrapper.children.size() == 1);
      auto const& child = wrapper.children.front();
      REQUIRE(child.children.size() == use.children.size() + 1);
      CHECK(child.children.front().type == "separator");
      REQUIRE(child.optTooltip);
      REQUIRE(child.optTooltip->nodePtr);
      CHECK(child.optTooltip->nodePtr->type == "template");
      auto const optEncoded = encodedLayout(dialog.document());
      REQUIRE(optEncoded);
      CHECK(optEncoded->size() < LayoutDocumentLimits::kDefaultMaxFileBytes);

      auto edited = dialog.document();
      edited.templates.at("shared").children.front().props["text"] = LayoutValue{"Updated"};
      edited.templates.at("tip").props["forceSquare"] = LayoutValue{true};
      auto const prepared = preparedLayout(edited);
      auto const& expanded = prepared.effectiveRoot().children.at(0).children.at(0);
      REQUIRE(expanded.children.size() == use.children.size() + 1);
      CHECK(expanded.children.front().type == "separator");

      for (std::size_t i = 1; i < expanded.children.size(); ++i)
      {
        CHECK(expanded.children.at(i).children.at(0).propertyOr<std::string>("text", "") == "Updated");
      }

      REQUIRE(expanded.optTooltip);
      REQUIRE(expanded.optTooltip->nodePtr);
      CHECK(expanded.optTooltip->nodePtr->propertyOr<bool>("forceSquare", false));
    }

    SECTION("wrapped nodes receive a unique container id")
    {
      auto dialog =
        LayoutEditorDialog{window, registry, actionRegistry, textCatalog, doc, "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      auto const modelPtr = treeView->get_model();
      REQUIRE(modelPtr);
      REQUIRE(!modelPtr->children().empty());

      auto const rootRow = *modelPtr->children().begin();
      REQUIRE(!rootRow.children().empty());
      treeView->get_selection()->select(rootRow.children().begin());

      auto const originalFirstChildId = dialog.document().root.children.front().id;
      CHECK(dialog.activate_action("editor.wrap_box"));

      auto const& wrapper = dialog.document().root.children.front();
      CHECK(wrapper.id == "box-wrap");
      REQUIRE(wrapper.children.size() == 1);
      CHECK(wrapper.children.front().id == originalFirstChildId);

      dialog.close();
    }
  }

  TEST_CASE("LayoutEditorDialog - destruction cancels a pending property preview")
  {
    auto const appPtr = Gtk::Application::create("io.github.aobus.layout_editor_preview_lifetime_test");
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = ao::gtk::test::makeRuntime(tempDir);
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto registry = ComponentRegistry{};
    registerStandardComponents(registry,
                               ownerPtr->runtime(),
                               uimodel::LibraryEditing{ownerPtr->libraryCommands()},
                               ShellLayoutCollaborators{
                                 .textCatalog = textCatalog,
                                 .outputDeviceIntent = uimodel::OutputDeviceIntent::discarded(),
                               });
    auto const actionRegistry = ActionRegistry{registry.schema()};
    auto window = Gtk::Window{};
    auto const doc = makeDefaultLayout();
    auto const stubLoader = [](std::string_view) { return uimodel::LayoutDocument{}; };
    std::int32_t previewCount = 0;
    std::int32_t scheduledPreviewCount = 0;
    auto manualScheduler = sigc::signal<bool()>{};

    {
      auto const scheduler = [&](std::function<bool()> callback)
      {
        ++scheduledPreviewCount;
        return manualScheduler.connect(std::move(callback));
      };
      auto dialogPtr = std::make_unique<LayoutEditorDialog>(
        window, registry, actionRegistry, textCatalog, doc, "classic", "modern", stubLoader, scheduler);
      dialogPtr->signalApplyPreview().connect([&](LayoutDocument const&) { ++previewCount; });

      auto* const treeView = findWidget<Gtk::TreeView>(*dialogPtr);
      REQUIRE(treeView != nullptr);
      auto const modelPtr = treeView->get_model();
      REQUIRE(modelPtr);
      REQUIRE(!modelPtr->children().empty());
      treeView->get_selection()->select(modelPtr->children().begin());

      auto const spinButtons = ao::gtk::test::collectAll<Gtk::SpinButton>(*dialogPtr);
      REQUIRE(!spinButtons.empty());
      spinButtons.front()->set_value(spinButtons.front()->get_value() + 1.0);
      REQUIRE(scheduledPreviewCount == 1);
      CHECK(previewCount == 0);
    }

    manualScheduler.emit();
    CHECK(previewCount == 0);
  }

  namespace
  {
    // The first store column mirrors the row's node id when the node has one.
    void selectRowByNodeName(Gtk::TreeView& treeView, std::string_view nodeName)
    {
      auto const modelPtr = treeView.get_model();
      REQUIRE(modelPtr);

      auto const visit = [&](auto const& self, Gtk::TreeModel::ConstChildren const& rows) -> bool
      {
        for (auto rowIt = rows.begin(); rowIt != rows.end(); ++rowIt)
        {
          auto displayName = Glib::ustring{};
          (*rowIt).get_value(0, displayName);

          if (displayName.raw() == nodeName)
          {
            treeView.get_selection()->select(rowIt);
            return true;
          }

          if (self(self, (*rowIt).children()))
          {
            return true;
          }
        }

        return false;
      };

      REQUIRE(visit(visit, modelPtr->children()));
    }

    std::string selectedRowName(Gtk::TreeView& treeView)
    {
      auto const selectedIt = treeView.get_selection()->get_selected();
      REQUIRE(selectedIt);
      auto displayName = Glib::ustring{};
      (*selectedIt).get_value(0, displayName);
      return displayName.raw();
    }

    void emitToolbarClick(LayoutEditorDialog& dialog, std::string_view tooltip)
    {
      Gtk::Button* button = nullptr;

      for (auto* const candidate : collectAll<Gtk::Button>(dialog))
      {
        if (candidate->get_tooltip_text().raw() == tooltip)
        {
          button = candidate;
        }
      }

      REQUIRE(button != nullptr);
      emitClicked(*button);
    }

    std::vector<std::string> childIds(LayoutEditorDialog const& dialog)
    {
      auto ids = std::vector<std::string>{};

      for (auto const& child : dialog.document().root.children)
      {
        ids.push_back(child.id);
      }

      return ids;
    }

    std::vector<std::string> nodeChildIds(uimodel::LayoutNode const& node)
    {
      auto ids = std::vector<std::string>{};

      for (auto const& child : node.children)
      {
        ids.push_back(child.id);
      }

      return ids;
    }

    std::string selectedNodeId(LayoutEditorDialog& dialog)
    {
      // The properties panel renders the selected node's id in its first entry.
      auto const entries = collectAll<Gtk::Entry>(dialog);
      REQUIRE(!entries.empty());
      return entries.front()->get_text().raw();
    }
  } // namespace

  TEST_CASE("LayoutEditorDialog - placement follows the immediate parent through template references and wraps")
  {
    auto const appPtr = Gtk::Application::create("io.github.aobus.layout_editor_placement_test");
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto registry = ComponentRegistry{};
    registerContainerComponents(registry, textCatalog);
    auto const actionRegistry = ActionRegistry{registry.schema()};
    auto window = Gtk::Window{};
    auto const stubLoader = [](std::string_view) { return LayoutDocument{}; };
    auto doc = LayoutDocument{.root = LayoutNode{.id = "pages", .type = "template"}};
    doc.root.props["templateId"] = LayoutValue{"container"};
    auto& container = doc.templates["container"];
    auto const openDialog = [&](LayoutDocumentLimits limits = {}) -> LayoutEditorDialog
    { return {window, registry, actionRegistry, textCatalog, doc, "classic", "modern", stubLoader, {}, limits}; };

    SECTION("an over-budget draft rejects structural edits until its ID is repaired")
    {
      doc.root = LayoutNode{.id = std::string(128, 'a'), .type = "centerBox"};
      container.type = "spacer";
      container.layout["slot"] = LayoutValue{"center"};
      doc.root.children.emplace_back(LayoutNode{.type = "template"}).props["templateId"] = LayoutValue{"container"};
      auto limits = LayoutDocumentLimits{};
      limits.effective.maxValueBytes = 64;
      auto const preparedRes = prepareLayout(doc, limits);
      REQUIRE_FALSE(preparedRes);
      auto const optOriginal = encodedLayout(doc);
      REQUIRE(optOriginal);
      auto dialog = openDialog(limits);
      std::int32_t previews = 0;
      dialog.signalApplyPreview().connect([&](LayoutDocument const&) { ++previews; });

      auto const rejectAndRetry = [&](char const* path, char const* action)
      {
        selectPath(dialog, path);
        REQUIRE(dialog.activate_action(action));
        CHECK(previews == 0);
        CHECK(encodedLayout(dialog.document()) == optOriginal);
        REQUIRE(std::ranges::any_of(collectAll<Gtk::Label>(dialog),
                                    [&](auto* label)
                                    {
                                      auto const text = label->get_text();
                                      return label->get_visible() && text.raw().contains("classic") &&
                                             text.raw().contains(preparedRes.error().message);
                                    }));

        selectPath(dialog, "0");
        auto& id = requirePropertyEditor<Gtk::Entry>(dialog, "ID");
        REQUIRE(id.get_text().raw() == doc.root.id);
        id.set_text("fixed");
        selectPath(dialog, path);
        REQUIRE(dialog.activate_action(action));
        REQUIRE(previews == 1);
      };

      SECTION("Add must not reuse the inherited slot")
      {
        rejectAndRetry("0", "editor.add_spacer");
        REQUIRE(dialog.document().root.children.size() == 2);
        CHECK(dialog.document().root.children.back().layoutOr<std::string>("slot", "") == "start");
      }

      SECTION("Wrap must not strand the inherited slot inside the wrapper")
      {
        rejectAndRetry("0:0", "editor.wrap_box");
        auto const& wrapper = dialog.document().root.children.at(0);
        REQUIRE(wrapper.type == "box");
        CHECK(wrapper.layoutOr<std::string>("slot", "") == "center");
        CHECK_FALSE(wrapper.children.at(0).layout.contains("slot"));
      }
    }

    SECTION("the first edit over the limit cannot replace a tab reference or insert a row")
    {
      container.type = "tabs";
      auto& item = doc.templates["page"];
      item.type = "spacer";
      item.layout["title"] = LayoutValue{"Albums"};
      doc.root.children.emplace_back(LayoutNode{.type = "template"}).props["templateId"] = LayoutValue{"page"};
      auto limits = LayoutDocumentLimits{};
      limits.effective.maxEntries = 3;
      REQUIRE(prepareLayout(doc, limits));
      auto const optOriginal = encodedLayout(doc);
      REQUIRE(optOriginal);
      auto dialog = openDialog(limits);
      selectPath(dialog, "0:0");
      REQUIRE(dialog.activate_action("editor.wrap_box"));
      CHECK(encodedLayout(dialog.document()) == optOriginal);
      selectPath(dialog, "0");
      REQUIRE(dialog.activate_action("editor.add_spacer"));
      CHECK(encodedLayout(dialog.document()) == optOriginal);

      selectPath(dialog, "0:0");
      requirePropertyEditor<Gtk::Entry>(dialog, "ID").set_text("retained-page");
      CHECK(dialog.document().root.children.at(0).id == "retained-page");
    }

    SECTION("a split draft still accepts Add and Wrap while missing a required child")
    {
      container.type = "split";
      doc.root.children.emplace_back(LayoutNode{.type = "spacer"});
      auto dialog = openDialog();
      selectPath(dialog, "0:0");
      REQUIRE(dialog.activate_action("editor.wrap_box"));
      CHECK(dialog.document().root.children.at(0).type == "box");
      selectPath(dialog, "0");
      REQUIRE(dialog.activate_action("editor.add_spacer"));
      REQUIRE(dialog.document().root.children.size() == 2);
      CHECK(dialog.document().root.children.back().type == "spacer");
    }

    SECTION("adding to a Center Box avoids slots occupied by inherited and appended children")
    {
      container.type = "centerBox";
      container.children.emplace_back(LayoutNode{.type = "spacer"}).layout["slot"] = LayoutValue{"center"};
      doc.root.children.emplace_back(LayoutNode{.type = "spacer"}).layout["slot"] = LayoutValue{"start"};
      auto dialog = openDialog();
      selectPath(dialog, "0");
      REQUIRE(dialog.activate_action("editor.add_spacer"));
      auto const& children = dialog.document().root.children;
      REQUIRE(children.size() == 2);
      CHECK(children.back().layoutOr<std::string>("slot", "") == "end");
      REQUIRE(findLabelByText(dialog, "Slot") != nullptr);
    }

    SECTION("an ordinary Center Box reserves slots inherited by its children")
    {
      doc.root = LayoutNode{.type = "centerBox"};
      container.type = "spacer";
      container.layout["slot"] = LayoutValue{"center"};
      doc.root.children.emplace_back(LayoutNode{.type = "template"}).props["templateId"] = LayoutValue{"container"};
      auto dialog = openDialog();
      selectPath(dialog, "0");
      REQUIRE(dialog.activate_action("editor.add_spacer"));
      auto const& children = dialog.document().root.children;
      REQUIRE(children.size() == 2);
      CHECK(children.back().layoutOr<std::string>("slot", "") == "start");
    }

    SECTION("moving an inherited slot leaves the template and its other use alone")
    {
      container.type = "centerBox";
      auto& item = doc.templates["item"];
      item.type = "spacer";
      item.layout["slot"] = LayoutValue{"start"};
      auto& first = doc.root.children.emplace_back(LayoutNode{.type = "template"});
      first.props["templateId"] = LayoutValue{"item"};
      first.layout["slot"] = LayoutValue{"end"};
      first.layout["hexpand"] = LayoutValue{true};
      auto& second = doc.root.children.emplace_back(LayoutNode{.type = "template"});
      second.props["templateId"] = LayoutValue{"item"};
      auto dialog = openDialog();
      selectPath(dialog, "0:0");
      REQUIRE(dialog.activate_action("editor.wrap_box"));
      auto const prepared = preparedLayout(dialog.document());
      auto const& children = prepared.effectiveRoot().children;
      REQUIRE(children.at(0).type == "box");
      CHECK(children.at(0).layoutOr<std::string>("slot", "") == "end");
      CHECK_FALSE(children.at(0).children.at(0).layout.contains("slot"));
      CHECK(children.at(0).children.at(0).layoutOr<bool>("hexpand", false));
      CHECK(children.at(1).layoutOr<std::string>("slot", "") == "start");
      CHECK(dialog.document().root.children.at(1).type == "template");
    }

    SECTION("wrapping keeps inherited missing and recursive template diagnostics ahead of authored children")
    {
      container.type = "tabs";
      auto& page = doc.templates["page"];
      page.type = "box";
      page.layout["title"] = LayoutValue{"Albums"};
      page.children.emplace_back(LayoutNode{.type = "template"}).props["templateId"] = LayoutValue{"missing"};
      page.children.emplace_back(LayoutNode{.type = "template"}).props["templateId"] = LayoutValue{"page"};
      auto& use = doc.root.children.emplace_back(LayoutNode{.type = "template"});
      use.props["templateId"] = LayoutValue{"page"};
      use.children.emplace_back(LayoutNode{.type = "spacer"});
      auto dialog = openDialog();
      selectPath(dialog, "0:0");
      REQUIRE(dialog.activate_action("editor.wrap_box"));
      auto const& children = dialog.document().root.children.at(0).children.at(0).children;
      REQUIRE(children.size() == 3);
      CHECK(children.at(0).type.starts_with("[TemplateError] Unknown template"));
      CHECK(children.at(1).type.starts_with("[TemplateError] Recursive template"));
      CHECK(children.at(2).type == "spacer");
    }

    SECTION("tab title placeholders reflect the effective ID only when title is absent")
    {
      container.type = "tabs";
      doc.templates["item"] = LayoutNode{.id = "Albums", .type = "spacer"};
      doc.root.children.emplace_back(LayoutNode{.type = "template"}).props["templateId"] = LayoutValue{"item"};
      doc.root.children.emplace_back(LayoutNode{.type = "spacer"});
      doc.root.children.emplace_back(LayoutNode{.id = "Tracks", .type = "spacer"}).layout["title"] = LayoutValue{""};
      auto dialog = openDialog();
      auto const titleAt = [&](char const* path) -> Gtk::Entry&
      {
        selectPath(dialog, path);
        auto& title = requirePropertyEditor<Gtk::Entry>(dialog, "Tab Title");
        CHECK(title.get_text().empty());
        return title;
      };
      CHECK(titleAt("0:1").get_placeholder_text() == "[Untitled]");
      CHECK(titleAt("0:2").get_placeholder_text().empty());
      auto& title = titleAt("0:0");
      CHECK(title.get_placeholder_text() == "Albums");
      auto& id = requirePropertyEditor<Gtk::Entry>(dialog, "ID");
      id.set_text("Artists");
      CHECK(title.get_placeholder_text() == "Artists");
      id.set_text("");
      CHECK(title.get_placeholder_text() == "Albums");
      CHECK_FALSE(dialog.document().root.children.at(0).layout.contains("title"));
      title.set_text("Custom");
      title.set_text("");
      CHECK(title.get_placeholder_text().empty());
    }

    SECTION("wrapping an untitled tab does not expose the generated wrapper id")
    {
      container.type = "tabs";
      doc.root.children.emplace_back(LayoutNode{.type = "spacer"});
      auto dialog = openDialog();
      selectPath(dialog, "0:0");
      REQUIRE(dialog.activate_action("editor.wrap_box"));
      CHECK(dialog.document().root.children.at(0).layoutOr<std::string>("title", "") == "[Untitled]");
    }

    SECTION("clearing an inherited tab icon and title overrides the template even after wrapping")
    {
      container.type = "tabs";
      auto& item = doc.templates["item"];
      item.type = "spacer";
      item.layout["title"] = LayoutValue{"Albums"};
      item.layout["icon"] = LayoutValue{"view-list-symbolic"};
      doc.root.children.emplace_back(LayoutNode{.id = "page", .type = "template"}).props["templateId"] =
        LayoutValue{"item"};
      auto dialog = openDialog();
      selectPath(dialog, "0:0");

      for (auto const* name : {"Tab Icon", "Tab Title"})
      {
        auto& entry = requirePropertyEditor<Gtk::Entry>(dialog, name);
        REQUIRE_FALSE(entry.get_text().empty());
        entry.set_text("");
      }

      auto const prepared = preparedLayout(dialog.document());
      auto const& page = prepared.effectiveRoot().children.at(0);
      CHECK(page.layoutOr<std::string>("icon", "missing").empty());
      CHECK(page.layoutOr<std::string>("title", "missing").empty());
      REQUIRE(dialog.activate_action("editor.wrap_box"));
      auto const wrapped = preparedLayout(dialog.document());
      auto const& wrapper = wrapped.effectiveRoot().children.at(0);
      REQUIRE(wrapper.type == "box");
      REQUIRE(wrapper.children.size() == 1);
      CHECK(wrapper.layoutOr<std::string>("title", "missing").empty());
      CHECK(wrapper.layoutOr<std::string>("icon", "missing").empty());
      CHECK_FALSE(wrapper.children.front().layout.contains("title"));
      CHECK_FALSE(wrapper.children.front().layout.contains("icon"));
      auto const& definition = dialog.document().templates.at("item");
      CHECK(definition.layoutOr<std::string>("title", "") == "Albums");
      CHECK(definition.layoutOr<std::string>("icon", "") == "view-list-symbolic");
    }

    SECTION("a second wrap keeps the edited tab title and icon outside and the new slot inside")
    {
      container.type = "tabs";
      auto& page = doc.root.children.emplace_back(LayoutNode{.id = "page", .type = "spacer"});
      page.layout["icon"] = LayoutValue{"view-list-symbolic"};
      auto dialog = openDialog();
      auto* const tree = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(tree != nullptr);
      selectRowByNodeName(*tree, "page");
      requirePropertyEditor<Gtk::Entry>(dialog, "Tab Title").set_text("Albums");
      REQUIRE(dialog.activate_action("editor.wrap_centerBox"));
      REQUIRE(dialog.activate_action("editor.wrap_box"));
      auto const& wrapper = dialog.document().root.children.at(0);
      REQUIRE(wrapper.type == "box");
      CHECK(wrapper.layoutOr<std::string>("title", "") == "Albums");
      CHECK(wrapper.layoutOr<std::string>("icon", "") == "view-list-symbolic");
      auto const& inner = wrapper.children.at(0);
      REQUIRE(inner.type == "centerBox");
      CHECK(inner.layout.empty());
      auto const& child = inner.children.at(0);
      CHECK(child.layoutOr<std::string>("slot", "") == "center");
      CHECK_FALSE(child.layout.contains("title"));
      CHECK_FALSE(child.layout.contains("icon"));
    }
  }

  TEST_CASE("LayoutEditorDialog - structural mutations keep the edited node selected")
  {
    auto const appPtr = Gtk::Application::create("io.github.aobus.layout_editor_selection_test");
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto registry = ComponentRegistry{};
    registerContainerComponents(registry, textCatalog);
    auto const actionRegistry = ActionRegistry{registry.schema()};

    auto window = Gtk::Window{};
    auto const stubLoader = [](std::string_view) { return uimodel::LayoutDocument{}; };

    auto const makeDocument = []
    {
      auto doc = LayoutDocument{};
      doc.root.id = "editor-root";
      doc.root.type = "box";
      doc.root.children = {
        LayoutNode{.id = "item-a", .type = "spacer"},
        LayoutNode{.id = "item-b", .type = "spacer"},
        LayoutNode{.id = "item-c", .type = "spacer"},
        LayoutNode{.id = "item-d", .type = "spacer"},
      };
      return doc;
    };

    SECTION("move up twice shifts the node two positions and keeps it selected")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "item-c");

      emitToolbarClick(dialog, "Move Up");
      emitToolbarClick(dialog, "Move Up");

      auto const expectedIds = std::vector<std::string>{"item-c", "item-a", "item-b", "item-d"};
      CHECK(childIds(dialog) == expectedIds);
      CHECK(selectedRowName(*treeView) == "item-c");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "item-c");
      dialog.close();
    }

    SECTION("move down twice shifts the node two positions and keeps it selected")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "item-b");

      emitToolbarClick(dialog, "Move Down");
      emitToolbarClick(dialog, "Move Down");

      auto const expectedIds = std::vector<std::string>{"item-a", "item-c", "item-d", "item-b"};
      CHECK(childIds(dialog) == expectedIds);
      CHECK(selectedRowName(*treeView) == "item-b");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "item-b");
      dialog.close();
    }

    SECTION("add child selects the newly added child")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "editor-root");

      CHECK(dialog.activate_action("editor.add_spacer"));

      auto const expectedIds = std::vector<std::string>{"item-a", "item-b", "item-c", "item-d", "spacer-new"};
      CHECK(childIds(dialog) == expectedIds);
      CHECK(selectedRowName(*treeView) == "spacer-new");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "spacer-new");
      dialog.close();
    }

    SECTION("wrap selects the new wrapper container")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "item-b");

      CHECK(dialog.activate_action("editor.wrap_box"));

      auto const expectedIds = std::vector<std::string>{"item-a", "box-wrap", "item-c", "item-d"};
      CHECK(childIds(dialog) == expectedIds);
      REQUIRE(dialog.document().root.children[1].children.size() == 1);
      CHECK(dialog.document().root.children[1].children.front().id == "item-b");
      CHECK(selectedRowName(*treeView) == "box-wrap");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "box-wrap");
      dialog.close();
    }

    SECTION("remove selects the next sibling")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "item-b");

      emitToolbarClick(dialog, "Remove Node");

      auto const expectedIds = std::vector<std::string>{"item-a", "item-c", "item-d"};
      CHECK(childIds(dialog) == expectedIds);
      CHECK(selectedRowName(*treeView) == "item-c");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "item-c");
      dialog.close();
    }

    SECTION("remove of the last child selects the previous sibling")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "item-d");

      emitToolbarClick(dialog, "Remove Node");

      auto const expectedIds = std::vector<std::string>{"item-a", "item-b", "item-c"};
      CHECK(childIds(dialog) == expectedIds);
      CHECK(selectedRowName(*treeView) == "item-c");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "item-c");
      dialog.close();
    }

    SECTION("remove of an only child selects the parent")
    {
      auto doc = LayoutDocument{};
      doc.root.id = "editor-root";
      doc.root.type = "box";
      auto outer = LayoutNode{.id = "outer", .type = "box"};
      outer.children.push_back(LayoutNode{.id = "inner", .type = "spacer"});
      doc.root.children.push_back(std::move(outer));

      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, std::move(doc), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "inner");

      emitToolbarClick(dialog, "Remove Node");

      auto const expectedIds = std::vector<std::string>{"outer"};
      CHECK(childIds(dialog) == expectedIds);
      REQUIRE(dialog.document().root.children.front().children.empty());
      CHECK(selectedRowName(*treeView) == "outer");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "outer");
      dialog.close();
    }
  }

  TEST_CASE("LayoutEditorDialog - structural mutations keep a nested node selected within its non-root parent")
  {
    auto const appPtr = Gtk::Application::create("io.github.aobus.layout_editor_nested_selection_test");
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto registry = ComponentRegistry{};
    registerContainerComponents(registry, textCatalog);
    auto const actionRegistry = ActionRegistry{registry.schema()};

    auto window = Gtk::Window{};
    auto const stubLoader = [](std::string_view) { return uimodel::LayoutDocument{}; };

    auto const makeDocument = []
    {
      auto doc = LayoutDocument{};
      doc.root.id = "editor-root";
      doc.root.type = "box";
      auto outer = LayoutNode{.id = "outer", .type = "box"};
      outer.children = {
        LayoutNode{.id = "inner-a", .type = "spacer"},
        LayoutNode{.id = "inner-b", .type = "spacer"},
        LayoutNode{.id = "inner-c", .type = "spacer"},
      };
      doc.root.children.push_back(std::move(outer));
      doc.root.children.push_back(LayoutNode{.id = "sibling", .type = "spacer"});
      return doc;
    };

    SECTION("move up on a nested node keeps it selected within its non-root parent")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "inner-b");

      emitToolbarClick(dialog, "Move Up");

      // The root ordering is unchanged; only the nested parent's children move.
      CHECK(childIds(dialog) == std::vector<std::string>{"outer", "sibling"});
      REQUIRE(dialog.document().root.children.front().children.size() == 3);
      CHECK(nodeChildIds(dialog.document().root.children.front()) ==
            std::vector<std::string>{"inner-b", "inner-a", "inner-c"});
      CHECK(selectedRowName(*treeView) == "inner-b");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "inner-b");
      dialog.close();
    }

    SECTION("move down on a nested node keeps it selected within its non-root parent")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "inner-b");

      emitToolbarClick(dialog, "Move Down");

      CHECK(childIds(dialog) == std::vector<std::string>{"outer", "sibling"});
      REQUIRE(dialog.document().root.children.front().children.size() == 3);
      CHECK(nodeChildIds(dialog.document().root.children.front()) ==
            std::vector<std::string>{"inner-a", "inner-c", "inner-b"});
      CHECK(selectedRowName(*treeView) == "inner-b");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "inner-b");
      dialog.close();
    }

    SECTION("add child to a non-root parent selects the new nested child")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "outer");

      CHECK(dialog.activate_action("editor.add_spacer"));

      CHECK(childIds(dialog) == std::vector<std::string>{"outer", "sibling"});
      REQUIRE(dialog.document().root.children.front().children.size() == 4);
      CHECK(nodeChildIds(dialog.document().root.children.front()) ==
            std::vector<std::string>{"inner-a", "inner-b", "inner-c", "spacer-new"});
      CHECK(selectedRowName(*treeView) == "spacer-new");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "spacer-new");
      dialog.close();
    }

    SECTION("wrap a nested node whose parent is not the root selects the wrapper")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "inner-b");

      CHECK(dialog.activate_action("editor.wrap_box"));

      CHECK(childIds(dialog) == std::vector<std::string>{"outer", "sibling"});
      REQUIRE(dialog.document().root.children.front().children.size() == 3);
      CHECK(nodeChildIds(dialog.document().root.children.front()) ==
            std::vector<std::string>{"inner-a", "box-wrap", "inner-c"});
      REQUIRE(dialog.document().root.children.front().children[1].children.size() == 1);
      CHECK(dialog.document().root.children.front().children[1].children.front().id == "inner-b");
      CHECK(selectedRowName(*treeView) == "box-wrap");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "box-wrap");
      dialog.close();
    }

    SECTION("remove of a middle nested child selects the next nested sibling")
    {
      auto dialog = LayoutEditorDialog{
        window, registry, actionRegistry, textCatalog, makeDocument(), "classic", "modern", stubLoader};

      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      selectRowByNodeName(*treeView, "inner-b");

      emitToolbarClick(dialog, "Remove Node");

      // Only the nested parent's children change; the root ordering is untouched.
      CHECK(childIds(dialog) == std::vector<std::string>{"outer", "sibling"});
      REQUIRE(dialog.document().root.children.front().children.size() == 2);
      CHECK(nodeChildIds(dialog.document().root.children.front()) == std::vector<std::string>{"inner-a", "inner-c"});
      CHECK(selectedRowName(*treeView) == "inner-c");
      CHECK(findLabelByText(dialog, "No selection") == nullptr);
      CHECK(selectedNodeId(dialog) == "inner-c");
      dialog.close();
    }
  }
} // namespace ao::gtk::layout::editor::test
