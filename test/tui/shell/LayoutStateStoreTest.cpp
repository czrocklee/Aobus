// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/shell/LayoutStateStore.h"

#include "testing/TestFixtureSupport.h"
#include "tui/shell/PanelWidths.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/utility/Uuid.h>

#include <catch2/catch_test_macros.hpp>

#ifdef __APPLE__
#include <sys/unistd.h>
#include <unistd.h>
#endif

#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    auto const kLibraryId = utility::parseUuid("123e4567-e89b-12d3-a456-426614174000").value();
  } // namespace

  TEST_CASE("LayoutStateStore - missing file preserves shared seeds and restores TUI defaults")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};
    auto columns = uimodel::TrackColumnLayouts::Snapshot{
      {ListId{7}, {uimodel::TrackColumnState{.field = rt::TrackField::Title, .weight = 2.0}}},
    };
    auto presentations = uimodel::ListPresentations::Snapshot{{ListId{7}, rt::BuiltinPreset::Songs}};
    auto const store = LayoutStateStore{libraryPath, kLibraryId};
    auto const seededColumns = columns;
    auto const seededPresentations = presentations;

    auto widths = PanelWidths{.navigation = 32, .detail = 48};
    bool navigationEnabled = false;
    store.load(columns, presentations, navigationEnabled, widths);

    CHECK(columns == seededColumns);
    CHECK(presentations == seededPresentations);
    CHECK(navigationEnabled);
    CHECK(widths == PanelWidths{});
  }

  TEST_CASE("LayoutStateStore - rejects aliases between TUI ConfigStore writers")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};
    auto const workspacePath = libraryPath / ".aobus" / "tui-workspace.yaml";
    auto const layoutPath = layoutStatePath(libraryPath);
    auto const appConfigPath = libraryPath / "config" / "tui.yaml";

    CHECK(validateConfigStorePaths(libraryPath, workspacePath, appConfigPath));

#if defined(_WIN32) || defined(__APPLE__)
    auto const caseVariantCollisionRes =
      validateConfigStorePaths(libraryPath, layoutPath.parent_path() / "TUI_LAYOUT.YAML", appConfigPath);

#ifdef __APPLE__
    if (::pathconf(libraryPath.c_str(), _PC_CASE_SENSITIVE) == 1)
    {
      CHECK(caseVariantCollisionRes);
    }
    else
#endif
    {
      REQUIRE_FALSE(caseVariantCollisionRes);
      CHECK(caseVariantCollisionRes.error().code == Error::Code::InvalidInput);
    }
