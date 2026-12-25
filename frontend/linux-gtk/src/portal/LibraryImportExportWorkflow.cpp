// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/portal/LibraryImportExportWorkflow.h"

#include "linux-gtk/common/UiWorkflow.h"
#include "linux-gtk/i18n/GtkText.h"
#include "linux-gtk/portal/ImportExportCallbacks.h"
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/LibraryImportPlan.h>
#include <ao/rt/library/LibraryJobs.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/uimodel/library/task/LibraryScanOutcome.h>
#include <ao/uimodel/status/activity/ActivityPresentationText.h>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

namespace ao::gtk::portal
{
  namespace
  {
    constexpr auto kScanExceptionContext = std::string_view{"library scan workflow"};
    constexpr auto kImportExceptionContext = std::string_view{"library import workflow"};
    constexpr auto kExportExceptionContext = std::string_view{"library export workflow"};
    constexpr auto kAudioIdentityExceptionContext = std::string_view{"audio identity workflow"};

    void logStructuredError(std::string_view action, Error const& error)
    {
      APP_LOG_ERROR("{}: code={}, message={}, location={}:{}",
                    action,
                    static_cast<int>(error.code),
                    error.message,
                    error.location.file_name(),
                    error.location.line());
    }
  } // namespace

  LibraryImportExportWorkflow::LibraryImportExportWorkflow(async::Runtime& asyncRuntime,
                                                           rt::LibraryJobs& libraryJobs,
                                                           rt::NotificationService& notifications,
                                                           ImportExportCallbacks const& callbacks,
                                                           i18n::MessageCatalog textCatalog)
    : _asyncRuntime{asyncRuntime}
    , _libraryJobs{libraryJobs}
    , _notifications{notifications}
    , _callbacks{callbacks}
    , _textCatalog{std::move(textCatalog)}
  {
  }

  LibraryImportExportWorkflow::~LibraryImportExportWorkflow()
  {
    _presentationCallbacks.close();
    _tasks.cancelAll();
  }

  void LibraryImportExportWorkflow::scan(ScanRequestMode mode)
  {
    if (_scanActive)
    {
      _notifications.post(rt::NotificationSeverity::Info,
                          gtkText(_textCatalog, i18n::SharedMessageId::LibraryScanAlreadyRunning),
                          rt::NotificationLifetime::transient());
      return;
    }

    setScanActive(true);
    APP_LOG_INFO("Starting library scan...");

    spawnUiWorkflow(_asyncRuntime,
                    _tasks,
                    *this,
                    kScanExceptionContext,
                    [mode](LibraryImportExportWorkflow* self, std::stop_token const stopToken)
                    { return self->scanWorkflowAsync(mode, stopToken); });
  }

  void LibraryImportExportWorkflow::importFrom(std::filesystem::path path)
  {
    spawnUiWorkflow(
      _asyncRuntime,
      _tasks,
      *this,
      kImportExceptionContext,
      [requestConfirmation = _callbacks.requestLibraryRestoreConfirmation, importPath = std::move(path)](
        LibraryImportExportWorkflow* self, std::stop_token const stopToken) mutable
      { return self->prepareImportWorkflowAsync(std::move(requestConfirmation), std::move(importPath), stopToken); });
  }

  void LibraryImportExportWorkflow::exportTo(std::filesystem::path path, rt::ExportMode mode)
  {
    spawnUiWorkflow(
      _asyncRuntime,
      _tasks,
      *this,
      kExportExceptionContext,
      [exportPath = std::move(path), mode](LibraryImportExportWorkflow* self, std::stop_token const stopToken) mutable
      { return self->exportWorkflowAsync(std::move(exportPath), mode, stopToken); });
  }

