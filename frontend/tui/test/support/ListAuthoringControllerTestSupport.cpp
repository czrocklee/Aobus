// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/test/support/ListAuthoringControllerTestSupport.h"

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/list/ListAuthoringController.h"
#include <ao/CoreIds.h>
#include <ao/async/Executor.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace ao::tui::test
{
  namespace
  {
    std::unique_ptr<async::Executor> makeQueuedExecutor(rt::test::QueuedExecutor*& executor)
    {
      auto ownerPtr = std::make_unique<rt::test::QueuedExecutor>();
      executor = ownerPtr.get();
      return ownerPtr;
    }
  } // namespace

  AuthoringFixture::AuthoringFixture(ao::test::TempDir directory)
    : tempDir{std::move(directory)}
    , sleeperPtr{std::make_unique<rt::test::ControlledSleeper>()}
    , runtimeOwnerPtr{rt::test::makeRuntime(tempDir, makeQueuedExecutor(executor), nullptr, sleeperPtr.get())}
    , runtime{runtimeOwnerPtr->runtime()}
    , presentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()}
    , listPresentations{presentationCatalog, runtime.library().changes()}
  {
  }

  ListAuthoringController AuthoringFixture::makeController(
    std::function<ListAuthoringController::TerminalSize()> terminalSize)
  {
    return ListAuthoringController{
      runtime.async(),
      uimodel::LibraryEditing{runtimeOwnerPtr->libraryCommands()},
      runtime.sources(),
      runtime.completion(),
      runtime.notifications(),
      ao::test::englishMessageCatalog(),
      ListAuthoringController::Outputs{
        .requestRefresh = [this] { ++refreshCount; },
        .notifySubmittedWriteSettled = [this] { ++settledCount; },
        .pinPlaylistOrder = [this](ListId const listId)
        { listPresentations.setPresentationIdForList(listId, rt::BuiltinPreset::ListOrder); },
        .openCreatedList = [this](ListId const listId) { openedLists.push_back(listId); },
        .terminalSize = std::move(terminalSize),
      }};
  }

  TrackId AuthoringFixture::addTrack(library::test::TrackSpec const& spec) const
  {
    return rt::test::addRuntimeTrack(*runtimeOwnerPtr, spec);
  }

  ListId AuthoringFixture::addList(std::string name, std::string expression) const
  {
    return ao::test::requireValue(
      rt::test::runRuntimeTask(runtime,
                               runtimeOwnerPtr->libraryCommands().createListAsync(
                                 rt::ListDraft{.name = std::move(name), .expression = std::move(expression)})));
  }

  std::optional<rt::ListNode> AuthoringFixture::listNode(ListId const listId) const
  {
    return runtime.library().snapshot().listNode(listId);
  }

  std::string AuthoringFixture::lastMessage() const
  {
    auto const feed = runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    return std::get<std::string>(feed.entries.back().message);
  }

  bool AuthoringFixture::hasNotifications() const
  {
    return !runtime.notifications().feed().entries.empty();
  }
} // namespace ao::tui::test
