// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/track/edit/TrackEditController.h"
#include <ao/CoreIds.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/uimodel/library/LibraryEditing.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace ao::tui::test::track_edit
{
  template<typename Executor = rt::test::QueuedExecutor>
  struct EditFixture final
  {
    ao::test::TempDir tempDir{};
    Executor* executor = nullptr;
    std::unique_ptr<rt::AppRuntimeOwner> runtimeOwnerPtr{rt::test::makeRuntime(tempDir, makeExecutor())};
    rt::AppRuntime& runtime = runtimeOwnerPtr->runtime();
    std::size_t refreshCount = 0;
    std::size_t settledCount = 0;

    TrackId addTrack(library::test::TrackSpec const& spec) const
    {
      return rt::test::addRuntimeTrack(*runtimeOwnerPtr, spec);
    }

    TrackEditController makeController()
    {
      return TrackEditController{runtime.async(),
                                 uimodel::LibraryEditing{runtimeOwnerPtr->libraryCommands()},
                                 runtime.notifications(),
                                 ao::test::englishMessageCatalog(),
                                 TrackEditController::Outputs{
                                   .requestRefresh = [this] { ++refreshCount; },
                                   .notifySubmittedWriteSettled = [this] { ++settledCount; },
                                 },
                                 runtime.completion(),
                                 runtime.textOrderingPolicy()};
    }

    /// Commits an unrelated change, which invalidates every open binding.
    void commitUnrelatedChange() const
    {
      REQUIRE(rt::test::runRuntimeTask(
        runtime, runtimeOwnerPtr->libraryCommands().createListAsync(rt::ListDraft{.name = "Other"})));
    }

    std::string lastMessage() const
    {
      auto const feed = runtime.notifications().feed();
      REQUIRE_FALSE(feed.entries.empty());
      return std::get<std::string>(feed.entries.back().message);
    }

    bool hasNotifications() const { return !runtime.notifications().feed().entries.empty(); }

    library::test::TrackSpec trackSpec(TrackId const trackId) const
    {
      return rt::test::runtimeTrackSpec(runtime, trackId);
    }

  private:
    std::unique_ptr<Executor> makeExecutor()
    {
      auto ownerPtr = std::make_unique<Executor>();
      executor = ownerPtr.get();
      return ownerPtr;
    }
  };

  ftxui::Event applyEvent();
  void focusRowInput(TrackEditController& controller, std::string_view label);
  void typeText(TrackEditController& controller, std::string_view text);

  /// Types @p value over @p label, which is what grants the row its Apply intent.
  void replaceField(TrackEditController& controller, std::string_view label, std::string_view value);
  void clearField(TrackEditController& controller, std::string_view label);
} // namespace ao::tui::test::track_edit
