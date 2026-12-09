// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "test/MessageCatalogTestSupport.h"
#include "test/TestFixtureSupport.h"
#include "test/runtime/AppRuntimeTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "tui/LibraryController.h"
#include <ao/async/LoopExecutor.h>
#include <ao/library/Credits.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibraryJobs.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("LibraryController credits - redraw borrows the same owning ordered list until focus changes")
  {
    auto const tempDir = ao::test::TempDir{};
    auto runtimeOwnerPtr = rt::test::makeRuntime(tempDir, std::make_unique<async::LoopExecutor>());
    auto& runtime = runtimeOwnerPtr->runtime();
    auto const expected = std::vector<library::Credit>{{"A", library::CreditKind::Performer, "Piano"},
                                                       {"A", library::CreditKind::Performer, "Voice"},
                                                       {"A", library::CreditKind::Performer, "Piano"}};
    auto const credited = rt::test::addRuntimeTrack(*runtimeOwnerPtr, {.title = "A", .credits = expected});
    auto const empty = rt::test::addRuntimeTrack(*runtimeOwnerPtr, {.title = "B"});
    auto catalog = uimodel::TrackPresentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()};
    auto presentations = uimodel::ListPresentations{catalog, runtime.library().changes()};
    auto const columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    auto controller = LibraryController{runtime.library(),
                                        runtime.views(),
                                        runtime.workspace(),
                                        ao::test::englishMessageCatalog(),
                                        presentations,
                                        columnLayouts};
    std::ignore = controller.setPresentation(rt::BuiltinPreset::Songs);
    controller.setSelectedTrackIndex(0);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    REQUIRE(controller.selectedTrackRow()->id == credited);
    auto const& first = controller.focusedCredits()[3];
    REQUIRE(first.optValue);
    CHECK(*first.optValue == expected);
    auto const* storage = first.optValue->data();
    // Equal entry storage proves that redraw did not replace the owned list;
    // snapshot-open counts are not exposed by the production contract.
    controller.toggleFocusedMark();
    controller.setSelectedTrackIndex(0);
    auto const& redrawn = controller.focusedCredits()[3];
    CHECK(&redrawn == &first);
    REQUIRE(redrawn.optValue);
    CHECK(redrawn.optValue->data() == storage);
    CHECK(*redrawn.optValue == expected);
    controller.setSelectedTrackIndex(1);
    REQUIRE(controller.selectedTrackRow() != nullptr);
    REQUIRE(controller.selectedTrackRow()->id == empty);

    for (auto const& section : controller.focusedCredits())
    {
      REQUIRE(section.optValue);
      CHECK(section.optValue->empty());
      CHECK_FALSE(section.mixed);
    }

    controller.setSelectedTrackIndex(0);
    CHECK(controller.focusedCredits()[3].optValue == expected);
    controller.reloadActiveList();
    CHECK(controller.focusedCredits()[3].optValue == expected);
  }

  TEST_CASE("LibraryController credits - publication replaces clears and deletes the cached focused facts")
  {
    using library::CreditKind;
    auto const tempDir = ao::test::TempDir{};
    auto runtimeOwnerPtr = rt::test::makeRuntime(tempDir, std::make_unique<async::LoopExecutor>());
    auto& runtime = runtimeOwnerPtr->runtime();
    auto const id = rt::test::addRuntimeTrack(
      *runtimeOwnerPtr, {.title = "A", .credits = {{"Before", CreditKind::Conductor, "Piano"}}});
    auto catalog = uimodel::TrackPresentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()};
    auto presentations = uimodel::ListPresentations{catalog, runtime.library().changes()};
    auto const columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    auto const controller = LibraryController{runtime.library(),
                                              runtime.views(),
                                              runtime.workspace(),
                                              ao::test::englishMessageCatalog(),
                                              presentations,
                                              columnLayouts};
    CHECK(controller.focusedCredits()[0].optValue ==
          std::vector<library::Credit>{{"Before", CreditKind::Conductor, "Piano"}});
    rt::test::updateRuntimeTrack(
      *runtimeOwnerPtr, id, [](auto& spec) { spec.credits = {{"After", CreditKind::Soloist, "Voice"}}; });
    CHECK(controller.focusedCredits()[0].optValue->empty());
    CHECK(controller.focusedCredits()[2].optValue ==
          std::vector<library::Credit>{{"After", CreditKind::Soloist, "Voice"}});
    rt::test::updateRuntimeTrack(*runtimeOwnerPtr, id, [](auto& spec) { spec.credits.clear(); });
    auto const& cleared = controller.focusedCredits()[2];
    REQUIRE(cleared.optValue);
    CHECK(cleared.optValue->empty());
    auto const deletedRes = rt::test::runRuntimeTask(runtime, runtimeOwnerPtr->libraryCommands().deleteTrackAsync(id));
    REQUIRE(deletedRes);
    CHECK(controller.tracks().empty());

    for (auto const& section : controller.focusedCredits())
    {
      CHECK_FALSE(section.optValue);
      CHECK_FALSE(section.mixed);
    }

    auto const newId = rt::test::addRuntimeTrack(
      *runtimeOwnerPtr, {.title = "New", .credits = {{"New", CreditKind::Performer, "Violin"}}});
    REQUIRE(controller.selectedTrackRow() != nullptr);
    CHECK(controller.selectedTrackRow()->id == newId);
    CHECK(controller.focusedCredits()[3].optValue ==
          std::vector<library::Credit>{{"New", CreditKind::Performer, "Violin"}});
  }

  TEST_CASE("LibraryController credits - library reset replaces cached credits from a disposable restore")
  {
    using library::CreditKind;
    auto const tempDir = ao::test::TempDir{};
    auto runtimeOwnerPtr = rt::test::makeRuntime(tempDir, std::make_unique<async::LoopExecutor>());
    auto& runtime = runtimeOwnerPtr->runtime();
    std::ignore = rt::test::addRuntimeTrack(
      *runtimeOwnerPtr, {.title = "Before", .credits = {{"Before", CreditKind::Performer, "Piano"}}});
    auto catalog = uimodel::TrackPresentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()};
    auto presentations = uimodel::ListPresentations{catalog, runtime.library().changes()};
    auto const columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    auto const controller = LibraryController{runtime.library(),
                                              runtime.views(),
                                              runtime.workspace(),
                                              ao::test::englishMessageCatalog(),
                                              presentations,
                                              columnLayouts};
    CHECK(controller.focusedCredits()[3].optValue ==
          std::vector<library::Credit>{{"Before", CreditKind::Performer, "Piano"}});
    auto const path = tempDir.path() / "restore.yaml";
    {
      auto yaml = std::ofstream{path};
      yaml << "version: 1\nexport-mode: full\nlibrary:\n  resources: []\n  tracks:\n"
              "    - uri: restored.flac\n      title: After\n      credits:\n"
              "        - name: After\n          kind: performer\n          role: Voice\n  lists: []\n";
      REQUIRE(yaml.good());
    }
    auto& jobs = runtimeOwnerPtr->libraryJobs();
    auto planRes = rt::test::runRuntimeTask(runtime, jobs.prepareLibraryImportAsync(path, rt::ImportMode::Restore));
    REQUIRE(planRes);
    auto appliedRes = rt::test::runRuntimeTask(runtime, jobs.applyLibraryImportPlanAsync(std::move(*planRes)));
    REQUIRE(appliedRes);
    REQUIRE(controller.tracks().size() == 1);
    CHECK(controller.focusedCredits()[3].optValue ==
          std::vector<library::Credit>{{"After", CreditKind::Performer, "Voice"}});
  }
} // namespace ao::tui::test
