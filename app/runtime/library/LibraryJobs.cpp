// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/library/LibraryJobs.h>

#include "runtime/library/AudioFingerprintVerification.h"
#include "runtime/library/AudioIdentityBatchWriter.h"
#include "runtime/library/AudioIdentityIndexer.h"
#include "runtime/library/LibraryWriteLane.h"
#include "runtime/library/LibraryYamlExporter.h"
#include "runtime/library/LibraryYamlImporter.h"
#include "runtime/library/ScanApplyOperation.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/async/Task.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/Log.h>
#include <ao/rt/library/AudioFingerprintReport.h>
#include <ao/rt/library/AudioIdentityIndex.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryImportPlan.h>
#include <ao/rt/library/LibraryScan.h>
#include <ao/rt/library/LibraryTaskEvents.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/rt/library/ScanPlan.h>
#include <ao/utility/Path.h>
#include <ao/utility/ThreadName.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::rt
{
  struct LibraryImportPlan::Impl final
  {
    Impl(LibraryYamlImporter::PreparedImport preparedValue,
         ImportReport reportValue,
         std::filesystem::path sourcePathValue,
         std::uint64_t runtimeInstanceIdValue)
      : prepared{std::move(preparedValue)}
      , report{reportValue}
      , sourcePath{std::move(sourcePathValue)}
      , runtimeInstanceId{runtimeInstanceIdValue}
    {
    }

    LibraryYamlImporter::PreparedImport prepared;
    ImportReport report;
    std::filesystem::path sourcePath{};
    std::uint64_t runtimeInstanceId = 0;
  };

  LibraryImportPlan::LibraryImportPlan(std::unique_ptr<Impl> implPtr)
    : _implPtr{std::move(implPtr)}
  {
  }

  LibraryImportPlan::~LibraryImportPlan() = default;
  LibraryImportPlan::LibraryImportPlan(LibraryImportPlan&&) noexcept = default;
  LibraryImportPlan& LibraryImportPlan::operator=(LibraryImportPlan&&) noexcept = default;

  ImportReport const& LibraryImportPlan::report() const noexcept
  {
    AO_EXPECTS(_implPtr != nullptr);
    return _implPtr->report;
  }

  namespace
  {
    using LibraryTaskProgressPublisher =
      compat::MoveOnlyFunction<void(LibraryTaskProgressKind kind, double fraction, std::string subject)>;

    struct LibraryTaskProgressConversation final
    {
      LibraryTaskProgressId id = kInvalidLibraryTaskProgressId;
      LibraryTaskProgressPublisher publish{};
    };

    LibraryTaskProgressKind scanApplyProgressKind(ScanApplyProgress const& progress)
    {
      if (progress.stage == ScanApplyProgressStage::Fingerprinting)
      {
        return LibraryTaskProgressKind::Fingerprinting;
      }

      return LibraryTaskProgressKind::Updating;
    }

    bool shouldPublishBackfillProgress(AudioIdentityIndexProgress const& progress)
    {
      constexpr std::int32_t kBackfillProgressItemInterval = 25;
      return progress.itemFraction == 0.0 && progress.processedCount % kBackfillProgressItemInterval == 0;
    }

    double backfillProgressFraction(AudioIdentityIndexProgress const& progress)
    {
      if (progress.totalCount <= 0)
      {
        return 0.0;
      }

      return std::min(1.0, static_cast<double>(progress.processedCount) / static_cast<double>(progress.totalCount));
    }

    struct CoordinatedScanResult final
    {
      ScanApplyResult result;
      bool cancelled = false;
    };

    async::Task<Result<CoordinatedScanResult>> applyCoordinatedScanAsync(
      LibraryWriteLane::Submission submission,
      LibraryWriteLane::BackgroundTaskLease const* backgroundTask,
      library::MusicLibrary* library,
      ScanPlan plan,
      ScanApplyOptions options,
      compat::MoveOnlyFunction<void(ScanApplyProgress const&)> progress,
      compat::MoveOnlyFunction<void(ScanFailure const&)> failure,
      std::stop_token stopToken)
    {
      AO_EXPECTS(backgroundTask != nullptr);
      AO_EXPECTS(library != nullptr);
      auto operation = ScanApplyOperation{*library, std::move(plan), std::move(progress), std::move(failure), options};
      auto prepareRes = operation.prepare(stopToken);

      if (!prepareRes)
      {
        co_return std::unexpected{prepareRes.error()};
      }

      if (operation.isCancelled())
      {
        co_return CoordinatedScanResult{.result = std::move(*prepareRes), .cancelled = true};
      }

      auto revalidatedResult = std::move(*prepareRes);
      auto mutationRes = co_await LibraryWriteLane::beginBackgroundMutationAsync(
        std::move(submission),
        *backgroundTask,
        [&operation, &revalidatedResult, stopToken](std::stop_token const closingStopToken) -> Result<>
        {
          auto combinedStopSource = std::stop_source{};
          auto const propagateStop = [&combinedStopSource] { std::ignore = combinedStopSource.request_stop(); };
          auto const callerStop = std::stop_callback{stopToken, propagateStop};
          auto const closingStop = std::stop_callback{closingStopToken, propagateStop};
          auto res = operation.revalidatePreparedFiles(combinedStopSource.get_token());

          if (!res)
          {
            return std::unexpected{res.error()};
          }

          revalidatedResult = std::move(*res);
          return {};
        });

      if (!mutationRes)
      {
        co_return std::unexpected{mutationRes.error()};
      }

      auto mutation = std::move(*mutationRes);

      if (operation.isCancelled())
      {
        mutation.abort();
        co_return CoordinatedScanResult{.result = std::move(revalidatedResult), .cancelled = true};
      }

      if (!operation.isReadyForMutation())
      {
        mutation.abort();
        co_return CoordinatedScanResult{.result = std::move(revalidatedResult)};
      }

      auto const closingStopToken = mutation.closingStopToken();
      auto executionRes = co_await mutation.executeAsync(
        [&operation, stopToken, closingStopToken](
          library::LibraryWrite& transaction) -> Result<OperationOutcome<CoordinatedScanResult>>
        {
          auto combinedStopSource = std::stop_source{};
          auto const propagateStop = [&combinedStopSource] { std::ignore = combinedStopSource.request_stop(); };
          auto const callerStop = std::stop_callback{stopToken, propagateStop};
          auto const closingStop = std::stop_callback{closingStopToken, propagateStop};
          auto applyRes = operation.apply(transaction, combinedStopSource.get_token());

          if (!applyRes)
          {
            return std::unexpected{applyRes.error()};
          }

          auto result = std::move(*applyRes);

          if (operation.isCancelled())
          {
            return Unchanged<CoordinatedScanResult>{
              .value = CoordinatedScanResult{.result = std::move(result), .cancelled = true},
            };
          }

          if (!operation.shouldCommitTransaction())
          {
            return Unchanged<CoordinatedScanResult>{
              .value = CoordinatedScanResult{.result = std::move(result)},
            };
          }

          auto mutatedIds = std::vector<TrackId>{};
          mutatedIds.reserve(result.mutatedIds.size() + result.relinkedIds.size() + result.statusChangedIds.size());
          mutatedIds.append_range(result.mutatedIds);
          mutatedIds.append_range(result.relinkedIds);
          mutatedIds.append_range(result.statusChangedIds);
          auto changeSet = LibraryChangeSet{
            .tracksInserted = result.insertedIds,
            .tracksMutated = std::move(mutatedIds),
          };
          return Changed<CoordinatedScanResult>{
            .value = CoordinatedScanResult{.result = std::move(result)},
            .changeSet = std::move(changeSet),
          };
        },
        "Apply scan plan");

      if (!executionRes)
      {
        co_return std::unexpected{executionRes.error()};
      }

      auto coordinated = std::move(executionRes->value);

      if (executionRes->optCommittedRevision)
      {
        coordinated.result.libraryRevision = *executionRes->optCommittedRevision;
      }

      co_return coordinated;
    }

    void logLibraryTaskFailure(std::string_view stage, std::string_view uri, std::string_view message)
    {
      if (uri.empty())
      {
        APP_LOG_ERROR("Failed to {}: {}", stage, message);
        return;
      }

      APP_LOG_ERROR("Failed to {} {}: {}", stage, uri, message);
    }

    LibraryJobs::ScanProgressCallback makeScanProgressReporter(std::size_t totalItems,
                                                               LibraryTaskProgressPublisher publish,
                                                               LibraryJobs::ScanProgressCallback callback)
    {
      return [totalItems, publish = std::move(publish), callback = std::move(callback)](
               ScanApplyProgress const& progress) mutable
      {
        auto const itemBase = static_cast<double>(progress.itemIndex);
        auto const fraction =
          totalItems > 0 ? (itemBase + progress.itemFraction) / static_cast<double>(totalItems) : 0.0;
        publish(scanApplyProgressKind(progress), fraction, utility::pathToUtf8(progress.path.filename()));

        if (callback)
        {
          callback(progress);
        }
      };
    }

    LibraryJobs::ScanFailureCallback makeScanFailureReporter(LibraryJobs::ScanFailureCallback callback)
    {
      return [callback = std::move(callback)](ScanFailure const& failure) mutable
      {
        // Diagnostics run on the worker thread; spdlog is thread-safe and the
        // failure's string views are only valid for the duration of this call.
        logLibraryTaskFailure(failure.stage, failure.uri, failure.message);

        if (callback)
        {
          callback(failure);
        }
      };
    }

    async::Task<Result<AudioIdentityBatchCommitResult>> commitAudioIdentityBatchAsync(
      LibraryWriteLane::Submission submission,
      LibraryWriteLane::BackgroundTaskLease const* backgroundTask,
      AudioIdentityIndexer::RevalidateBatch revalidate)
    {
      AO_EXPECTS(backgroundTask != nullptr);
      auto candidates = std::vector<AudioIdentityWriteCandidate>{};
      auto mutationRes = co_await LibraryWriteLane::beginBackgroundMutationAsync(
        std::move(submission),
        *backgroundTask,
        [&revalidate, &candidates](std::stop_token closingStopToken) -> Result<>
        {
          candidates = revalidate(closingStopToken);
          return {};
        });

      if (!mutationRes)
      {
        co_return std::unexpected{mutationRes.error()};
      }

      auto mutation = std::move(*mutationRes);
      auto executionRes = co_await mutation.executeAsync(
        [candidates = std::move(candidates)](
          library::LibraryWrite& transaction) -> Result<OperationOutcome<AudioIdentityBatchCommitResult>>
        {
          auto res = applyAudioIdentityBatch(transaction, candidates);

          if (!res)
          {
            return std::unexpected{res.error()};
          }

          if (res->completedCount == 0)
          {
            return Unchanged<AudioIdentityBatchCommitResult>{.value = std::move(*res)};
          }

          return Changed<AudioIdentityBatchCommitResult>{.value = std::move(*res), .changeSet = {}};
        },
        "Backfill audio identity");

      if (!executionRes)
      {
        co_return std::unexpected{executionRes.error()};
      }

      co_return std::move(executionRes->value);
    }

    async::Task<> runBackfillOnWorkerAsync(async::Task<Result<AudioIdentityIndexResult>> task,
                                           Result<AudioIdentityIndexResult>* result,
                                           std::stop_token stopToken)
    {
      AO_EXPECTS(result != nullptr);
      async::throwIfStopRequested(stopToken);
      setCurrentThreadName("AudioBackfill");
      *result = co_await std::move(task);
    }

    AudioIdentityIndexProgressCallback makeAudioIdentityProgressReporter(LibraryTaskProgressPublisher publish,
                                                                         AudioIdentityIndexProgressCallback callback)
    {
      return [publish = std::move(publish),
              callback = std::move(callback)](AudioIdentityIndexProgress const& progress) mutable
      {
        if (shouldPublishBackfillProgress(progress))
        {
          auto const fraction = backfillProgressFraction(progress);
          publish(
            LibraryTaskProgressKind::IndexingAudioIdentity, fraction, utility::pathToUtf8(progress.path.filename()));
        }

        if (callback)
        {
          callback(progress);
        }
      };
    }

    AudioIdentityIndexFailureCallback makeAudioIdentityFailureReporter(AudioIdentityIndexFailureCallback callback)
    {
      return [callback = std::move(callback)](AudioIdentityIndexFailure const& failure) mutable
      {
        logLibraryTaskFailure(failure.stage, failure.uri, failure.message);

        if (callback)
        {
          callback(failure);
        }
      };
    }
  } // namespace

  struct LibraryJobs::Impl final
  {
    struct Signals final
    {
      async::Signal<LibraryTaskProgressFinished const&> progressFinished;
      async::Signal<LibraryTaskProgressUpdated const&> progress;
    };

    struct ProgressDeliveryState final
    {
      ProgressDeliveryState(async::Executor& executorRef, std::weak_ptr<Signals> weakSignalsPtr)
        : executor{executorRef}, weakSignalsPtr{std::move(weakSignalsPtr)}
      {
      }

      async::Executor& executor;
      std::weak_ptr<Signals> weakSignalsPtr;
      std::mutex mutex;
      std::vector<LibraryTaskProgressUpdated> pendingEvents;
      bool deliveryPending = false;
    };

    Impl(async::Runtime& runtimeRef, library::MusicLibrary& libraryRef, LibraryWriteLane& writeLaneRef)
      : asyncRuntime{runtimeRef}, library{libraryRef}, writeLane{writeLaneRef}
    {
    }

    LibraryTaskProgressConversation makeProgressConversation()
    {
      auto const id = LibraryTaskProgressId{nextProgressId.fetch_add(1, std::memory_order_relaxed)};
      auto const statePtr = std::make_shared<ProgressDeliveryState>(asyncRuntime.callbackExecutor(), signalsPtr);

      return {
        .id = id,
        .publish =
          [statePtr, id](LibraryTaskProgressKind kind, double fraction, std::string subject)
        {
          bool scheduleDelivery = false;

          {
            auto const lock = std::scoped_lock{statePtr->mutex};
            auto event = LibraryTaskProgressUpdated{
              .id = id,
              .kind = kind,
              .fraction = fraction,
              .subject = std::move(subject),
            };

            if (!statePtr->pendingEvents.empty() && statePtr->pendingEvents.back().kind == kind)
            {
              statePtr->pendingEvents.back() = std::move(event);
            }
            else
            {
              statePtr->pendingEvents.push_back(std::move(event));
            }

            scheduleDelivery = !statePtr->deliveryPending;
            statePtr->deliveryPending = true;
          }

          if (!scheduleDelivery)
          {
            return;
          }

          try
          {
            statePtr->executor.dispatch(
              [statePtr]
              {
                auto events = std::vector<LibraryTaskProgressUpdated>{};

                {
                  auto const lock = std::scoped_lock{statePtr->mutex};
                  events.swap(statePtr->pendingEvents);
                  statePtr->deliveryPending = false;
                }

                if (auto const signalsPtr = statePtr->weakSignalsPtr.lock(); signalsPtr != nullptr)
                {
                  for (auto const& event : events)
                  {
                    signalsPtr->progress.emit(event);
                  }
                }
              });
          }
          catch (...)
          {
            {
              auto const lock = std::scoped_lock{statePtr->mutex};
              statePtr->pendingEvents.clear();
              statePtr->deliveryPending = false;
            }

            throw;
          }
        },
      };
    }

    void notifyProgressFinished(LibraryTaskProgressId const id) const noexcept
    {
      signalsPtr->progressFinished.emit(LibraryTaskProgressFinished{.id = id});
    }

    async::Task<void> resumeOnCallbackExecutorForFinalizationAsync()
    {
      auto deferredFailure = std::exception_ptr{};

      try
      {
        co_await asyncRuntime.resumeOnCallbackExecutorAsync();
      }
      catch (...)
      {
        deferredFailure = std::current_exception();
      }

      if (deferredFailure)
      {
        writeLane.handleFinalizationAdmissionFailure(deferredFailure);
        async::throwOperationCancelled();
      }
    }

    // Settles an import whose maintenance admission fails. The progress
    // conversation has already published, so a refused admission and one that
    // lane closing retires both finish the background lease and the
    // conversation over the finalization hop before the failure propagates.
    // Exceptions stay exceptions; cancellation posts no error notification.
    async::Task<Result<LibraryWriteLane::MaintenanceGuard>> beginImportMaintenanceAsync(
      LibraryWriteLane::BackgroundTaskLease* backgroundTask,
      LibraryTaskProgressId const progressId)
    {
      AO_EXPECTS(backgroundTask != nullptr);

      auto optAdmissionError = std::optional<Error>{};
      auto admissionFailure = std::exception_ptr{};

      try
      {
        auto maintenanceRes = co_await LibraryWriteLane::beginMaintenanceAsync(writeLane.captureSubmission());

        if (maintenanceRes)
        {
          co_return maintenanceRes;
        }

        optAdmissionError = std::move(maintenanceRes.error());
      }
      catch (...)
      {
        admissionFailure = std::current_exception();
      }

      co_await resumeOnCallbackExecutorForFinalizationAsync();
      backgroundTask->finish();
      notifyProgressFinished(progressId);

      if (admissionFailure)
      {
        async::rethrowException(admissionFailure);
      }

      AO_INVARIANT(optAdmissionError);
      co_return std::unexpected{std::move(*optAdmissionError)};
    }

    async::Runtime& asyncRuntime;
    library::MusicLibrary& library;
    LibraryWriteLane& writeLane;
    std::shared_ptr<Signals> signalsPtr = std::make_shared<Signals>();
    std::atomic<std::uint64_t> nextProgressId{1};
  };

  LibraryJobs::LibraryJobs(async::Runtime& asyncRuntime, library::MusicLibrary& library, LibraryWriteLane& writeLane)
    : _implPtr{std::make_unique<Impl>(asyncRuntime, library, writeLane)}
  {
  }

  LibraryJobs::~LibraryJobs() = default;

  async::Subscription LibraryJobs::onProgressFinished(
    compat::MoveOnlyFunction<void(LibraryTaskProgressFinished const&)> handler) const
  {
    return _implPtr->signalsPtr->progressFinished.connect(std::move(handler));
  }

  async::Subscription LibraryJobs::onProgress(
    compat::MoveOnlyFunction<void(LibraryTaskProgressUpdated const&)> handler) const
  {
    return _implPtr->signalsPtr->progress.connect(std::move(handler));
  }

  async::Task<Result<LibraryImportPlan>> LibraryJobs::prepareLibraryImportAsync(std::filesystem::path path,
                                                                                ImportMode const mode,
                                                                                std::stop_token const stopToken)
  {
    co_await _implPtr->asyncRuntime.resumeOnCallbackExecutorAsync(stopToken);
    auto progressConversation = _implPtr->makeProgressConversation();
    progressConversation.publish(LibraryTaskProgressKind::PreparingImport, 0.0, utility::pathToUtf8(path.filename()));
    auto backgroundTaskRes = _implPtr->writeLane.beginBackgroundTask(LibraryWriteLane::BackgroundTaskKind::Import);

    if (!backgroundTaskRes)
    {
      _implPtr->notifyProgressFinished(progressConversation.id);
      co_return std::unexpected{backgroundTaskRes.error()};
    }

    auto backgroundTask = std::move(*backgroundTaskRes);
    auto maintenanceRes = co_await _implPtr->beginImportMaintenanceAsync(&backgroundTask, progressConversation.id);

    if (!maintenanceRes)
    {
      co_return std::unexpected{maintenanceRes.error()};
    }

    auto maintenance = std::move(*maintenanceRes);
    auto const availability = _implPtr->writeLane.availability();
    auto optRes = std::optional<Result<LibraryImportPlan>>{};
    auto workFailure = std::exception_ptr{};
    auto settlementFailure = std::exception_ptr{};

    try
    {
      co_await _implPtr->asyncRuntime.resumeOnWorkerAsync(stopToken);
      setCurrentThreadName("LibraryImportPreview");

      auto importer = LibraryYamlImporter{_implPtr->library};

      if (auto preparedRes = importer.prepare(path, mode, true); !preparedRes)
      {
        optRes.emplace(std::unexpected{preparedRes.error()});
      }
      else
      {
        auto mutationRes = co_await LibraryWriteLane::beginMaintenanceMutationAsync(
          _implPtr->writeLane.captureSubmission(), maintenance);

        if (!mutationRes)
        {
          optRes.emplace(std::unexpected{mutationRes.error()});
        }
        else
        {
          auto mutation = std::move(*mutationRes);
          auto reportRes = mutation.apply([&importer, &preparedRes](library::LibraryWrite& transaction)
                                          { return importer.preview(*preparedRes, transaction); });

          if (!reportRes)
          {
            optRes.emplace(std::unexpected{reportRes.error()});
          }
          else
          {
            auto const report = std::move(*reportRes);
            mutation.abort();
            optRes.emplace(LibraryImportPlan{std::make_unique<LibraryImportPlan::Impl>(
              std::move(*preparedRes), report, path, availability.runtimeInstanceId)});
          }
        }
      }
    }
    catch (...)
    {
      workFailure = std::current_exception();
    }

    try
    {
      co_await maintenance.finishAsync();
    }
    catch (...)
    {
      settlementFailure = std::current_exception();
    }

    co_await _implPtr->resumeOnCallbackExecutorForFinalizationAsync();

    backgroundTask.finish();
    _implPtr->notifyProgressFinished(progressConversation.id);

    if (workFailure)
    {
      async::rethrowException(workFailure);
    }

    if (settlementFailure)
    {
      async::rethrowException(settlementFailure);
    }

    if (stopToken.stop_requested())
    {
      async::throwOperationCancelled();
    }

    AO_INVARIANT(optRes);
    co_return std::move(*optRes);
  }

  async::Task<Result<ImportReport>> LibraryJobs::applyLibraryImportPlanAsync(LibraryImportPlan plan,
                                                                             std::stop_token const stopToken)
  {
    co_await _implPtr->asyncRuntime.resumeOnCallbackExecutorAsync(stopToken);

    AO_EXPECTS(plan._implPtr, "Import plan has already been consumed");
    auto progressConversation = _implPtr->makeProgressConversation();
    progressConversation.publish(
      LibraryTaskProgressKind::Importing, 0.0, utility::pathToUtf8(plan._implPtr->sourcePath.filename()));

    auto backgroundTaskRes = _implPtr->writeLane.beginBackgroundTask(LibraryWriteLane::BackgroundTaskKind::Import);

    if (!backgroundTaskRes)
    {
      _implPtr->notifyProgressFinished(progressConversation.id);
      co_return std::unexpected{backgroundTaskRes.error()};
    }

    auto backgroundTask = std::move(*backgroundTaskRes);
    auto maintenanceRes = co_await _implPtr->beginImportMaintenanceAsync(&backgroundTask, progressConversation.id);

    if (!maintenanceRes)
    {
      co_return std::unexpected{maintenanceRes.error()};
    }

    auto maintenance = std::move(*maintenanceRes);
    auto const availability = _implPtr->writeLane.availability();
    auto optRes = std::optional<Result<ImportReport>>{};
    auto workFailure = std::exception_ptr{};
    auto settlementFailure = std::exception_ptr{};

    try
    {
      co_await _implPtr->asyncRuntime.resumeOnWorkerAsync(stopToken);
      setCurrentThreadName("LibraryImport");

      if (auto const& binding = *plan._implPtr; availability.runtimeInstanceId != binding.runtimeInstanceId)
      {
        optRes.emplace(makeError(Error::Code::Conflict, "Import plan belongs to a different library runtime"));
      }
      else
      {
        auto importer = LibraryYamlImporter{_implPtr->library};
        auto bindingRes = importer.checkPreviewBindings(binding.prepared);

        if (!bindingRes)
        {
          optRes.emplace(std::unexpected{bindingRes.error()});
        }
        else
        {
          auto mutationRes = co_await LibraryWriteLane::beginMaintenanceMutationAsync(
            _implPtr->writeLane.captureSubmission(), maintenance);

          if (!mutationRes)
          {
            optRes.emplace(std::unexpected{mutationRes.error()});
          }
          else
          {
            auto mutation = std::move(*mutationRes);
            auto executionRes = co_await mutation.executeAsync(
              [&importer, &binding](library::LibraryWrite& transaction) -> Result<OperationOutcome<ImportReport>>
              {
                auto importRes = importer.apply(binding.prepared, transaction);

                if (!importRes)
                {
                  return std::unexpected{importRes.error()};
                }

                auto changeSet = importer.buildChangeSet(binding.prepared, transaction);
                return Changed<ImportReport>{
                  .value = std::move(*importRes),
                  .changeSet = std::move(changeSet),
                };
              },
              "Import library YAML");

            if (!executionRes)
            {
              optRes.emplace(std::unexpected{executionRes.error()});
            }
            else
            {
              optRes.emplace(std::move(executionRes->value));
            }
          }
        }
      }
    }
    catch (...)
    {
      workFailure = std::current_exception();
    }

    // Once a maintenance transaction may have committed, workflow settlement
    // is mandatory even if the caller requested cancellation in the meantime.
    try
    {
      co_await maintenance.finishAsync();
    }
    catch (...)
    {
      settlementFailure = std::current_exception();
    }

    co_await _implPtr->resumeOnCallbackExecutorForFinalizationAsync();

    backgroundTask.finish();
    _implPtr->notifyProgressFinished(progressConversation.id);

    if (workFailure)
    {
      async::rethrowException(workFailure);
    }

    if (settlementFailure)
    {
      async::rethrowException(settlementFailure);
    }

    AO_INVARIANT(optRes);
    co_return std::move(*optRes);
  }

  async::Task<Result<>> LibraryJobs::exportLibraryAsync(std::filesystem::path path,
                                                        rt::ExportMode mode,
                                                        std::stop_token const stopToken)
  {
    co_await _implPtr->asyncRuntime.resumeOnCallbackExecutorAsync(stopToken);
    auto progressConversation = _implPtr->makeProgressConversation();
    progressConversation.publish(LibraryTaskProgressKind::Exporting, 0.0, utility::pathToUtf8(path.filename()));
    auto res = Result<>{};
    auto deferredFailure = std::exception_ptr{};

    try
    {
      co_await _implPtr->asyncRuntime.resumeOnWorkerAsync(stopToken);
      setCurrentThreadName("LibraryExport");
      // Export only opens a read transaction; the LMDB snapshot is consistent
      // on its own, so it does not serialize against in-flight mutations.
      auto exporter = ao::rt::LibraryYamlExporter{_implPtr->library};
      res = exporter.exportToYaml(path, mode, stopToken);
    }
    catch (...)
    {
      deferredFailure = std::current_exception();
    }

    // Finish the conversation on the callback executor before propagating the
    // worker outcome. Caller stop here cannot change the exporter's result.
    co_await _implPtr->asyncRuntime.resumeOnCallbackExecutorAsync();
    _implPtr->notifyProgressFinished(progressConversation.id);

    if (deferredFailure)
    {
      async::rethrowException(deferredFailure);
    }

    co_return res;
  }

  async::Task<Result<ScanPlan>> LibraryJobs::buildScanPlanAsync(std::stop_token const stopToken)
  {
    co_await _implPtr->asyncRuntime.resumeOnCallbackExecutorAsync(stopToken);
    auto progressConversation = _implPtr->makeProgressConversation();
    auto optPlanRes = std::optional<Result<ScanPlan>>{};
    auto deferredFailure = std::exception_ptr{};

    try
    {
      co_await _implPtr->asyncRuntime.resumeOnWorkerAsync(stopToken);
      setCurrentThreadName("LibraryScan");

      // Plan building only opens a read transaction; the LMDB snapshot is
      // consistent on its own, and holding the mutation mutex here would not
      // keep the plan fresh anyway (the lock is released before apply).
      auto scanService = LibraryScan{_implPtr->library};
      optPlanRes.emplace(scanService.buildPlan(
        [publishProgress = std::move(progressConversation.publish)](std::filesystem::path const& path) mutable
        { publishProgress(LibraryTaskProgressKind::Scanning, 0.0, utility::pathToUtf8(path.filename())); },
        stopToken));
    }
    catch (...)
    {
      deferredFailure = std::current_exception();
    }

    co_await _implPtr->asyncRuntime.resumeOnCallbackExecutorAsync();
    _implPtr->notifyProgressFinished(progressConversation.id);

    if (deferredFailure)
    {
      async::rethrowException(deferredFailure);
    }

    if (stopToken.stop_requested())
    {
      async::throwOperationCancelled();
    }

    AO_INVARIANT(optPlanRes);
    co_return std::move(*optPlanRes);
  }

  async::Task<Result<ScanApplyResult>> LibraryJobs::applyScanPlanAsync(ScanPlan plan,
                                                                       ScanApplyOptions options,
                                                                       std::stop_token const stopToken,
                                                                       ScanProgressCallback progressCallback,
                                                                       ScanFailureCallback failureCallback)
  {
    co_await _implPtr->asyncRuntime.resumeOnCallbackExecutorAsync(stopToken);
    auto progressConversation = _implPtr->makeProgressConversation();
    auto backgroundTaskRes = _implPtr->writeLane.beginBackgroundTask(LibraryWriteLane::BackgroundTaskKind::ScanApply);

    if (!backgroundTaskRes)
    {
      _implPtr->notifyProgressFinished(progressConversation.id);
      co_return std::unexpected{backgroundTaskRes.error()};
    }

    auto backgroundTask = std::move(*backgroundTaskRes);
    auto submission = _implPtr->writeLane.captureSubmission();
    auto coordinatedScanRes = Result<CoordinatedScanResult>{};
    auto const totalItems = plan.size();
    auto deferredFailure = std::exception_ptr{};

    try
    {
      co_await _implPtr->asyncRuntime.resumeOnWorkerAsync(stopToken);
      setCurrentThreadName("ApplyScanPlan");
      auto progress =
        makeScanProgressReporter(totalItems, std::move(progressConversation.publish), std::move(progressCallback));
      auto failure = makeScanFailureReporter(std::move(failureCallback));

      coordinatedScanRes = co_await applyCoordinatedScanAsync(std::move(submission),
                                                              &backgroundTask,
                                                              &_implPtr->library,
                                                              std::move(plan),
                                                              options,
                                                              std::move(progress),
                                                              std::move(failure),
                                                              stopToken);
    }
    catch (...)
    {
      deferredFailure = std::current_exception();
    }

    co_await _implPtr->resumeOnCallbackExecutorForFinalizationAsync();

    backgroundTask.finish();
    _implPtr->notifyProgressFinished(progressConversation.id);

    if (deferredFailure)
    {
      async::rethrowException(deferredFailure);
    }

    if (!coordinatedScanRes)
    {
      co_return std::unexpected{coordinatedScanRes.error()};
    }

    if (coordinatedScanRes->cancelled)
    {
      async::throwOperationCancelled();
    }

    if (coordinatedScanRes->result.staleCount > 0)
    {
      APP_LOG_INFO("Scan skipped {} stale item(s); a later scan will evaluate current evidence",
                   coordinatedScanRes->result.staleCount);
    }

    co_return Result<ScanApplyResult>{std::move(coordinatedScanRes->result)};
  }

  async::Task<Result<AudioFingerprintReport>> LibraryJobs::verifyAudioFingerprintAsync(
    std::string uri,
    std::optional<std::string> optConfirmation,
    std::stop_token const stopToken)
  {
    co_await _implPtr->asyncRuntime.resumeOnCallbackExecutorAsync(stopToken);
    auto conversation = _implPtr->makeProgressConversation();
    auto optLease = std::optional<LibraryWriteLane::BackgroundTaskLease>{};

    if (optConfirmation)
    {
      auto leaseRes =
        _implPtr->writeLane.beginBackgroundTask(LibraryWriteLane::BackgroundTaskKind::AudioFingerprintVerification);

      if (!leaseRes)
      {
        _implPtr->notifyProgressFinished(conversation.id);
        co_return std::unexpected{std::move(leaseRes.error())};
      }

      optLease.emplace(std::move(*leaseRes));
    }

    auto submission = _implPtr->writeLane.captureSubmission();
    auto res = Result<AudioFingerprintReport>{};
    auto failure = std::exception_ptr{};

    try
    {
      conversation.publish(LibraryTaskProgressKind::Fingerprinting, 0.0, uri);
      co_await _implPtr->asyncRuntime.resumeOnWorkerAsync(stopToken);
      auto inspect =
        [this, uri = std::move(uri), publish = std::move(conversation.publish)](std::stop_token effectiveStop) mutable
      {
        auto const progress = [&](double fraction)
        {
          if (fraction > 0.0)
          {
            publish(LibraryTaskProgressKind::Fingerprinting, fraction, uri);
          }
        };
        return inspectAudioFingerprint(_implPtr->library, uri, effectiveStop, progress);
      };

      if (optConfirmation)
      {
        res = co_await confirmAudioFingerprintAsync(std::move(submission),
                                                    &*optLease,
                                                    &_implPtr->library,
                                                    std::move(*optConfirmation),
                                                    stopToken,
                                                    std::move(inspect));
      }
      else
      {
        res = inspect(stopToken);
      }
    }
    catch (...)
    {
      failure = std::current_exception();
    }

    co_await _implPtr->resumeOnCallbackExecutorForFinalizationAsync();
    optLease.reset();
    _implPtr->notifyProgressFinished(conversation.id);

    if (failure)
    {
      async::rethrowException(failure);
    }

    co_return res;
  }

  async::Task<Result<AudioIdentityIndexResult>> LibraryJobs::backfillAudioIdentityAsync(
    std::stop_token const stopToken,
    AudioIdentityIndexProgressCallback progressCallback,
    AudioIdentityIndexFailureCallback failureCallback)
  {
    co_await _implPtr->asyncRuntime.resumeOnCallbackExecutorAsync(stopToken);
    auto progressConversation = _implPtr->makeProgressConversation();
    auto backgroundTaskRes =
      _implPtr->writeLane.beginBackgroundTask(LibraryWriteLane::BackgroundTaskKind::AudioIdentityBackfill);

    if (!backgroundTaskRes)
    {
      _implPtr->notifyProgressFinished(progressConversation.id);
      co_return std::unexpected{backgroundTaskRes.error()};
    }

    auto backgroundTask = std::move(*backgroundTaskRes);
    auto submission = _implPtr->writeLane.captureSubmission();
    auto backfillRes = Result<AudioIdentityIndexResult>{};
    auto deferredFailure = std::exception_ptr{};

    try
    {
      auto commitBatch = [submission = std::move(submission),
                          backgroundTask = &backgroundTask](AudioIdentityIndexer::RevalidateBatch revalidate)
      { return commitAudioIdentityBatchAsync(submission, backgroundTask, std::move(revalidate)); };
      auto progress =
        makeAudioIdentityProgressReporter(std::move(progressConversation.publish), std::move(progressCallback));
      auto failure = makeAudioIdentityFailureReporter(std::move(failureCallback));

      // Root the coordinator on the pool: a lane grant resumes on its waiter's associated
      // executor. A worker hop alone would still inherit a foreign caller's executor.
      auto indexer = AudioIdentityIndexer{_implPtr->asyncRuntime, _implPtr->library};
      auto task =
        indexer.indexPendingAsync(std::move(commitBatch), {}, std::move(progress), std::move(failure), stopToken);
      auto workers = std::vector<async::Task<>>{};
      workers.push_back(runBackfillOnWorkerAsync(std::move(task), &backfillRes, stopToken));
      co_await _implPtr->asyncRuntime.whenAllAsync(std::move(workers));
    }
    catch (...)
    {
      deferredFailure = std::current_exception();
    }

    co_await _implPtr->resumeOnCallbackExecutorForFinalizationAsync();

    backgroundTask.finish();
    _implPtr->notifyProgressFinished(progressConversation.id);

    if (deferredFailure)
    {
      async::rethrowException(deferredFailure);
    }

    co_return backfillRes;
  }
} // namespace ao::rt
