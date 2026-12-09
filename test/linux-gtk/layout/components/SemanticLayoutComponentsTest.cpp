// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "app/AppDialog.h"
#include "app/ShellLayoutCollaborators.h"
#include "app/ThemeCoordinator.h"
#include "app/linux-gtk/image/CoverArtView.h"
#include "app/linux-gtk/image/ImageCache.h"
#include "app/linux-gtk/image/ResourceImageLoader.h"
#include "app/linux-gtk/layout/component/ComponentRegistrations.h"
#include "app/linux-gtk/layout/runtime/ActionRegistry.h"
#include "app/linux-gtk/layout/runtime/ComponentRegistry.h"
#include "app/linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "app/linux-gtk/layout/runtime/LayoutComponent.h"
#include "app/linux-gtk/layout/runtime/LayoutRuntime.h"
#include "app/linux-gtk/track/TrackRowCache.h"
#include "layout/component/track/TrackDetailUndo.h"
#include "layout/component/track/TrackFieldGridOperationProbe.h"
#include "layout/component/track/TrackFieldGridWidgets.h"
#include "list/ListNavigationController.h"
#include "portal/ImportExportActions.h"
#include "tag/TagEditController.h"
#include "tag/TagEditor.h"
#include "test/MessageCatalogTestSupport.h"
#include "test/TestFixtureSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/linux-gtk/GtkApplicationTestSupport.h"
#include "test/linux-gtk/GtkLayoutTestSupport.h"
#include "test/linux-gtk/GtkRuntimeTestSupport.h"
#include "test/linux-gtk/GtkWidgetTestSupport.h"
#include "test/linux-gtk/layout/LayoutTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "track/TrackPageHost.h"
#include "track/TrackQuickFilter.h"
#include <ao/CoreIds.h>
#include <ao/i18n/IcuTextOrdering.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/library/Credits.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/projection/TrackDetailSnapshot.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>
#include <ao/uimodel/presentation/CoverArtPlaceholder.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <giomm/menu.h>
#include <glibmm/main.h>
#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/entry.h>
#include <gtkmm/enums.h>
#include <gtkmm/grid.h>
#include <gtkmm/label.h>
#include <gtkmm/menubutton.h>
#include <gtkmm/popover.h>
#include <gtkmm/popovermenubar.h>
#include <gtkmm/scrolledwindow.h>
#include <gtkmm/stack.h>
#include <gtkmm/window.h>
#include <pangomm/layout.h>
#include <sigc++/functors/slot.h>
#include <sigc++/scoped_connection.h>