#endif

    auto const layoutCollisionRes = validateConfigStorePaths(libraryPath, layoutPath, appConfigPath);
    REQUIRE_FALSE(layoutCollisionRes);
    CHECK(layoutCollisionRes.error().code == Error::Code::InvalidInput);

    std::filesystem::create_directories(layoutPath.parent_path());
    std::ofstream{layoutPath, std::ios::binary} << "layout-sentinel\n";
    auto const layoutAliasPath = libraryPath / "layout-alias.yaml";
    std::filesystem::create_hard_link(layoutPath, layoutAliasPath);
    auto const physicalCollisionRes = validateConfigStorePaths(libraryPath, layoutAliasPath, appConfigPath);
    REQUIRE_FALSE(physicalCollisionRes);
    CHECK(physicalCollisionRes.error().code == Error::Code::InvalidInput);

    auto const appCollisionRes = validateConfigStorePaths(libraryPath, appConfigPath, appConfigPath);
    REQUIRE_FALSE(appCollisionRes);
    CHECK(appCollisionRes.error().code == Error::Code::InvalidInput);

    auto const fixedPathCollisionRes = validateConfigStorePaths(libraryPath, workspacePath, layoutPath);
    REQUIRE_FALSE(fixedPathCollisionRes);
    CHECK(fixedPathCollisionRes.error().code == Error::Code::InvalidInput);
  }

  TEST_CASE("LayoutStateStore - owns the per-library terminal layout document")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};

    CHECK(layoutStatePath(libraryPath) == libraryPath / ".aobus" / "tui_layout.yaml");

    auto store = LayoutStateStore{libraryPath, kLibraryId};
    auto const runtimeSessionPath = libraryPath / ".aobus" / "tui-workspace.yaml";
    std::ofstream{runtimeSessionPath, std::ios::binary} << "workspace-sentinel\n";
    auto columnLayouts = uimodel::TrackColumnLayouts::Snapshot{};
    columnLayouts[ListId{10}] = {
      uimodel::TrackColumnState{.field = rt::TrackField::Artist, .width = -1, .weight = 1.75},
      uimodel::TrackColumnState{
        .field = rt::TrackField::Duration,
        .width = 17,
        .visibility = uimodel::TrackColumnVisibility::Show,
      },
      uimodel::TrackColumnState{.field = rt::TrackField::Album, .visibility = uimodel::TrackColumnVisibility::Hide},
    };
    auto presentations = uimodel::ListPresentations::Snapshot{{ListId{10}, rt::BuiltinPreset::Albums}};

    REQUIRE(store.save(columnLayouts, presentations, true, PanelWidths{}));
    CHECK(ao::test::readFile(runtimeSessionPath) == "workspace-sentinel\n");

    auto const serialized = ao::test::readFile(layoutStatePath(libraryPath));
    CHECK(serialized == "panels:\n"
                        "  version: 1\n"
                        "  navigation: 0\n"
                        "  detail: 0\n"
                        "navigation:\n"
                        "  version: 1\n"
                        "  enabled: true\n"
                        "trackView.columnLayouts:\n"
                        "  version: 1\n"
                        "  libraryId: \"123e4567-e89b-12d3-a456-426614174000\"\n"
                        "  layouts:\n"
                        "    - listId: 10\n"
                        "      columns:\n"
                        "        - field: \"artist\"\n"
                        "          width: -1\n"
                        "          weight: 1.75\n"
                        "          visibility: \"default\"\n"
                        "        - field: \"duration\"\n"
                        "          width: 17\n"
                        "          weight: -1\n"
                        "          visibility: \"show\"\n"
                        "        - field: \"album\"\n"
                        "          visibility: \"hide\"\n"
                        "trackView.presentations:\n"
                        "  version: 1\n"
                        "  libraryId: \"123e4567-e89b-12d3-a456-426614174000\"\n"
                        "  preferences:\n"
                        "    - listId: 10\n"
                        "      presentationId: \"albums\"\n");

    auto loadedColumns = uimodel::TrackColumnLayouts::Snapshot{};
    auto loadedPresentations = uimodel::ListPresentations::Snapshot{};
    auto const reopenedStore = LayoutStateStore{libraryPath, kLibraryId};
    auto widths = PanelWidths{.navigation = 32, .detail = 48};
    bool navigationEnabled = false;
    reopenedStore.load(loadedColumns, loadedPresentations, navigationEnabled, widths);

    CHECK(loadedColumns == columnLayouts);
    CHECK(loadedPresentations == presentations);
    CHECK(navigationEnabled);
    CHECK(widths == PanelWidths{});
  }

  TEST_CASE("LayoutStateStore - a file saved for another library restores only virtual-list entries")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};
    auto const allTracksColumns =
      std::vector{uimodel::TrackColumnState{.field = rt::TrackField::Duration, .width = 9, .weight = -1.0}};
    auto const otherLibraryId = utility::parseUuid("00000000-0000-4000-8000-000000000001").value();
    auto const savedWidths = PanelWidths{.navigation = 32, .detail = 48};

    {
      auto store = LayoutStateStore{libraryPath, otherLibraryId};
      REQUIRE(store.save(
        uimodel::TrackColumnLayouts::Snapshot{
          {ListId{10}, {uimodel::TrackColumnState{.field = rt::TrackField::Duration, .width = 20, .weight = -1.0}}},
          {rt::kAllTracksListId, allTracksColumns},
        },
        uimodel::ListPresentations::Snapshot{
          {ListId{10}, rt::BuiltinPreset::Albums}, {rt::kAllTracksListId, rt::BuiltinPreset::Songs}},
        false,
        savedWidths));
    }

    auto const store = LayoutStateStore{libraryPath, kLibraryId};
    auto columns = uimodel::TrackColumnLayouts::Snapshot{};
    auto presentations = uimodel::ListPresentations::Snapshot{};
    auto widths = PanelWidths{};
    bool navigationEnabled = true;
    store.load(columns, presentations, navigationEnabled, widths);

    CHECK(columns == uimodel::TrackColumnLayouts::Snapshot{{rt::kAllTracksListId, allTracksColumns}});
    CHECK(presentations == uimodel::ListPresentations::Snapshot{{rt::kAllTracksListId, rt::BuiltinPreset::Songs}});
    // Terminal geometry and navigation name no library object, so they still apply.
    CHECK_FALSE(navigationEnabled);
    CHECK(widths == savedWidths);
  }

  TEST_CASE("LayoutStateStore - loads valid groups independently and never rewrites on load")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};
    auto const configPath = layoutStatePath(libraryPath);
    std::filesystem::create_directories(configPath.parent_path());
    auto const stored = std::string{"future.owner:\n"
                                    "  value: keep-me\n"
                                    "trackView.columnLayouts:\n"
                                    "  version: 99\n"
                                    "  layouts: []\n"
                                    "trackView.presentations:\n"
                                    "  version: 1\n"
                                    "  libraryId: 123e4567-e89b-12d3-a456-426614174000\n"
                                    "  preferences:\n"
                                    "    - listId: 42\n"
                                    "      presentationId: albums\n"};
    std::ofstream{configPath, std::ios::binary} << stored;
    auto const store = LayoutStateStore{libraryPath, kLibraryId};
    auto columns = uimodel::TrackColumnLayouts::Snapshot{
      {ListId{7}, {uimodel::TrackColumnState{.field = rt::TrackField::Title, .weight = 2.0}}},
    };
    auto presentations = uimodel::ListPresentations::Snapshot{{ListId{7}, rt::BuiltinPreset::Songs}};

    auto widths = PanelWidths{};
    bool navigationEnabled = true;
    store.load(columns, presentations, navigationEnabled, widths);

    REQUIRE(columns.size() == 1);
    CHECK(columns.contains(ListId{7}));
    REQUIRE(presentations.size() == 1);
    CHECK(presentations.at(ListId{42}) == rt::TrackPresetId{rt::BuiltinPreset::Albums});
    CHECK(ao::test::readFile(configPath) == stored);
  }

  TEST_CASE("LayoutStateStore - checkpoints earlier boolean columns with visibility tokens without losing state")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};
    auto const configPath = layoutStatePath(libraryPath);
    std::filesystem::create_directories(configPath.parent_path());
    auto const stored = std::string{"trackView.columnLayouts:\n"
                                    "  version: 1\n"
                                    "  libraryId: 123e4567-e89b-12d3-a456-426614174000\n"
                                    "  layouts:\n"
                                    "    - listId: 42\n"
                                    "      columns:\n"
                                    "        - field: duration\n"
                                    "          width: 17\n"
                                    "          weight: -1\n"
                                    "          visible: false\n"
                                    "        - field: artist\n"
                                    "          width: -1\n"
                                    "          weight: 1.75\n"
                                    "          visible: true\n"
                                    "trackView.presentations:\n"
                                    "  version: 99\n"
                                    "  preferences: []\n"};
    std::ofstream{configPath, std::ios::binary} << stored;
    auto store = LayoutStateStore{libraryPath, kLibraryId};
    auto columns = uimodel::TrackColumnLayouts::Snapshot{};
    auto presentations = uimodel::ListPresentations::Snapshot{{ListId{7}, rt::BuiltinPreset::Songs}};
    auto const expectedColumns = uimodel::TrackColumnLayouts::Snapshot{
      {
        ListId{42},
        {
          uimodel::TrackColumnState{
            .field = rt::TrackField::Duration,
            .width = 17,
            .visibility = uimodel::TrackColumnVisibility::Hide,
          },
          uimodel::TrackColumnState{.field = rt::TrackField::Artist, .weight = 1.75},
        },
      },
    };

    auto widths = PanelWidths{};
    bool navigationEnabled = true;
    store.load(columns, presentations, navigationEnabled, widths);

    CHECK(columns == expectedColumns);
    CHECK(presentations == uimodel::ListPresentations::Snapshot{{ListId{7}, rt::BuiltinPreset::Songs}});
    CHECK(ao::test::readFile(configPath) == stored);

    REQUIRE(store.save(columns, presentations, false, widths));
    auto const checkpoint = ao::test::readFile(configPath);
    CHECK(checkpoint.contains("trackView.columnLayouts:\n  version: 1\n"));
    CHECK(checkpoint.contains("visibility: \"hide\""));
    CHECK(checkpoint.contains("visibility: \"default\""));
    CHECK_FALSE(checkpoint.contains("visible:"));

    auto const reopened = LayoutStateStore{libraryPath, kLibraryId};
    auto loadedColumns = uimodel::TrackColumnLayouts::Snapshot{};
    reopened.load(loadedColumns, presentations, navigationEnabled, widths);

    CHECK(loadedColumns == expectedColumns);
  }

  TEST_CASE("LayoutStateStore - serialization failure preserves state and permits a later retry")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};
    auto const configPath = layoutStatePath(libraryPath);
    std::filesystem::create_directories(configPath.parent_path());
    std::ofstream{configPath, std::ios::binary} << "future.owner:\n  value: keep-me\n";
    auto store = LayoutStateStore{libraryPath, kLibraryId};
    auto columns = uimodel::TrackColumnLayouts::Snapshot{
      {ListId{10}, {uimodel::TrackColumnState{.field = rt::TrackField::Duration, .width = 17}}},
    };
    auto presentations = uimodel::ListPresentations::Snapshot{{ListId{10}, rt::BuiltinPreset::Albums}};

    REQUIRE(store.save(columns, presentations, true, PanelWidths{}));
    auto const before = ao::test::readFile(configPath);
    CHECK(before.contains("future.owner:\n  value: keep-me\n"));
    CHECK(before.contains("width: 17"));
    CHECK(before.contains("presentationId: \"albums\""));

    columns.at(ListId{10})[0] = uimodel::TrackColumnState{.field = rt::TrackField::Artist, .width = 29, .weight = -1.0};
    presentations.at(ListId{10}) = rt::BuiltinPreset::Artists;
    auto const desiredWidths = PanelWidths{.navigation = 32, .detail = 48};
    auto const failedSaveRes = store.save(columns, presentations, false, desiredWidths);

    REQUIRE_FALSE(failedSaveRes);
    CHECK(failedSaveRes.error().code == Error::Code::InvalidState);
    CHECK(failedSaveRes.error().message == "Failed to serialize config group 'trackView.columnLayouts': "
                                           "Track column width and weight do not match the field sizing policy");
    CHECK(ao::test::readFile(configPath) == before);

    columns.at(ListId{10})[0] = uimodel::TrackColumnState{.field = rt::TrackField::Artist, .width = -1, .weight = 2.0};
    REQUIRE(store.save(columns, presentations, false, desiredWidths));

    auto const after = ao::test::readFile(configPath);
    CHECK(after.contains("future.owner:\n  value: keep-me\n"));
    auto const reopened = LayoutStateStore{libraryPath, kLibraryId};
    auto loadedColumns = uimodel::TrackColumnLayouts::Snapshot{};
    auto loadedPresentations = uimodel::ListPresentations::Snapshot{};
    auto loadedWidths = PanelWidths{};
    bool navigationEnabled = true;
    reopened.load(loadedColumns, loadedPresentations, navigationEnabled, loadedWidths);
    CHECK(loadedColumns == columns);
    CHECK(loadedPresentations == presentations);
    CHECK_FALSE(navigationEnabled);
    CHECK(loadedWidths == desiredWidths);
  }

  TEST_CASE("LayoutStateStore - navigation visibility round trips independently of focus and geometry")
  {
    auto const directory = ao::test::TempDir{};
    auto store = LayoutStateStore{directory.path(), kLibraryId};
    auto columns = uimodel::TrackColumnLayouts::Snapshot{};
    auto presentations = uimodel::ListPresentations::Snapshot{{ListId{7}, rt::BuiltinPreset::Songs}};
    REQUIRE(store.save(columns, presentations, false, PanelWidths{}));
    auto reopened = LayoutStateStore{directory.path(), kLibraryId};
    auto widths = PanelWidths{};
    bool enabled = true;
    presentations.clear();
    reopened.load(columns, presentations, enabled, widths);
    CHECK_FALSE(enabled);
    CHECK(presentations.at(ListId{7}) == rt::TrackPresetId{rt::BuiltinPreset::Songs});
    REQUIRE(reopened.save(columns, presentations, true, widths));
    auto const again = LayoutStateStore{directory.path(), kLibraryId};
    enabled = false;
    again.load(columns, presentations, enabled, widths);
    CHECK(enabled);
  }

  TEST_CASE("LayoutStateStore - malformed navigation defaults without discarding other groups")
  {
    for (auto const* group : {
           "navigation: {version: 2, enabled: false}",
           "navigation: {version: 1, enabled: nope}",
           "navigation: []",
           "navigation: {enabled: false}",
         })
    {
      auto const directory = ao::test::TempDir{};
      auto const path = layoutStatePath(directory.path());
      std::filesystem::create_directories(path.parent_path());
      {
        auto output = std::ofstream{path};
        output << group << "\n";
      }
      auto store = LayoutStateStore{directory.path(), kLibraryId};
      auto columns = uimodel::TrackColumnLayouts::Snapshot{};
      auto presentations = uimodel::ListPresentations::Snapshot{{ListId{7}, rt::BuiltinPreset::Songs}};
      auto widths = PanelWidths{};
      bool enabled = false;
      store.load(columns, presentations, enabled, widths);
      CHECK(enabled);
      CHECK(presentations.at(ListId{7}) == rt::TrackPresetId{rt::BuiltinPreset::Songs});
      REQUIRE(store.save(columns, presentations, false, widths));
      auto const reopened = LayoutStateStore{directory.path(), kLibraryId};
      reopened.load(columns, presentations, enabled, widths);
      CHECK_FALSE(enabled);
    }
  }

  TEST_CASE("LayoutStateStore - panel widths round trip")
  {
    auto const directory = ao::test::TempDir{};
    auto store = LayoutStateStore{directory.path(), kLibraryId};
    auto columns = uimodel::TrackColumnLayouts::Snapshot{};
    auto presentations = uimodel::ListPresentations::Snapshot{};
    auto widths = PanelWidths{.navigation = 32, .detail = 48};
    REQUIRE(store.save(columns, presentations, true, widths));
    auto const reopened = LayoutStateStore{directory.path(), kLibraryId};
    auto loaded = PanelWidths{};
    bool enabled = false;
    reopened.load(columns, presentations, enabled, loaded);
    CHECK(loaded == widths);
  }

  TEST_CASE("LayoutStateStore - missing or malformed panel widths use automatic sizing")
  {
    auto const directory = ao::test::TempDir{};
    auto const path = layoutStatePath(directory.path());
    std::filesystem::create_directories(path.parent_path());

    for (auto const* document : {
           "navigation: {version: 1, enabled: false}\n",
           "panels: {version: 2, navigation: 32, detail: 48}\n",
           "panels: {version: 1, navigation: -1, detail: 48}\n",
           "panels: {version: 1, navigation: 32, detail: broken}\n",
         })
    {
      std::ofstream{path} << document;
      auto const invalid = LayoutStateStore{directory.path(), kLibraryId};
      auto columns = uimodel::TrackColumnLayouts::Snapshot{};
      auto presentations = uimodel::ListPresentations::Snapshot{};
      auto loaded = PanelWidths{.navigation = 32, .detail = 48};
      bool enabled = false;
      invalid.load(columns, presentations, enabled, loaded);
      CHECK(loaded == PanelWidths{});
    }
  }
} // namespace ao::tui::test
