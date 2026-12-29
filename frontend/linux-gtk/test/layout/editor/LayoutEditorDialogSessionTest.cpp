// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "linux-gtk/app/AppDialog.h"
#include "linux-gtk/app/ShellLayoutCollaborators.h"
#include "linux-gtk/layout/document/LayoutPresets.h"
#include "linux-gtk/layout/editor/LayoutEditorDialog.h"
#include "linux-gtk/layout/runtime/ActionRegistry.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutRuntime.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include "linux-gtk/test/layout/LayoutTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/uimodel/playback/output/OutputDeviceIntent.h>

#include <catch2/catch_test_macros.hpp>
#include <gtkmm/application.h>
#include <gtkmm/button.h>
#include <gtkmm/comboboxtext.h>
#include <gtkmm/dialog.h>
#include <gtkmm/label.h>
#include <gtkmm/spinbutton.h>
#include <gtkmm/treeview.h>
#include <gtkmm/widget.h>
#include <gtkmm/window.h>
#include <sigc++/signal.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::gtk::layout::editor::test
{
  using namespace uimodel;
  using ao::gtk::layout::test::encodedLayout;
  using ao::gtk::test::collectAll;
  using ao::gtk::test::emitClicked;
  using ao::gtk::test::findWidget;

  namespace
  {
    struct DialogSessionFixture final
    {
      DialogSessionFixture()
      {
        registerStandardComponents(registry,
                                   ownerPtr->runtime(),
                                   uimodel::LibraryEditing{ownerPtr->libraryCommands()},
                                   ShellLayoutCollaborators{
                                     .textCatalog = textCatalog,
                                     .outputDeviceIntent = uimodel::OutputDeviceIntent::discarded(),
                                   });
        actionRegistry.tryRegisterAction(
          {.id = "playback.showOutputDeviceSelector", .label = "Output Device", .category = "Playback"}, {});
        actionRegistry.tryRegisterAction(
          {.id = "shell.showSystemMenu", .label = "System Menu", .category = "Shell"}, {});
        actionRegistry.tryRegisterAction({.id = "shell.showSoul", .label = "Show Soul", .category = "Shell"}, {});
      }

      Glib::RefPtr<Gtk::Application> appPtr = Gtk::Application::create("io.github.aobus.layout_editor_session_test");
      ao::test::TempDir tempDir{};
      std::unique_ptr<rt::AppRuntimeOwner> ownerPtr = ao::gtk::test::makeRuntime(tempDir);
      i18n::MessageCatalog textCatalog = ao::test::englishMessageCatalog();
      ComponentRegistry registry{};
      ActionRegistry actionRegistry{registry.schema()};
      Gtk::Window window{};
      LayoutDocument doc = makeDefaultLayout();
    };

    Gtk::ComboBoxText* presetCombo(LayoutEditorDialog& dialog)
    {
      auto combos = collectAll<Gtk::ComboBoxText>(dialog.headerBar());
      REQUIRE(combos.size() == 2);

      auto* const combo = combos[0]->get_active_id() == "classic" ? combos[0] : combos[1];
      REQUIRE(combo != nullptr);
      return combo;
    }

    Gtk::Button* resetDefaultButton(LayoutEditorDialog& dialog)
    {
      for (auto* const button : collectAll<Gtk::Button>(dialog.headerBar()))
      {
        if (button->get_tooltip_text() == "Reset selected preset to its default layout")
        {
          return button;
        }
      }

      return nullptr;
    }

    void selectRoot(LayoutEditorDialog& dialog)
    {
      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);

      if (auto const modelPtr = treeView->get_model(); modelPtr && !modelPtr->children().empty())
      {
        treeView->get_selection()->select(modelPtr->children().begin());
      }
    }

    LayoutDocument presetRootDocument(std::string_view presetId)
    {
      auto testDoc = LayoutDocument{};
      testDoc.root.type = "box";
      testDoc.root.id = std::string{presetId} + "_root";
      return testDoc;
    }

    LayoutDocument emptyLayout(std::string_view /*unused*/)
    {
      return {};
    }
  } // namespace

  TEST_CASE("LayoutEditorDialog - preset session cache preserves dirty edits")
  {
    auto fixture = DialogSessionFixture{};
    std::int32_t loadCount = 0;
    auto loadedPresets = std::vector<std::string>{};
    auto const customLoader = [&](std::string_view presetId)
    {
      ++loadCount;
      loadedPresets.emplace_back(presetId);
      return presetRootDocument(presetId);
    };

    auto dialog = LayoutEditorDialog{fixture.window,
                                     fixture.registry,
                                     fixture.actionRegistry,
                                     ao::test::englishMessageCatalog(),
                                     fixture.doc,
                                     "classic",
                                     "modern",
                                     customLoader};

    auto* const combo = presetCombo(dialog);
    CHECK(combo->get_active_id() == "classic");

    selectRoot(dialog);
    auto const initialCount = dialog.document().root.children.size();

    CHECK(dialog.activate_action("editor.add_spacer"));
    CHECK(dialog.document().root.children.size() == initialCount + 1);

    combo->set_active_id("modern");

    CHECK(loadCount == 1);
    CHECK(loadedPresets.back() == "modern");
    CHECK(dialog.document().root.id == "modern_root");

    combo->set_active_id("classic");
    CHECK(loadCount == 1);
    CHECK(dialog.document().root.children.size() == initialCount + 1);
    auto const optExpectedActiveDocument = encodedLayout(dialog.document());
    REQUIRE(optExpectedActiveDocument);

    auto saveResult = LayoutSaveResult{};
    std::int32_t saveCount = 0;
    dialog.signalSaveRequest().connect(
      [&](LayoutSaveResult const& res)
      {
        saveResult = res;
        ++saveCount;
        return Result<>{};
      });

    dialog.response(Gtk::ResponseType::OK);
    CHECK(saveCount == 1);
    CHECK(saveResult.activePresetId == "classic");
    REQUIRE(saveResult.modified.size() == 1);
    REQUIRE(saveResult.modified.contains("classic"));
    CHECK(saveResult.stateResets.empty());
    auto const optActiveDocument = encodedLayout(saveResult.activeDocument);
    auto const optModifiedClassic = encodedLayout(saveResult.modified.at("classic"));
    REQUIRE(optActiveDocument);
    REQUIRE(optModifiedClassic);
    CHECK(*optActiveDocument == *optExpectedActiveDocument);
    CHECK(*optModifiedClassic == *optExpectedActiveDocument);

    dialog.close();
  }

  TEST_CASE("LayoutEditorDialog - a failed restoration names the affected file and keeps the draft open")
  {
    auto fixture = DialogSessionFixture{};
    auto dialog = LayoutEditorDialog{fixture.window,
                                     fixture.registry,
                                     fixture.actionRegistry,
                                     fixture.textCatalog,
                                     fixture.doc,
                                     "classic",
                                     "modern",
                                     presetRootDocument};
    dialog.present();
    selectRoot(dialog);
    REQUIRE(dialog.activate_action("editor.add_spacer"));
    auto const optEdited = encodedLayout(dialog.document());
    REQUIRE(optEdited);
    REQUIRE(optEdited != encodedLayout(fixture.doc));
    auto message = std::string{"Failed to save preferences: Disk full\n\n"
                               "Failed to restore '/config/layouts/classic.yaml': Permission denied"};
    auto expected = message;

    SECTION("valid UTF-8 stays unchanged")
    {
      message += "\nFailed to restore '/配置/modern.yaml': Disk full";
      expected = message;
    }

    SECTION("a bad path is escaped without flattening the recovery list")
    {
      message += "\nFailed to restore '/\xff/modern.yaml': Disk full";
      expected += "\n\"Failed to restore '/\\x{ff}/modern.yaml': Disk full\"";
    }

    dialog.signalSaveRequest().connect([message](LayoutSaveResult const&) -> Result<>
                                       { return makeFailure(Error::Code::IoError, message); });

    dialog.response(Gtk::ResponseType::OK);
    ao::gtk::test::drainGtkEvents();
    auto* const error = ao::gtk::test::findAppDialogByTitle(
      i18n::requiredText(fixture.textCatalog, i18n::SharedMessageId::LayoutUnableToSave));
    REQUIRE(error != nullptr);
    CHECK(error->get_visible());
    CHECK(ao::gtk::test::findLabelByText(*error, expected) != nullptr);
    error->close();
    ao::gtk::test::drainGtkEvents();
    CHECK(dialog.get_visible());
    CHECK(encodedLayout(dialog.document()) == optEdited);
    dialog.close();
  }

  TEST_CASE("LayoutEditorDialog - Save reports malformed bytes from an expanded template")
  {
    auto fixture = DialogSessionFixture{};
    auto doc = LayoutDocument{};
    doc.root.type = "template";
    doc.root.props["templateId"] = LayoutValue{std::string{"panel"}};
    auto& panel = doc.templates["panel"];
    auto title = i18n::SharedMessageId::LayoutInvalidDocument;

    SECTION("duplicate stateful component id")
    {
      title = i18n::SharedMessageId::LayoutInvalidComponentIds;
      panel.type = "box";
      panel.children = {
        LayoutNode{.id = "bad-\xff", .type = "split"},
        LayoutNode{.id = "bad-\xff", .type = "collapsibleSplit"},
      };
    }

    SECTION("unknown component type in a schema rejection")
    {
      panel.type = "bad-\xff";
    }

    auto dialog = LayoutEditorDialog{fixture.window,
                                     fixture.registry,
                                     fixture.actionRegistry,
                                     fixture.textCatalog,
                                     doc,
                                     "classic",
                                     "modern",
                                     presetRootDocument};
    dialog.present();
    dialog.response(Gtk::ResponseType::OK);
    ao::gtk::test::drainGtkEvents();
    auto* const error = ao::gtk::test::findAppDialogByTitle(i18n::requiredText(fixture.textCatalog, title));
    REQUIRE(error != nullptr);
    CHECK(std::ranges::any_of(collectAll<Gtk::Label>(*error),
                              [](Gtk::Label* label) { return label->get_text().raw().contains(R"(bad-\x{ff})"); }));
    error->close();
    ao::gtk::test::drainGtkEvents();
    CHECK(dialog.get_visible());
    dialog.close();
  }

  TEST_CASE("LayoutEditorDialog - reset default records reset and modified preset")
  {
    auto fixture = DialogSessionFixture{};
    auto const customLoader = [](std::string_view presetId) { return presetRootDocument(presetId); };
    auto dialog = LayoutEditorDialog{fixture.window,
                                     fixture.registry,
                                     fixture.actionRegistry,
                                     ao::test::englishMessageCatalog(),
                                     fixture.doc,
                                     "classic",
                                     "modern",
                                     customLoader};

    auto* const combo = presetCombo(dialog);
    auto* const resetButton = resetDefaultButton(dialog);
    REQUIRE(resetButton != nullptr);
    emitClicked(*resetButton);

    combo->set_active_id("modern");
    selectRoot(dialog);
    CHECK(dialog.activate_action("editor.add_spacer"));
    auto const optExpectedActiveDocument = encodedLayout(dialog.document());
    REQUIRE(optExpectedActiveDocument);

    auto saveResult = LayoutSaveResult{};
    std::int32_t saveCount = 0;
    dialog.signalSaveRequest().connect(
      [&](LayoutSaveResult const& res)
      {
        saveResult = res;
        ++saveCount;
        return Result<>{};
      });

    dialog.response(Gtk::ResponseType::OK);
    CHECK(saveCount == 1);
    CHECK(saveResult.activePresetId == "modern");
    CHECK(saveResult.stateResets == std::set<std::string>{"classic"});
    REQUIRE(saveResult.modified.size() == 1);
    REQUIRE(saveResult.modified.contains("modern"));
    auto const optActiveDocument = encodedLayout(saveResult.activeDocument);
    auto const optModifiedModern = encodedLayout(saveResult.modified.at("modern"));
    REQUIRE(optActiveDocument);
    REQUIRE(optModifiedModern);
    CHECK(*optActiveDocument == *optExpectedActiveDocument);
    CHECK(*optModifiedModern == *optExpectedActiveDocument);

    dialog.close();
  }

  TEST_CASE("LayoutEditorDialog - dirty invalid background preset blocks save")
  {
    auto fixture = DialogSessionFixture{};
    std::int32_t loadCount = 0;
    auto loadedPresets = std::vector<std::string>{};
    auto const customLoader = [&](std::string_view presetId)
    {
      ++loadCount;
      loadedPresets.emplace_back(presetId);

      if (presetId == "modern")
      {
        auto testDoc = presetRootDocument(presetId);
        auto invalidChild = LayoutNode{.type = "actionButton"};
        invalidChild.props["primaryAction"] = LayoutValue{"this.does.not.exist"};
        testDoc.root.children.push_back(std::move(invalidChild));
        return testDoc;
      }

      return presetRootDocument(presetId);
    };

    auto dialog = LayoutEditorDialog{fixture.window,
                                     fixture.registry,
                                     fixture.actionRegistry,
                                     ao::test::englishMessageCatalog(),
                                     fixture.doc,
                                     "classic",
                                     "modern",
                                     customLoader};
    auto* const combo = presetCombo(dialog);

    combo->set_active_id("modern");
    CHECK(loadCount == 1);
    combo->set_active_id("classic");
    CHECK(loadCount == 1);
    combo->set_active_id("modern");
    CHECK(loadCount == 1);

    selectRoot(dialog);
    REQUIRE(dialog.activate_action("editor.add_spacer"));
    REQUIRE(dialog.document().root.children.size() == 2);
    combo->set_active_id("classic");

    auto saveResult = LayoutSaveResult{};
    std::int32_t saveCount = 0;
    dialog.signalSaveRequest().connect(
      [&](LayoutSaveResult const& res)
      {
        saveResult = res;
        ++saveCount;
        return Result<>{};
      });

    dialog.response(Gtk::ResponseType::OK);
    CHECK(saveCount == 0);

    dialog.close();
  }

  TEST_CASE("LayoutEditorDialog - a reset survives editing its draft and saving a different preset")
  {
    auto fixture = DialogSessionFixture{};
    auto dialog = LayoutEditorDialog{fixture.window,
                                     fixture.registry,
                                     fixture.actionRegistry,
                                     ao::test::englishMessageCatalog(),
                                     fixture.doc,
                                     "classic",
                                     "modern",
                                     presetRootDocument};

    auto* const resetButton = resetDefaultButton(dialog);
    REQUIRE(resetButton != nullptr);
    emitClicked(*resetButton);
    selectRoot(dialog);
    REQUIRE(dialog.activate_action("editor.add_spacer"));
    auto const optEdited = encodedLayout(dialog.document());
    REQUIRE(optEdited);
    presetCombo(dialog)->set_active_id("modern");

    auto saveResult = LayoutSaveResult{};
    std::int32_t saveCount = 0;
    dialog.signalSaveRequest().connect(
      [&](LayoutSaveResult const& res)
      {
        saveResult = res;
        ++saveCount;
        return Result<>{};
      });

    dialog.response(Gtk::ResponseType::OK);
    CHECK(saveCount == 1);
    CHECK(saveResult.activePresetId == "modern");
    CHECK(saveResult.stateResets == std::set<std::string>{"classic"});
    REQUIRE(saveResult.modified.contains("classic"));
    CHECK(encodedLayout(saveResult.modified.at("classic")) == optEdited);

    dialog.close();
  }

  TEST_CASE("LayoutEditorDialog - Reset and Save use the current draft when the preset row is unselected")
  {
    auto fixture = DialogSessionFixture{};
    auto dialog = LayoutEditorDialog{fixture.window,
                                     fixture.registry,
                                     fixture.actionRegistry,
                                     ao::test::englishMessageCatalog(),
                                     fixture.doc,
                                     "classic",
                                     "modern",
                                     emptyLayout};

    selectRoot(dialog);
    REQUIRE(dialog.activate_action("editor.add_spacer"));
    auto const optDefault = encodedLayout(fixture.doc);
    REQUIRE(optDefault);
    REQUIRE(encodedLayout(dialog.document()) != optDefault);
    presetCombo(dialog)->set_active(-1);

    auto* const resetButton = resetDefaultButton(dialog);
    REQUIRE(resetButton != nullptr);
    emitClicked(*resetButton);

    CHECK(encodedLayout(dialog.document()) == optDefault);

    auto saveResult = LayoutSaveResult{};
    std::int32_t saveCount = 0;
    dialog.signalSaveRequest().connect(
      [&](LayoutSaveResult const& res)
      {
        saveResult = res;
        ++saveCount;
        return Result<>{};
      });

    dialog.response(Gtk::ResponseType::OK);
    CHECK(saveCount == 1);
    CHECK(saveResult.activePresetId == "classic");
    CHECK(saveResult.stateResets == std::set<std::string>{"classic"});
    CHECK(saveResult.modified.empty());
    CHECK(encodedLayout(saveResult.activeDocument) == optDefault);

    dialog.close();
  }

  TEST_CASE("LayoutEditorDialog - hiding the editor retires a pending property preview")
  {
    auto fixture = DialogSessionFixture{};
    auto manualScheduler = sigc::signal<bool()>{};
    std::int32_t scheduledPreviewCount = 0;
    auto const scheduler = [&](std::function<bool()> callback)
    {
      ++scheduledPreviewCount;
      return manualScheduler.connect(std::move(callback));
    };
    auto dialog = LayoutEditorDialog{fixture.window,
                                     fixture.registry,
                                     fixture.actionRegistry,
                                     ao::test::englishMessageCatalog(),
                                     fixture.doc,
                                     "classic",
                                     "modern",
                                     presetRootDocument,
                                     scheduler};
    std::int32_t previewCount = 0;
    std::int32_t saveCount = 0;
    dialog.signalApplyPreview().connect([&](LayoutDocument const&) { ++previewCount; });
    dialog.signalSaveRequest().connect(
      [&](LayoutSaveResult const&) -> Result<>
      {
        ++saveCount;
        return {};
      });

    selectRoot(dialog);
    auto const spinButtons = collectAll<Gtk::SpinButton>(dialog);
    REQUIRE(!spinButtons.empty());
    spinButtons.front()->set_value(spinButtons.front()->get_value() + 1.0);
    REQUIRE(scheduledPreviewCount == 1);
    REQUIRE(previewCount == 0);
    dialog.present();
    REQUIRE(ao::gtk::test::tryPumpGtkEventsUntil([&] { return dialog.get_mapped(); }));
    REQUIRE_FALSE(manualScheduler.empty());

    SECTION("Cancel response")
    {
      dialog.response(Gtk::ResponseType::CANCEL);
      CHECK(saveCount == 0);
    }

    SECTION("hide without a response")
    {
      dialog.hide();
      CHECK(saveCount == 0);
    }

    SECTION("ordinary close")
    {
      dialog.close();
      CHECK(saveCount == 0);
    }

    SECTION("successful Save response")
    {
      dialog.response(Gtk::ResponseType::OK);
      REQUIRE(saveCount == 1);
    }

    REQUIRE_FALSE(dialog.get_visible());
    manualScheduler.emit();
    CHECK(previewCount == 0);
  }

  TEST_CASE("LayoutEditorDialog - a rejected structural edit delivers a pending property preview before the error")
  {
    auto fixture = DialogSessionFixture{};
    auto doc = presetRootDocument("classic");
    doc.root.props["spacing"] = LayoutValue{std::int64_t{5}};
    doc.root.children.emplace_back(LayoutNode{.type = "spacer"});
    auto limits = LayoutDocumentLimits{};
    limits.effective.maxEntries = 3;
    REQUIRE(prepareLayout(doc, limits));
    auto manualScheduler = sigc::signal<bool()>{};
    auto const scheduler = [&](std::function<bool()> callback) { return manualScheduler.connect(std::move(callback)); };
    auto dialog = LayoutEditorDialog{fixture.window,
                                     fixture.registry,
                                     fixture.actionRegistry,
                                     fixture.textCatalog,
                                     doc,
                                     "classic",
                                     "modern",
                                     presetRootDocument,
                                     scheduler,
                                     limits};
    auto previews = std::vector<LayoutDocument>{};
    dialog.signalApplyPreview().connect(
      [&](LayoutDocument const& preview)
      {
        previews.push_back(preview);
        dialog.showPreviewResult({});
      });
    selectRoot(dialog);
    auto* const label = ao::gtk::test::findLabelByText(dialog, "Spacing");
    REQUIRE(label != nullptr);
    auto* const spacing = dynamic_cast<Gtk::SpinButton*>(label->get_next_sibling());
    REQUIRE(spacing != nullptr);
    spacing->set_value(9);
    doc.root.props["spacing"] = LayoutValue{std::int64_t{9}};
    auto const optEdited = encodedLayout(doc);
    REQUIRE(optEdited);
    REQUIRE(encodedLayout(dialog.document()) == optEdited);

    auto const rejectAndCheck = [&](char const* action)
    {
      REQUIRE_FALSE(manualScheduler.empty());
      REQUIRE(previews.empty());
      REQUIRE(dialog.activate_action(action));
      CHECK(encodedLayout(dialog.document()) == optEdited);
      CHECK(previews.size() == 1);
      CHECK_FALSE(manualScheduler.emit());
      REQUIRE(previews.size() == 1);
      CHECK(encodedLayout(previews.front()) == optEdited);
      CHECK(std::ranges::any_of(
        collectAll<Gtk::Label>(dialog),
        [](auto* error) { return error->get_visible() && error->get_text().raw().contains("effective entries"); }));
    };

    SECTION("Add")
    {
      rejectAndCheck("editor.add_spacer");
    }

    SECTION("Wrap")
    {
      auto* const tree = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(tree != nullptr);
      tree->get_selection()->select(Gtk::TreeModel::Path{"0:0"});
      rejectAndCheck("editor.wrap_box");
    }
  }

  TEST_CASE("LayoutEditorDialog - pending property previews follow the draft rather than the selected node")
  {
    auto fixture = DialogSessionFixture{};
    auto manualScheduler = sigc::signal<bool()>{};
    std::int32_t scheduledPreviewCount = 0;
    auto const scheduler = [&](std::function<bool()> callback)
    {
      ++scheduledPreviewCount;
      return manualScheduler.connect(std::move(callback));
    };
    auto dialog = LayoutEditorDialog{fixture.window,
                                     fixture.registry,
                                     fixture.actionRegistry,
                                     ao::test::englishMessageCatalog(),
                                     fixture.doc,
                                     "classic",
                                     "modern",
                                     presetRootDocument,
                                     scheduler};
    auto previews = std::vector<LayoutDocument>{};
    dialog.signalApplyPreview().connect([&](LayoutDocument const& document) { previews.push_back(document); });

    selectRoot(dialog);
    auto const spinButtons = collectAll<Gtk::SpinButton>(dialog);
    REQUIRE(!spinButtons.empty());
    spinButtons.front()->set_value(spinButtons.front()->get_value() + 1.0);
    REQUIRE(scheduledPreviewCount == 1);
    REQUIRE_FALSE(manualScheduler.empty());
    REQUIRE(previews.empty());

    auto optExpected = encodedLayout(dialog.document());
    REQUIRE(optExpected);
    REQUIRE(optExpected != encodedLayout(fixture.doc));

    SECTION("selecting another node leaves the edited draft scheduled")
    {
      auto* const tree = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(tree != nullptr);
      auto const selectionPtr = tree->get_selection();
      auto const root = selectionPtr->get_selected();
      REQUIRE(root);
      auto const children = (*root).children();
      REQUIRE_FALSE(children.empty());
      selectionPtr->select(children.begin());
      REQUIRE(selectionPtr->is_selected(children.begin()));
      CHECK(previews.empty());
    }

    SECTION("Apply immediately previews the edited draft")
    {
      dialog.response(Gtk::ResponseType::APPLY);
      REQUIRE(previews.size() == 1);
    }

    SECTION("a structural edit immediately previews the updated draft")
    {
      REQUIRE(dialog.activate_action("editor.add_spacer"));
      REQUIRE(previews.size() == 1);
      optExpected = encodedLayout(dialog.document());
    }

    SECTION("switching presets previews only the selected preset")
    {
      presetCombo(dialog)->set_active_id("modern");
      REQUIRE(previews.size() == 1);
      optExpected = encodedLayout(presetRootDocument("modern"));
    }

    CHECK_FALSE(manualScheduler.emit());
    REQUIRE(previews.size() == 1);
    REQUIRE(optExpected);
    CHECK(encodedLayout(previews.front()) == optExpected);

    dialog.close();
  }
} // namespace ao::gtk::layout::editor::test
