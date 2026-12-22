// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/GtkLayoutStateStore.h"

#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/utility/Uuid.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ao::gtk::test
{
  namespace
  {
    auto const kLibraryId = utility::parseUuid("123e4567-e89b-12d3-a456-426614174000").value();
  } // namespace

  TEST_CASE("GtkLayoutStateStore - missing and rejected groups preserve caller state")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};

    auto const seededLayouts = uimodel::TrackColumnLayouts::Snapshot{
      {
        ListId{7},
        {
          uimodel::TrackColumnState{
            .field = rt::TrackField::Artist,
            .width = 123,
            .weight = 2.25,
            .visibility = uimodel::TrackColumnVisibility::Hide,
          },
        },
      },
    };
    auto const seededPreferences = uimodel::ListPresentations::Snapshot{{ListId{7}, rt::BuiltinPreset::Artists}};

    SECTION("Load non-existent config returns default")
    {
      auto const store = GtkLayoutStateStore{libraryPath, kLibraryId};
      auto newState = seededLayouts;
      auto newPrefState = seededPreferences;
      store.load(newState, newPrefState);

      CHECK(newState == seededLayouts);
      CHECK(newPrefState == seededPreferences);
    }

    SECTION("Reject unversioned numeric column layouts without changing seeded state")
    {
      std::filesystem::create_directories(libraryPath);
      auto output = std::ofstream{libraryPath / "gtk_layout.yaml"};
      output << "trackView.columnLayouts:\n"
                "  listLayouts:\n"
                "    42:\n"
                "      - field: 0\n"
                "        width: 321\n";
      output.close();

      auto const store = GtkLayoutStateStore{libraryPath, kLibraryId};
      auto state = seededLayouts;
      auto prefState = seededPreferences;
      store.load(state, prefState);

      CHECK(state == seededLayouts);
      CHECK(prefState == seededPreferences);
    }

    SECTION("Reject unversioned presentation preferences without changing seeded state")
    {
      std::filesystem::create_directories(libraryPath);
      auto output = std::ofstream{libraryPath / "gtk_layout.yaml"};
      output << "trackView.presentations:\n"
                "  presentations:\n"
                "    42: albums\n";
      output.close();

      auto const store = GtkLayoutStateStore{libraryPath, kLibraryId};
      auto state = seededLayouts;
      auto prefState = seededPreferences;
      store.load(state, prefState);

      CHECK(state == seededLayouts);
      CHECK(prefState == seededPreferences);
    }
  }

  TEST_CASE("GtkLayoutStateStore - save round-trips both groups through a fresh reader")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};
    auto const expectedState = uimodel::TrackColumnLayouts::Snapshot{
      {ListId{10}, {uimodel::TrackColumnState{.field = rt::TrackField::Artist, .width = -1, .weight = 1.75}}},
      {
        ListId{20},
        {
          uimodel::TrackColumnState{
            .field = rt::TrackField::Duration,
            .width = 200,
            .visibility = uimodel::TrackColumnVisibility::Hide,
          },
        },
      },
    };
    auto const expectedPrefState = uimodel::ListPresentations::Snapshot{
      {ListId{10}, rt::BuiltinPreset::Albums},
      {ListId{20}, rt::CustomPresetId{0xcafe}},
    };

    {
      auto store = GtkLayoutStateStore{libraryPath, kLibraryId};
      store.save(expectedState, expectedPrefState);
    }

    auto const serialized = ao::test::readFile(libraryPath / "gtk_layout.yaml");
    CHECK(serialized == "trackView.columnLayouts:\n"
                        "  version: 1\n"
                        "  libraryId: \"123e4567-e89b-12d3-a456-426614174000\"\n"
                        "  layouts:\n"
                        "    - listId: 10\n"
                        "      columns:\n"
                        "        - field: \"artist\"\n"
                        "          width: -1\n"
                        "          weight: 1.75\n"
                        "          visibility: \"default\"\n"
                        "    - listId: 20\n"
                        "      columns:\n"
                        "        - field: \"duration\"\n"
                        "          width: 200\n"
                        "          weight: -1\n"
                        "          visibility: \"hide\"\n"
                        "trackView.presentations:\n"
                        "  version: 1\n"
                        "  libraryId: \"123e4567-e89b-12d3-a456-426614174000\"\n"
                        "  preferences:\n"
                        "    - listId: 10\n"
                        "      presentationId: \"albums\"\n"
                        "    - listId: 20\n"
                        "      presentationId: \"000000000000cafe\"\n");

    auto const freshStore = GtkLayoutStateStore{libraryPath, kLibraryId};
    auto state = uimodel::TrackColumnLayouts::Snapshot{
      {ListId{99}, {uimodel::TrackColumnState{.field = rt::TrackField::Title, .width = 999}}},
    };
    auto prefState = uimodel::ListPresentations::Snapshot{{ListId{99}, rt::BuiltinPreset::Songs}};
    freshStore.load(state, prefState);

    CHECK(state == expectedState);
    CHECK(prefState == expectedPrefState);
  }

  TEST_CASE("GtkLayoutStateStore - unsupported column group does not block a valid presentation group")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};
    std::filesystem::create_directories(libraryPath);
    auto const stored = std::string{"trackView.columnLayouts:\n"
                                    "  version: 99\n"
                                    "  layouts: []\n"
                                    "trackView.presentations:\n"
                                    "  version: 1\n"
                                    "  libraryId: 123e4567-e89b-12d3-a456-426614174000\n"
                                    "  preferences:\n"
                                    "    - listId: 42\n"
                                    "      presentationId: albums\n"};
    std::ofstream{libraryPath / "gtk_layout.yaml"} << stored;

    auto const expectedState = uimodel::TrackColumnLayouts::Snapshot{
      {ListId{7}, {uimodel::TrackColumnState{.field = rt::TrackField::Artist, .width = 123, .weight = -1.0}}},
    };
    auto const expectedPrefState = uimodel::ListPresentations::Snapshot{{ListId{42}, rt::BuiltinPreset::Albums}};
    auto const store = GtkLayoutStateStore{libraryPath, kLibraryId};
    auto state = expectedState;
    auto prefState = uimodel::ListPresentations::Snapshot{{ListId{7}, rt::BuiltinPreset::Artists}};
    store.load(state, prefState);

    CHECK(state == expectedState);
    CHECK(prefState == expectedPrefState);
    // Reading a group this build cannot understand must not cost the user the
    // document a later build can: loading never rewrites the file.
    CHECK(ao::test::readFile(libraryPath / "gtk_layout.yaml") == stored);
  }

  TEST_CASE("GtkLayoutStateStore - a file saved for another library restores only virtual-list entries")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};
    auto const allTracksColumns =
      std::vector{uimodel::TrackColumnState{.field = rt::TrackField::Duration, .width = 90, .weight = -1.0}};
    auto const otherLibraryId = utility::parseUuid("00000000-0000-4000-8000-000000000001").value();

    {
      auto store = GtkLayoutStateStore{libraryPath, otherLibraryId};
      store.save(
        uimodel::TrackColumnLayouts::Snapshot{
          {ListId{10}, {uimodel::TrackColumnState{.field = rt::TrackField::Duration, .width = 200, .weight = -1.0}}},
          {rt::kAllTracksListId, allTracksColumns},
        },
        uimodel::ListPresentations::Snapshot{
          {ListId{10}, rt::BuiltinPreset::Albums},
          {rt::kAllTracksListId, rt::BuiltinPreset::Songs},
        });
    }

    auto const store = GtkLayoutStateStore{libraryPath, kLibraryId};
    auto state = uimodel::TrackColumnLayouts::Snapshot{};
    auto prefState = uimodel::ListPresentations::Snapshot{};
    store.load(state, prefState);

    CHECK(state == uimodel::TrackColumnLayouts::Snapshot{{rt::kAllTracksListId, allTracksColumns}});
    CHECK(prefState == uimodel::ListPresentations::Snapshot{{rt::kAllTracksListId, rt::BuiltinPreset::Songs}});
  }

  TEST_CASE("GtkLayoutStateStore - failed serialization leaves both durable groups unchanged")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const libraryPath = std::filesystem::path{tempDir.path()};
    auto const expectedState = uimodel::TrackColumnLayouts::Snapshot{
      {ListId{10}, {uimodel::TrackColumnState{.field = rt::TrackField::Duration, .width = 123, .weight = -1.0}}},
    };
    auto const expectedPrefState = uimodel::ListPresentations::Snapshot{{ListId{10}, rt::BuiltinPreset::Albums}};
    auto store = GtkLayoutStateStore{libraryPath, kLibraryId};
    store.save(expectedState, expectedPrefState);
    auto const before = ao::test::readFile(libraryPath / "gtk_layout.yaml");
    REQUIRE_FALSE(before.empty());

    auto candidateState = expectedState;
    auto candidatePrefState = expectedPrefState;
    // Artist is a flexible field, so a fixed width violates its sizing policy
    // and rejects the column group; its valid sibling must not commit alone.
    candidateState.at(ListId{10}).at(0).field = rt::TrackField::Artist;
    candidateState.at(ListId{10}).at(0).width = 456;
    candidatePrefState.at(ListId{10}) = rt::BuiltinPreset::Artists;
    store.save(candidateState, candidatePrefState);

    CHECK(ao::test::readFile(libraryPath / "gtk_layout.yaml") == before);

    auto const freshStore = GtkLayoutStateStore{libraryPath, kLibraryId};
    auto loadedState = uimodel::TrackColumnLayouts::Snapshot{};
    auto loadedPrefState = uimodel::ListPresentations::Snapshot{};
    freshStore.load(loadedState, loadedPrefState);
    CHECK(loadedState == expectedState);
    CHECK(loadedPrefState == expectedPrefState);
  }
} // namespace ao::gtk::test
