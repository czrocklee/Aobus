// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "macos-appkit/LibraryEditorModel.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/async/Runtime.h>
#include <ao/i18n/AppKitMessageId.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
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
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ao::appkit::test
{
  TEST_CASE("LibraryEditorModel - token edits preserve an empty tag until separately toggled")
  {
    auto const tempDir = ao::test::TempDir{};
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
    auto const tempDir = ao::test::TempDir{};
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
    auto const tempDir = ao::test::TempDir{};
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
    CHECK(model.state().error == i18n::requiredText(catalog, i18n::SharedMessageId::TrackNumberInvalid));
    CHECK(year->text == "0655350");
    CHECK(model.state().dirty);

    model.editField(index, "02003");
    CHECK(year->text == "2003");
    CHECK_FALSE(model.state().dirty);
    CHECK_FALSE(model.state().optInvalidField);
    CHECK(model.state().error.empty());
  }

  TEST_CASE("LibraryEditorModel - a Properties save settles after a competing publication", "[concurrency]")
  {
    auto storage = rt::test::MusicLibraryFixture{};
    auto const originalTitle = std::string{"Caf\u00e9"};
    auto const target = storage.addTrack(originalTitle);
    auto executor = rt::test::ManualExecutor{};
    auto changes = rt::test::makeLibraryChanges(executor, storage.library());
    auto fixture = rt::test::LibraryCommandsFixture{storage.library(), changes, executor};
    auto const editing = uimodel::LibraryEditing{fixture.commands()};
    auto& runtime = fixture.runtime();
    auto notifications = rt::NotificationService{runtime};
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = LibraryEditorModel{editing, runtime, notifications, catalog, [] {}};
    auto list = LibraryEditorModel{editing, runtime, notifications, catalog, [] {}};
    auto const closeOnExit = gsl_lite::finally(
      [&]
      {
        model.shutdown();
        list.shutdown();
        fixture.beginClosing();
        runtime.requestStop();
        runtime.join();
        executor.runUntilIdle();
      });

    REQUIRE(model.beginProperties(std::array{target}));
    auto const title = std::ranges::find(
      model.state().fields, rt::TrackField::Title, [](LibraryEditorField const& row) { return row.spec.field; });
    REQUIRE(title != model.state().fields.end());
    auto const index = static_cast<std::size_t>(title - model.state().fields.begin());
    REQUIRE_FALSE(model.state().dirty);
    auto draft = std::string{"Draft"};
    auto const saveTitle = [&]
    {
      model.editField(index, draft);
      REQUIRE(title->text == draft);
      REQUIRE(model.state().dirty);
      model.save();
    };
    REQUIRE(list.beginList());
    list.editList("Unrelated", "", "");

    auto const revision = fixture.library().authoringAvailability().libraryRevision;
    auto const reopen = i18n::requiredText(catalog, i18n::AppKitMessageId::PropertiesStale);
    auto expectedError = std::string{reopen};
    bool titleChanged = false;

    SECTION("Busy keeps the Properties reopen instruction from invalidation")
    {
      saveTitle();
      REQUIRE(executor.tryWaitUntilQueued());
      list.save();
      REQUIRE(executor.tryWaitUntilQueuedCount(2));
      // Enter Properties with the list write still holding the lane; park the Busy reply behind publication.
      REQUIRE(executor.tryRunOne());
      REQUIRE(executor.tryWaitUntilQueuedCount(2));
    }

    SECTION("an explicit Stale reply replaces the Properties instruction with the generic one")
    {
      list.save();
      REQUIRE(executor.tryWaitUntilQueued());
      saveTitle();
      REQUIRE(executor.tryWaitUntilQueuedCount(2));
      expectedError = i18n::requiredText(catalog, i18n::AppKitMessageId::EditorStale);
    }

    SECTION("a later revision cannot turn an accepted write into a refusal")
    {
      SECTION("Applied publishes the title change")
      {
        saveTitle();
        REQUIRE(executor.tryDrainUntil(
          [&] { return fixture.library().authoringAvailability().libraryRevision == revision + 1; }));
        titleChanged = true;
      }

      SECTION("NoOp accepts a different spelling without publishing a title change")
      {
        draft = "Cafe\u0301";
        saveTitle();
        executor.checkQueued();
        REQUIRE(executor.tryRunOne());
      }

      // Queue the list publication behind the track command reply, ahead of the model's final executor hop.
      executor.checkQueued();
      REQUIRE(model.state().busy);
      list.save();
      REQUIRE(executor.tryWaitUntilQueuedCount(2));
      expectedError.clear();
    }

    REQUIRE(executor.tryDrainUntil([&] { return model.state().stale; }));
    REQUIRE(model.state().busy);
    CHECK(model.state().error == reopen);
    REQUIRE(executor.tryDrainUntil([&] { return !model.state().busy && !list.state().busy; }));
    REQUIRE(list.state().completed);
    auto const accepted = expectedError.empty();
    CHECK(model.state().error == expectedError);
    CHECK(model.state().completed == accepted);
    CHECK(model.state().dirty == !accepted);

    if (!accepted)
    {
      CHECK(model.state().stale);
    }

    CHECK(title->text == draft);
    auto const snapshot = fixture.library().snapshot();
    auto const optRow = snapshot.trackRow(target);
    REQUIRE(optRow);
    CHECK(optRow->title == (titleChanged ? draft : originalTitle));
    CHECK(snapshot.revision() == revision + (titleChanged ? 2U : 1U));
  }

  TEST_CASE("LibraryEditorModel - a Properties save commits after shutdown in its busy callback", "[concurrency]")
  {
    auto storage = rt::test::MusicLibraryFixture{};
    auto const target = storage.addTrack("Before");
    auto executor = rt::test::ManualExecutor{};
    auto changes = rt::test::makeLibraryChanges(executor, storage.library());
    auto fixture = rt::test::LibraryCommandsFixture{storage.library(), changes, executor};
    auto& runtime = fixture.runtime();
    auto notifications = rt::NotificationService{runtime};
    bool retired = false;
    std::size_t lateChanges = 0;
    auto optModel = std::optional<LibraryEditorModel>{};
    optModel.emplace(uimodel::LibraryEditing{fixture.commands()},
                     runtime,
                     notifications,
                     ao::test::englishMessageCatalog(),
                     [&]
                     {
                       if (retired)
                       {
                         ++lateChanges;
                       }
                       else if (optModel->state().busy)
                       {
                         retired = true;
                         optModel->shutdown();
                       }
                     });
    auto& model = *optModel;
    auto const closeOnExit = gsl_lite::finally(
      [&]
      {
        model.shutdown();
        fixture.beginClosing();
        runtime.requestStop();
        runtime.join();
        executor.runUntilIdle();
      });
    auto const& library = fixture.library();
    auto const revision = library.snapshot().revision();
    REQUIRE(model.beginProperties(std::array{target}));
    auto const title = std::ranges::find(
      model.state().fields, rt::TrackField::Title, [](LibraryEditorField const& row) { return row.spec.field; });
    REQUIRE(title != model.state().fields.end());
    model.editField(static_cast<std::size_t>(title - model.state().fields.begin()), "Saved");
    model.save();
    REQUIRE(retired);
    REQUIRE(library.snapshot().revision() == revision);

    REQUIRE(executor.tryDrainUntil([&] { return library.authoringAvailability().libraryRevision == revision + 1; }));
    // Deliver the command reply and the final editor hop while the runtime is still open.
    executor.checkQueued();
    REQUIRE(executor.tryRunOne());
    executor.checkQueued();
    REQUIRE(executor.tryRunOne());

    auto const snapshot = library.snapshot();
    auto const optRow = snapshot.trackRow(target);
    REQUIRE(optRow);
    CHECK(optRow->title == "Saved");
    CHECK(snapshot.revision() == revision + 1);
    CHECK(lateChanges == 0);
    CHECK_FALSE(model.state().completed);
  }

  TEST_CASE("LibraryEditorModel - shutdown preserves a committed Properties edit with publication pending",
            "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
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
