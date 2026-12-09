// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/async/Task.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/ScanPlan.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace ao::rt
{
  class LibraryJobs;
}

namespace ao::uimodel
{
  enum class LibraryScanMode : std::uint8_t
  {
    Eager,
    FastBootstrap,
  };

  struct LibraryScanIssue final
  {
    std::string uri{};
    std::string message{};
    rt::ScanCueDiagnostic cueDiagnostic = rt::ScanCueDiagnostic::None;
    std::string detail{};
    /// A notice accompanies an item that kept its classification; it is not a failure.
    bool isNotice = false;

    friend bool operator==(LibraryScanIssue const&, LibraryScanIssue const&) = default;
  };

  struct LibraryScanPlanSummary final
  {
    std::size_t newCount = 0;
    std::size_t changedCount = 0;
    /// Files to relink, including filename spelling changes.
    std::size_t movedCount = 0;
    std::size_t missingCount = 0;
    std::size_t errorCount = 0;
    std::size_t noticeCount = 0;

    friend bool operator==(LibraryScanPlanSummary const&, LibraryScanPlanSummary const&) = default;
  };

  enum class LibraryScanVerdict : std::uint8_t
  {
    /// The library already matched what is on disk.
    UpToDate,
    /// The scan completed without item failures. Items whose evidence became
    /// stale may have been left for a later scan.
    Complete,
    /// Applied or already current, but files the library knows about are no
    /// longer where it left them, or notices report state that only a person
    /// can settle.
    NeedsReview,
    /// Applied, and files were lost along the way.
    CompletedWithErrors,
    /// Nothing readable was found to apply.
    Unreadable,
    Failed,
  };

  /**
   * A finished scan reduced to one judgement that decides severity, lifetime, and message text, so every shell
   * reports the same event the same way.
   */
  struct LibraryScanOutcome final
  {
    LibraryScanVerdict verdict = LibraryScanVerdict::UpToDate;
    LibraryScanPlanSummary summary{};
    std::size_t relinkedCount = 0;
    std::size_t missingCount = 0;
    std::size_t staleCount = 0;
    std::size_t failureCount = 0;
    /// Set only when @ref verdict is Failed.
    std::optional<Error> optError{};
    /// Whether the scan deferred audio identity work it expects to be finished.
    bool shouldBackfillAudioIdentity = false;
    std::vector<LibraryScanIssue> issues{};
  };

  rt::NotificationSeverity libraryScanSeverity(LibraryScanVerdict verdict) noexcept;

  /**
   * Anything a person may have to act on stays reachable; an outcome that only confirms the library is as they
   * left it passes.
   */
  rt::NotificationLifetime libraryScanLifetime(LibraryScanVerdict verdict) noexcept;

  /** Run a scan and reduce every internal planning/apply state to one shell-facing outcome. */
  async::Task<LibraryScanOutcome> runLibraryScanAsync(rt::LibraryJobs* jobs,
                                                      LibraryScanMode mode,
                                                      std::stop_token stopToken = {});
} // namespace ao::uimodel
