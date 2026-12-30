// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/list/ListAuthoringController.h"
#include <ao/CoreIds.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListNode.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ao::tui::test
{
  struct AuthoringFixture final
  {
    ao::test::TempDir tempDir{};
    std::unique_ptr<rt::test::ControlledSleeper> sleeperPtr;
    rt::test::QueuedExecutor* executor = nullptr;
    std::unique_ptr<rt::AppRuntimeOwner> runtimeOwnerPtr;
    rt::AppRuntime& runtime;
    uimodel::TrackPresentationCatalog presentationCatalog;
    uimodel::ListPresentations listPresentations;
    std::size_t refreshCount = 0;
    std::size_t settledCount = 0;
    std::vector<ListId> openedLists{};

    explicit AuthoringFixture(ao::test::TempDir directory = {});

    ListAuthoringController makeController(std::function<ListAuthoringController::TerminalSize()> terminalSize = {});
    TrackId addTrack(library::test::TrackSpec const& spec) const;
    ListId addList(std::string name, std::string expression = {}) const;
    std::optional<rt::ListNode> listNode(ListId listId) const;
    std::string lastMessage() const;
    bool hasNotifications() const;
  };
} // namespace ao::tui::test