#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ao::gtk::layout::test
{
  using ao::gtk::test::runGtkTask;
  using ao::gtk::test::tryPumpGtkEventsUntil;

  using namespace uimodel;
  using ao::gtk::test::collectAll;
  using ao::gtk::test::directChildLabelTextsByClass;
  using ao::gtk::test::drainGtkEvents;
  using ao::gtk::test::emitClicked;
  using ao::gtk::test::findButtonByLabel;
  using ao::gtk::test::findLabelByText;
  using ao::gtk::test::findWidget;
  using ao::gtk::test::findWidgetByClass;
  using ao::gtk::test::GtkRuntimeFixture;
  using ao::gtk::test::measureWidget;

  namespace
  {
    constexpr std::size_t kOversizedMetadataLength = std::size_t{1024} * 1024;

    class RecordingImportExportActions final : public portal::ImportExportActions
    {
    public:
      void openLibrary() override { ++_openLibraryCount; }
      void scanLibrary() override {}
      void importLibrary() override {}
      void exportLibrary() override {}

      std::int32_t openLibraryCount() const noexcept { return _openLibraryCount; }

    private:
      std::int32_t _openLibraryCount = 0;
    };

    library::test::TrackSpec trackSpecFor(rt::AppRuntime& runtime, TrackId const trackId)
    {
      return rt::test::runtimeTrackSpec(runtime, trackId);
    }

    track_field_grid::DetailFieldEditor& fieldEditorWithText(Gtk::Widget& root, std::string_view const text)
    {
      auto const editors = collectAll<track_field_grid::DetailFieldEditor>(root);
      auto const it =
        std::ranges::find_if(editors, [text](auto const* editor) { return editor->text().raw() == text; });
      REQUIRE(it != editors.end());
      return **it;
    }

    bool hasNotification(rt::NotificationService const& notifications,
                         rt::NotificationSeverity const severity,
                         std::string_view const message)
    {
      auto const feed = notifications.feed();
      return std::ranges::any_of(feed.entries,
                                 [severity, message](auto const& entry)
                                 {
                                   auto const* text = std::get_if<std::string>(&entry.message);
                                   return entry.severity == severity && text != nullptr && *text == message;
                                 });
    }
  } // namespace

  TEST_CASE("SemanticLayoutComponents - render missing-service errors")
  {
    auto fixture = LayoutRuntimeFixture{};

    SECTION("library.listTree shows error when listNavigationController missing")
    {
      auto const compPtr = fixture.create(LayoutNode{.type = "library.listTree"});
      REQUIRE(compPtr != nullptr);
      CHECK(findLabelByText(compPtr->widget(), "Error: listNavigationController missing") != nullptr);
    }

    SECTION("track.table shows error when trackPageGraph missing")
    {
      auto const node = LayoutNode{.type = "track.table"};
      auto const compPtr = fixture.create(node);

      REQUIRE(compPtr != nullptr);

      auto* const box = dynamic_cast<Gtk::Box*>(&compPtr->widget());
      REQUIRE(box != nullptr);

      auto* const child = box->get_first_child();
      REQUIRE(child != nullptr);

      auto* const label = dynamic_cast<Gtk::Label*>(child);
      REQUIRE(label != nullptr);
      CHECK(label->get_label().raw().contains("trackPageHost missing"));
    }

    SECTION("track.coverArt shows error when image loader is missing")
    {
      auto const compPtr = fixture.create(LayoutNode{.type = "track.coverArt"});

      REQUIRE(compPtr != nullptr);
      auto* const label = dynamic_cast<Gtk::Label*>(&compPtr->widget());
      REQUIRE(label != nullptr);
      CHECK(label->get_label().raw().contains("imageLoader missing"));
    }

    SECTION("library.openLibraryButton is disabled when its action service is missing")
    {
      auto const compPtr = fixture.create(LayoutNode{.type = "library.openLibraryButton"});

      REQUIRE(compPtr != nullptr);
      auto* const button = dynamic_cast<Gtk::Button*>(&compPtr->widget());
      REQUIRE(button != nullptr);
      CHECK_FALSE(button->get_sensitive());
    }
  }

  TEST_CASE("SemanticLayoutComponents - renders the ready status message")
  {
    auto fixture = LayoutRuntimeFixture{};
    auto const node = LayoutNode{.type = "status.message"};
    auto const compPtr = fixture.create(node);

    REQUIRE(compPtr != nullptr);

    auto* const label = dynamic_cast<Gtk::Label*>(&compPtr->widget());
    REQUIRE(label != nullptr);
    CHECK(label->get_text().raw() ==
          i18n::requiredText(ao::test::englishMessageCatalog(), i18n::MessageId::CommonReady));
  }

  TEST_CASE("SemanticLayoutComponents - open library button invokes its action service")
  {
    auto fixture = LayoutRuntimeFixture{};
    auto actions = RecordingImportExportActions{};
    auto const& catalog = ao::test::englishMessageCatalog();
    registerOpenLibraryButtonComponent(fixture.components(), &actions, catalog);
    auto const node = LayoutNode{.type = "library.openLibraryButton"};
    auto const compPtr = fixture.create(node);

    REQUIRE(compPtr != nullptr);

    auto* const btn = dynamic_cast<Gtk::Button*>(&compPtr->widget());
    REQUIRE(btn != nullptr);
    auto const openLibraryLabel = i18n::requiredText(catalog, i18n::MessageId::ShellOpenLibrary);
    CHECK(btn->get_icon_name() == "folder-open-symbolic");
    CHECK(btn->get_tooltip_text().raw() == openLibraryLabel);
    CHECK(ao::gtk::test::hasAccessibleLabel(*btn, openLibraryLabel));
    CHECK(btn->get_sensitive());

    emitClicked(*btn);
    CHECK(actions.openLibraryCount() == 1);
  }

  TEST_CASE("SemanticLayoutComponents - configures native menu widgets")
  {
    auto fixture = LayoutRuntimeFixture{};
    auto menuModelPtr = Gio::Menu::create();
    menuModelPtr->append_submenu("Test Menu", Gio::Menu::create());
    registerMenuBarComponent(fixture.components(), menuModelPtr);
    registerMenuButtonComponent(fixture.components(), menuModelPtr, ao::test::englishMessageCatalog());

    SECTION("app.menuBar creates Gtk::PopoverMenuBar")
    {
      auto const node = LayoutNode{.type = "app.menuBar"};
      auto const compPtr = fixture.create(node);

      REQUIRE(compPtr != nullptr);

      auto* const menuBar = dynamic_cast<Gtk::PopoverMenuBar*>(&compPtr->widget());
      CHECK(menuBar != nullptr);
    }

    SECTION("menuButton creates Gtk::MenuButton and sets menu model")
    {
      auto const node = LayoutNode{.type = "menuButton", .props = {{"icon", LayoutValue{"test-icon"}}}};
      auto const compPtr = fixture.create(node);

      REQUIRE(compPtr != nullptr);

      auto* const menuButton = dynamic_cast<Gtk::MenuButton*>(&compPtr->widget());
      REQUIRE(menuButton != nullptr);
      auto windowFixture = ao::gtk::test::GtkWindowFixture{};
      windowFixture.mount(compPtr->widget());
      windowFixture.present();
      CHECK(menuButton->get_icon_name() == "test-icon");
      CHECK(menuButton->get_menu_model() == menuModelPtr);
      CHECK(ao::gtk::test::hasAccessibleLabel(*menuButton, "Application menu"));
    }

    SECTION("app.menuBar tolerates absent menu model")
    {
      registerMenuBarComponent(fixture.components(), nullptr);
      auto const node = LayoutNode{.type = "app.menuBar"};
      auto const compPtr = fixture.create(node);

      REQUIRE(compPtr != nullptr);
      CHECK(dynamic_cast<Gtk::PopoverMenuBar*>(&compPtr->widget()) != nullptr);
    }
  }

  TEST_CASE("SemanticLayoutComponents - builds detail and selection scopes")
  {
    auto fixture = LayoutRuntimeFixture{};
    auto& ctx = fixture.context();

    SECTION("track.detailScope creates box and acts as scope provider")
    {
      auto const node = LayoutNode{.type = "track.detailScope"};
      auto const compPtr = fixture.create(node);

      REQUIRE(compPtr != nullptr);
      CHECK(dynamic_cast<Gtk::Box*>(&compPtr->widget()) != nullptr);
      CHECK(ctx.detailScope == nullptr);
    }

    SECTION("track.selectionRegion creates box container")
    {
      auto const node = LayoutNode{.type = "track.selectionRegion"};
      auto const compPtr = fixture.create(node);

      REQUIRE(compPtr != nullptr);
      CHECK(dynamic_cast<Gtk::Box*>(&compPtr->widget()) != nullptr);
    }

    SECTION("track.selectionRegion can retain a disabled no-selection placeholder")
    {
      auto& scope = fixture.attachTrackDetailScope();

      auto const node = LayoutNode{.type = "track.selectionRegion",
                                   .props = {{"showPlaceholder", LayoutValue{true}}},
                                   .children = {LayoutNode{.type = "spacer"}}};
      auto const compPtr = fixture.create(node);
      REQUIRE(compPtr != nullptr);

      auto const& widget = compPtr->widget();
      CHECK(widget.get_visible());
      CHECK_FALSE(widget.get_sensitive());

      auto selected = rt::TrackDetailSnapshot{};
      selected.selectionKind = rt::SelectionKind::Single;
      selected.trackIds = {TrackId{1}};
      scope.setSnapshot(std::move(selected));

      CHECK(widget.get_visible());
      CHECK(widget.get_sensitive());
    }
  }

  TEST_CASE("SemanticLayoutComponents - configures cover art geometry and placeholder")
  {
    auto trackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{
      "io.github.aobus.layout_test",
      [&trackId](library::MusicLibrary& musicLibrary)
      { trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "No cover target"}); }};
    int const cacheSize = 10;
    auto imageCachePtr = std::make_unique<ImageCache>(cacheSize);
    auto const imageLoaderPtr = std::make_unique<ResourceImageLoader>(
      fixture.runtime().resourceBytes(), *imageCachePtr, fixture.runtime().async());
    registerTrackCoverArtComponent(fixture.components(), imageLoaderPtr.get(), ao::test::englishMessageCatalog());

    SECTION("track.coverArt creates a stable responsive square slot")
    {
      auto node = LayoutNode{.type = "track.coverArt"};
      node.props["targetSize"] = LayoutValue{static_cast<std::int64_t>(250)};
      auto const compPtr = fixture.create(node);

      REQUIRE(compPtr != nullptr);

      auto& widget = compPtr->widget();
      CHECK(widget.get_overflow() == Gtk::Overflow::HIDDEN);
      CHECK(widget.get_first_child() != nullptr);

      auto const horizontalMeasure = measureWidget(widget, Gtk::Orientation::HORIZONTAL, -1);
      CHECK(horizontalMeasure.minimum == 0);
      CHECK(horizontalMeasure.natural == 250);

      auto const heightConstrainedHorizontalMeasure = measureWidget(widget, Gtk::Orientation::HORIZONTAL, 233);
      CHECK(heightConstrainedHorizontalMeasure.minimum == 0);
      CHECK(heightConstrainedHorizontalMeasure.natural == 233);

      auto const unconstrainedVerticalMeasure = measureWidget(widget, Gtk::Orientation::VERTICAL, -1);
      CHECK(unconstrainedVerticalMeasure.minimum == 0);
      CHECK(unconstrainedVerticalMeasure.natural == 250);

      auto const narrowVerticalMeasure = measureWidget(widget, Gtk::Orientation::VERTICAL, 180);
      CHECK(narrowVerticalMeasure.minimum == 0);
      CHECK(narrowVerticalMeasure.natural == 180);

      auto const wideVerticalMeasure = measureWidget(widget, Gtk::Orientation::VERTICAL, 320);
      CHECK(wideVerticalMeasure.minimum == 0);
      CHECK(wideVerticalMeasure.natural == 250);

      auto* const imageWidget = widget.get_first_child();
      CHECK(imageWidget != nullptr);
      fixture.window().set_child(widget);

      widget.size_allocate(Gtk::Allocation{0, 0, 180, 300}, -1);
      CHECK(widget.get_width() == 180);
      CHECK(imageWidget->get_width() == 180);
      CHECK(imageWidget->get_height() == 180);

      fixture.window().unset_child();
    }

    SECTION("track.coverArt displays a no-cover placeholder for missing art")
    {
      auto& scope = fixture.attachTrackDetailScope();
      auto node = LayoutNode{.type = "track.coverArt"};
      node.props["placeholderStyle"] = LayoutValue{"soul"};
      auto const compPtr = fixture.create(node);

      REQUIRE(compPtr != nullptr);
      auto* const coverArt = dynamic_cast<CoverArtView*>(compPtr->widget().get_first_child());
      REQUIRE(coverArt != nullptr);
      CHECK_FALSE(coverArt->get_visible());

      auto selected = rt::TrackDetailSnapshot{};
      selected.selectionKind = rt::SelectionKind::Single;
      selected.trackIds = {trackId};
      scope.setSnapshot(std::move(selected));
      drainGtkEvents();

      CHECK(coverArt->get_visible());
      CHECK(coverArt->isShowingPlaceholder());
      CHECK(coverArt->placeholderPresentation().style == CoverArtPlaceholderStyle::Soul);
    }
  }

  TEST_CASE("SemanticLayoutComponents - field grid leaves scrolling to its layout parent")
  {
    auto fixture = LayoutRuntimeFixture{};
    auto const node = LayoutNode{.type = "track.fieldGrid"};
    auto const compPtr = fixture.create(node);

    REQUIRE(compPtr != nullptr);
    auto& root = compPtr->widget();
    auto* const grid = findWidget<Gtk::Grid>(root);
    CHECK(grid != nullptr);
    CHECK(dynamic_cast<Gtk::ScrolledWindow*>(&root) == nullptr);
    CHECK(dynamic_cast<Gtk::ScrolledWindow*>(grid != nullptr ? grid->get_parent() : nullptr) == nullptr);
  }

  TEST_CASE("SemanticLayoutComponents - detail undo bar reflects pending undo and rejection")
  {
    auto undoTrackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.layout_test",
                                        [&undoTrackId](library::MusicLibrary& musicLibrary)
                                        {
                                          undoTrackId = library::test::addTrackWithUniqueFixtureUri(
                                            musicLibrary, {.title = "Undo notification target"});
                                        }};
    auto& ctx = fixture.context();
    auto undoController = TrackDetailUndoController{};
    ctx.detailUndo = &undoController;

    auto const node = LayoutNode{.type = "track.detailUndoBar"};
    auto const compPtr = fixture.create(node);

    REQUIRE(compPtr != nullptr);
    auto& bar = compPtr->widget();
    CHECK_FALSE(bar.get_visible());

    auto sessionPtr = ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), std::array{undoTrackId}));
    undoController.presentCustomMetadataDeletedUndo("Mood", "Energetic", std::move(sessionPtr));
    drainGtkEvents();

    CHECK(bar.get_visible());
    auto* const label = findWidget<Gtk::Label>(bar);
    REQUIRE(label != nullptr);
    CHECK(label->get_text() == "Custom metadata 'Mood' removed");

    undoController.clear();
    drainGtkEvents();

    CHECK_FALSE(bar.get_visible());

    auto rejectedSessionPtr =
      ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), std::array{undoTrackId}));
    undoController.presentCustomMetadataDeletedUndo(
      "Mood", std::string(kOversizedMetadataLength, 'x'), std::move(rejectedSessionPtr));
    auto* const undoButton = findWidgetByClass<Gtk::Button>(bar, "ao-undo-button");
    REQUIRE(undoButton != nullptr);
    emitClicked(*undoButton);
    REQUIRE(tryPumpGtkEventsUntil([&fixture] { return !fixture.runtime().notifications().feed().entries.empty(); }));

    auto const feed = fixture.runtime().notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Error);
    CHECK_FALSE(bar.get_visible());
  }

  TEST_CASE("SemanticLayoutComponents - tag editor retains its empty selection footprint")
  {
    auto fixture = LayoutRuntimeFixture{};

    SECTION("track.tagEditor creates tag editor container")
    {
      auto const node = LayoutNode{.type = "track.tagEditor"};
      auto const compPtr = fixture.create(node);

      REQUIRE(compPtr != nullptr);
      CHECK(!compPtr->widget().get_name().empty());
    }

    SECTION("track.tagEditor keeps its empty-selection footprint")
    {
      fixture.attachTrackDetailScope();

      auto const node = LayoutNode{.type = "track.tagEditor"};
      auto const compPtr = fixture.create(node);

      REQUIRE(compPtr != nullptr);
      CHECK(compPtr->widget().get_visible());
    }
  }

  TEST_CASE("TrackTagEditorComponent - snapshot callbacks outlive the transient build context")
  {
    auto trackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.tag_editor_transient_context_test",
                                        [&trackId](library::MusicLibrary& musicLibrary)
                                        {
                                          trackId = library::test::addTrackWithUniqueFixtureUri(
                                            musicLibrary, {.title = "Tag target", .tags = {"after-context"}});
                                        }};
    auto& scope = fixture.attachTrackDetailScope();
    auto const componentPtr = fixture.createWithTransientContext(LayoutNode{.type = "track.tagEditor"});
    REQUIRE(componentPtr != nullptr);
    auto* const editor = dynamic_cast<TagEditor*>(&componentPtr->widget());
    REQUIRE(editor != nullptr);
    CHECK(directChildLabelTextsByClass(*editor, "ao-tag-chip-current").empty());

    auto snapshot = rt::TrackDetailSnapshot{};
    snapshot.selectionKind = rt::SelectionKind::Single;
    snapshot.trackIds = {trackId};
    scope.setSnapshot(snapshot);

    CHECK(scope.snapshot().trackIds == snapshot.trackIds);
    CHECK(componentPtr->widget().get_visible());
    CHECK(directChildLabelTextsByClass(*editor, "ao-tag-chip-current") == std::vector<std::string>{"after-context"});
  }

  TEST_CASE("TrackTagEditorComponent - forwards runtime text order to tag suggestions")
  {
    auto policyRes = i18n::createIcuTextOrderingPolicy("de-DE");
    REQUIRE(policyRes);
    auto const policyPtr = std::move(*policyRes);
    auto trackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{
      "io.github.aobus.tag_editor_collation_test",
      [&trackId](library::MusicLibrary& musicLibrary)
      {
        trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Tag Target"});
        library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Zulu Tag Source", .tags = {"z"}});
        library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Umlaut Tag Source", .tags = {"ä"}});
      },
      "de",
      policyPtr.get()};
    auto snapshot = rt::TrackDetailSnapshot{};
    snapshot.selectionKind = rt::SelectionKind::Single;
    snapshot.trackIds = {trackId};
    fixture.attachTrackDetailScope(std::move(snapshot));

    auto const componentPtr = fixture.create(LayoutNode{.type = "track.tagEditor"});
    REQUIRE(componentPtr != nullptr);
    auto* const editor = dynamic_cast<TagEditor*>(&componentPtr->widget());
    REQUIRE(editor != nullptr);
    CHECK(directChildLabelTextsByClass(*editor, "ao-tag-chip-suggested") == std::vector<std::string>{"ä", "z"});
  }

  TEST_CASE("TrackTagEditorComponent - stale completion preserves a replacement selection session", "[concurrency]")
  {
    auto firstTrackId = kInvalidTrackId;
    auto secondTrackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{
      "io.github.aobus.tag_editor_stale_fallback_test",
      [&](library::MusicLibrary& musicLibrary)
      {
        firstTrackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "First Target"});
        secondTrackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Second Target"});
      }};
    auto& runtime = fixture.runtime();
    auto& scope = fixture.attachTrackDetailScope();
    auto snapshot = rt::TrackDetailSnapshot{};
    snapshot.selectionKind = rt::SelectionKind::Single;
    snapshot.trackIds = {firstTrackId};
    scope.setSnapshot(std::move(snapshot));

    auto const componentPtr = fixture.create(LayoutNode{.type = "track.tagEditor"});
    REQUIRE(componentPtr != nullptr);
    auto* const editor = dynamic_cast<TagEditor*>(&componentPtr->widget());
    REQUIRE(editor != nullptr);

    auto const firstAddition = std::array{std::string{"First"}};
    editor->signalTagsChanged().emit(std::span<std::string const>{firstAddition}, std::span<std::string const>{});

    auto const expectedTags = std::vector<std::string>{"First"};
    REQUIRE(tryPumpGtkEventsUntil([&runtime, firstTrackId, &expectedTags]
                                  { return trackSpecFor(runtime, firstTrackId).tags == expectedTags; }));
    REQUIRE(tryPumpGtkEventsUntil([&runtime] { return !runtime.notifications().feed().entries.empty(); }));
    CHECK(trackSpecFor(runtime, firstTrackId).tags == expectedTags);
    auto feed = runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Info);
    CHECK(std::get<std::string>(feed.entries.back().message) == "Tags added 1 for 1 track");

    REQUIRE(runGtkTask(runtime, fixture.owner().libraryCommands().createListAsync(rt::ListDraft{.name = "Unrelated"})));
    auto const secondAddition = std::array{std::string{"Second"}};
    editor->signalTagsChanged().emit(std::span<std::string const>{secondAddition}, std::span<std::string const>{});

    auto replacementSnapshot = rt::TrackDetailSnapshot{};
    replacementSnapshot.selectionKind = rt::SelectionKind::Single;
    replacementSnapshot.trackIds = {secondTrackId};
    scope.setSnapshot(std::move(replacementSnapshot));
    auto const replacementAddition = std::array{std::string{"Replacement"}};
    editor->signalTagsChanged().emit(std::span<std::string const>{replacementAddition}, std::span<std::string const>{});

    REQUIRE(tryPumpGtkEventsUntil(
      [&runtime, secondTrackId]
      {
        return trackSpecFor(runtime, secondTrackId).tags == std::vector<std::string>{"Replacement"} &&
               hasNotification(runtime.notifications(),
                               rt::NotificationSeverity::Error,
                               "Library changed while the tag editor was open. Reload and try again.");
      }));
    CHECK(trackSpecFor(runtime, firstTrackId).tags == expectedTags);
    drainGtkEvents();

    REQUIRE(runGtkTask(
      runtime, fixture.owner().libraryCommands().createListAsync(rt::ListDraft{.name = "Invalidate Second"})));
    auto const notificationCount = runtime.notifications().feed().entries.size();
    auto const retryAddition = std::array{std::string{"Retry"}};
    editor->signalTagsChanged().emit(std::span<std::string const>{retryAddition}, std::span<std::string const>{});
    REQUIRE(tryPumpGtkEventsUntil([&runtime, notificationCount]
                                  { return runtime.notifications().feed().entries.size() > notificationCount; }));

    CHECK(trackSpecFor(runtime, secondTrackId).tags == std::vector<std::string>{"Replacement"});
    CHECK(runtime.notifications().feed().entries.back().severity == rt::NotificationSeverity::Error);
  }

  TEST_CASE("TrackTagEditorComponent - fallback reports a concurrent retry as busy", "[concurrency]")
  {
    auto trackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{
      "io.github.aobus.tag_editor_busy_fallback_test",
      [&trackId](library::MusicLibrary& musicLibrary)
      { trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Tag Target"}); }};
    auto& runtime = fixture.runtime();
    auto& scope = fixture.attachTrackDetailScope();
    auto snapshot = rt::TrackDetailSnapshot{};
    snapshot.selectionKind = rt::SelectionKind::Single;
    snapshot.trackIds = {trackId};
    scope.setSnapshot(std::move(snapshot));

    auto const componentPtr = fixture.create(LayoutNode{.type = "track.tagEditor"});
    REQUIRE(componentPtr != nullptr);
    auto* const editor = dynamic_cast<TagEditor*>(&componentPtr->widget());
    REQUIRE(editor != nullptr);

    auto const firstAddition = std::array{std::string{"First"}};
    auto const secondAddition = std::array{std::string{"Second"}};
    editor->signalTagsChanged().emit(std::span<std::string const>{firstAddition}, std::span<std::string const>{});
    editor->signalTagsChanged().emit(std::span<std::string const>{secondAddition}, std::span<std::string const>{});

    REQUIRE(tryPumpGtkEventsUntil(
      [&runtime]
      {
        return hasNotification(
          runtime.notifications(), rt::NotificationSeverity::Warning, "Library is busy. Try again.");
      }));
    REQUIRE(tryPumpGtkEventsUntil([&runtime, trackId] { return trackSpecFor(runtime, trackId).tags.size() == 1; }));
  }

  TEST_CASE("TrackDetailUndoController - restores deleted custom metadata")
  {
    [[maybe_unused]] auto const appPtr = ao::gtk::test::ensureGtkApplication();
    auto trackId = kInvalidTrackId;
    auto fixture = GtkRuntimeFixture{
      [&trackId](library::MusicLibrary& musicLibrary)
      { trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Undo Target"}); }};
    auto& runtime = fixture.runtime();
    auto undoController = TrackDetailUndoController{};
    auto sessionPtr = ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), std::array{trackId}));

    undoController.presentCustomMetadataDeletedUndo("Mood", "Bright", std::move(sessionPtr));
    REQUIRE(runGtkTask(runtime, undoController.undoAsync()));

    auto const spec = trackSpecFor(runtime, trackId);
    REQUIRE(spec.customMetadata.size() == 1);
    CHECK(spec.customMetadata[0].first == "Mood");
    CHECK(spec.customMetadata[0].second == "Bright");
  }

  TEST_CASE("TrackDetailUndoController - clears pending undo after timeout")
  {
    [[maybe_unused]] auto const appPtr = ao::gtk::test::ensureGtkApplication();
    auto trackId = kInvalidTrackId;
    auto fixture = GtkRuntimeFixture{
      [&trackId](library::MusicLibrary& musicLibrary)
      { trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Undo timeout target"}); }};
    auto timeoutCallback = sigc::slot<bool()>{};
    auto controller = TrackDetailUndoController{[&](std::chrono::milliseconds interval, sigc::slot<bool()> callback)
                                                {
                                                  CHECK(interval == std::chrono::milliseconds{5000});
                                                  timeoutCallback = std::move(callback);
                                                  return sigc::connection{};
                                                }};
    auto sessionPtr = ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), std::array{trackId}));

    controller.presentCustomMetadataDeletedUndo("Mood", "Bright", std::move(sessionPtr));
    REQUIRE(controller.pendingCustomMetadataUndo());
    REQUIRE(!timeoutCallback.empty());

    CHECK(timeoutCallback() == false);

    CHECK_FALSE(controller.pendingCustomMetadataUndo());
  }

  TEST_CASE("TrackDetailUndoController - an intervening commit makes undo stale")
  {
    [[maybe_unused]] auto const appPtr = ao::gtk::test::ensureGtkApplication();
    auto trackId = kInvalidTrackId;
    auto fixture = GtkRuntimeFixture{[&trackId](library::MusicLibrary& musicLibrary)
                                     {
                                       trackId = library::test::addTrackWithUniqueFixtureUri(
                                         musicLibrary, {.customMetadata = {{"Mood", "Bright"}}});
                                     }};
    auto& runtime = fixture.runtime();
    auto sessionPtr = ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), std::array{trackId}));
    auto deletePatch = rt::MetadataPatch{};
    deletePatch.customUpdates["Mood"] = std::nullopt;
    auto deleteRes = runGtkTask(runtime, sessionPtr.submitMetadataAsync(deletePatch));
    REQUIRE(deleteRes);
    REQUIRE(deleteRes->status == rt::AuthoringStatus::Applied);
    auto controller = TrackDetailUndoController{};
    controller.presentCustomMetadataDeletedUndo("Mood", "Bright", std::move(sessionPtr));

    REQUIRE(runGtkTask(runtime, fixture.owner().libraryCommands().createListAsync(rt::ListDraft{.name = "Unrelated"})));
    REQUIRE(controller.pendingCustomMetadataUndo());
    CHECK_FALSE(controller.pendingCustomMetadataUndo()->session.isCurrent());

    auto const undoRes = runGtkTask(runtime, controller.undoAsync());

    REQUIRE_FALSE(undoRes);
    CHECK(undoRes.error().message == "Library changed before metadata undo could be applied");
    CHECK_FALSE(controller.pendingCustomMetadataUndo());
    CHECK(trackSpecFor(runtime, trackId).customMetadata.empty());
  }

  TEST_CASE("TrackDetailUndoController - rejected undo clears the terminal action")
  {
    [[maybe_unused]] auto const appPtr = ao::gtk::test::ensureGtkApplication();
    auto trackId = kInvalidTrackId;
    auto fixture = GtkRuntimeFixture{
      [&trackId](library::MusicLibrary& musicLibrary)
      { trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Rejected undo target"}); }};
    auto sessionPtr = ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), std::array{trackId}));
    auto controller = TrackDetailUndoController{};
    std::size_t changedCount = 0;
    auto const changedConnection = controller.signalChanged().connect([&changedCount] { ++changedCount; });

    controller.presentCustomMetadataDeletedUndo(
      "Mood", std::string(kOversizedMetadataLength, 'x'), std::move(sessionPtr));
    REQUIRE(controller.pendingCustomMetadataUndo());

    auto const undoRes = runGtkTask(fixture.runtime(), controller.undoAsync());

    REQUIRE_FALSE(undoRes);
    CHECK_FALSE(controller.pendingCustomMetadataUndo());
    CHECK(changedCount == 2);
    CHECK(trackSpecFor(fixture.runtime(), trackId).customMetadata.empty());
  }

  TEST_CASE("TrackDetailUndoController - publication may destroy the controller before undo settles", "[concurrency]")
  {
    [[maybe_unused]] auto const appPtr = ao::gtk::test::ensureGtkApplication();
    auto trackId = kInvalidTrackId;
    auto fixture = GtkRuntimeFixture{
      [&trackId](library::MusicLibrary& musicLibrary)
      { trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Undo teardown target"}); }};
    auto& runtime = fixture.runtime();
    auto controllerPtr = std::make_unique<TrackDetailUndoController>();
    auto sessionPtr = ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), std::array{trackId}));
    controllerPtr->presentCustomMetadataDeletedUndo("Mood", "Bright", std::move(sessionPtr));
    bool controllerDestroyed = false;
    auto const changedSubscription = runtime.library().changes().onChanged(
      [&controllerPtr, &controllerDestroyed](rt::LibraryChangeSet const&)
      {
        controllerPtr.reset();
        controllerDestroyed = true;
      });

    auto undoTask = controllerPtr->undoAsync();
    auto const undoRes = runGtkTask(runtime, std::move(undoTask));

    REQUIRE(undoRes);
    CHECK(controllerDestroyed);
    CHECK(controllerPtr == nullptr);
    auto const spec = trackSpecFor(runtime, trackId);
    REQUIRE(spec.customMetadata.size() == 1);
    CHECK(spec.customMetadata.front() == std::pair{std::string{"Mood"}, std::string{"Bright"}});
  }

  TEST_CASE("TrackFieldGrid - revealing a different track retires the opening title draft")
  {
    auto first = kInvalidTrackId;
    auto second = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{
      "io.github.aobus.detail_reveal_test",
      [&](library::MusicLibrary& lib)
      {
        first = library::test::addTrackWithUniqueFixtureUri(lib, {.title = "First title", .album = "First album"});
        second = library::test::addTrackWithUniqueFixtureUri(lib, {.title = "Second title", .album = "Second album"});
      }};
    auto& runtime = fixture.runtime();
    auto& window = fixture.window();
    auto const& catalog = ao::test::englishMessageCatalog();
    auto cache = TrackRowCache{runtime.library(), catalog};
    auto stack = Gtk::Stack{};
    auto theme = ThemeCoordinator{};
    auto tags = TagEditController{window,
                                  runtime.async(),
                                  fixture.editing(),
                                  runtime.completion(),
                                  runtime.notifications(),
                                  runtime.textOrderingPolicy(),
                                  catalog,
                                  {},
                                  theme};
    auto lists = ListNavigationController{window, runtime, fixture.editing(), catalog, {}, theme};
    auto columns = TrackColumnLayouts{runtime.library().changes()};
    auto host = TrackPageHost{stack,
                              runtime.async(),
                              fixture.editing(),
                              runtime.playback(),
                              runtime.views(),
                              runtime.workspace(),
                              tags,
                              lists,
                              columns,
                              catalog,
                              runtime.resourceBytes()};
    auto const viewId = ao::test::requireValue(runtime.workspace().navigate({.target = rt::kAllTracksListId}));
    host.rebuild(cache);
    auto const componentPtr =
      fixture.create(LayoutNode{.type = "track.detailScope", .children = {LayoutNode{.type = "track.fieldGrid"}}});
    auto& root = componentPtr->widget();
    auto content = Gtk::Box{Gtk::Orientation::HORIZONTAL};
    auto detailPane = Gtk::ScrolledWindow{};
    detailPane.set_hexpand(true);
    detailPane.set_child(root);
    content.append(stack);
    content.append(detailPane);
    window.set_child(content);
    window.set_default_size(1000, 640);
    window.present();
    auto* const page = host.currentVisible();
    REQUIRE(page != nullptr);
    REQUIRE(tryPumpGtkEventsUntil([&] { return page->pagePtr->get_mapped() && root.get_mapped(); }));

    auto const reveal = [&](TrackId id)
    {
      runtime.playback().commands().revealTrack(id, viewId, rt::kAllTracksListId);
      CAPTURE(id.raw());
      REQUIRE(page->pagePtr->selectionController().selectedTrackIds() == std::vector{id});
      REQUIRE(runtime.views().trackListState(viewId).selection == std::vector{id});
    };
    reveal(first);
    drainGtkEvents();
    auto& title = fieldEditorWithText(root, "First title");
    auto const& album = fieldEditorWithText(root, "First album");
    auto const revision = runtime.library().snapshot().revision();
    emitClicked(title.editButton());
    REQUIRE(title.isEditing());
    REQUIRE(title.entry().get_mapped());
    auto* const focus = window.get_focus();
    REQUIRE(focus != nullptr);
    REQUIRE((focus == &title.entry() || focus->is_ancestor(title.entry())));
    title.entry().set_text("Draft from first");

    auto selectionAtCommit = std::vector<TrackId>{};
    auto committed = sigc::scoped_connection{
      title.signalCommitted().connect([&] { selectionAtCommit = runtime.views().trackListState(viewId).selection; })};
    reveal(second);
    REQUIRE(album.text().raw() == "Second album");
    CAPTURE(revision, selectionAtCommit.empty(), title.isEditing(), title.text().raw());
    REQUIRE(runtime.library().snapshot().revision() == revision);

    auto const activateDraft = [&](TrackId selected)
    {
      REQUIRE(title.isEditing());
      REQUIRE(title.text().raw() == "Draft from first");
      REQUIRE(selectionAtCommit.empty());
      REQUIRE(title.entry().get_mapped());
      ao::gtk::test::emitActivate(title.entry());
      REQUIRE(selectionAtCommit == std::vector{selected});
    };

    SECTION("Enter before the retirement idle")
    {
      if (title.isEditing())
      {
        activateDraft(second);
      }
    }

    SECTION("return to the opening track before Enter")
    {
      reveal(first);
      REQUIRE(album.text().raw() == "First album");
      REQUIRE(runtime.library().snapshot().revision() == revision);
      activateDraft(first);
      REQUIRE(tryPumpGtkEventsUntil(
        [&] { return title.text().raw() == "First title" || runtime.library().snapshot().revision() != revision; }));
      REQUIRE(runtime.library().snapshot().revision() == revision);
      reveal(second);
    }

    SECTION("let the selection settle without Enter")
    {
      drainGtkEvents();
      REQUIRE_FALSE(title.isEditing());
    }

    committed.disconnect();
    REQUIRE(tryPumpGtkEventsUntil(
      [&] { return title.text().raw() == "Second title" || runtime.library().snapshot().revision() != revision; }));
    auto const storedTitle = [&](TrackId id) { return runtime.library().snapshot().trackRow(id).value().title; };
    CHECK(storedTitle(first) == "First title");
    CHECK(storedTitle(second) == "Second title");
    CHECK(title.text().raw() == "Second title");

    emitClicked(title.editButton());
    REQUIRE(title.isEditing());
    REQUIRE(title.entry().get_mapped());
    title.entry().set_text("Edited second");
    ao::gtk::test::emitActivate(title.entry());
    REQUIRE(tryPumpGtkEventsUntil([&] { return storedTitle(second) == "Edited second"; }));
    CHECK(storedTitle(first) == "First title");
    window.unset_child();
  }

  TEST_CASE("TrackFieldGrid - a selection change rejects drafts in retained composite and custom editors")
  {
    auto first = kInvalidTrackId;
    auto second = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{
      "io.github.aobus.detail_retained_editor_test",
      [&](library::MusicLibrary& lib)
      {
        first = library::test::addTrackWithUniqueFixtureUri(
          lib,
          {.title = "First track", .customMetadata = {{"Mood", "Bright"}}, .movementNumber = 2, .movementTotal = 7});
        second = library::test::addTrackWithUniqueFixtureUri(
          lib,
          {.title = "Second track", .customMetadata = {{"Mood", "Calm"}}, .movementNumber = 3, .movementTotal = 9});
      }};
    auto& runtime = fixture.runtime();
    auto const viewId = ao::test::requireValue(runtime.workspace().navigate({.target = rt::kAllTracksListId}));
    REQUIRE(runtime.views().setSelection(viewId, {first}));
    auto const componentPtr =
      fixture.create(LayoutNode{.type = "track.detailScope", .children = {LayoutNode{.type = "track.fieldGrid"}}});
    REQUIRE(componentPtr != nullptr);
    auto& root = componentPtr->widget();
    auto& window = fixture.window();
    window.set_child(root);
    window.set_default_size(480, 640);
    window.present();
    drainGtkEvents();
    auto const& title = fieldEditorWithText(root, "First track");

    auto const verifyDraft = [&](std::string const& firstText,
                                 std::string const& secondText,
                                 std::string const& staleDraft,
                                 std::string const& freshDraft,
                                 auto const& storedValue)
    {
      auto* const openingEditor = &fieldEditorWithText(root, firstText);
      REQUIRE(openingEditor->editButton().get_mapped());
      emitClicked(openingEditor->editButton());
      REQUIRE(openingEditor->isEditing());
      openingEditor->entry().set_text(staleDraft);
      auto const revision = runtime.library().snapshot().revision();

      // Selection delivery is synchronous. Don't dispatch the retirement idle
      // before Enter reaches the retained editor with its opening draft.
      REQUIRE(runtime.views().setSelection(viewId, {second}));
      REQUIRE(title.text().raw() == "Second track");
      auto& editor = fieldEditorWithText(root, staleDraft);
      REQUIRE(&editor == openingEditor);
      REQUIRE(editor.isEditing());
      REQUIRE(editor.entry().get_mapped());
      ao::gtk::test::emitActivate(editor.entry());

      REQUIRE_FALSE(editor.isEditing());
      REQUIRE(editor.text().raw() == secondText);
      CHECK(runtime.library().snapshot().revision() == revision);
      CHECK(storedValue(first) == firstText);
      CHECK(storedValue(second) == secondText);

      emitClicked(editor.editButton());
      REQUIRE(editor.isEditing());
      REQUIRE(editor.entry().get_mapped());
      editor.entry().set_text(freshDraft);
      ao::gtk::test::emitActivate(editor.entry());
      REQUIRE(tryPumpGtkEventsUntil([&] { return storedValue(second) == freshDraft; }));
      CHECK(storedValue(first) == firstText);
      CHECK(runtime.library().snapshot().revision() == revision + 1);
    };

    SECTION("composite primary editor")
    {
      auto const storedNumber = [&](TrackId id) { return std::to_string(trackSpecFor(runtime, id).movementNumber); };
      verifyDraft("2", "3", "4", "5", storedNumber);
    }

    SECTION("composite secondary editor")
    {
      auto const storedTotal = [&](TrackId id) { return std::to_string(trackSpecFor(runtime, id).movementTotal); };
      verifyDraft("7", "9", "11", "12", storedTotal);
    }

    SECTION("custom editor with the same key on both tracks")
    {
      verifyDraft("Bright",
                  "Calm",
                  "Draft mood",
                  "Fresh mood",
                  [&](TrackId id) { return runtime.library().snapshot().trackCustomMetadataValue(id, "Mood"); });
    }

    window.unset_child();
  }

  TEST_CASE("TrackFieldGrid - retiring an edit hides a field that is empty on the new selection")
  {
    auto first = kInvalidTrackId;
    auto second = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.detail_empty_after_retirement_test",
                                        [&](library::MusicLibrary& lib)
                                        {
                                          first = library::test::addTrackWithUniqueFixtureUri(
                                            lib, {.title = "First", .album = "Opening album", .movementNumber = 23});
                                          second = library::test::addTrackWithUniqueFixtureUri(
                                            lib, {.title = "Second", .album = ""});
                                        }};
    auto& runtime = fixture.runtime();
    auto const viewId = ao::test::requireValue(runtime.workspace().navigate({.target = rt::kAllTracksListId}));
    REQUIRE(runtime.views().setSelection(viewId, {first}));
    auto const componentPtr =
      fixture.create(LayoutNode{.type = "track.detailScope", .children = {LayoutNode{.type = "track.fieldGrid"}}});
    auto& root = componentPtr->widget();
    fixture.window().set_child(root);
    fixture.window().present();
    drainGtkEvents();
    auto const revision = runtime.library().snapshot().revision();
    auto& title = fieldEditorWithText(root, "First");

    auto const retire = [&](std::string_view displayed)
    {
      auto& editor = fieldEditorWithText(root, displayed);
      REQUIRE(editor.editButton().get_mapped());
      emitClicked(editor.editButton());
      REQUIRE(editor.isEditing());
      REQUIRE(runtime.views().setSelection(viewId, {second}));
      REQUIRE(tryPumpGtkEventsUntil([&] { return title.text().raw() == "Second" && !editor.isEditing(); }));
      CHECK(editor.text().empty());
      CHECK_FALSE(editor.get_mapped());
      CHECK(runtime.library().snapshot().revision() == revision);
    };

    SECTION("album")
    {
      retire("Opening album");
    }

    SECTION("movement number without a total")
    {
      retire("23");
    }

    fixture.window().unset_child();
  }

  TEST_CASE("TrackFieldGrid - a stale authoring session cancels the active editor")
  {
    auto trackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{
      "io.github.aobus.detail_stale_editor_test",
      [&trackId](library::MusicLibrary& musicLibrary)
      { trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Before"}); }};
    auto& runtime = fixture.runtime();
    auto const navigation =
      ao::test::requireValue(runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks}));
    REQUIRE(runtime.views().setSelection(navigation, {trackId}));
    drainGtkEvents();

    auto const componentPtr =
      fixture.create(LayoutNode{.type = "track.detailScope", .children = {LayoutNode{.type = "track.fieldGrid"}}});
    REQUIRE(componentPtr != nullptr);
    auto& root = componentPtr->widget();
    fixture.window().set_child(root);
    auto const editors = collectAll<track_field_grid::DetailFieldEditor>(root);
    auto const titleEditorIter =
      std::ranges::find_if(editors, [](auto const* editor) { return editor->text().raw() == "Before"; });
    REQUIRE(titleEditorIter != editors.end());
    auto* const titleEditor = *titleEditorIter;

    emitClicked(titleEditor->editButton());
    REQUIRE(titleEditor->isEditing());
    REQUIRE(runGtkTask(runtime, fixture.owner().libraryCommands().createListAsync(rt::ListDraft{.name = "Unrelated"})));
    drainGtkEvents();

    CHECK_FALSE(titleEditor->isEditing());
    CHECK(titleEditor->text().raw() == "Before");
    fixture.window().unset_child();
  }

  TEST_CASE("TrackFieldGrid - deferred invalidation leaves a replacement scalar editor usable")
  {
    auto track = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.detail_late_idle_test",
                                        [&](library::MusicLibrary& lib)
                                        {
                                          track = library::test::addTrackWithUniqueFixtureUri(
                                            lib, {.title = "Original title", .album = "Original album"});
                                        }};
    auto& runtime = fixture.runtime();
    auto const viewId = ao::test::requireValue(runtime.workspace().navigate({.target = rt::kAllTracksListId}));
    REQUIRE(runtime.views().setSelection(viewId, {track}));
    auto const componentPtr =
      fixture.create(LayoutNode{.type = "track.detailScope", .children = {LayoutNode{.type = "track.fieldGrid"}}});
    auto& root = componentPtr->widget();
    fixture.window().set_child(root);
    fixture.window().set_default_size(480, 640);
    fixture.window().present();
    drainGtkEvents();
    auto& title = fieldEditorWithText(root, "Original title");
    auto& album = fieldEditorWithText(root, "Original album");
    REQUIRE(title.editButton().get_mapped());
    emitClicked(title.editButton());
    REQUIRE(title.isEditing());

    auto const revision = runtime.library().snapshot().revision();
    auto turns = std::vector<std::string_view>{};
    auto open = sigc::scoped_connection{};
    auto sentinel = sigc::scoped_connection{};
    auto const availabilitySub = runtime.library().onAuthoringAvailabilityChanged(
      [&](rt::LibraryAuthoringAvailability const& availability)
      {
        if (!turns.empty() || availability.libraryRevision == revision)
        {
          return;
        }

        turns.emplace_back("availability");
        // runGtkTask pumps GTK. Switch after availability delivery unwinds but
        // before the grid's default idle; leave E1 unchanged so it has nothing to submit.
        open = Glib::signal_idle().connect(
          [&]
          {
            if (title.isEditing() && album.editButton().get_mapped())
            {
              emitClicked(album.editButton());

              if (!title.isEditing() && album.isEditing())
              {
                album.entry().set_text("Replacement draft");
                turns.emplace_back("opened album");
              }
            }

            return false;
          },
          Glib::PRIORITY_HIGH_IDLE);
        sentinel = Glib::signal_idle().connect(
          [&]
          {
            turns.emplace_back("sentinel");
            return false;
          },
          Glib::PRIORITY_LOW);
      });
    REQUIRE(runGtkTask(runtime, fixture.owner().libraryCommands().createListAsync(rt::ListDraft{.name = "Unrelated"})));
    REQUIRE(tryPumpGtkEventsUntil([&] { return !turns.empty() && turns.back() == "sentinel"; }));
    REQUIRE(turns == std::vector<std::string_view>{"availability", "opened album", "sentinel"});
    REQUIRE(album.isEditing());
    REQUIRE(album.text().raw() == "Replacement draft");
    {
      auto const snapshot = runtime.library().snapshot();
      CHECK(snapshot.revision() == revision + 1);
      auto const before = snapshot.trackRow(track).value();
      CHECK(before.title == "Original title");
      CHECK(before.album == "Original album");
    }
    ao::gtk::test::emitActivate(album.entry());
    REQUIRE(tryPumpGtkEventsUntil(
      [&] { return runtime.library().snapshot().trackRow(track).value().album == "Replacement draft"; }));
    auto const after = runtime.library().snapshot().trackRow(track).value();
    CHECK(after.title == "Original title");
    CHECK(after.album == "Replacement draft");
    fixture.window().unset_child();
  }

  TEST_CASE("TrackFieldGrid - an intervening revision cancels custom metadata editing without changing storage")
  {
    auto trackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.detail_stale_custom_metadata_test",
                                        [&trackId](library::MusicLibrary& musicLibrary)
                                        {
                                          trackId = library::test::addTrackWithUniqueFixtureUri(
                                            musicLibrary, {.customMetadata = {{"Mood", "Bright"}}});
                                        }};
    auto& runtime = fixture.runtime();
    auto const navigation =
      ao::test::requireValue(runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks}));
    REQUIRE(runtime.views().setSelection(navigation, {trackId}));
    drainGtkEvents();

    auto const componentPtr =
      fixture.create(LayoutNode{.type = "track.detailScope", .children = {LayoutNode{.type = "track.fieldGrid"}}});
    REQUIRE(componentPtr != nullptr);
    auto& root = componentPtr->widget();
    fixture.window().set_child(root);
    auto const editors = collectAll<track_field_grid::DetailFieldEditor>(root);
    auto const moodEditorIter =
      std::ranges::find_if(editors, [](auto const* editor) { return editor->text().raw() == "Bright"; });
    REQUIRE(moodEditorIter != editors.end());
    auto* const moodEditor = *moodEditorIter;

    moodEditor->startEditing();
    REQUIRE(moodEditor->isEditing());
    moodEditor->entry().set_text("Dark");
    REQUIRE(runGtkTask(runtime, fixture.owner().libraryCommands().createListAsync(rt::ListDraft{.name = "Unrelated"})));

    REQUIRE(tryPumpGtkEventsUntil([moodEditor] { return !moodEditor->isEditing(); }));

    auto const spec = trackSpecFor(runtime, trackId);
    REQUIRE(spec.customMetadata.size() == 1);
    auto const expectedMetadata = std::pair{std::string{"Mood"}, std::string{"Bright"}};
    CHECK(spec.customMetadata.front() == expectedMetadata);
    auto const feed = runtime.notifications().feed();
    CHECK(feed.entries.empty());

    drainGtkEvents();
    fixture.window().unset_child();
  }

  TEST_CASE("TrackFieldGrid - custom metadata delete offers the stored value at the bound revision")
  {
    auto trackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{
      "io.github.aobus.detail_custom_delete_undo_test",
      [&trackId](library::MusicLibrary& musicLibrary)
      { trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.customMetadata = {{"Mood", "New"}}}); }};
    auto& runtime = fixture.runtime();

    // The projection lags the stored value: the row still displays the old
    // text while the library already holds the newer one.
    auto& scope = fixture.attachTrackDetailScope();
    auto snap = rt::TrackDetailSnapshot{};
    snap.trackIds = {trackId};
    snap.customMetadata.push_back(rt::CustomMetadataItem{
      .key = "Mood", .value = {.optValue = std::string{"Old"}}, .presentOnAll = true, .presentOnAny = true});
    scope.setSnapshot(snap);

    auto undoController = TrackDetailUndoController{};
    fixture.context().detailUndo = &undoController;
    auto const componentPtr = fixture.create(LayoutNode{.type = "track.fieldGrid"});
    REQUIRE(componentPtr != nullptr);
    auto& root = componentPtr->widget();
    auto* const deleteButton = findWidgetByClass<Gtk::Button>(root, "ao-detail-field-delete");
    REQUIRE(deleteButton != nullptr);

    emitClicked(*deleteButton);

    REQUIRE(tryPumpGtkEventsUntil([&] { return undoController.pendingCustomMetadataUndo() != nullptr; }));
    CHECK(undoController.pendingCustomMetadataUndo()->key == "Mood");

    // The undo value is the stored value the delete removed, not the stale
    // projection PRE the row happened to display.
    CHECK(undoController.pendingCustomMetadataUndo()->value == "New");

    REQUIRE(runGtkTask(runtime, undoController.undoAsync()));
    auto const spec = trackSpecFor(runtime, trackId);
    REQUIRE(spec.customMetadata.size() == 1);
    CHECK(spec.customMetadata.front() == std::pair{std::string{"Mood"}, std::string{"New"}});
  }

  TEST_CASE("TrackFieldGrid - mixed custom metadata values delete without an undo opportunity")
  {
    auto first = kInvalidTrackId;
    auto second = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{
      "io.github.aobus.detail_custom_delete_mixed_test",
      [&](library::MusicLibrary& musicLibrary)
      {
        first = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.customMetadata = {{"Mood", "Bright"}}});
        second = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.customMetadata = {{"Mood", "Dark"}}});
      }};
    auto& runtime = fixture.runtime();

    auto& scope = fixture.attachTrackDetailScope();
    auto snap = rt::TrackDetailSnapshot{};
    snap.trackIds = {first, second};
    snap.customMetadata.push_back(
      rt::CustomMetadataItem{.key = "Mood", .value = {.mixed = true}, .presentOnAll = true, .presentOnAny = true});
    scope.setSnapshot(snap);

    auto undoController = TrackDetailUndoController{};
    fixture.context().detailUndo = &undoController;
    auto const componentPtr = fixture.create(LayoutNode{.type = "track.fieldGrid"});
    REQUIRE(componentPtr != nullptr);
    auto* const deleteButton = findWidgetByClass<Gtk::Button>(componentPtr->widget(), "ao-detail-field-delete");
    REQUIRE(deleteButton != nullptr);

    emitClicked(*deleteButton);
    REQUIRE(detail::TrackFieldGridOperationProbe::hasPendingSubmissions(*componentPtr));

    // Keep the owner alive until the admitted workflow, including publication
    // and the frontend completion hop that could offer Undo, has terminated.
    REQUIRE(tryPumpGtkEventsUntil(
      [&] { return !detail::TrackFieldGridOperationProbe::hasPendingSubmissions(*componentPtr); }));
    REQUIRE(tryPumpGtkEventsUntil(
      [&]
      {
        return trackSpecFor(runtime, first).customMetadata.empty() &&
               trackSpecFor(runtime, second).customMetadata.empty();
      }));
    drainGtkEvents();

    // No common value exists to restore, so no undo opportunity is offered.
    CHECK_FALSE(undoController.pendingCustomMetadataUndo());
  }

  TEST_CASE("TrackFieldGrid - custom metadata delete eligibility covers common empty and missing values")
  {
    auto first = kInvalidTrackId;
    auto second = kInvalidTrackId;
    auto undoController = TrackDetailUndoController{};

    auto const deleteThroughGrid =
      [&](LayoutRuntimeFixture& fixture, FakeTrackDetailScope& scope, rt::TrackDetailSnapshot& snap)
    {
      scope.setSnapshot(snap);
      fixture.context().detailUndo = &undoController;
      auto componentPtr = fixture.create(LayoutNode{.type = "track.fieldGrid"});
      REQUIRE(componentPtr != nullptr);

      // An empty-valued row stays hidden until empty fields are requested.
      if (auto* const showEmptyButton =
            findWidgetByClass<Gtk::Button>(componentPtr->widget(), "ao-detail-show-all-button");
          showEmptyButton != nullptr)
      {
        emitClicked(*showEmptyButton);
      }

      auto* const deleteButton = findWidgetByClass<Gtk::Button>(componentPtr->widget(), "ao-detail-field-delete");
      REQUIRE(deleteButton != nullptr);
      emitClicked(*deleteButton);
      REQUIRE(detail::TrackFieldGridOperationProbe::hasPendingSubmissions(*componentPtr));

      // Scope settlement is later than both commit and frontend delivery. Do
      // not retire/cancel the component to manufacture an empty task scope.
      REQUIRE(tryPumpGtkEventsUntil(
        [&] { return !detail::TrackFieldGridOperationProbe::hasPendingSubmissions(*componentPtr); }));
      return componentPtr;
    };

    SECTION("a common present empty value stays undo-eligible")
    {
      auto fixture = LayoutRuntimeFixture{
        "io.github.aobus.detail_custom_delete_empty_test",
        [&](library::MusicLibrary& musicLibrary)
        {
          first = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.customMetadata = {{"Mood", ""}}});
          second = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.customMetadata = {{"Mood", ""}}});
        }};
      auto& runtime = fixture.runtime();
      auto& scope = fixture.attachTrackDetailScope();
      auto snap = rt::TrackDetailSnapshot{};
      snap.trackIds = {first, second};
      snap.customMetadata.push_back(rt::CustomMetadataItem{
        .key = "Mood", .value = {.optValue = std::string{""}}, .presentOnAll = true, .presentOnAny = true});
      auto const componentPtr = deleteThroughGrid(fixture, scope, snap);

      REQUIRE(tryPumpGtkEventsUntil(
        [&]
        {
          return undoController.pendingCustomMetadataUndo() != nullptr &&
                 trackSpecFor(runtime, first).customMetadata.empty() &&
                 trackSpecFor(runtime, second).customMetadata.empty();
        }));

      // An empty stored value is a present value: the offered undo restores
      // the empty entry, not an absent key.
      CHECK(undoController.pendingCustomMetadataUndo()->value.empty());

      REQUIRE(runGtkTask(runtime, undoController.undoAsync()));
      REQUIRE(trackSpecFor(runtime, first).customMetadata.size() == 1);
      CHECK(trackSpecFor(runtime, first).customMetadata.front() == std::pair{std::string{"Mood"}, std::string{""}});
      REQUIRE(trackSpecFor(runtime, second).customMetadata.size() == 1);
      CHECK(trackSpecFor(runtime, second).customMetadata.front() == std::pair{std::string{"Mood"}, std::string{""}});
    }

    SECTION("a target missing the key leaves no undo opportunity")
    {
      auto fixture = LayoutRuntimeFixture{"io.github.aobus.detail_custom_delete_missing_test",
                                          [&](library::MusicLibrary& musicLibrary)
                                          {
                                            first = library::test::addTrackWithUniqueFixtureUri(
                                              musicLibrary, {.customMetadata = {{"Mood", "Bright"}}});
                                            second = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {});
                                          }};
      auto& runtime = fixture.runtime();
      auto& scope = fixture.attachTrackDetailScope();
      auto snap = rt::TrackDetailSnapshot{};
      snap.trackIds = {first, second};
      snap.customMetadata.push_back(rt::CustomMetadataItem{
        .key = "Mood", .value = {.optValue = std::string{"Bright"}}, .presentOnAll = false, .presentOnAny = true});
      auto const componentPtr = deleteThroughGrid(fixture, scope, snap);

      REQUIRE(tryPumpGtkEventsUntil(
        [&]
        {
          return trackSpecFor(runtime, first).customMetadata.empty() &&
                 trackSpecFor(runtime, second).customMetadata.empty();
        }));
      drainGtkEvents();

      // One bound target never carried the key, so there is no common value
      // to restore.
      CHECK_FALSE(undoController.pendingCustomMetadataUndo());
    }
  }

  TEST_CASE("TrackDetailUndoController - an invalidated session cannot displace or resurrect an undo opportunity")
  {
    [[maybe_unused]] auto const appPtr = ao::gtk::test::ensureGtkApplication();
    auto trackId = kInvalidTrackId;
    auto fixture = GtkRuntimeFixture{[&trackId](library::MusicLibrary& musicLibrary)
                                     { trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {}); }};
    auto& runtime = fixture.runtime();
    auto undoController = TrackDetailUndoController{};
    std::size_t commitCounter = 0;

    auto const makeStaleSession = [&] -> TrackAuthoringSession
    {
      auto sessionPtr = ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), std::array{trackId}));
      auto patch = rt::MetadataPatch{};
      patch.customUpdates["Mood"] = std::string{"Committed by the older operation "} + std::to_string(commitCounter++);
      auto replyRes = runGtkTask(runtime, sessionPtr.submitMetadataAsync(patch));
      REQUIRE(replyRes);
      REQUIRE(replyRes->status == rt::AuthoringStatus::Applied);
      REQUIRE(
        runGtkTask(runtime, fixture.owner().libraryCommands().createListAsync(rt::ListDraft{.name = "Unrelated"})));
      REQUIRE_FALSE(sessionPtr.isCurrent());
      return sessionPtr;
    };

    SECTION("a stale delayed presentation cannot replace a newer current opportunity")
    {
      auto staleSession = makeStaleSession();

      auto currentSessionPtr =
        ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), std::array{trackId}));
      undoController.presentCustomMetadataDeletedUndo("Mood", "Newer", std::move(currentSessionPtr));
      REQUIRE(undoController.pendingCustomMetadataUndo());
      CHECK(undoController.pendingCustomMetadataUndo()->value == "Newer");

      undoController.presentCustomMetadataDeletedUndo("Mood", "Older", std::move(staleSession));
      REQUIRE(undoController.pendingCustomMetadataUndo());
      CHECK(undoController.pendingCustomMetadataUndo()->value == "Newer");
    }

    SECTION("a stale credits offer cannot displace a newer current custom opportunity")
    {
      auto staleCreditSession = makeStaleSession();

      auto currentSessionPtr =
        ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), std::array{trackId}));
      undoController.presentCustomMetadataDeletedUndo("Mood", "Newer", std::move(currentSessionPtr));
      REQUIRE(undoController.pendingCustomMetadataUndo());
      CHECK(undoController.pendingCustomMetadataUndo()->value == "Newer");

      undoController.presentCreditsClearedUndo({.kinds = std::bitset<library::kCreditKindCount>{}.set(),
                                                .entries = {{"Restored", library::CreditKind::Performer, "Piano"}}},
                                               std::move(staleCreditSession));
      REQUIRE(undoController.pendingCustomMetadataUndo());
      CHECK(undoController.pendingCustomMetadataUndo()->value == "Newer");
      CHECK_FALSE(undoController.pendingCreditsUndo());
    }

    SECTION("a stale delayed presentation cannot resurrect after intervening commits")
    {
      auto staleSession = makeStaleSession();

      undoController.presentCustomMetadataDeletedUndo("Mood", "Older", std::move(staleSession));
      CHECK_FALSE(undoController.pendingCustomMetadataUndo());

      auto staleCreditSession = makeStaleSession();
      undoController.presentCreditsClearedUndo({.kinds = std::bitset<library::kCreditKindCount>{}.set(),
                                                .entries = {{"Restored", library::CreditKind::Performer, "Piano"}}},
                                               std::move(staleCreditSession));
      CHECK_FALSE(undoController.pendingCreditsUndo());
    }
  }

  TEST_CASE("TrackFieldGrid - built-in edit failures restore display and notify", "[concurrency]")
  {
    auto trackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{
      "io.github.aobus.detail_builtin_metadata_failure_test",
      [&trackId](library::MusicLibrary& musicLibrary)
      { trackId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {.title = "Before", .year = 2020}); }};
    auto& runtime = fixture.runtime();
    auto const navigation =
      ao::test::requireValue(runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks}));
    REQUIRE(runtime.views().setSelection(navigation, {trackId}));
    drainGtkEvents();
    auto const componentPtr =
      fixture.create(LayoutNode{.type = "track.detailScope", .children = {LayoutNode{.type = "track.fieldGrid"}}});
    REQUIRE(componentPtr != nullptr);
    auto& root = componentPtr->widget();
    fixture.window().set_child(root);
    auto const editors = collectAll<track_field_grid::DetailFieldEditor>(root);

    SECTION("parse failures")
    {
      auto const editorIter =
        std::ranges::find_if(editors, [](auto const* editor) { return editor->text().raw() == "2020"; });
      REQUIRE(editorIter != editors.end());
      auto* const editor = *editorIter;

      editor->startEditing();
      editor->entry().set_text("not-a-year");
      editor->stopEditing(true);

      CHECK(editor->text().raw() == "2020");
      CHECK(trackSpecFor(runtime, trackId).year == 2020);
      auto const feed = runtime.notifications().feed();
      REQUIRE_FALSE(feed.entries.empty());
      CHECK(feed.entries.back().severity == rt::NotificationSeverity::Error);
    }

    SECTION("concurrent submissions")
    {
      auto const editorIter =
        std::ranges::find_if(editors, [](auto const* editor) { return editor->text().raw() == "Before"; });
      REQUIRE(editorIter != editors.end());
      auto* const editor = *editorIter;

      editor->startEditing();
      editor->entry().set_text("First");
      editor->stopEditing(true);
      editor->startEditing();
      editor->entry().set_text("Second");
      editor->stopEditing(true);

      REQUIRE(tryPumpGtkEventsUntil(
        [&runtime]
        {
          return hasNotification(
            runtime.notifications(), rt::NotificationSeverity::Warning, "Library is busy. Try again.");
        }));
      REQUIRE(tryPumpGtkEventsUntil([&runtime, trackId] { return trackSpecFor(runtime, trackId).title != "Before"; }));
    }

    drainGtkEvents();
    fixture.window().unset_child();
  }

  TEST_CASE("TrackDetailScope - clears pending detail undo when selection changes")
  {
    auto firstTrackId = kInvalidTrackId;
    auto secondTrackId = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.detail_undo_scope_test",
                                        [&](library::MusicLibrary& musicLibrary)
                                        {
                                          firstTrackId = library::test::addTrackWithUniqueFixtureUri(
                                            musicLibrary, {.title = "First", .customMetadata = {{"Mood", "Bright"}}});
                                          secondTrackId = library::test::addTrackWithUniqueFixtureUri(
                                            musicLibrary, {.title = "Second"});
                                        }};
    auto& runtime = fixture.runtime();

    auto const viewId = ao::test::requireValue(runtime.workspace().navigate({.target = rt::kAllTracksListId}));
    REQUIRE(runtime.views().setSelection(viewId, {firstTrackId}));
    drainGtkEvents();

    auto const node =
      LayoutNode{.type = "track.detailScope",
                 .children = {LayoutNode{.type = "track.fieldGrid"}, LayoutNode{.type = "track.detailUndoBar"}}};
    auto const compPtr = fixture.create(node);
    REQUIRE(compPtr != nullptr);

    auto& root = compPtr->widget();
    auto* const undoBar = findWidgetByClass<Gtk::Widget>(root, "ao-undo-bar");
    REQUIRE(undoBar != nullptr);
    CHECK_FALSE(undoBar->get_visible());

    auto* const deleteButton = findWidgetByClass<Gtk::Button>(root, "ao-detail-field-delete");
    REQUIRE(deleteButton != nullptr);
    emitClicked(*deleteButton);
    REQUIRE(tryPumpGtkEventsUntil([undoBar] { return undoBar->get_visible(); }));

    CHECK(undoBar->get_visible());

    REQUIRE(runtime.views().setSelection(viewId, {secondTrackId}));
    drainGtkEvents();

    CHECK_FALSE(undoBar->get_visible());
  }

  TEST_CASE("TrackDetailUndoBar - restores deleted custom metadata from button", "[concurrency]")
  {
    auto trackId = kInvalidTrackId;
    auto fixture =
      LayoutRuntimeFixture{"io.github.aobus.detail_undo_button_test",
                           [&trackId](library::MusicLibrary& musicLibrary)
                           {
                             trackId = library::test::addTrackWithUniqueFixtureUri(
                               musicLibrary, {.title = "Undo Button Target", .customMetadata = {{"Mood", "Bright"}}});
                           }};
    auto& runtime = fixture.runtime();

    auto const viewId = ao::test::requireValue(runtime.workspace().navigate({.target = rt::kAllTracksListId}));
    REQUIRE(runtime.views().setSelection(viewId, {trackId}));
    drainGtkEvents();

    auto const node =
      LayoutNode{.type = "track.detailScope",
                 .children = {LayoutNode{.type = "track.fieldGrid"}, LayoutNode{.type = "track.detailUndoBar"}}};
    auto const compPtr = fixture.create(node);
    REQUIRE(compPtr != nullptr);

    auto& root = compPtr->widget();
    auto* const undoBar = findWidgetByClass<Gtk::Widget>(root, "ao-undo-bar");
    REQUIRE(undoBar != nullptr);

    auto* const deleteButton = findWidgetByClass<Gtk::Button>(root, "ao-detail-field-delete");
    REQUIRE(deleteButton != nullptr);
    emitClicked(*deleteButton);
    REQUIRE(tryPumpGtkEventsUntil(
      [&runtime, trackId, undoBar]
      { return trackSpecFor(runtime, trackId).customMetadata.empty() && undoBar->get_visible(); }));

    CHECK(trackSpecFor(runtime, trackId).customMetadata.empty());
    CHECK(undoBar->get_visible());
    auto* const undoLabel = findLabelByText(root, "Custom metadata 'Mood' removed");
    REQUIRE(undoLabel != nullptr);
    CHECK(undoLabel->get_ellipsize() == Pango::EllipsizeMode::END);
    CHECK(undoLabel->get_tooltip_text() == "Custom metadata 'Mood' removed");

    auto* const undoButton = findWidgetByClass<Gtk::Button>(root, "ao-undo-button");
    REQUIRE(undoButton != nullptr);
    emitClicked(*undoButton);
    emitClicked(*undoButton);
    REQUIRE(tryPumpGtkEventsUntil(
      [&runtime, trackId, undoBar]
      { return !trackSpecFor(runtime, trackId).customMetadata.empty() && !undoBar->get_visible(); }));

    auto const spec = trackSpecFor(runtime, trackId);
    REQUIRE(spec.customMetadata.size() == 1);
    CHECK(spec.customMetadata[0].first == "Mood");
    CHECK(spec.customMetadata[0].second == "Bright");
    CHECK_FALSE(undoBar->get_visible());
    CHECK(hasNotification(runtime.notifications(), rt::NotificationSeverity::Warning, "Library is busy. Try again."));
  }

  TEST_CASE("TrackFieldGrid - add custom metadata writes metadata and clears stale delete undo")
  {
    auto trackId = kInvalidTrackId;
    auto fixture =
      LayoutRuntimeFixture{"io.github.aobus.detail_add_custom_test",
                           [&trackId](library::MusicLibrary& musicLibrary)
                           {
                             trackId = library::test::addTrackWithUniqueFixtureUri(
                               musicLibrary, {.title = "Add Target", .customMetadata = {{"Mood", "Bright"}}});
                           }};
    auto& runtime = fixture.runtime();

    auto const viewId = ao::test::requireValue(runtime.workspace().navigate({.target = rt::kAllTracksListId}));
    REQUIRE(runtime.views().setSelection(viewId, {trackId}));
    drainGtkEvents();

    auto const node =
      LayoutNode{.type = "track.detailScope",
                 .children = {LayoutNode{.type = "track.fieldGrid"}, LayoutNode{.type = "track.detailUndoBar"}}};
    auto const compPtr = fixture.create(node);
    REQUIRE(compPtr != nullptr);

    auto& root = compPtr->widget();
    fixture.window().set_child(root);

    auto* const deleteButton = findWidgetByClass<Gtk::Button>(root, "ao-detail-field-delete");
    REQUIRE(deleteButton != nullptr);
    emitClicked(*deleteButton);

    auto* const undoBar = findWidgetByClass<Gtk::Widget>(root, "ao-undo-bar");
    REQUIRE(undoBar != nullptr);
    REQUIRE(tryPumpGtkEventsUntil(
      [&runtime, trackId, undoBar]
      { return trackSpecFor(runtime, trackId).customMetadata.empty() && undoBar->get_visible(); }));
    CHECK(undoBar->get_visible());
    CHECK(trackSpecFor(runtime, trackId).customMetadata.empty());

    auto* const addButton = findWidgetByClass<Gtk::Button>(root, "ao-detail-add-custom-metadata-button");
    REQUIRE(addButton != nullptr);
    emitClicked(*addButton);
    drainGtkEvents();

    auto* const popover = findWidget<Gtk::Popover>(*addButton);
    REQUIRE(popover != nullptr);
    auto entries = collectAll<Gtk::Entry>(*popover);
    REQUIRE(entries.size() == 2);
    entries[0]->set_text("Mood");
    entries[1]->set_text("Dark");

    auto* const submitButton = findButtonByLabel(*popover, "Add");
    REQUIRE(submitButton != nullptr);
    emitClicked(*submitButton);
    REQUIRE(tryPumpGtkEventsUntil(
      [&runtime, trackId, popover, undoBar]
      {
        auto const current = trackSpecFor(runtime, trackId);
        return current.customMetadata.size() == 1 && current.customMetadata.front().second == "Dark" &&
               !popover->get_visible() && !undoBar->get_visible();
      }));

    auto const spec = trackSpecFor(runtime, trackId);
    REQUIRE(spec.customMetadata.size() == 1);
    CHECK(spec.customMetadata[0].first == "Mood");
    CHECK(spec.customMetadata[0].second == "Dark");
    CHECK_FALSE(undoBar->get_visible());
    CHECK_FALSE(popover->get_visible());

    fixture.window().unset_child();
  }

  TEST_CASE("TrackFieldGrid - adding an equivalent partial custom key preserves both tracks and permits correction")
  {
    auto first = kInvalidTrackId;
    auto second = kInvalidTrackId;
    auto fixture = LayoutRuntimeFixture{"io.github.aobus.detail_add_custom_nfc_test",
                                        [&](library::MusicLibrary& musicLibrary)
                                        {
                                          first = library::test::addTrackWithUniqueFixtureUri(
                                            musicLibrary, {.customMetadata = {{"Café", "Original"}}});
                                          second = library::test::addTrackWithUniqueFixtureUri(musicLibrary, {});
                                        }};
    auto& runtime = fixture.runtime();
    auto const viewId = ao::test::requireValue(runtime.workspace().navigate({.target = rt::kAllTracksListId}));
    REQUIRE(runtime.views().setSelection(viewId, {first, second}));
    drainGtkEvents();

    auto const compPtr =
      fixture.create(LayoutNode{.type = "track.detailScope", .children = {LayoutNode{.type = "track.fieldGrid"}}});
    REQUIRE(compPtr != nullptr);
    auto& root = compPtr->widget();
    fixture.window().set_child(root);
    fixture.window().present();
    drainGtkEvents();

    auto* const addButton = findWidgetByClass<Gtk::Button>(root, "ao-detail-add-custom-metadata-button");
    REQUIRE(addButton != nullptr);
    emitClicked(*addButton);
    auto* const popover = findWidget<Gtk::Popover>(*addButton);
    REQUIRE(popover != nullptr);
    auto const entries = collectAll<Gtk::Entry>(*popover);
    REQUIRE(entries.size() == 2);
    auto* const submitButton = findButtonByLabel(*popover, "Add");
    REQUIRE(submitButton != nullptr);

    entries[0]->set_text(" Cafe\u0301 ");
    entries[1]->set_text("New value");
    emitClicked(*submitButton);
    REQUIRE(entries[0]->has_css_class("error"));
    CHECK(popover->get_visible());
    CHECK(entries[0]->get_text().raw() == " Cafe\u0301 ");
    CHECK(entries[1]->get_text() == "New value");
    auto const original = std::pair{std::string{"Café"}, std::string{"Original"}};
    CHECK(trackSpecFor(runtime, first).customMetadata == std::vector{original});
    CHECK(trackSpecFor(runtime, second).customMetadata.empty());

    entries[0]->set_text(" Re\u0301gion ");
    emitClicked(*submitButton);
    REQUIRE(tryPumpGtkEventsUntil([&] { return entries[0]->get_text().empty(); }));
    auto const added = std::pair{std::string{"Région"}, std::string{"New value"}};
    auto const firstMetadata = trackSpecFor(runtime, first).customMetadata;
    CHECK(firstMetadata.size() == 2);
    CHECK(std::ranges::contains(firstMetadata, original));
    CHECK(std::ranges::contains(firstMetadata, added));
    CHECK(trackSpecFor(runtime, second).customMetadata == std::vector{added});
    fixture.window().unset_child();
  }

  TEST_CASE("track.quickFilter - creates smart lists under the page active at click time")
  {
    [[maybe_unused]] auto const appPtr = ao::gtk::test::ensureGtkApplication();
    auto fixture = ao::gtk::test::GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    auto cache = TrackRowCache{runtime.library(), ao::test::englishMessageCatalog()};
    auto window = Gtk::Window{};
    auto stack = Gtk::Stack{};
    auto themeCoordinator = ThemeCoordinator{};
    auto tagEditCallbacks = TagEditController::Callbacks{};
    auto tagEditController = TagEditController{window,
                                               runtime.async(),
                                               fixture.editing(),
                                               runtime.completion(),
                                               runtime.notifications(),
                                               runtime.textOrderingPolicy(),
                                               ao::test::englishMessageCatalog(),
                                               std::move(tagEditCallbacks),
                                               themeCoordinator};
    auto navCallbacks = ListNavigationController::Callbacks{};
    auto listNavigation = ListNavigationController{
      window, runtime, fixture.editing(), ao::test::englishMessageCatalog(), std::move(navCallbacks), themeCoordinator};
    auto columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    auto pageHost = TrackPageHost{stack,
                                  runtime.async(),
                                  fixture.editing(),
                                  runtime.playback(),
                                  runtime.views(),
                                  runtime.workspace(),
                                  tagEditController,
                                  listNavigation,
                                  columnLayouts,
                                  ao::test::englishMessageCatalog(),
                                  runtime.resourceBytes()};

    REQUIRE(runtime.workspace().navigate({.target = rt::kAllTracksListId}));
    drainGtkEvents();

    pageHost.rebuild(cache);
    drainGtkEvents();

    listNavigation.rebuildTree(cache);
    auto const createSmartListFromExpression = [&](ListId parentListId, std::string expression)
    { listNavigation.createSmartListFromExpression(parentListId, std::move(expression)); };

    auto registry = ComponentRegistry{};
    registerStandardComponents(registry,
                               runtime,
                               fixture.editing(),
                               ShellLayoutCollaborators{
                                 .textCatalog = ao::test::englishMessageCatalog(),
                                 .trackPageHost = &pageHost,
                                 .outputDeviceIntent = uimodel::OutputDeviceIntent::discarded(),
                                 .createSmartListFromExpression = createSmartListFromExpression,
                               });

    auto const actionRegistry = ActionRegistry{registry.schema()};
    auto session = uimodel::LayoutSession{};
    auto buildSnapshot = activateBuildSnapshot(session);
    auto ctx = LayoutBuildContext{.registry = registry,
                                  .actionRegistry = actionRegistry,
                                  .parentWindow = window,
                                  .session = session,
                                  .buildSnapshot = std::move(buildSnapshot)};
    auto pendingDebounce = sigc::slot<bool()>{};
    ctx.timeoutScheduler = [&](std::chrono::milliseconds interval, sigc::slot<bool()> callback)
    {
      CHECK(interval == std::chrono::milliseconds{200});
      pendingDebounce = std::move(callback);
      return sigc::connection{};
    };

    auto const node = LayoutNode{.type = "track.quickFilter"};
    auto const compPtr = registry.create(ctx, node);
    REQUIRE(compPtr != nullptr);

    auto* const filter = dynamic_cast<TrackQuickFilter*>(&compPtr->widget());
    REQUIRE(filter != nullptr);

    filter->setText(R"($artist = "Muse")");
    REQUIRE(!pendingDebounce.empty());
    CHECK(pendingDebounce() == false);
    drainGtkEvents();

    auto* const createButton = findWidgetByClass<Gtk::Button>(*filter, "ao-quick-filter-create");
    REQUIRE(createButton != nullptr);

    auto const createList = [&](std::string const& name)
    {
      emitClicked(*createButton);
      AppDialog* const dialog = ao::gtk::test::findAppDialogByTitle("New List");
      REQUIRE(dialog != nullptr);
      ao::gtk::test::requireEntryByPlaceholder(*dialog, "List name").set_text(name);
      auto* const submit = findButtonByLabel(*dialog, "Create");
      REQUIRE(submit != nullptr);
      REQUIRE(tryPumpGtkEventsUntil([&] { return submit->get_sensitive(); }));
      emitClicked(*submit);
      REQUIRE(tryPumpGtkEventsUntil([] { return ao::gtk::test::findAppDialogByTitle("New List") == nullptr; }));

      auto const lists = runtime.library().snapshot().lists();
      auto const saved = std::ranges::find(lists, name, &rt::ListNode::name);
      REQUIRE(saved != lists.end());
      return *saved;
    };

    auto const favorites = createList("Favorites");
    CHECK(favorites.parentId == kInvalidListId);
    CHECK(favorites.expression == R"($artist = "Muse")");

    REQUIRE(runtime.workspace().navigate(
      {.target = rt::FilteredListTarget{.listId = favorites.id, .filterExpression = "$year = 2020"}}));
    drainGtkEvents();
    auto const child = createList("Favorites 2020");
    CHECK(child.parentId == favorites.id);
    CHECK(child.expression == "$year = 2020");
  }
} // namespace ao::gtk::layout::test
