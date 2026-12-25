// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/ShellLayoutController.h"

#include "audio/testing/AudioFixtureSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "linux-gtk/app/AppConfigStore.h"
#include "linux-gtk/app/ShellLayoutCollaborators.h"
#include "linux-gtk/app/ShellLayoutComponentStateStore.h"
#include "linux-gtk/app/ShellLayoutStore.h"
#include "linux-gtk/app/ThemeCoordinator.h"
#include "linux-gtk/playback/OutputDevicePopover.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkLayoutTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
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
      ThemeCoordinator themeCoordinator;
      uimodel::PlaybackActions playbackActions{runtimeFixture.runtime().playback(), {}};
      std::optional<audio::OutputDeviceSelection> optOutputSelectionRequested;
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
    };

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

    REQUIRE(controller.editorDialog() == nullptr);

    controller.activateAction("shell.editLayout");

    CHECK(controller.editorDialog() == nullptr);
    drainGtkEvents();
    CHECK(controller.editorDialog() != nullptr);
  }

  TEST_CASE("ShellLayoutController - editor position previews publish once or retire at editor transitions")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto& controller = fixture.controller;
    constexpr auto kChildId = std::string_view{"positioned-child"};
    using Position = std::pair<std::int64_t, std::int64_t>;
    auto layout = LayoutDocument{};
    layout.root.type = "absoluteCanvas";
    layout.root.children.push_back(LayoutNode{
      .id = std::string{kChildId},
      .type = "spacer",
      .layout = {{"x", LayoutValue{std::int64_t{12}}}, {"y", LayoutValue{std::int64_t{20}}}},
    });
    REQUIRE(fixture.storePtr->save(layout, "classic"));
    layout.root.children.front().layout["x"] = LayoutValue{std::int64_t{30}};
    REQUIRE(fixture.storePtr->save(layout, "modern"));

    controller.attachToWindow();
    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&] { return findNodeById(controller.activeLayout().root, kChildId) != nullptr; }));
    controller.openEditor(*fixture.configStorePtr);
    drainGtkEvents();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);

    auto const positionOf = [&](LayoutDocument const& document) -> Position
    {
      auto const* const node = findNodeById(document.root, kChildId);
      REQUIRE(node != nullptr);
      return {node->layoutOr<std::int64_t>("x", -1), node->layoutOr<std::int64_t>("y", -1)};
    };
    auto const generation = [&] { return controller.layoutSession().generation(); };
    auto const initialGeneration = generation();
    auto previews = std::vector<Position>{};
    auto const previewConnection = sigc::scoped_connection{
      dialog->signalApplyPreview().connect([&](LayoutDocument const& doc) { previews.push_back(positionOf(doc)); })};

    REQUIRE(positionOf(dialog->document()) == Position{12, 20});
    // This is an ordinary editor API call, outside any widget input callback.
    dialog->updateNodePosition(kChildId, 48, 64);
    CHECK(positionOf(dialog->document()) == Position{48, 64});
    CHECK(generation() == initialGeneration);
    CHECK(previews.empty());

    SECTION("idle publishes the latest position once")
    {
      dialog->updateNodePosition(kChildId, 56, 72);
      CHECK(positionOf(dialog->document()) == Position{56, 72});
      CHECK(generation() == initialGeneration);
      drainGtkEvents();
      CHECK(previews == std::vector<Position>{{56, 72}});
      CHECK(generation() == initialGeneration + 1);
    }

    SECTION("Apply supersedes the pending preview")
    {
      dialog->response(Gtk::ResponseType::APPLY);
      CHECK(generation() == initialGeneration + 1);
      drainGtkEvents();
      CHECK(previews == std::vector<Position>{{48, 64}});
      CHECK(generation() == initialGeneration + 1);
    }

    SECTION("switching presets publishes only the newly selected draft")
    {
      auto const classicPresetLabel =
        i18n::requiredText(ao::test::englishMessageCatalog(), i18n::SharedMessageId::LayoutClassicPreset);
      auto const combos = collectAll<Gtk::ComboBoxText>(*dialog);
      auto const preset = std::ranges::find_if(
        combos, [&](Gtk::ComboBoxText* combo) { return combo->get_active_text().raw() == classicPresetLabel; });
      REQUIRE(preset != combos.end());
      (*preset)->set_active_id("modern");
      CHECK(dialog->selectedPresetId() == "modern");
      CHECK(generation() == initialGeneration + 1);
      drainGtkEvents();
      CHECK(previews == std::vector<Position>{{30, 20}});
      CHECK(generation() == initialGeneration + 1);
    }

    SECTION("closing restores the active layout without publishing the queued draft")
    {
      dialog->close();
      drainGtkEvents();
      CHECK(controller.editorDialog() == nullptr);
      CHECK_FALSE(controller.layoutSession().isEditMode());
      CHECK(generation() == initialGeneration + 1);
      CHECK(previews.empty());
      CHECK(positionOf(controller.activeLayout()) == Position{12, 20});
    }

    SECTION("Save persists the coordinates before the preview runs")
    {
      dialog->response(Gtk::ResponseType::OK);
      drainGtkEvents();
      CHECK(controller.editorDialog() == nullptr);
      CHECK(generation() == initialGeneration + 1);
      CHECK(previews.empty());
      auto const loadedRes = fixture.storePtr->load("classic");
      REQUIRE(loadedRes);
      REQUIRE(*loadedRes);
      CHECK(positionOf(**loadedRes) == Position{48, 64});
    }
  }

  TEST_CASE("ShellLayoutController - editor retirement preserves a replacement beyond the old hide callback")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& configStorePtr = fixture.configStorePtr;
    auto& controller = fixture.controller;

    auto const topLevelCount = Gtk::Window::list_toplevels().size();
    controller.openEditor(*configStorePtr);
    drainGtkEvents();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    REQUIRE(Gtk::Window::list_toplevels().size() == topLevelCount + 1);

    dialog->hide();

    CHECK(controller.editorDialog() == nullptr);
    CHECK_FALSE(controller.layoutSession().isEditMode());
    CHECK(Gtk::Window::list_toplevels().size() == topLevelCount + 1);

    controller.openEditor(*configStorePtr);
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
    auto const& configStorePtr = fixture.configStorePtr;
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

    controller.openEditor(*configStorePtr);
    drainGtkEvents();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    // The theme combo also starts on "classic", so the preset combo is found by its label.
    auto combos = collectAll<Gtk::ComboBoxText>(*dialog);
    auto const classicPresetLabel =
      i18n::requiredText(ao::test::englishMessageCatalog(), i18n::SharedMessageId::LayoutClassicPreset);
    auto const comboIter = std::ranges::find_if(
      combos, [&](Gtk::ComboBoxText* combo) { return combo->get_active_text().raw() == classicPresetLabel; });
    REQUIRE(comboIter != combos.end());

    (*comboIter)->set_active_id("modern");
    drainGtkEvents();

    auto const feed = notifications.feed();
    REQUIRE(feed.entries.size() == 1);
    CHECK(std::get<std::string>(feed.entries.front().message) ==
          i18n::requiredText(ao::test::englishMessageCatalog(), i18n::GtkMessageId::ConfigNewerLayout));
    CHECK(ao::test::readFile(layoutPath) == original);
  }

  TEST_CASE("ShellLayoutController - over-budget editor preview preserves the active GTK tree")
  {
    auto fixture = ShellLayoutControllerFixture{};
    auto const& configStorePtr = fixture.configStorePtr;
    auto& controller = fixture.controller;

    controller.loadLayout();
    REQUIRE(tryPumpGtkEventsUntil([&controller]
                                  { return findNodeById(controller.activeLayout().root, "main-paned") != nullptr; }));
    controller.openEditor(*configStorePtr);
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

    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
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
    controller.openEditor(*configStorePtr);
    drainGtkEvents();

    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog != nullptr);
    auto* const treeView = findWidget<Gtk::TreeView>(*dialog);
    REQUIRE(treeView != nullptr);
    auto const treeModelPtr = treeView->get_model();
    REQUIRE(treeModelPtr);
    REQUIRE_FALSE(treeModelPtr->children().empty());
    treeView->get_selection()->select(treeModelPtr->children().begin());
    auto const activeRootChildCount = controller.activeLayout().root.children.size();
    REQUIRE(dialog->activate_action("editor.add_spacer"));
    CHECK(dialog->document().root.children.size() == activeRootChildCount + 1);

    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();

    REQUIRE(controller.editorDialog() == dialog);
    CHECK(dialog->get_visible());
    CHECK(controller.activeLayout().root.children.size() == activeRootChildCount);
    CHECK(ao::test::readFile(layoutPath) == original);

    auto* const errorDialog = findAppDialogByTitle("Unable to Save Layout");
    REQUIRE(errorDialog != nullptr);
    CHECK(errorDialog->get_visible());
    CHECK(errorDialog->get_transient_for() == dialog);
    errorDialog->close();
    drainGtkEvents();

    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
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
    controller.openEditor(*configStorePtr);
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

    REQUIRE(tryPumpGtkEventsUntil(
      [&controller] { return controller.layoutSession().componentState().components.contains("main-paned"); }));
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
    controller.openEditor(*configStorePtr);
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

    controller.openEditor(*configStorePtr);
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

    auto stateDoc = uimodel::LayoutComponentStateDocument{.preset = "classic"};
    auto const* split = findNodeById(doc.root, "main-paned");
    REQUIRE(split != nullptr);
    stateDoc.components["main-paned"] = uimodel::LayoutComponentStateEntry{
      .type = "split",
      .stateVersion = uimodel::kStateEntryVersion,
      .baselineHash = uimodel::componentBaselineHash(*split),
      .state = {{"positionPercent", uimodel::LayoutValue{0.42}}},
    };
    componentStateStorePtr->save("classic", stateDoc);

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

    auto stateDoc = uimodel::LayoutComponentStateDocument{.preset = "classic"};
    stateDoc.components["main-paned"] = uimodel::LayoutComponentStateEntry{
      .type = "split",
      .stateVersion = uimodel::kStateEntryVersion,
      .baselineHash = uimodel::componentBaselineHash(*split),
      .state = {{"positionPercent", uimodel::LayoutValue{0.42}}},
    };
    componentStateStorePtr->save("classic", stateDoc);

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
    componentStateStorePtr->save("classic", stateDoc);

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
