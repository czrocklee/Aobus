// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "linux-gtk/app/AppConfigStore.h"
#include "linux-gtk/app/ShellLayoutCollaborators.h"
#include "linux-gtk/app/ShellLayoutComponentStateStore.h"
#include "linux-gtk/app/ShellLayoutController.h"
#include "linux-gtk/app/ShellLayoutStore.h"
#include "linux-gtk/app/ThemeCoordinator.h"
#include "linux-gtk/layout/editor/LayoutEditorDialog.h"
#include "linux-gtk/list/ListNavigationController.h"
#include "linux-gtk/tag/TagEditController.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include "linux-gtk/track/TrackPageHost.h"
#include "testing/TestFixtureSupport.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/library/Library.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/output/OutputDeviceIntent.h>
#include <ao/uimodel/presentation/CoverArtPlaceholder.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <glibmm/refptr.h>
#include <gtkmm/application.h>
#include <gtkmm/applicationwindow.h>
#include <gtkmm/comboboxtext.h>
#include <gtkmm/dialog.h>
#include <gtkmm/label.h>
#include <gtkmm/stack.h>
#include <gtkmm/treeselection.h>
#include <gtkmm/treeview.h>
#include <sigc++/scoped_connection.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>

namespace ao::gtk::test
{
  namespace
  {
    struct CandidateFixture final
    {
      Glib::RefPtr<Gtk::Application> appPtr = ensureRegisteredGtkApplication();
      GtkRuntimeFixture runtimeFixture{};
      rt::AppRuntime& runtime = runtimeFixture.runtime();
      Gtk::ApplicationWindow window{appPtr};
      std::filesystem::path dir = runtimeFixture.tempDir().path();
      std::shared_ptr<AppConfigStore> configPtr = std::make_shared<AppConfigStore>(dir / "shell-config.yaml");
      i18n::MessageCatalog const& catalog = ao::test::englishMessageCatalog();
      ThemeCoordinator theme;
      ListNavigationController navigation{window, runtime, runtimeFixture.editing(), catalog, {}, theme};
      TagEditController tags{window,
                             runtime.async(),
                             runtimeFixture.editing(),
                             runtime.completion(),
                             runtime.notifications(),
                             runtime.textOrderingPolicy(),
                             catalog,
                             {},
                             theme};
      Gtk::Stack stack;
      uimodel::TrackColumnLayouts columns{runtime.library().changes()};
      TrackPageHost pages{stack,
                          runtime.async(),
                          runtimeFixture.editing(),
                          runtime.playback(),
                          runtime.views(),
                          runtime.workspace(),
                          tags,
                          navigation,
                          columns,
                          catalog,
                          runtime.resourceBytes()};
      uimodel::PlaybackActions playback{runtime.playback(), {}};
      ShellLayoutController controller{runtime,
                                       runtimeFixture.editing(),
                                       window,
                                       configPtr,
                                       std::make_shared<ShellLayoutStore>(dir / "layouts"),
                                       std::make_shared<ShellLayoutComponentStateStore>(dir / "layout-state"),
                                       ShellLayoutCollaborators{
                                         .textCatalog = catalog,
                                         .playbackActions = &playback,
                                         .themeCoordinator = &theme,
                                         .trackPageHost = &pages,
                                         .listNavigationController = &navigation,
                                         .outputDeviceIntent = uimodel::OutputDeviceIntent::discarded(),
                                       }};

      Gtk::ComboBoxText& selectModernRoot()
      {
        controller.loadLayout();
        REQUIRE(tryPumpGtkEventsUntil([this] { return controller.layoutSession().presetId() == "classic"; }));
        controller.openEditor(*configPtr);
        auto* const dialog = controller.editorDialog();
        REQUIRE(dialog);
        auto const combos = collectAll<Gtk::ComboBoxText>(dialog->headerBar());
        auto const classic = i18n::requiredText(catalog, i18n::SharedMessageId::LayoutClassicPreset);
        auto const preset = std::ranges::find_if(
          combos, [&](Gtk::ComboBoxText* combo) { return combo->get_active_text().raw() == classic; });
        REQUIRE(preset != combos.end());
        auto& combo = **preset;
        combo.set_active_id("modern");
        REQUIRE(dialog->selectedPresetId() == "modern");
        auto* const tree = findWidget<Gtk::TreeView>(*dialog);
        REQUIRE(tree);
        auto const modelPtr = tree->get_model();
        REQUIRE(modelPtr);
        REQUIRE_FALSE(modelPtr->children().empty());
        tree->get_selection()->select(modelPtr->children().begin());
        return combo;
      }
    };
  } // namespace

