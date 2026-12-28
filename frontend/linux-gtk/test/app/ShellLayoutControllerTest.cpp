// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/ShellLayoutController.h"

#include "audio/testing/AudioFixtureSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "linux-gtk/app/AppConfigStore.h"
#include "linux-gtk/app/AppDialog.h"
#include "linux-gtk/app/ShellLayoutCollaborators.h"
#include "linux-gtk/app/ShellLayoutComponentStateStore.h"
#include "linux-gtk/app/ShellLayoutStore.h"
#include "linux-gtk/app/ThemeCoordinator.h"
#include "linux-gtk/app/WindowState.h"
#include "linux-gtk/layout/document/LayoutPresets.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include "linux-gtk/playback/OutputDevicePopover.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkLayoutTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include "linux-gtk/test/app/ShellLayoutStoreTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/audio/Transport.h>
#include <ao/i18n/GtkMessageId.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppState.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/uimodel/layout/component/LayoutComponentState.h>
#include <ao/uimodel/layout/component/LayoutComponentStateStore.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/output/OutputDeviceIntent.h>
#include <ao/uimodel/preference/ThemePreset.h>
#include <ao/utility/UnicodeText.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <giomm/simpleaction.h>
#include <glibmm/refptr.h>
#include <gtkmm/application.h>
#include <gtkmm/applicationwindow.h>
#include <gtkmm/button.h>
#include <gtkmm/comboboxtext.h>
#include <gtkmm/dialog.h>
#include <gtkmm/label.h>
#include <gtkmm/listbox.h>
#include <gtkmm/listboxrow.h>
#include <gtkmm/paned.h>
#include <gtkmm/treeview.h>
#include <gtkmm/window.h>
#include <sigc++/scoped_connection.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::gtk::test
{
  using namespace uimodel;
  namespace
  {
    struct ShellLayoutControllerFixture final
    {
      Glib::RefPtr<Gtk::Application> appPtr = ensureRegisteredGtkApplication();
      GtkRuntimeFixture runtimeFixture{};
      Gtk::ApplicationWindow window{appPtr};
      std::filesystem::path tempDir = runtimeFixture.tempDir().path();
      std::shared_ptr<AppConfigStore> configStorePtr = std::make_shared<AppConfigStore>(tempDir / "config.yaml");
      std::shared_ptr<ShellLayoutStore> storePtr = std::make_shared<ShellLayoutStore>(tempDir / "layouts");
      std::shared_ptr<ShellLayoutComponentStateStore> componentStateStorePtr =
        std::make_shared<ShellLayoutComponentStateStore>(tempDir / "layout-state");
      ThemeCoordinator themeCoordinator{};
      uimodel::PlaybackActions playbackActions{runtimeFixture.runtime().playback(), {}};
      std::optional<audio::OutputDeviceSelection> optOutputSelectionRequested{};
      ShellLayoutController controller{
        runtimeFixture.runtime(),
        runtimeFixture.editing(),
        window,
        configStorePtr,
        storePtr,
        componentStateStorePtr,
        ShellLayoutCollaborators{
          .textCatalog = ao::test::englishMessageCatalog(),
          .playbackActions = &playbackActions,
          .themeCoordinator = &themeCoordinator,
          .outputDeviceIntent = uimodel::OutputDeviceIntent::recordedBy(
            [this](audio::OutputDeviceSelection const& selection) { optOutputSelectionRequested = selection; }),
        }};

      Gtk::Paned& currentPaned(AllocationHost& allocationHost)
      {
        allocationHost.allocateChild(1000, 400);
        auto* const paned = findWidget<Gtk::Paned>(controller.host());
        REQUIRE(paned != nullptr);
        return *paned;
      }

      double savedClassicPosition(LayoutNode const& split) const
      {
        auto const optSaved = componentStateStorePtr->load("classic");
        REQUIRE(optSaved);
        auto const optEntry = resolveComponentState(*optSaved, split);
        REQUIRE(optEntry);
        return optEntry->state.at("positionPercent").asDouble();
      }
    };

    AppDialog* findSaveErrorDialog()
    {
      return findAppDialogByTitle(
        i18n::requiredText(ao::test::englishMessageCatalog(), i18n::SharedMessageId::LayoutUnableToSave));
    }

    Gtk::ComboBoxText& presetCombo(layout::editor::LayoutEditorDialog& dialog)
    {
      auto const combos = collectAll<Gtk::ComboBoxText>(dialog.headerBar());
      auto const classicPresetLabel =
        i18n::requiredText(ao::test::englishMessageCatalog(), i18n::SharedMessageId::LayoutClassicPreset);
      auto const preset = std::ranges::find_if(
        combos, [&](Gtk::ComboBoxText* combo) { return combo->get_active_text().raw() == classicPresetLabel; });
      REQUIRE(preset != combos.end());
      return **preset;
    }

    void addRootSpacer(layout::editor::LayoutEditorDialog& dialog)
    {
      auto* const treeView = findWidget<Gtk::TreeView>(dialog);
      REQUIRE(treeView != nullptr);
      auto const treeModelPtr = treeView->get_model();
      REQUIRE(treeModelPtr);
      REQUIRE_FALSE(treeModelPtr->children().empty());
      treeView->get_selection()->select(treeModelPtr->children().begin());
      REQUIRE(dialog.activate_action("editor.add_spacer"));
    }

    void resetPreset(layout::editor::LayoutEditorDialog& dialog)
    {
      auto const buttons = collectAll<Gtk::Button>(dialog.headerBar());
      auto const resetLabel =
        i18n::requiredText(ao::test::englishMessageCatalog(), i18n::GtkMessageId::LayoutResetPreset);
      auto const reset =
        std::ranges::find_if(buttons, [&](auto* button) { return button->get_tooltip_text().raw() == resetLabel; });
      REQUIRE(reset != buttons.end());
      emitClicked(**reset);
    }

    uimodel::LayoutNode splitNode(std::string_view id)
    {
      auto node = uimodel::LayoutNode{};
      node.id = std::string{id};
      node.type = "split";
      node.props["orientation"] = uimodel::LayoutValue{std::string{"horizontal"}};
      node.props["position"] = uimodel::LayoutValue{static_cast<std::int64_t>(200)};
      node.children.push_back(uimodel::LayoutNode{.type = "spacer"});
      node.children.push_back(uimodel::LayoutNode{.type = "spacer"});
      return node;
    }

    uimodel::LayoutNode collapsibleSplitNode(std::string_view id)
    {
      auto node = uimodel::LayoutNode{};
      node.id = std::string{id};
      node.type = "collapsibleSplit";
      node.props["orientation"] = uimodel::LayoutValue{std::string{"horizontal"}};
      node.props["position"] = uimodel::LayoutValue{static_cast<std::int64_t>(150)};
      node.props["initialPositionPercent"] = uimodel::LayoutValue{0.25};
      node.props["revealed"] = uimodel::LayoutValue{true};
      node.children.push_back(uimodel::LayoutNode{.type = "spacer"});
      node.children.push_back(uimodel::LayoutNode{.type = "spacer"});
      return node;
    }

    uimodel::LayoutDocument panelLayoutDocument()
    {
      auto doc = uimodel::LayoutDocument{};
      doc.root.type = "box";
      doc.root.props["orientation"] = uimodel::LayoutValue{std::string{"vertical"}};
      doc.root.children.push_back(splitNode("main-paned"));
      doc.root.children.push_back(collapsibleSplitNode("detail-split"));
      return doc;
    }

    void savePosition(ShellLayoutComponentStateStore& store,
                      std::string const& preset,
                      LayoutNode const& split,
                      double percent)
    {
      auto state = LayoutComponentStateDocument{.preset = preset};
      state.components[split.id] = LayoutComponentStateEntry{
        .type = split.type,
        .baselineHash = componentBaselineHash(split),
        .state = {{"positionPercent", LayoutValue{percent}}},
      };
      REQUIRE(store.trySave(preset, state));
    }

    uimodel::LayoutNode const* findNodeById(uimodel::LayoutNode const& node, std::string_view id)
    {
      if (node.id == id)
      {
        return &node;
      }

      for (auto const& child : node.children)
      {
        if (auto const* result = findNodeById(child, id); result != nullptr)
        {
          return result;
        }
      }

      if (node.optTooltip && node.optTooltip->nodePtr)
      {
        return findNodeById(*node.optTooltip->nodePtr, id);
      }

      return nullptr;
    }
  } // namespace

  TEST_CASE("ShellLayoutController - attaches its host and exports transport-gated actions")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& window = fixture.window;
    auto& controller = fixture.controller;

    controller.attachToWindow();
    CHECK(window.get_child() == &controller.host());

    auto* actionMap = dynamic_cast<Gio::ActionMap*>(&window);
    REQUIRE(actionMap != nullptr);

    auto gioActionPtr = actionMap->lookup_action("playback.stop");
    REQUIRE(gioActionPtr != nullptr);
    CHECK(actionMap->lookup_action("playback.play") != nullptr);
    CHECK(actionMap->lookup_action("playback.pause") != nullptr);
    CHECK(actionMap->lookup_action("shell.showSystemMenu") != nullptr);
    CHECK(actionMap->lookup_action("playback.showOutputDeviceSelector") == nullptr);
    CHECK(actionMap->lookup_action("track.editTags") == nullptr);

    // Layout state actions are owned by the window menu, not exported as shell.* actions.
    CHECK(actionMap->lookup_action("shell.resetRuntimeLayoutState") == nullptr);
    CHECK(actionMap->lookup_action("shell.saveCurrentPanelSizesAsLayoutDefaults") == nullptr);

    // Nothing is playing yet, so stop should be disabled.
    controller.refreshExportedActions();
    CHECK(gioActionPtr->property_enabled() == false);
  }

  TEST_CASE("ShellLayoutController - registers stable action ids with catalog-selected presentation")
  {
    auto const fixture = ShellLayoutControllerFixture{};
    auto const& controller = fixture.controller;

    auto const optDescriptor = controller.layoutSchema().action("playback.playPause");
    REQUIRE(optDescriptor);
    CHECK(optDescriptor->id == "playback.playPause");
    CHECK(optDescriptor->label == "Play/Pause");
    CHECK(optDescriptor->category == "Playback");
  }

  TEST_CASE("ShellLayoutController - output-device action reports the selected popover route")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& runtime = fixture.runtimeFixture.runtime();
    auto& window = fixture.window;
    auto& optOutputSelectionRequested = fixture.optOutputSelectionRequested;
    auto& controller = fixture.controller;

    rt::test::addReadyAudioProvider(runtime, rt::test::makePipeWireOutputStatus());
    controller.attachToWindow();
    window.present();
    drainGtkEvents();

    controller.activateAction("playback.showOutputDeviceSelector");
    auto* const openedPopover = findWidget<OutputDevicePopover>(window);
    REQUIRE(openedPopover != nullptr);
    auto const surfacePtr = openedPopover->get_surface();
    REQUIRE(surfacePtr);

    bool layoutDispatched = false;
    auto const layoutConnection = sigc::scoped_connection{
      surfacePtr->signal_layout().connect([&layoutDispatched](auto, auto) { layoutDispatched = true; })};

    if (openedPopover->get_width() > 0 && openedPopover->get_height() > 0)
    {
      // Presentation may have allocated synchronously. Observe a native layout rather than waiting for a past signal.
      surfacePtr->request_layout();
    }

    REQUIRE(
      tryPumpGtkEventsUntil([&] { return layoutDispatched || findWidget<OutputDevicePopover>(window) == nullptr; }));

    auto* const popover = findWidget<OutputDevicePopover>(window);
    REQUIRE(popover != nullptr);
    REQUIRE(popover->get_surface() == surfacePtr);
    REQUIRE(popover->get_mapped());
    auto* const listBox = findWidget<Gtk::ListBox>(*popover);
    REQUIRE(listBox != nullptr);
    auto* const exclusiveBadge = findLabelByText(*listBox, "[E]");
    REQUIRE(exclusiveBadge != nullptr);
    auto* const exclusiveRow =
      dynamic_cast<Gtk::ListBoxRow*>(exclusiveBadge->get_ancestor(Gtk::ListBoxRow::get_base_type()));
    REQUIRE(exclusiveRow != nullptr);

    emitRowActivated(*listBox, *exclusiveRow);

    REQUIRE(optOutputSelectionRequested);
    CHECK(optOutputSelectionRequested->backendId == audio::BackendId{"pipewire"});
    CHECK(optOutputSelectionRequested->deviceId == audio::DeviceId{"node:device1"});
    CHECK(optOutputSelectionRequested->profileId == audio::kProfileExclusive);
  }

  TEST_CASE("ShellLayoutController - layout edit action defers generation replacement until after dispatch")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().presetId() == "classic"; }));
    REQUIRE(controller.editorDialog() == nullptr);

    controller.activateAction("shell.editLayout");

    CHECK(controller.editorDialog() == nullptr);
    drainGtkEvents();
    CHECK(controller.editorDialog() != nullptr);
  }

  TEST_CASE("ShellLayoutController - preset previews use the selected preset's panel state")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto doc = LayoutDocument{.root = splitNode("main-paned")};
    doc.root.props.erase("position");
    doc.root.props["initialPositionPercent"] = LayoutValue{0.2};
    REQUIRE(fixture.storePtr->save(doc, "classic"));
    REQUIRE(fixture.storePtr->save(doc, "modern"));

    savePosition(*fixture.componentStateStorePtr, "classic", doc.root, 0.4);

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.activeLayout().root.id == doc.root.id; }));
    auto allocationHost = AllocationHost{controller.host()};
    auto const currentPaned = [&] -> Gtk::Paned&
    {
      allocationHost.allocateChild(3000, 1000);
      auto* const paned = findWidget<Gtk::Paned>(controller.host());
      REQUIRE(paned != nullptr);
      return *paned;
    };
    REQUIRE(currentPaned().get_position() == 1200);
    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    auto& combo = presetCombo(*dialog);
    auto const checkReset = [&](std::string_view presetId)
    {
      resetPreset(*dialog);

      auto const preparedRes = prepareLayout(dialog->document());
      REQUIRE(preparedRes);
      auto const* split = findNodeById(preparedRes->effectiveRoot(), doc.root.id);
      REQUIRE(split != nullptr);
      auto const optState = fixture.componentStateStorePtr->load(presetId);
      REQUIRE(optState);
      REQUIRE(resolveComponentState(*optState, *split));
      CHECK(currentPaned().get_position() == 600);
    };

    SECTION("Apply keeps the draft's panel state when the preset row is unselected")
    {
      combo.set_active(-1);
      currentPaned().set_position(500);
      dialog->response(Gtk::ResponseType::APPLY);
      CHECK(currentPaned().get_position() == 1200);
    }

    SECTION("saving an unedited reset removes the layout override and its panel state")
    {
      checkReset("classic");
      dialog->response(Gtk::ResponseType::OK);
      drainGtkEvents();
      REQUIRE(controller.editorDialog() == nullptr);
      CHECK(currentPaned().get_position() == 600);
      CHECK_FALSE(fixture.componentStateStorePtr->load("classic"));
      auto const savedRes = fixture.storePtr->load("classic");
      REQUIRE(savedRes);
      CHECK_FALSE(*savedRes);
      return;
    }

    SECTION("editing after a reset saves the new layout without restoring the old panel state")
    {
      checkReset("classic");
      addRootSpacer(*dialog);
      CHECK(currentPaned().get_position() == 600);
      REQUIRE(fixture.componentStateStorePtr->load("classic"));

      dialog->response(Gtk::ResponseType::OK);
      drainGtkEvents();
      REQUIRE(controller.editorDialog() == nullptr);
      CHECK(currentPaned().get_position() == 600);
      CHECK_FALSE(fixture.componentStateStorePtr->load("classic"));
      auto const savedRes = fixture.storePtr->load("classic");
      REQUIRE(savedRes);
      REQUIRE(*savedRes);
      auto const& children = (**savedRes).root.children;
      REQUIRE_FALSE(children.empty());
      CHECK(children.back().type == "spacer");
      return;
    }

    SECTION("saving Modern installs its saved panel position without a reset")
    {
      savePosition(*fixture.componentStateStorePtr, "modern", doc.root, 0.6);
      combo.set_active_id("modern");
      currentPaned().set_position(500);
      dialog->response(Gtk::ResponseType::OK);
      drainGtkEvents();
      REQUIRE(controller.editorDialog() == nullptr);
      CHECK(controller.layoutSession().presetId() == "modern");
      CHECK(currentPaned().get_position() == 1800);
      return;
    }

    SECTION("switching presets uses the selected preset's position or its authored default")
    {
      auto const hasModernState = GENERATE(true, false);
      CAPTURE(hasModernState);

      if (hasModernState)
      {
        savePosition(*fixture.componentStateStorePtr, "modern", doc.root, 0.6);
      }

      combo.set_active_id("modern");
      auto const expectedPosition = hasModernState ? 1800 : 600;
      CHECK(currentPaned().get_position() == expectedPosition);
      CHECK(controller.layoutSession().presetId() == "classic");

      currentPaned().set_position(500);
      dialog->response(Gtk::ResponseType::APPLY);
      CHECK(currentPaned().get_position() == expectedPosition);
      CHECK(controller.layoutSession().presetId() == "classic");

      if (hasModernState)
      {
        checkReset("modern");
      }
    }

    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
    CHECK(currentPaned().get_position() == 1200);
  }

  TEST_CASE("ShellLayoutController - Apply previews a customized preset and only Save persists the draft")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto initialPrefs = rt::AppPrefsState{};
    initialPrefs.lastLayoutPreset = "classic";
    fixture.configStorePtr->saveAppPrefs(initialPrefs);
    auto const savedPreset = [&]
    {
      auto prefs = rt::AppPrefsState{};
      fixture.configStorePtr->loadAppPrefs(prefs);
      return prefs.lastLayoutPreset;
    };

    auto custom = LayoutDocument{};
    custom.root = LayoutNode{.id = "custom-classic", .type = "box"};
    REQUIRE(fixture.storePtr->save(custom, "classic"));
    custom.root.id = "custom-modern";
    custom.root.layout["cssClasses"] = LayoutValue{std::vector<std::string>{"custom-modern"}};
    REQUIRE(fixture.storePtr->save(custom, "modern"));
    auto const path = fixture.tempDir / "layouts" / "modern.yaml";
    auto const original = ao::test::readFile(path);

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.activeLayout().root.id == "custom-classic"; }));
    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    presetCombo(*dialog).set_active_id("modern");
    REQUIRE(dialog->document().root.id == "custom-modern");
    REQUIRE(findWidgetByClass<Gtk::Widget>(controller.host(), "custom-modern") != nullptr);

    addRootSpacer(*dialog);
    auto const generation = controller.layoutSession().generation();
    dialog->response(Gtk::ResponseType::APPLY);
    auto* const preview = findWidgetByClass<Gtk::Widget>(controller.host(), "custom-modern");
    REQUIRE(preview != nullptr);
    CHECK(preview->get_first_child() != nullptr);
    CHECK(controller.layoutSession().generation() == generation + 1);
    drainGtkEvents();
    CHECK(controller.layoutSession().generation() == generation + 1);
    CHECK(controller.layoutSession().isEditMode());
    CHECK(controller.activeLayout().root.id == "custom-classic");
    CHECK(savedPreset() == "classic");
    CHECK(ao::test::readFile(path) == original);

    SECTION("closing discards the draft")
    {
      dialog->close();
      drainGtkEvents();
      CHECK(findWidgetByClass<Gtk::Widget>(controller.host(), "custom-modern") == nullptr);
      CHECK(controller.activeLayout().root.id == "custom-classic");
      CHECK(savedPreset() == "classic");
      CHECK(ao::test::readFile(path) == original);
    }

    SECTION("Save installs the edited preset and writes its override")
    {
      auto const inaccessibleState = GENERATE(true, false);
      CAPTURE(inaccessibleState);

      if (inaccessibleState)
      {
        auto const stateDir = fixture.tempDir / "layout-state";
        std::filesystem::create_directory_symlink(stateDir, stateDir);
      }

      dialog->response(Gtk::ResponseType::OK);
      drainGtkEvents();
      CHECK(savedPreset() == "modern");
      CHECK(controller.activeLayout().root.id == "custom-modern");
      REQUIRE(controller.activeLayout().root.children.size() == 1);
      CHECK(controller.activeLayout().root.children.front().type == "spacer");
      auto const loadedRes = fixture.storePtr->load("modern");
      REQUIRE(loadedRes);
      REQUIRE(*loadedRes);
      CHECK((*loadedRes)->root.id == "custom-modern");
      REQUIRE((*loadedRes)->root.children.size() == 1);
      CHECK((*loadedRes)->root.children.front().type == "spacer");
    }

    CHECK(controller.editorDialog() == nullptr);
    CHECK_FALSE(controller.layoutSession().isEditMode());
    CHECK(controller.layoutSession().generation() == generation + 2);
  }

  TEST_CASE("ShellLayoutController - editor retirement preserves a replacement beyond the old hide callback")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().presetId() == "classic"; }));
    auto const topLevelCount = Gtk::Window::list_toplevels().size();
    controller.openEditor();
    drainGtkEvents();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    REQUIRE(Gtk::Window::list_toplevels().size() == topLevelCount + 1);

    dialog->hide();

    CHECK(controller.editorDialog() == nullptr);
    CHECK_FALSE(controller.layoutSession().isEditMode());
    CHECK(Gtk::Window::list_toplevels().size() == topLevelCount + 1);

    controller.openEditor();
    auto* const replacementDialog = controller.editorDialog();
    REQUIRE(replacementDialog != nullptr);
    REQUIRE(replacementDialog != dialog);
    REQUIRE(Gtk::Window::list_toplevels().size() == topLevelCount + 2);

    ::g_signal_emit_by_name(dialog->gobj(), "hide");
    CHECK(controller.editorDialog() == replacementDialog);
    CHECK(controller.layoutSession().isEditMode());

    drainGtkEvents();
    CHECK(controller.editorDialog() == replacementDialog);
    CHECK(controller.layoutSession().isEditMode());
    CHECK(Gtk::Window::list_toplevels().size() == topLevelCount + 1);

    replacementDialog->hide();
    drainGtkEvents();
    CHECK(Gtk::Window::list_toplevels().size() == topLevelCount);
  }

  TEST_CASE("ShellLayoutController - Soul window retirement is deferred beyond the hide callback")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;

    REQUIRE(controller.soulWindow() == nullptr);

    controller.activateAction("shell.showSoul");
    auto* const soulWindow = controller.soulWindow();
    REQUIRE(soulWindow != nullptr);

    soulWindow->hide();
    CHECK(controller.soulWindow() == soulWindow);

    drainGtkEvents();
    CHECK(controller.soulWindow() == nullptr);
  }

  TEST_CASE("ShellLayoutController - loads the default and saved built-in presets")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& configStorePtr = fixture.configStorePtr;
    auto& controller = fixture.controller;

    SECTION("loadLayout load works")
    {
      controller.loadLayout();
      REQUIRE(tryPumpGtkEventsUntil([&controller] { return controller.layoutSession().presetId() == "classic"; }));
      CHECK(controller.activeLayout().root.type == "box");
    }

    SECTION("loadLayout accepts the modern built-in preset")
    {
      auto prefs = rt::AppPrefsState{};
      prefs.lastLayoutPreset = "modern";
      configStorePtr->saveAppPrefs(prefs);

      controller.loadLayout();
      REQUIRE(tryPumpGtkEventsUntil([&controller] { return controller.layoutSession().presetId() == "modern"; }));

      CHECK(controller.activeLayout().root.type == "box");
      CHECK(findNodeById(controller.activeLayout().root, "modern-bar") != nullptr);
    }
  }

  TEST_CASE("ShellLayoutController - startup edits wait for the latest layout load", "[concurrency]")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto const generation = controller.layoutSession().generation();
    auto const owners = fixture.componentStateStorePtr.use_count();
    auto const supersede = GENERATE(false, true);
    CAPTURE(supersede);

    if (supersede)
    {
      auto const dir = fixture.tempDir / "layouts";
      std::filesystem::create_directories(dir);
      std::ofstream{dir / "classic.yaml"} << "layout:\n  version: 99\n  root: future-layout\n";
      controller.loadLayout();
      controller.openEditor();
    }

    auto prefs = rt::AppPrefsState{};
    prefs.lastLayoutPreset = "modern";
    fixture.configStorePtr->saveAppPrefs(prefs);
    controller.loadLayout();

    if (!supersede)
    {
      controller.openEditor();
    }

    CHECK(controller.editorDialog() == nullptr);
    CHECK_FALSE(controller.layoutSession().isEditMode());
    CHECK(controller.layoutSession().generation() == generation);
    // Each load retains the store through presentation, regardless of callback order.
    REQUIRE(tryPumpGtkEventsUntil([&] { return fixture.componentStateStorePtr.use_count() == owners; }));
    CHECK(fixture.runtimeFixture.runtime().notifications().feed().entries.empty());
    CHECK(controller.layoutSession().generation() == generation + 2);
    CHECK(controller.layoutSession().presetId() == "modern");
    REQUIRE(controller.layoutSession().isEditMode());
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    CHECK(dialog->selectedPresetId() == "modern");
    CHECK(findNodeById(dialog->document().root, "modern-bar") != nullptr);
    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
    CHECK(findNodeById(controller.activeLayout().root, "modern-bar") != nullptr);
  }

  TEST_CASE("ShellLayoutController - a stale reload cannot drop an editor request after a panel reset", "[concurrency]")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().presetId() == "classic"; }));
    auto prefs = rt::AppPrefsState{};
    prefs.lastLayoutPreset = "modern";
    fixture.configStorePtr->saveAppPrefs(prefs);
    controller.loadLayout();
    auto const generation = controller.layoutSession().generation();
    controller.resetRuntimeLayoutState();
    REQUIRE(controller.layoutSession().generation() == generation + 1);
    controller.openEditor();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.editorDialog() != nullptr; }));
    CHECK(controller.editorDialog()->selectedPresetId() == "classic");
    CHECK(controller.layoutSession().presetId() == "classic");
    controller.editorDialog()->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
  }

  TEST_CASE("ShellLayoutController - a failed startup tree discards its queued editor request")
  {
    bool attempted = false;
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    controller.registry().registerSharedComponent("box",
                                                  [&attempted](layout::LayoutBuildContext&, LayoutNode const&)
                                                  {
                                                    attempted = true;
                                                    return std::unique_ptr<layout::LayoutComponent>{};
                                                  });
    controller.loadLayout();
    controller.openEditor();
    REQUIRE(tryPumpGtkEventsUntil([&] { return attempted; }));
    CHECK(controller.editorDialog() == nullptr);
    CHECK(controller.layoutSession().presetId().empty());
    CHECK_FALSE(controller.layoutSession().isEditMode());

    REQUIRE(fixture.storePtr->save(LayoutDocument{.root = splitNode("retry")}, "classic"));
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.activeLayout().root.id == "retry"; }));
    CHECK(controller.editorDialog() == nullptr);
    CHECK(findWidget<Gtk::Paned>(controller.host()) != nullptr);
  }

  TEST_CASE("ShellLayoutController - a layout load keeps the preset preferred when it started", "[concurrency]")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& configStorePtr = fixture.configStorePtr;
    auto& controller = fixture.controller;
    auto prefs = rt::AppPrefsState{};
    prefs.lastLayoutPreset = "modern";
    configStorePtr->saveAppPrefs(prefs);

    controller.loadLayout();

    // Nothing orders this save against the worker's preset selection. In a plain
    // build, a worker that reads the store fails here only when it reads after
    // the save; under TSan, its read is reported in either order.
    prefs.lastLayoutPreset = "classic";
    configStorePtr->saveAppPrefs(prefs);

    REQUIRE(tryPumpGtkEventsUntil([&controller] { return controller.layoutSession().presetId() == "modern"; }));
    CHECK(findNodeById(controller.activeLayout().root, "modern-bar") != nullptr);
  }

  TEST_CASE("ShellLayoutController - custom layout rejection falls back without changing the file")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& tempDir = fixture.tempDir;
    auto const& configStorePtr = fixture.configStorePtr;
    auto const& storePtr = fixture.storePtr;
    auto& controller = fixture.controller;

    SECTION("loadLayout falls back from an oversized custom layout without changing its file")
    {
      auto prefs = rt::AppPrefsState{};
      prefs.lastLayoutPreset = "classic";
      configStorePtr->saveAppPrefs(prefs);

      auto const layoutsDir = tempDir / "layouts";
      std::filesystem::create_directories(layoutsDir);
      auto const layoutPath = layoutsDir / "classic.yaml";
      auto const original = std::string(uimodel::LayoutDocumentLimits::kDefaultMaxFileBytes + 1, 'x');
      std::ofstream{layoutPath, std::ios::binary} << original;

      controller.loadLayout();
      REQUIRE(tryPumpGtkEventsUntil([&controller]
                                    { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));

      CHECK(ao::test::readFile(layoutPath) == original);
    }

    SECTION("loadLayout rejects a custom layout outside the GTK schema and preserves its file")
    {
      auto prefs = rt::AppPrefsState{};
      prefs.lastLayoutPreset = "classic";
      configStorePtr->saveAppPrefs(prefs);

      auto custom = LayoutDocument{};
      custom.root.type = "windows.navigationPane";
      REQUIRE(storePtr->save(custom, "classic"));

      auto const layoutPath = tempDir / "layouts" / "classic.yaml";
      auto const original = ao::test::readFile(layoutPath);

      controller.loadLayout();
      REQUIRE(tryPumpGtkEventsUntil([&controller]
                                    { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));

      CHECK(controller.activeLayout().root.type == "box");
      CHECK(ao::test::readFile(layoutPath) == original);
    }
  }

  TEST_CASE("ShellLayoutController - loadLayout falls back from a custom layout a newer version saved and reports it")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;

    auto prefs = rt::AppPrefsState{};
    prefs.lastLayoutPreset = "classic";
    fixture.configStorePtr->saveAppPrefs(prefs);

    auto const layoutsDir = fixture.tempDir / "layouts";
    std::filesystem::create_directories(layoutsDir);
    auto const layoutPath = layoutsDir / "classic.yaml";
    auto const original = std::string{"layout:\n  version: 2\n  root: future-layout\n"};
    std::ofstream{layoutPath, std::ios::binary} << original;

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));

    auto const feed = fixture.runtimeFixture.runtime().notifications().feed();
    REQUIRE(feed.entries.size() == 1);
    CHECK(feed.entries.front().severity == rt::NotificationSeverity::Warning);
    CHECK(std::get<std::string>(feed.entries.front().message) ==
          i18n::requiredText(ao::test::englishMessageCatalog(), i18n::GtkMessageId::ConfigNewerLayout));
    CHECK(ao::test::readFile(layoutPath) == original);
  }

  TEST_CASE("ShellLayoutController - the layout editor reports a preset a newer version saved")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto const layoutsDir = fixture.tempDir / "layouts";
    std::filesystem::create_directories(layoutsDir);
    auto const layoutPath = layoutsDir / "modern.yaml";
    auto const original = std::string{"layout:\n  version: 2\n  root: future-layout\n"};
    std::ofstream{layoutPath, std::ios::binary} << original;

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));
    auto const& notifications = fixture.runtimeFixture.runtime().notifications();
    REQUIRE(notifications.feed().entries.empty());

    controller.openEditor();
    drainGtkEvents();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    presetCombo(*dialog).set_active_id("modern");
    drainGtkEvents();

    auto const feed = notifications.feed();
    REQUIRE(feed.entries.size() == 1);
    CHECK(std::get<std::string>(feed.entries.front().message) ==
          i18n::requiredText(ao::test::englishMessageCatalog(), i18n::GtkMessageId::ConfigNewerLayout));
    CHECK(ao::test::readFile(layoutPath) == original);
  }

  TEST_CASE("ShellLayoutController - wrapping a child in a Center Box keeps it mounted after Save")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto doc = LayoutDocument{.root = LayoutNode{.type = "box"}};
    auto& child = doc.root.children.emplace_back(LayoutNode{.type = "spacer"});
    child.layout["cssClasses"] = LayoutValue{std::vector<std::string>{"wrapped-spacer"}};
    REQUIRE(fixture.storePtr->save(doc, "classic"));
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().presetId() == "classic"; }));
    REQUIRE(findWidgetByClass<Gtk::Widget>(controller.host(), "wrapped-spacer") != nullptr);
    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    auto* const tree = findWidget<Gtk::TreeView>(*dialog);
    REQUIRE(tree != nullptr);
    tree->get_selection()->select(Gtk::TreeModel::Path{"0:0"});
    REQUIRE(dialog->activate_action("editor.wrap_centerBox"));
    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();
    REQUIRE(controller.editorDialog() == nullptr);
    CHECK(findWidgetByClass<Gtk::Widget>(controller.host(), "wrapped-spacer") != nullptr);
    auto const optSaved = ao::test::requireValue(fixture.storePtr->load("classic"));
    REQUIRE(optSaved);
    auto const& wrapper = optSaved->root.children.at(0);
    REQUIRE(wrapper.type == "centerBox");
    CHECK(wrapper.children.at(0).layoutOr<std::string>("slot", "") == "center");
  }

  TEST_CASE("ShellLayoutController - wrapping the Modern search field previews the wrapper in the center slot")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().presetId() == "classic"; }));
    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    presetCombo(*dialog).set_active_id("modern");
    auto* const tree = findWidget<Gtk::TreeView>(*dialog);
    REQUIRE(tree != nullptr);
    tree->get_selection()->select(Gtk::TreeModel::Path{"0:0:1:0:0:1"});
    auto const generation = controller.layoutSession().generation();
    REQUIRE(dialog->activate_action("editor.wrap_box"));
    auto const* const wrapper = findNodeById(dialog->document().root, "box-wrap");
    REQUIRE(wrapper != nullptr);
    CHECK(wrapper->layoutOr<std::string>("slot", "") == "center");
    auto const& filter = wrapper->children.at(0);
    REQUIRE(filter.type == "track.quickFilter");
    CHECK_FALSE(filter.layout.contains("slot"));
    CHECK(filter.layoutOr<bool>("hexpand", false));
    CHECK(controller.layoutSession().generation() == generation + 1);
    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
  }

  TEST_CASE("ShellLayoutController - over-budget editor preview preserves the active GTK tree")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));
    controller.openEditor();
    drainGtkEvents();

    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    auto* const activeChild = controller.host().get_first_child();
    REQUIRE(activeChild != nullptr);

    auto overBudget = LayoutDocument{};
    overBudget.root.type = "box";
    overBudget.root.children.reserve(LayoutDocumentLimits::kDefaultMaxEffectiveEntries);

    for (std::size_t i = 0; i < LayoutDocumentLimits::kDefaultMaxEffectiveEntries; ++i)
    {
      overBudget.root.children.push_back(LayoutNode{.type = "spacer"});
    }

    dialog->signalApplyPreview().emit(overBudget);

    CHECK(controller.host().get_first_child() == activeChild);
    auto const hasVisibleLabel = [&](std::string_view text)
    {
      return std::ranges::any_of(collectAll<Gtk::Label>(*dialog),
                                 [text](auto* label)
                                 { return label->get_visible() && label->get_text().raw().contains(text); });
    };
    auto const failure = std::string_view{"Validation failed on preset 'classic'"};
    CHECK(hasVisibleLabel(failure));
    auto const malformed = LayoutDocument{.root = LayoutNode{.type = "bad-\xff"}};
    dialog->signalApplyPreview().emit(malformed);
    CHECK(controller.host().get_first_child() == activeChild);
    CHECK(hasVisibleLabel(R"(bad-\x{ff})"));
    dialog->response(Gtk::ResponseType::APPLY);
    CHECK_FALSE(hasVisibleLabel(failure));

    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
  }

  TEST_CASE("ShellLayoutController - saving an edited Classic override leaves matching preferences untouched")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto const config = fixture.tempDir / "config.yaml";
    auto const original = std::string{"# Keep this comment\nruntime:\n  version: 1\n  lastLayoutPreset: classic\n"};
    std::ofstream{config} << original;
    auto const originalTime = backdateWriteTime(config);
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().presetId() == "classic"; }));
    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    auto const childCount = dialog->document().root.children.size();
    addRootSpacer(*dialog);
    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();
    REQUIRE(controller.editorDialog() == nullptr);
    CHECK(ao::test::readFile(config) == original);
    CHECK(std::filesystem::last_write_time(config) == originalTime);
    auto const savedRes = fixture.storePtr->load("classic");
    REQUIRE(savedRes);
    REQUIRE(*savedRes);
    REQUIRE((**savedRes).root.children.size() == childCount + 1);
    CHECK((**savedRes).root.children.back().type == "spacer");
  }

  TEST_CASE("ShellLayoutController - editor save leaves Classic untouched if Modern is protected")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto const layouts = fixture.tempDir / "layouts";
    auto const classic = layouts / "classic.yaml";
    auto const modern = layouts / "modern.yaml";
    auto const original = std::string{"layout:\n  version: 1\n  root: {type: box, id: custom}\n"};
    auto const protectedLayout = std::string{"layout:\n  version: 99\n  root: future-layout\n"};
    std::filesystem::create_directories(layouts);
    std::ofstream{classic} << original;
    std::ofstream{modern} << protectedLayout;
    auto const classicTime = backdateWriteTime(classic);
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.activeLayout().root.id == "custom"; }));
    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    addRootSpacer(*dialog);
    REQUIRE(dialog->document().root.children.size() == 1);
    presetCombo(*dialog).set_active_id("modern");

    SECTION("writing the fallback draft")
    {
      addRootSpacer(*dialog);
    }

    SECTION("removing the override")
    {
      resetPreset(*dialog);
    }

    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();
    CHECK(ao::test::readFile(classic) == original);
    CHECK(std::filesystem::last_write_time(classic) == classicTime);
    CHECK(ao::test::readFile(modern) == protectedLayout);
    REQUIRE(controller.editorDialog() == dialog);
    auto* const error = findSaveErrorDialog();
    REQUIRE(error != nullptr);
    CHECK(std::ranges::any_of(collectAll<Gtk::Label>(*error),
                              [](Gtk::Label* label) { return label->get_text().casefold().raw().contains("modern"); }));
    error->close();
    drainGtkEvents();
    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
    CHECK(controller.activeLayout().root.children.empty());
    CHECK(ao::test::readFile(classic) == original);
    CHECK(ao::test::readFile(modern) == protectedLayout);
    auto const loadedRes = ShellLayoutStore{layouts}.load("classic");
    REQUIRE(loadedRes);
    REQUIRE(*loadedRes);
    CHECK((**loadedRes).root.children.empty());
  }

  TEST_CASE("ShellLayoutController - editor save installs the edited preset without a configuration location")
  {
    auto fixture = ShellLayoutControllerFixture{
      .configStorePtr = std::make_shared<AppConfigStore>(rt::ConfigStore::NoLocation{}),
      .storePtr = std::make_shared<ShellLayoutStore>(rt::ConfigStore::NoLocation{}),
      .componentStateStorePtr = nullptr,
    };
    auto& controller = fixture.controller;
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().presetId() == "classic"; }));
    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    presetCombo(*dialog).set_active_id("modern");
    auto const childCount = dialog->document().root.children.size();
    addRootSpacer(*dialog);
    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();

    REQUIRE(controller.editorDialog() == nullptr);
    auto prefs = rt::AppPrefsState{};
    fixture.configStorePtr->loadAppPrefs(prefs);
    CHECK(prefs.lastLayoutPreset == "modern");
    CHECK(controller.layoutSession().presetId() == "modern");
    auto const& root = controller.activeLayout().root;
    CHECK(findNodeById(root, "modern-bar") != nullptr);
    REQUIRE(root.children.size() == childCount + 1);
    CHECK(root.children.back().type == "spacer");
    CHECK_FALSE(std::filesystem::exists("config.yaml"));
    CHECK_FALSE(std::filesystem::exists("modern.yaml"));
  }

  TEST_CASE("ShellLayoutController - editor save rejects edits and preset switches if stored preferences are rejected")
  {
    auto const switchPreset = GENERATE(true, false);
    CAPTURE(switchPreset);
    auto const configDir = ao::test::TempDir{};
    auto config = configDir.path() / "config.yaml";
    auto original = std::string{};
    bool newer = false;
    auto expectedEscape = std::string_view{};

    SECTION("a newer version wrote the preferences")
    {
      newer = true;
      original = "runtime:\n  version: 99\n  future: kept\nwindow:\n  width: 1234\n";
    }

    SECTION("the preset is not a scalar")
    {
      original = "runtime:\n  version: 1\n  lastLayoutPreset: []\n  lastThemePreset: modern\n";
    }

    SECTION("a duplicate key contains a non-UTF-8 byte")
    {
      expectedEscape = R"(\x{ff})";
      original = "\xff: first\n\xff: second\n";
    }

    SECTION("a duplicate key contains an embedded NUL before the rejection reason")
    {
      expectedEscape = R"(pre\u{0}post appears more than once)";
      original = "\"pre\\0post\": first\n\"pre\\0post\": second\n";
    }

    SECTION("the rejected file has a non-UTF-8 path")
    {
      expectedEscape = R"(\x{ff})";
      config = configDir.path() / "config-\xff.yaml";
      original = "[]\n";
    }

    std::ofstream{config, std::ios::binary} << original;
    auto fixture = ShellLayoutControllerFixture{.configStorePtr = std::make_shared<AppConfigStore>(config)};
    auto& controller = fixture.controller;
    auto const layouts = fixture.tempDir / "layouts";
    auto const classic = layouts / "classic.yaml";
    REQUIRE(fixture.storePtr->save(panelLayoutDocument(), "classic"));
    auto const originalLayout = ao::test::readFile(classic);
    auto const classicTime = backdateWriteTime(classic);
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().presetId() == "classic"; }));
    REQUIRE(fixture.configStorePtr->hasNewerGroup(rt::kAppPrefsConfigGroup) == newer);
    auto const childCount = controller.activeLayout().root.children.size();
    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);

    if (switchPreset)
    {
      presetCombo(*dialog).set_active_id("modern");
    }
    else
    {
      addRootSpacer(*dialog);
      REQUIRE(dialog->document().root.children.size() == childCount + 1);
    }

    auto const generation = controller.layoutSession().generation();
    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();
    CHECK(ao::test::readFile(config) == original);
    CHECK(ao::test::readFile(classic) == originalLayout);
    CHECK(std::filesystem::last_write_time(classic) == classicTime);
    CHECK_FALSE(std::filesystem::exists(layouts / "modern.yaml"));
    CHECK(controller.activeLayout().root.children.size() == childCount);
    CHECK(controller.layoutSession().presetId() == "classic");
    CHECK(controller.layoutSession().generation() == generation);
    REQUIRE(controller.editorDialog() == dialog);
    CHECK(dialog->get_visible());
    CHECK(dialog->selectedPresetId() == (switchPreset ? "modern" : "classic"));

    if (!switchPreset)
    {
      CHECK(dialog->document().root.children.size() == childCount + 1);
    }

    auto* const error = findSaveErrorDialog();
    REQUIRE(error != nullptr);

    if (auto const& catalog = ao::test::englishMessageCatalog(); newer)
    {
      CHECK(findLabelByText(
              *error, std::string{i18n::requiredText(catalog, i18n::GtkMessageId::LayoutPreferencesNewer)}) != nullptr);
    }
    else
    {
      auto prefs = rt::AppPrefsState{};
      auto const loadedRes = fixture.configStorePtr->loadAppPrefsChecked(prefs);
      REQUIRE_FALSE(loadedRes);
      auto expectedDetail = loadedRes.error().message;

      if (!expectedEscape.empty())
      {
        expectedDetail = utility::quoteDiagnosticText(expectedDetail);
        REQUIRE(expectedDetail.contains(expectedEscape));
      }

      auto const expected =
        i18n::requiredFormat(catalog, i18n::GtkMessageId::LayoutPreferencesUnreadable, {{"detail", expectedDetail}});
      CHECK(findLabelByText(*error, expected) != nullptr);
    }

    error->close();
    drainGtkEvents();
    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
    auto const beforeLoad = controller.layoutSession().generation();
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().generation() > beforeLoad; }));
    CHECK(controller.layoutSession().presetId() == "classic");
  }

  TEST_CASE("ShellLayoutController - editor save restores overrides and allows retry after a preference write error")
  {
    auto const malformedPath = GENERATE(false, true);
    CAPTURE(malformedPath);
    auto const configDir = ao::test::TempDir{};
    auto const config = configDir.path() / (malformedPath ? "config-\xff.yaml" : "config.yaml");
    auto fixture = ShellLayoutControllerFixture{.configStorePtr = std::make_shared<AppConfigStore>(config)};
    auto& controller = fixture.controller;
    auto const layouts = fixture.tempDir / "layouts";
    auto const classic = layouts / "classic.yaml";
    auto const modern = layouts / "modern.yaml";
    auto const state = fixture.tempDir / "layout-state" / "classic.yaml";
    auto doc = panelLayoutDocument();
    doc.root.id = "custom";
    REQUIRE(fixture.storePtr->save(doc, "classic"));
    std::ofstream{classic, std::ios::app} << "\n# Preserve on rollback\n";
    savePosition(*fixture.componentStateStorePtr, "classic", doc.root.children.front(), 0.42);
    auto const original = ao::test::readFile(classic);
    auto const originalState = ao::test::readFile(state);
    REQUIRE_FALSE(originalState.empty());
    std::ofstream{config}
      << "runtime:\n  version: 1\n  lastLayoutPreset: classic\n  lastThemePreset: classic\nwindow:\n  width: 1234\n";
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.activeLayout().root.id == "custom"; }));
    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    resetPreset(*dialog);
    presetCombo(*dialog).set_active_id("modern");
    addRootSpacer(*dialog);
    auto const generation = controller.layoutSession().generation();
    auto const configBackup = configDir.path() / "saved-config.yaml";
    std::filesystem::rename(config, configBackup);
    std::filesystem::create_directory(config);
    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();
    CHECK(std::filesystem::exists(classic));
    CHECK_FALSE(std::filesystem::exists(modern));
    CHECK(controller.layoutSession().generation() == generation);
    CHECK(controller.layoutSession().presetId() == "classic");
    auto prefs = rt::AppPrefsState{};
    fixture.configStorePtr->loadAppPrefs(prefs);
    CHECK(prefs.lastLayoutPreset == "classic");
    REQUIRE(controller.editorDialog() == dialog);
    CHECK(ao::test::readFile(classic) == original);
    CHECK(ao::test::readFile(state) == originalState);
    auto* const error = findSaveErrorDialog();
    REQUIRE(error != nullptr);
    auto const context = i18n::requiredFormat(
      ao::test::englishMessageCatalog(), i18n::GtkMessageId::LayoutPreferencesSaveFailed, {{"detail", ""}});
    auto const expectedPath = malformedPath ? R"(config-\x{ff}.yaml)" : config.native();
    CHECK(std::ranges::any_of(collectAll<Gtk::Label>(*error),
                              [&](Gtk::Label* label)
                              {
                                auto const message = label->get_text();
                                return message.raw().starts_with(context) && message.raw().contains(expectedPath);
                              }));
    error->close();
    drainGtkEvents();
    std::filesystem::remove(config);
    std::filesystem::rename(configBackup, config);
    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();
    REQUIRE(controller.editorDialog() == nullptr);
    CHECK(controller.layoutSession().presetId() == "modern");
    CHECK_FALSE(std::filesystem::exists(classic));
    CHECK_FALSE(std::filesystem::exists(state));
    auto const savedRes = ShellLayoutStore{layouts}.load("modern");
    REQUIRE(savedRes);
    REQUIRE(*savedRes);
    REQUIRE_FALSE((**savedRes).root.children.empty());
    CHECK((**savedRes).root.children.back().type == "spacer");
    auto const freshConfig = AppConfigStore{config};
    auto freshPrefs = rt::AppPrefsState{};
    freshConfig.loadAppPrefs(freshPrefs);
    CHECK(freshPrefs.lastLayoutPreset == "modern");
    CHECK(freshPrefs.lastThemePreset == "classic");
    auto window = WindowState{};
    freshConfig.loadWindow(window);
    CHECK(window.width == 1234);
  }

  TEST_CASE("ShellLayoutController - editor save failure keeps the draft open and reports the error")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& tempDir = fixture.tempDir;
    auto const& configStorePtr = fixture.configStorePtr;
    auto& controller = fixture.controller;

    auto prefs = rt::AppPrefsState{};
    prefs.lastLayoutPreset = "classic";
    configStorePtr->saveAppPrefs(prefs);

    auto const layoutsDir = tempDir / "layouts";
    std::filesystem::create_directories(layoutsDir);
    auto const layoutPath = layoutsDir / "classic.yaml";
    auto const original = std::string{"layout:\n  version: 99\n  root: future-layout\n"};
    std::ofstream{layoutPath, std::ios::binary} << original;

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));
    controller.openEditor();
    drainGtkEvents();

    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    auto const activeRootChildCount = controller.activeLayout().root.children.size();
    addRootSpacer(*dialog);
    CHECK(dialog->document().root.children.size() == activeRootChildCount + 1);

    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();

    REQUIRE(controller.editorDialog() == dialog);
    CHECK(dialog->get_visible());
    CHECK(controller.activeLayout().root.children.size() == activeRootChildCount);
    CHECK(ao::test::readFile(layoutPath) == original);

    auto* const errorDialog = findSaveErrorDialog();
    REQUIRE(errorDialog != nullptr);
    CHECK(errorDialog->get_visible());
    CHECK(errorDialog->get_transient_for() == dialog);
    errorDialog->close();
    drainGtkEvents();

    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
  }

  TEST_CASE("ShellLayoutController - entering the editor checkpoints the latest pending divider position")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto const doc = LayoutDocument{.root = splitNode("divider")};
    REQUIRE(fixture.storePtr->save(doc, "classic"));
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.activeLayout().root.id == "divider"; }));
    auto allocationHost = AllocationHost{controller.host()};

    {
      auto& live = fixture.currentPaned(allocationHost);
      REQUIRE(live.get_position() == 200);
      live.set_position(310);
      live.set_position(460);
    }

    auto const optLive = resolveComponentState(controller.layoutSession().componentState(), doc.root);
    REQUIRE(optLive);
    CHECK(optLive->state.at("positionPercent").asDouble() == 0.46);
    CHECK_FALSE(fixture.componentStateStorePtr->load("classic"));

    auto const save = GENERATE(false, true);
    auto const inaccessibleState = save && GENERATE(false, true);
    CAPTURE(save, inaccessibleState);

    if (inaccessibleState)
    {
      auto const stateDir = fixture.tempDir / "layout-state";
      std::filesystem::create_directory_symlink(stateDir, stateDir);
    }

    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    CHECK(fixture.currentPaned(allocationHost).get_position() == 460);
    fixture.currentPaned(allocationHost).set_position(720);
    dialog->response(save ? Gtk::ResponseType::OK : Gtk::ResponseType::CANCEL);
    drainGtkEvents();
    REQUIRE(controller.editorDialog() == nullptr);
    CHECK(fixture.currentPaned(allocationHost).get_position() == 460);

    if (inaccessibleState)
    {
      CHECK_FALSE(fixture.componentStateStorePtr->load("classic"));
      return;
    }

    CHECK(fixture.savedClassicPosition(doc.root) == 0.46);
  }

  TEST_CASE("ShellLayoutController - switching presets retries a failed divider checkpoint only after Save succeeds")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto const doc = LayoutDocument{.root = splitNode("divider")};
    REQUIRE(fixture.storePtr->save(doc, "classic"));
    savePosition(*fixture.componentStateStorePtr, "classic", doc.root, 0.2);
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.activeLayout().root.id == "divider"; }));
    auto allocationHost = AllocationHost{controller.host()};
    auto& paned = fixture.currentPaned(allocationHost);
    REQUIRE(paned.get_position() == 200);
    auto const stateDir = fixture.tempDir / "layout-state";
    auto const backup = fixture.tempDir / "saved-state";
    std::filesystem::rename(stateDir, backup);
    std::filesystem::create_directory_symlink(stateDir, stateDir);
    paned.set_position(460);
    controller.openEditor();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    auto const& session = controller.layoutSession();
    REQUIRE(session.checkpointRevision() != session.interactionRevision());
    REQUIRE(std::filesystem::remove(stateDir));
    std::filesystem::rename(backup, stateDir);
    presetCombo(*dialog).set_active_id("modern");

    auto const config = fixture.tempDir / "config.yaml";
    REQUIRE(std::filesystem::create_directory(config));
    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();
    REQUIRE(controller.editorDialog() == dialog);
    REQUIRE(session.presetId() == "classic");
    CHECK(fixture.savedClassicPosition(doc.root) == 0.2);
    auto* const error = findSaveErrorDialog();
    REQUIRE(error != nullptr);
    error->close();
    drainGtkEvents();
    REQUIRE(std::filesystem::remove(config));

    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();
    REQUIRE(controller.editorDialog() == nullptr);
    REQUIRE(session.presetId() == "modern");
    CHECK(fixture.savedClassicPosition(doc.root) == 0.46);
  }

  TEST_CASE("ShellLayoutController - a reload keeps divider changes made before its callback", "[concurrency]")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto const doc = LayoutDocument{.root = splitNode("divider")};
    REQUIRE(fixture.storePtr->save(doc, "classic"));
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.activeLayout().root.id == "divider"; }));
    auto allocationHost = AllocationHost{controller.host()};
    auto& paned = fixture.currentPaned(allocationHost);
    REQUIRE(paned.get_position() == 200);
    auto replacement = doc;
    replacement.root.children.front().id = "reloaded";
    REQUIRE(fixture.storePtr->save(replacement, "classic"));
    auto const stateDir = fixture.tempDir / "layout-state";

    SECTION("movement while the worker owns an older snapshot")
    {
      controller.loadLayout();
      paned.set_position(460);
    }

    SECTION("the checkpoint before the reload cannot write the state file")
    {
      std::filesystem::create_directory_symlink(stateDir, stateDir);
      paned.set_position(460);
      controller.loadLayout();
    }

    controller.openEditor();
    CHECK(controller.editorDialog() == nullptr);
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.editorDialog() != nullptr; }));
    auto const checkReload = [&](LayoutDocument const& layout)
    {
      CHECK(findNodeById(layout.root, "reloaded") != nullptr);
      CHECK(fixture.currentPaned(allocationHost).get_position() == 460);
    };
    checkReload(controller.editorDialog()->document());
    controller.editorDialog()->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
    checkReload(controller.activeLayout());

    if (std::filesystem::is_symlink(stateDir))
    {
      REQUIRE(std::filesystem::remove(stateDir));
      auto const generation = controller.layoutSession().generation();
      controller.loadLayout();
      REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().generation() > generation; }));
      checkReload(controller.activeLayout());
    }

    CHECK(fixture.savedClassicPosition(replacement.root) == 0.46);
  }

  TEST_CASE("ShellLayoutController - editor cancel restores a persistable shell generation")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& configStorePtr = fixture.configStorePtr;
    auto const& storePtr = fixture.storePtr;
    auto const& componentStateStorePtr = fixture.componentStateStorePtr;
    auto& controller = fixture.controller;

    auto prefs = rt::AppPrefsState{};
    prefs.lastLayoutPreset = "classic";
    configStorePtr->saveAppPrefs(prefs);
    REQUIRE(storePtr->save(panelLayoutDocument(), "classic"));

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));
    controller.openEditor();
    drainGtkEvents();

    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();

    auto allocationHost = AllocationHost{controller.host()};
    allocationHost.allocateChild(1000, 400);
    auto* const paned = findWidget<Gtk::Paned>(controller.host());
    REQUIRE(paned != nullptr);
    paned->set_position(400);

    CHECK(controller.layoutSession().componentState().components.contains("main-paned"));
    REQUIRE(tryPumpGtkEventsUntil([&] { return componentStateStorePtr->load("classic").has_value(); }));
    auto const optPersisted = componentStateStorePtr->load("classic");
    REQUIRE(optPersisted);
    REQUIRE(optPersisted->components.contains("main-paned"));
    CHECK(optPersisted->components.at("main-paned").type == "split");
    CHECK(optPersisted->components.at("main-paned").state.contains("positionPercent"));
  }

  TEST_CASE("ShellLayoutController - ordinary editor close restores layout and theme previews")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& configStorePtr = fixture.configStorePtr;
    auto& themeCoordinator = fixture.themeCoordinator;
    auto& controller = fixture.controller;

    auto prefs = rt::AppPrefsState{};
    prefs.lastLayoutPreset = "classic";
    prefs.lastThemePreset = "classic";
    configStorePtr->saveAppPrefs(prefs);
    themeCoordinator.load(*configStorePtr);

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));
    controller.openEditor();
    drainGtkEvents();

    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    auto preview = controller.activeLayout();
    preview.root.layout["cssClasses"] = LayoutValue{std::vector<std::string>{"editor-close-preview"}};
    dialog->signalApplyPreview().emit(preview);
    dialog->setSelectedThemeId("modern");
    drainGtkEvents();

    auto* const previewRoot = controller.host().get_first_child();
    REQUIRE(previewRoot != nullptr);
    REQUIRE(hasCssClass(*previewRoot, "editor-close-preview"));
    REQUIRE(themeCoordinator.activeTheme() == uimodel::ThemePreset::Modern);
    REQUIRE(controller.layoutSession().isEditMode());

    dialog->close();
    drainGtkEvents();

    CHECK(controller.editorDialog() == nullptr);
    CHECK_FALSE(controller.layoutSession().isEditMode());
    auto* const restoredRoot = controller.host().get_first_child();
    REQUIRE(restoredRoot != nullptr);
    CHECK_FALSE(hasCssClass(*restoredRoot, "editor-close-preview"));
    CHECK(themeCoordinator.activeTheme() == uimodel::ThemePreset::Classic);
  }

  TEST_CASE("ShellLayoutController - ending a theme preview leaves persisted preferences unchanged")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& configStorePtr = fixture.configStorePtr;
    auto& themeCoordinator = fixture.themeCoordinator;
    auto& controller = fixture.controller;

    auto prefs = rt::AppPrefsState{};
    prefs.lastLayoutPreset = "classic";
    prefs.lastThemePreset = "classic";
    configStorePtr->saveAppPrefs(prefs);
    themeCoordinator.load(*configStorePtr);

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));

    controller.openEditor();
    drainGtkEvents();

    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    CHECK(dialog->selectedThemeId() == "classic");

    dialog->setSelectedThemeId("modern");
    drainGtkEvents();
    CHECK(themeCoordinator.activeTheme() == uimodel::ThemePreset::Modern);

    auto const action = GENERATE(std::string{"Cancel"}, std::string{"Save"});
    auto* const button = findButtonByLabel(*dialog, action);
    REQUIRE(button != nullptr);
    emitClicked(*button);
    drainGtkEvents();

    auto savedPrefs = rt::AppPrefsState{};
    configStorePtr->loadAppPrefs(savedPrefs);
    CHECK(savedPrefs.lastLayoutPreset == "classic");
    CHECK(savedPrefs.lastThemePreset == "classic");
    CHECK(themeCoordinator.activeTheme() == uimodel::ThemePreset::Classic);
  }

  TEST_CASE("ShellLayoutController - repeated attachment revokes the previous action generation")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& window = fixture.window;
    auto& controller = fixture.controller;

    controller.attachToWindow();
    auto* const actionMap = dynamic_cast<Gio::ActionMap*>(&window);
    REQUIRE(actionMap != nullptr);
    auto oldActionPtr = std::dynamic_pointer_cast<Gio::SimpleAction>(actionMap->lookup_action("shell.showSoul"));
    REQUIRE(oldActionPtr);
    oldActionPtr->activate();
    REQUIRE(controller.soulWindow() != nullptr);
    controller.soulWindow()->hide();
    drainGtkEvents();
    REQUIRE(controller.soulWindow() == nullptr);

    controller.attachToWindow();
    auto newActionPtr = std::dynamic_pointer_cast<Gio::SimpleAction>(actionMap->lookup_action("shell.showSoul"));
    REQUIRE(newActionPtr);
    CHECK(newActionPtr.get() != oldActionPtr.get());

    oldActionPtr->activate();
    CHECK(controller.soulWindow() == nullptr);

    newActionPtr->activate();
    CHECK(controller.soulWindow() != nullptr);
  }

  TEST_CASE("ShellLayoutController - playPause resumes restored idle playback and stop is transport-gated")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& runtime = fixture.runtimeFixture.runtime();
    auto& window = fixture.window;
    auto& playback = fixture.runtimeFixture.runtime().playback();
    auto& controller = fixture.controller;

    rt::test::addReadyAudioProvider(runtime);
    auto const fixturePath = audio::test::requireAudioFixture("basic_metadata.flac").string();
    auto const trackId = addRuntimeTrack(
      fixture.runtimeFixture.owner(), library::test::TrackSpec{.title = "Restored", .uri = fixturePath});
    runtime.sources().reloadAllTracks();
    auto const viewRes = runtime.workspace().navigate({.target = rt::kAllTracksListId});
    REQUIRE(viewRes);
    REQUIRE(playback.commands().startFromView(*viewRes, trackId));
    REQUIRE(tryWaitForPlaybackSettlement(runtime, trackId));
    playback.commands().seek(std::chrono::milliseconds{50});
    REQUIRE(runtime.savePlaybackSession());
    playback.commands().stop();
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    controller.attachToWindow();
    controller.refreshExportedActions();

    auto* actionMap = dynamic_cast<Gio::ActionMap*>(&window);
    REQUIRE(actionMap != nullptr);
    auto const stopActionPtr = actionMap->lookup_action("playback.stop");
    REQUIRE(stopActionPtr != nullptr);
    CHECK(stopActionPtr->property_enabled() == false);

    controller.activateAction("playback.playPause");
    CHECK(playback.snapshot().transport.transport == audio::Transport::Playing);
    CHECK(playback.snapshot().transport.nowPlaying.trackId == trackId);

    controller.refreshExportedActions();
    CHECK(stopActionPtr->property_enabled() == true);

    controller.activateAction("playback.stop");
    CHECK(playback.snapshot().transport.transport == audio::Transport::Idle);
  }

  TEST_CASE("ShellLayoutController - resetting runtime panel state preserves the customized layout file")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& tempDir = fixture.tempDir;
    auto const& storePtr = fixture.storePtr;
    auto const& componentStateStorePtr = fixture.componentStateStorePtr;
    auto& controller = fixture.controller;

    auto const doc = panelLayoutDocument();
    REQUIRE(storePtr->save(doc, "classic"));
    auto const layoutPath = tempDir / "layouts" / "classic.yaml";
    auto const original = ao::test::readFile(layoutPath);

    auto const* split = findNodeById(doc.root, "main-paned");
    REQUIRE(split != nullptr);
    savePosition(*componentStateStorePtr, "classic", *split, 0.42);

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));
    REQUIRE(controller.layoutSession().componentState().components.contains("main-paned"));

    controller.resetRuntimeLayoutState();

    CHECK(controller.layoutSession().componentState().components.empty());
    CHECK_FALSE(componentStateStorePtr->load("classic").has_value());
    auto const loadedLayoutRes = storePtr->load("classic");
    REQUIRE(loadedLayoutRes);
    CHECK((*loadedLayoutRes).has_value());
    CHECK(ao::test::readFile(layoutPath) == original);
  }

  TEST_CASE("ShellLayoutController - declining panel promotion preserves layout defaults and runtime state")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& storePtr = fixture.storePtr;
    auto const& componentStateStorePtr = fixture.componentStateStorePtr;
    auto& controller = fixture.controller;

    auto const doc = panelLayoutDocument();
    REQUIRE(storePtr->save(doc, "classic"));

    auto const* split = findNodeById(doc.root, "main-paned");
    REQUIRE(split != nullptr);

    savePosition(*componentStateStorePtr, "classic", *split, 0.42);

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));

    controller.setConfirmPromotionCallback(
      [](std::string const& /*presetId*/, ShellLayoutController::ConfirmPromotionAnswer answer) { answer(false); });
    controller.saveCurrentPanelSizesAsLayoutDefaults();

    auto savedRes = storePtr->load("classic");
    REQUIRE(savedRes);
    REQUIRE(*savedRes);
    auto const& savedDoc = **savedRes;

    auto const* savedSplit = findNodeById(savedDoc.root, "main-paned");
    REQUIRE(savedSplit != nullptr);
    CHECK(savedSplit->props.at("position").asInt() == 200);

    auto optUntouchedState = componentStateStorePtr->load("classic");
    REQUIRE(optUntouchedState);
    CHECK(optUntouchedState->components.contains("main-paned"));
  }

  TEST_CASE("ShellLayoutController - Classic promotes the detail panel size on its nested template reference")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    auto const prepared = ao::test::requireValue(prepareLayout(layout::makeDefaultLayout()));
    auto const* const detail = findNodeById(prepared.effectiveRoot(), "layout");
    REQUIRE(detail != nullptr);
    REQUIRE(detail->type == "collapsibleSplit");
    auto state = LayoutComponentStateDocument{.preset = "classic"};
    state.components[detail->id] = LayoutComponentStateEntry{
      .type = detail->type,
      .baselineHash = componentBaselineHash(*detail),
      .state = {{"size", LayoutValue{std::int64_t{437}}}, {"revealed", LayoutValue{true}}},
    };
    REQUIRE(fixture.componentStateStorePtr->trySave("classic", state));
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return controller.layoutSession().presetId() == "classic"; }));
    REQUIRE(resolveComponentState(controller.layoutSession().componentState(), *detail));
    controller.saveCurrentPanelSizesAsLayoutDefaults();
    auto const optSaved = ao::test::requireValue(fixture.storePtr->load("classic"));
    REQUIRE(optSaved);
    auto const reloaded = ao::test::requireValue(prepareLayout(*optSaved));
    auto const* const promoted = findNodeById(reloaded.effectiveRoot(), "layout");
    REQUIRE(promoted != nullptr);
    CHECK(promoted->propertyOr<std::int64_t>("position", -1) == 437);
    auto const optResidual = fixture.componentStateStorePtr->load("classic");
    REQUIRE(optResidual);
    auto const optEntry = resolveComponentState(*optResidual, *promoted);
    REQUIRE(optEntry);
    CHECK_FALSE(optEntry->state.contains("size"));
    CHECK(optEntry->state.at("revealed").asBool());
  }

  TEST_CASE("ShellLayoutController - panel promotion saves geometry defaults and retains nongeometry state")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& storePtr = fixture.storePtr;
    auto const& componentStateStorePtr = fixture.componentStateStorePtr;
    auto& controller = fixture.controller;

    auto const doc = panelLayoutDocument();
    REQUIRE(storePtr->save(doc, "classic"));

    auto const* split = findNodeById(doc.root, "main-paned");
    auto const* collapsible = findNodeById(doc.root, "detail-split");
    REQUIRE(split != nullptr);
    REQUIRE(collapsible != nullptr);

    auto stateDoc = uimodel::LayoutComponentStateDocument{.preset = "classic"};
    stateDoc.components["main-paned"] = uimodel::LayoutComponentStateEntry{
      .type = "split",
      .stateVersion = uimodel::kStateEntryVersion,
      .baselineHash = uimodel::componentBaselineHash(*split),
      .state = {{"positionPercent", uimodel::LayoutValue{0.42}}},
    };
    stateDoc.components["detail-split"] = uimodel::LayoutComponentStateEntry{
      .type = "collapsibleSplit",
      .stateVersion = uimodel::kStateEntryVersion,
      .baselineHash = uimodel::componentBaselineHash(*collapsible),
      .state =
        {
          {"size", uimodel::LayoutValue{static_cast<std::int64_t>(320)}},
          {"revealed", uimodel::LayoutValue{false}},
        },
    };
    REQUIRE(componentStateStorePtr->trySave("classic", stateDoc));

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));

    controller.setConfirmPromotionCallback(
      [](std::string const& /*presetId*/, ShellLayoutController::ConfirmPromotionAnswer answer) { answer(true); });
    controller.saveCurrentPanelSizesAsLayoutDefaults();

    auto savedRes = storePtr->load("classic");
    REQUIRE(savedRes);
    REQUIRE(*savedRes);
    auto const& savedDoc = **savedRes;

    auto const* savedSplit = findNodeById(savedDoc.root, "main-paned");
    auto const* savedCollapsible = findNodeById(savedDoc.root, "detail-split");
    REQUIRE(savedSplit != nullptr);
    REQUIRE(savedCollapsible != nullptr);

    CHECK_FALSE(savedSplit->props.contains("position"));
    CHECK(savedSplit->props.at("initialPositionPercent").asDouble() == 0.42);
    CHECK(savedCollapsible->props.at("position").asInt() == 320);
    CHECK_FALSE(savedCollapsible->props.contains("initialPositionPercent"));

    auto optPromotedState = componentStateStorePtr->load("classic");
    REQUIRE(optPromotedState);
    CHECK_FALSE(optPromotedState->components.contains("main-paned"));
    REQUIRE(optPromotedState->components.contains("detail-split"));
    auto const& remainingEntry = optPromotedState->components.at("detail-split");
    CHECK(remainingEntry.baselineHash == uimodel::componentBaselineHash(*savedCollapsible));
    CHECK(remainingEntry.state.size() == 1);
    CHECK(remainingEntry.state.at("revealed").asBool(true) == false);
  }

  TEST_CASE("ShellLayoutController - teardown revokes exported actions while the window remains alive")
  {
    [[maybe_unused]] auto const appPtr = ensureRegisteredGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    auto window = Gtk::ApplicationWindow{};
    window.set_application(appPtr);
    auto themeCoordinator = ThemeCoordinator{};
    auto playbackActions = uimodel::PlaybackActions{runtime.playback(), {}};
    auto const unrelatedActionPtr = Gio::SimpleAction::create("unrelated");
    window.add_action(unrelatedActionPtr);
    auto retainedShellActionPtr = Glib::RefPtr<Gio::SimpleAction>{};
    auto const topLevelCount = Gtk::Window::list_toplevels().size();
    auto const tempDir = fixture.tempDir().path();

    {
      auto controller =
        ShellLayoutController{runtime,
                              fixture.editing(),
                              window,
                              std::make_shared<AppConfigStore>(tempDir / "config.yaml"),
                              std::make_shared<ShellLayoutStore>(tempDir / "layouts"),
                              std::make_shared<ShellLayoutComponentStateStore>(tempDir / "layout-state"),
                              ShellLayoutCollaborators{
                                .textCatalog = ao::test::englishMessageCatalog(),
                                .playbackActions = &playbackActions,
                                .themeCoordinator = &themeCoordinator,
                                .outputDeviceIntent = uimodel::OutputDeviceIntent::discarded(),
                              }};
      controller.attachToWindow();
      retainedShellActionPtr = std::dynamic_pointer_cast<Gio::SimpleAction>(window.lookup_action("shell.showSoul"));
      REQUIRE(retainedShellActionPtr);
      retainedShellActionPtr->activate();
      REQUIRE(controller.soulWindow() != nullptr);
      REQUIRE(Gtk::Window::list_toplevels().size() == topLevelCount + 1);
      controller.soulWindow()->hide();
      drainGtkEvents();
      REQUIRE(controller.soulWindow() == nullptr);
      REQUIRE(Gtk::Window::list_toplevels().size() == topLevelCount);
    }

    CHECK(window.lookup_action("shell.showSoul") == nullptr);
    auto const currentUnrelatedActionPtr = window.lookup_action("unrelated");
    REQUIRE(currentUnrelatedActionPtr);
    CHECK(currentUnrelatedActionPtr.get() == unrelatedActionPtr.get());

    retainedShellActionPtr->activate();
    drainGtkEvents();
    CHECK(Gtk::Window::list_toplevels().size() == topLevelCount);
  }

  TEST_CASE("ShellLayoutController - teardown releases the stores captured by a pending layout load", "[concurrency]")
  {
    [[maybe_unused]] auto const appPtr = ensureRegisteredGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    auto window = Gtk::ApplicationWindow{};
    window.set_application(appPtr);
    auto themeCoordinator = ThemeCoordinator{};
    auto playbackActions = uimodel::PlaybackActions{runtime.playback(), {}};
    auto const tempDir = fixture.tempDir().path();
    auto configStorePtr = std::make_shared<AppConfigStore>(tempDir / "config.yaml");
    auto layoutStorePtr = std::make_shared<ShellLayoutStore>(tempDir / "layouts");
    auto componentStateStorePtr = std::make_shared<ShellLayoutComponentStateStore>(tempDir / "layout-state");
    auto const weakConfigStorePtr = std::weak_ptr{configStorePtr};
    auto const weakLayoutStorePtr = std::weak_ptr{layoutStorePtr};
    auto const weakComponentStateStorePtr = std::weak_ptr{componentStateStorePtr};

    {
      auto controller = ShellLayoutController{runtime,
                                              fixture.editing(),
                                              window,
                                              std::move(configStorePtr),
                                              std::move(layoutStorePtr),
                                              std::move(componentStateStorePtr),
                                              ShellLayoutCollaborators{
                                                .textCatalog = ao::test::englishMessageCatalog(),
                                                .playbackActions = &playbackActions,
                                                .themeCoordinator = &themeCoordinator,
                                                .outputDeviceIntent = uimodel::OutputDeviceIntent::discarded(),
                                              }};
      controller.loadLayout();
      controller.openEditor();
      CHECK(controller.editorDialog() == nullptr);
    }

    REQUIRE(tryPumpGtkEventsUntil(
      [&]
      {
        return weakConfigStorePtr.expired() && weakLayoutStorePtr.expired() && weakComponentStateStorePtr.expired();
      }));
  }

  TEST_CASE("ShellLayoutController - teardown cancels pending Soul window retirement")
  {
    [[maybe_unused]] auto const appPtr = ensureRegisteredGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    auto window = Gtk::ApplicationWindow{};
    window.set_application(appPtr);
    auto themeCoordinator = ThemeCoordinator{};
    auto playbackActions = uimodel::PlaybackActions{runtime.playback(), {}};

    auto const tempDir = fixture.tempDir().path();
    auto const topLevelCount = Gtk::Window::list_toplevels().size();

    {
      auto controller =
        ShellLayoutController{runtime,
                              fixture.editing(),
                              window,
                              std::make_shared<AppConfigStore>(tempDir / "config.yaml"),
                              std::make_shared<ShellLayoutStore>(tempDir / "layouts"),
                              std::make_shared<ShellLayoutComponentStateStore>(tempDir / "layout-state"),
                              ShellLayoutCollaborators{
                                .textCatalog = ao::test::englishMessageCatalog(),
                                .playbackActions = &playbackActions,
                                .themeCoordinator = &themeCoordinator,
                                .outputDeviceIntent = uimodel::OutputDeviceIntent::discarded(),
                              }};

      controller.activateAction("shell.showSoul");
      REQUIRE(controller.soulWindow() != nullptr);
      CHECK(Gtk::Window::list_toplevels().size() == topLevelCount + 1);
      controller.soulWindow()->hide();
    }

    drainGtkEvents();
    CHECK(Gtk::Window::list_toplevels().size() == topLevelCount);
  }

  TEST_CASE("ShellLayoutController - teardown flushes pending component state while its sole store owner is alive")
  {
    [[maybe_unused]] auto const appPtr = ensureRegisteredGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    auto window = Gtk::ApplicationWindow{};
    window.set_application(appPtr);
    auto themeCoordinator = ThemeCoordinator{};
    auto playbackActions = uimodel::PlaybackActions{runtime.playback(), {}};

    auto const tempDir = fixture.tempDir().path();
    auto const componentStateDir = tempDir / "layout-state";
    auto configStorePtr = std::make_shared<AppConfigStore>(tempDir / "config.yaml");
    auto* const configStore = configStorePtr.get();
    auto prefs = rt::AppPrefsState{};
    prefs.lastLayoutPreset = "classic";
    configStore->saveAppPrefs(prefs);
    auto layoutStorePtr = std::make_shared<ShellLayoutStore>(tempDir / "layouts");
    auto const document = panelLayoutDocument();
    REQUIRE(layoutStorePtr->save(document, "classic"));
    auto componentStateStorePtr = std::make_shared<ShellLayoutComponentStateStore>(componentStateDir);

    {
      auto controller = ShellLayoutController{runtime,
                                              fixture.editing(),
                                              window,
                                              std::move(configStorePtr),
                                              std::move(layoutStorePtr),
                                              std::move(componentStateStorePtr),
                                              ShellLayoutCollaborators{
                                                .textCatalog = ao::test::englishMessageCatalog(),
                                                .playbackActions = &playbackActions,
                                                .themeCoordinator = &themeCoordinator,
                                                .outputDeviceIntent = uimodel::OutputDeviceIntent::discarded(),
                                              }};
      controller.loadLayout();
      REQUIRE(tryPumpGtkEventsUntil([&controller]
                                    { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));

      auto allocationHost = AllocationHost{controller.host()};
      allocationHost.allocateChild(1000, 400);
      auto* const paned = findWidget<Gtk::Paned>(controller.host());
      REQUIRE(paned != nullptr);
      auto* const handle = findWidgetByClass<Gtk::Button>(controller.host(), "ao-detail-handle");
      REQUIRE(handle != nullptr);
      emitClicked(*handle);
      paned->set_position(400);
    }

    auto const persistedStore = ShellLayoutComponentStateStore{componentStateDir};
    auto const optState = persistedStore.load("classic");
    REQUIRE(optState);
    auto const optSplit = resolveComponentState(*optState, document.root.children.front());
    auto const optDetail = resolveComponentState(*optState, document.root.children.back());
    REQUIRE(optSplit);
    REQUIRE(optDetail);
    CHECK(optSplit->state.at("positionPercent").asDouble() == 0.4);
    CHECK(optDetail->state.at("size").asInt() == 150);
    CHECK_FALSE(optDetail->state.at("revealed").asBool(true));
  }
} // namespace ao::gtk::test
