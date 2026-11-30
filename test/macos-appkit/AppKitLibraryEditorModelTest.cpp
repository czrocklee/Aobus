// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "app/macos-appkit/LibraryEditorModel.h"
#include "test/MessageCatalogTestSupport.h"
#include "test/TestFixtureSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/runtime/AppRuntimeTestSupport.h"
#include "test/runtime/ExecutorTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/LibraryEditing.h>

#include <catch2/catch_test_macros.hpp>
#include <gsl-lite/gsl-lite.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ao::appkit::test
{
  TEST_CASE("LibraryEditorModel - token edits preserve an empty tag until separately toggled")
  {
    auto tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<rt::test::ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = rt::test::makeRuntime(tempDir, std::move(executorPtr));
    auto& runtime = ownerPtr->runtime();
    auto const tagged = rt::test::addRuntimeTrack(*ownerPtr, library::test::TrackSpec{.tags = {"", "#\"\"", "Jazz"}});
    auto const untagged = rt::test::addRuntimeTrack(*ownerPtr, {});
    executor->runUntilIdle();
    auto model = LibraryEditorModel{uimodel::LibraryEditing{ownerPtr->libraryCommands()},
                                    runtime.async(),
                                    runtime.notifications(),
                                    ao::test::englishMessageCatalog(),
                                    [] {}};

    REQUIRE(model.beginProperties(std::array{tagged}));
    REQUIRE(model.tryEditTags({"#\"\"", "Jazz"}));
    CHECK_FALSE(model.state().dirty);
    CHECK(model.state().tags == std::vector<std::string>{"", "#\"\"", "Jazz"});

    model.toggleEmptyTag();
    REQUIRE(model.tryEditTags({"#\"\"", "Jazz", ""}));
    CHECK(model.state().dirty);
    CHECK(model.state().tags == std::vector<std::string>{"#\"\"", "Jazz"});

    model.toggleEmptyTag();
    CHECK_FALSE(model.state().dirty);
    CHECK(model.state().tags == std::vector<std::string>{"", "#\"\"", "Jazz"});
    model.cancel();

    REQUIRE(model.beginProperties(std::array{untagged}));
    REQUIRE(model.tryEditTags({""}));
    CHECK(model.state().tags.empty());
    model.toggleEmptyTag();
    CHECK_FALSE(model.state().dirty);
    CHECK(model.state().tags.empty());
  }

  TEST_CASE("LibraryEditorModel - saving removes the empty tag without removing the literal tag")
  {
    auto tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<rt::test::ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = rt::test::makeRuntime(tempDir, std::move(executorPtr));
    auto& runtime = ownerPtr->runtime();
    auto const& library = runtime.library();
    auto const originalTags = std::vector<std::string>{"", "#\"\"", "Jazz"};
    auto const track = rt::test::addRuntimeTrack(*ownerPtr, {.tags = originalTags});
    auto const targets = std::array{track};
    executor->runUntilIdle();
    auto const revision = library.snapshot().revision();
    auto model = LibraryEditorModel{uimodel::LibraryEditing{ownerPtr->libraryCommands()},
                                    runtime.async(),
                                    runtime.notifications(),
                                    ao::test::englishMessageCatalog(),
                                    [] {}};
    auto const closeOnExit = gsl_lite::finally(
      [&]
      {
        model.shutdown();
        ownerPtr->shutdown();
        executor->runUntilIdle();
      });

    REQUIRE(model.beginProperties(targets));
    model.toggleEmptyTag();
    REQUIRE(model.state().dirty);
    REQUIRE(std::ranges::is_permutation(library.snapshot().selectionTags(targets), originalTags));
    model.save();
    REQUIRE(executor->tryDrainUntil([&] { return !model.state().busy; }));
    REQUIRE(model.state().completed);

    auto const snapshot = library.snapshot();
    CHECK(snapshot.revision() == revision + 1);
    CHECK(std::ranges::is_permutation(snapshot.selectionTags(targets), std::vector<std::string>{"#\"\"", "Jazz"}));
  }

  TEST_CASE("LibraryEditorModel - an invalid year keeps its raw spelling until corrected to the baseline")
  {
    auto tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<rt::test::ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = rt::test::makeRuntime(tempDir, std::move(executorPtr));
    auto& runtime = ownerPtr->runtime();
    auto const track = rt::test::addRuntimeTrack(*ownerPtr, {.year = 2003});
    executor->runUntilIdle();
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = LibraryEditorModel{
      uimodel::LibraryEditing{ownerPtr->libraryCommands()}, runtime.async(), runtime.notifications(), catalog, [] {}};
    auto const closeOnExit = gsl_lite::finally(
      [&]
      {
        model.shutdown();
        ownerPtr->shutdown();
        executor->runUntilIdle();
      });
    REQUIRE(model.beginProperties(std::array{track}));
    auto const year = std::ranges::find(
      model.state().fields, rt::TrackField::Year, [](LibraryEditorField const& row) { return row.spec.field; });
    REQUIRE(year != model.state().fields.end());
    auto const index = static_cast<std::size_t>(year - model.state().fields.begin());
    model.editField(index, "065535");
    model.editField(index, "0655350");
    model.save();
    REQUIRE_FALSE(model.state().busy);
    CHECK(model.state().optInvalidField == rt::TrackField::Year);
    CHECK(model.state().error == i18n::requiredText(catalog, i18n::MessageId::TrackNumberInvalid));
    CHECK(year->text == "0655350");
    CHECK(model.state().dirty);

    model.editField(index, "02003");
    CHECK(year->text == "2003");
    CHECK_FALSE(model.state().dirty);
    CHECK_FALSE(model.state().optInvalidField);
    CHECK(model.state().error.empty());
  }

  TEST_CASE("LibraryEditorModel - shutdown preserves a committed Properties edit with publication pending",
            "[concurrency]")
  {
    auto tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<rt::test::ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = rt::test::makeRuntime(tempDir, std::move(executorPtr));
    auto& runtime = ownerPtr->runtime();
    auto const& library = runtime.library();
    auto const target = rt::test::addRuntimeTrack(*ownerPtr, {.title = "Target", .genre = "Before"});
    auto const control = rt::test::addRuntimeTrack(*ownerPtr, {.title = "Control", .genre = "Untouched"});
    executor->runUntilIdle();
    auto const revision = library.snapshot().revision();

    std::size_t publications = 0;
    auto const subscription = library.changes().onChanged([&](rt::LibraryChangeSet const&) { ++publications; });
    std::size_t editorChanges = 0;
    auto model = LibraryEditorModel{uimodel::LibraryEditing{ownerPtr->libraryCommands()},
                                    runtime.async(),
                                    runtime.notifications(),
                                    ao::test::englishMessageCatalog(),
                                    [&] { ++editorChanges; }};
    REQUIRE(model.beginProperties(std::array{target}));
    auto const field = std::ranges::find(
      model.state().fields, rt::TrackField::Genre, [](LibraryEditorField const& row) { return row.spec.field; });
    REQUIRE(field != model.state().fields.end());
    model.editField(static_cast<std::size_t>(std::distance(model.state().fields.begin(), field)), "Committed");
    std::size_t changesAtSave = 0;

    auto const checkCommittedRows = [&]
    {
      auto const snapshot = library.snapshot();
      auto const optTarget = snapshot.trackRow(target);
      auto const optControl = snapshot.trackRow(control);
      REQUIRE(optTarget);
      REQUIRE(optControl);
      CHECK(optTarget->genre == "Committed");
      CHECK(optControl->genre == "Untouched");
      CHECK(snapshot.revision() == revision + 1);
    };

    {
      auto const closeOnExit = gsl_lite::finally(
        [&]
        {
          model.shutdown();
          ownerPtr->shutdown();
          executor->runUntilIdle();
        });
      model.save();
      changesAtSave = editorChanges;
      REQUIRE(model.state().busy);

      // Run only the hop that admits the write. The next turn is publication,
      // queued by the write lane after the transaction becomes durable.
      REQUIRE(executor->tryWaitUntilQueued());
      REQUIRE(executor->tryRunOne());
      REQUIRE(executor->tryWaitUntilQueued());
      REQUIRE(executor->queuedCount() == 1);
      checkCommittedRows();
      REQUIRE(model.state().busy);
      CHECK_FALSE(model.state().completed);
      CHECK(publications == 0);
      CHECK(editorChanges == changesAtSave);
    }

    CHECK(executor->queuedCount() == 0);
    CHECK(publications == 0);
    CHECK(editorChanges == changesAtSave);
    CHECK_FALSE(model.state().completed);
    checkCommittedRows();
  }
} // namespace ao::appkit::test