  async::Task<void> LibraryImportExportWorkflow::scanWorkflowAsync(ScanRequestMode mode,
                                                                   std::stop_token const stopToken)
  {
    auto presentResult = _presentationCallbacks.guard([this](uimodel::LibraryScanOutcome outcome) mutable
                                                      { presentScanOutcome(outcome); });
    auto* const jobs = &_libraryJobs;
    auto outcome = co_await uimodel::runLibraryScanAsync(jobs, mode, stopToken);
    presentResult(std::move(outcome));
  }

  async::Task<void> LibraryImportExportWorkflow::backfillAudioIdentityWorkflowAsync(std::stop_token const stopToken)
  {
    auto presentResult = _presentationCallbacks.guard(
      [this](std::optional<Error> optError, std::int32_t completedCount, std::int32_t failureCount)
      {
        if (optError)
        {
          logStructuredError("Audio identity indexing failed", *optError);
          _notifications.post(rt::NotificationSeverity::Warning,
                              gtkText(_textCatalog, i18n::SharedMessageId::LibraryAudioIdentityIndexingFailed),
                              rt::NotificationLifetime::history());
        }
        else if (failureCount > 0)
        {
          _notifications.post(
            rt::NotificationSeverity::Warning,
            gtkText(_textCatalog, i18n::SharedMessageId::LibraryAudioIdentityIndexingCompletedWithErrors),
            rt::NotificationLifetime::history());
        }
        else if (completedCount > 0)
        {
          _notifications.post(rt::NotificationSeverity::Info,
                              gtkText(_textCatalog, i18n::SharedMessageId::LibraryAudioIdentityIndexingComplete),
                              rt::NotificationLifetime::transient());
        }

        setScanActive(false);
      });
    auto* const jobs = &_libraryJobs;
    auto res = co_await jobs->backfillAudioIdentityAsync(stopToken);

    if (!res)
    {
      presentResult(std::optional{res.error()}, 0, 0);
      co_return;
    }

    presentResult(std::nullopt, res->completedCount, res->failureCount);
  }

  async::Task<void> LibraryImportExportWorkflow::exportWorkflowAsync(std::filesystem::path exportPath,
                                                                     rt::ExportMode mode,
                                                                     std::stop_token const stopToken)
  {
    auto presentResult = _presentationCallbacks.guard(
      [this](Result<> res)
      {
        if (!res)
        {
          presentFailure("Export failed",
                         i18n::requiredFormat(
                           _textCatalog, i18n::SharedMessageId::LibraryExportFailed, {{"error", res.error().message}}),
                         res.error());
          return;
        }

        _notifications.post(rt::NotificationSeverity::Info,
                            gtkText(_textCatalog, i18n::SharedMessageId::LibraryExported),
                            rt::NotificationLifetime::transient());
      });
    auto* const jobs = &_libraryJobs;
    auto res = co_await jobs->exportLibraryAsync(std::move(exportPath), mode, stopToken);
    presentResult(std::move(res));
  }

  async::Task<void> LibraryImportExportWorkflow::prepareImportWorkflowAsync(
    ImportExportCallbacks::RequestRestoreConfirmation requestConfirmation,
    std::filesystem::path importPath,
    std::stop_token const stopToken)
  {
    auto presentResult = _presentationCallbacks.guard(
      [this, requestConfirmation = std::move(requestConfirmation)](Result<rt::LibraryImportPlan> res) mutable
      {
        if (!res)
        {
          presentFailure("Import failed",
                         i18n::requiredFormat(
                           _textCatalog, i18n::SharedMessageId::LibraryImportFailed, {{"error", res.error().message}}),
                         res.error());
          return;
        }

        if (!requestConfirmation)
        {
          auto const error =
            Error{.code = Error::Code::InvalidState, .message = "Library restore confirmation is unavailable"};
          presentFailure(
            "Import failed", gtkText(_textCatalog, i18n::SharedMessageId::LibraryImportConfirmationUnavailable), error);
          return;
        }

        auto const report = res->report();
        auto const pendingPlanPtr = std::make_shared<std::optional<rt::LibraryImportPlan>>(std::move(*res));
        requestConfirmation(report,
                            _presentationCallbacks.guard(
                              [this, pendingPlanPtr](bool const confirmed) mutable
                              {
                                if (!pendingPlanPtr->has_value())
                                {
                                  return;
                                }

                                if (!confirmed)
                                {
                                  *pendingPlanPtr = std::nullopt;
                                  return;
                                }

                                auto plan = std::move(**pendingPlanPtr);
                                *pendingPlanPtr = std::nullopt;
                                applyPreparedImport(std::move(plan));
                              }));
      });
    auto* const jobs = &_libraryJobs;
    auto res = co_await jobs->prepareLibraryImportAsync(std::move(importPath), rt::ImportMode::Restore, stopToken);
    presentResult(std::move(res));
  }