  TEST_CASE("ShellLayoutController - Save rejects competing widget reservations even in a background draft")
  {
    auto const* const selectedPreset = GENERATE("modern", "classic");
    CAPTURE(selectedPreset);
    auto fixture = CandidateFixture{};
    auto const& controller = fixture.controller;
    auto& combo = fixture.selectModernRoot();
    auto* const dialog = controller.editorDialog();
    auto const previewGeneration = controller.layoutSession().generation();
    REQUIRE_FALSE(dialog->document().root.children.empty());

    SECTION("two library list trees")
    {
      REQUIRE(dialog->activate_action("editor.add_library_listTree"));
      REQUIRE(dialog->document().root.children.back().type == "library.listTree");
    }

    SECTION("the new workspace and the existing track table share the track stack")
    {
      REQUIRE(dialog->activate_action("editor.add_workspace_withDetailPane"));
      REQUIRE(dialog->document().root.children.back().type == "workspace.withDetailPane");
    }

    REQUIRE(controller.layoutSession().generation() == previewGeneration);
    combo.set_active_id(selectedPreset);
    REQUIRE(dialog->selectedPresetId() == selectedPreset);
    auto const generation = controller.layoutSession().generation();
    auto* const listParent = fixture.navigation.widget().get_parent();
    auto* const stackParent = fixture.stack.get_parent();
    REQUIRE(listParent);
    REQUIRE(stackParent);
    bool parentChanged = false;
    auto const onParentChanged = [&parentChanged] { parentChanged = true; };
    auto const listConnection =
      sigc::scoped_connection{fixture.navigation.widget().property_parent().signal_changed().connect(onParentChanged)};
    auto const stackConnection =
      sigc::scoped_connection{fixture.stack.property_parent().signal_changed().connect(onParentChanged)};
    fixture.pages.setGroupCoverPlaceholderStyle(uimodel::CoverArtPlaceholderStyle::Vinyl);
    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();

    CHECK(controller.layoutSession().generation() == generation);
    CHECK(fixture.navigation.widget().get_parent() == listParent);
    CHECK(fixture.stack.get_parent() == stackParent);
    CHECK_FALSE(parentChanged);
    CHECK(fixture.pages.groupCoverPlaceholderStyle() == uimodel::CoverArtPlaceholderStyle::Vinyl);
    CHECK_FALSE(std::filesystem::exists(fixture.dir / "shell-config.yaml"));

    for (auto const* file : {"classic.yaml", "modern.yaml"})
    {
      CAPTURE(file);
      CHECK_FALSE(std::filesystem::exists(fixture.dir / "layouts" / file));
      CHECK_FALSE(std::filesystem::exists(fixture.dir / "layout-state" / file));
    }

    REQUIRE(controller.editorDialog() == dialog);
    auto* const error =
      findAppDialogByTitle(i18n::requiredText(fixture.catalog, i18n::SharedMessageId::LayoutUnableToSave));
    REQUIRE(error);
    CHECK(error->get_transient_for() == dialog);
    CHECK(std::ranges::any_of(collectAll<Gtk::Label>(*error),
                              [](Gtk::Label* label) { return label->get_text().casefold().raw().contains("modern"); }));
    error->close();
    drainGtkEvents();
    dialog->response(Gtk::ResponseType::CANCEL);
    drainGtkEvents();
  }

  TEST_CASE("ShellLayoutController - Save ignores a displaced list reservation in a background draft")
  {
    auto fixture = CandidateFixture{};
    auto const layouts = fixture.dir / "layouts";
    std::filesystem::create_directories(layouts);
    std::ofstream{layouts / "modern.yaml"} << R"(layout:
  version: 1
  root:
    type: box
    children:
      - type: centerBox
        children:
          - {type: library.listTree, layout: {slot: start}}
          - {type: spacer, layout: {slot: start}}
          - {type: library.listTree, layout: {slot: end}}
)";
    auto const& controller = fixture.controller;
    auto& combo = fixture.selectModernRoot();
    auto* const dialog = controller.editorDialog();
    REQUIRE(dialog->document().root.children.size() == 1);
    REQUIRE(dialog->activate_action("editor.add_spacer"));
    combo.set_active_id("classic");
    auto const generation = controller.layoutSession().generation();
    dialog->response(Gtk::ResponseType::OK);
    drainGtkEvents();
    REQUIRE(controller.editorDialog() == nullptr);
    CHECK(controller.layoutSession().presetId() == "classic");
    CHECK(controller.layoutSession().generation() == generation + 1);
    CHECK(fixture.navigation.widget().get_parent() != nullptr);
    auto const savedRes = ShellLayoutStore{layouts}.load("modern");
    REQUIRE(savedRes);
    REQUIRE(*savedRes);
    REQUIRE((**savedRes).root.children.size() == 2);
    CHECK((**savedRes).root.children.back().type == "spacer");
  }
} // namespace ao::gtk::test