  void LibraryImportExportWorkflow::applyPreparedImport(rt::LibraryImportPlan plan)
  {
    spawnUiWorkflow(_asyncRuntime,
                    _tasks,
                    *this,
                    kImportExceptionContext,
                    [plan = std::move(plan)](LibraryImportExportWorkflow* self, std::stop_token const stopToken) mutable
                    { return self->applyImportWorkflowAsync(std::move(plan), stopToken); });
  }

  async::Task<void> LibraryImportExportWorkflow::applyImportWorkflowAsync(rt::LibraryImportPlan plan,
                                                                          std::stop_token const stopToken)
  {
    auto presentResult = _presentationCallbacks.guard(
      [this](Result<rt::ImportReport> res)
      {
        if (!res)
        {
          presentFailure("Import failed",
                         i18n::requiredFormat(
                           _textCatalog, i18n::SharedMessageId::LibraryImportFailed, {{"error", res.error().message}}),
                         res.error());
          return;
        }

        _notifications.post(rt::NotificationSeverity::Info,
                            gtkText(_textCatalog, i18n::SharedMessageId::LibraryImported),
                            rt::NotificationLifetime::transient());
      });
    auto* const jobs = &_libraryJobs;
    auto res = co_await jobs->applyLibraryImportPlanAsync(std::move(plan), stopToken);
    presentResult(std::move(res));
  }

  void LibraryImportExportWorkflow::presentScanOutcome(uimodel::LibraryScanOutcome const& outcome)
  {
    // Verdict, message and lifetime come from uimodel so this window and the Windows one report scans identically.
    _notifications.post(uimodel::libraryScanSeverity(outcome.verdict),
                        uimodel::formatLibraryScanMessage(_textCatalog, outcome),
                        uimodel::libraryScanLifetime(outcome.verdict));

    if (outcome.shouldBackfillAudioIdentity)
    {
      // The bootstrap and its indexer share one admission interval, including the handoff.
      startAudioIdentityIndexing();
      return;
    }

    setScanActive(false);
  }

  void LibraryImportExportWorkflow::setScanActive(bool const active)
  {
    _scanActive = active;

    if (_callbacks.onScanActiveChanged)
    {
      _callbacks.onScanActiveChanged(active);
    }
  }

  void LibraryImportExportWorkflow::startAudioIdentityIndexing()
  {
    _notifications.post(rt::NotificationSeverity::Info,
                        gtkText(_textCatalog, i18n::SharedMessageId::LibraryReadyIndexingAudioIdentity),
                        rt::NotificationLifetime::transient());

    spawnUiWorkflow(_asyncRuntime,
                    _tasks,
                    *this,
                    kAudioIdentityExceptionContext,
                    [](LibraryImportExportWorkflow* self, std::stop_token const stopToken)
                    { return self->backfillAudioIdentityWorkflowAsync(stopToken); });
  }

  void LibraryImportExportWorkflow::presentFailure(std::string_view action,
                                                   std::string const& notificationMessage,
                                                   Error const& error)
  {
    logStructuredError(action, error);
    _notifications.post(rt::NotificationSeverity::Error, notificationMessage, rt::NotificationLifetime::history());
  }
} // namespace ao::gtk::portal
