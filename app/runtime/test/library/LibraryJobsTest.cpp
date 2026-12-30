// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/library/LibraryJobs.h>

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/library/LibraryYamlImporter.h"
#include "runtime/library/ScanApplyOperation.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Subscription.h>
#include <ao/async/Task.h>
#include <ao/async/TaskFuture.h>
#include <ao/library/AudioIdentity.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/FileStatus.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/library/WritableMusicLibrary.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/library/AudioIdentityIndex.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibraryImportPlan.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/rt/library/LibraryScan.h>
#include <ao/rt/library/LibraryTaskEvents.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/rt/library/ScanPlan.h>
#include <ao/utility/Path.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace ao::rt::test
{
  namespace
  {
    // These exception/cleanup contracts use a hang guard, not a wall-clock latency assertion.
    // Keep generous bounded scheduling headroom for loaded native CI rather than adding a fixed delay.
    constexpr auto kBackgroundTaskSettlementTimeout = std::chrono::seconds{10};

    template<typename Future>
    void requireCancellation(Future& future)
    {
      auto const exceptionPtr = captureTaskFutureException(future);
      REQUIRE(exceptionPtr);

      bool sawCancellation = false;

      try
      {
        std::rethrow_exception(exceptionPtr);
      }
      catch (async::OperationCancelled const&)
      {
        sawCancellation = true;
      }

      REQUIRE(sawCancellation);
    }

    async::Task<void> applyScanPlanAndRecordCancellationAsync(LibraryJobs* jobs,
                                                              ScanPlan plan,
                                                              AsyncTestState<bool> fingerprintingEntered,
                                                              AsyncBarrier* fingerprintingRelease,
                                                              AsyncTestState<bool> sawCancellation,
                                                              std::stop_token const stopToken)
    {
      try
      {
        [[maybe_unused]] auto const res = co_await jobs->applyScanPlanAsync(
          std::move(plan),
          {},
          stopToken,
          [fingerprintingEntered, fingerprintingRelease](ScanApplyProgress const& progress)
          {
            if (progress.stage == ScanApplyProgressStage::Fingerprinting && !fingerprintingEntered.load())
            {
              fingerprintingEntered.set(true);
              fingerprintingRelease->wait();
            }
          });
      }
      catch (async::OperationCancelled const&)
      {
        sawCancellation.set(true);
        throw;
      }
    }

    void writeImportPayload(std::filesystem::path const& path, std::string_view title)
    {
      auto yaml = std::ofstream{path};
      yaml << "version: 1\n"
              "export-mode: full\n"
              "library:\n"
              "  resources: []\n"
              "  tracks:\n"
              "    - uri: imported.flac\n"
              "      title: \""
           << title
           << "\"\n"
              "  lists: []\n";
    }

#ifdef _WIN32
    using ImportHandle = std::unique_ptr<void, decltype(&::CloseHandle)>;

    ImportHandle lockImportByte(std::filesystem::path const& path, DWORD const offset)
    {
      auto const openReader = [&path]
      {
        auto* const handle = ::CreateFileW(path.c_str(),
                                           GENERIC_READ,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                           nullptr,
                                           OPEN_EXISTING,
                                           FILE_ATTRIBUTE_NORMAL,
                                           nullptr);
        REQUIRE(handle != INVALID_HANDLE_VALUE);
        return ImportHandle{handle, &::CloseHandle};
      };
      auto lockPtr = openReader();
      REQUIRE(::LockFile(lockPtr.get(), offset, 0, 1, 0) != 0);

      // A second handle must open and read the entire prefix; only the following read may fail.
      auto const probePtr = openReader();
      auto prefix = std::vector<char>(offset);
      DWORD count = 0;
      REQUIRE(::ReadFile(probePtr.get(), prefix.data(), offset, &count, nullptr) != 0);
      REQUIRE(count == offset);
      char byte = 0;
      auto const readSucceeded = ::ReadFile(probePtr.get(), &byte, 1, &count, nullptr);
      auto const error = ::GetLastError();
      REQUIRE_FALSE(readSucceeded);
      REQUIRE(error == ERROR_LOCK_VIOLATION);
      return lockPtr;
    }
#endif

    template<typename T>
    auto spawnFuture(async::Runtime& runtime,
                     async::Task<T> task,
                     std::shared_ptr<std::atomic_bool> const& completedPtr)
    {
      return runtime.spawn(flagCompletionAsync(completedPtr, std::move(task)));
    }

    bool isReady(std::shared_ptr<std::atomic_bool> const& completedPtr)
    {
      return completedPtr->load();
    }

    auto settleScanAndRequireFinished(LibraryCommandsFixture& fixture,
                                      QueuedExecutor& executor,
                                      async::Task<Result<ScanApplyResult>> task)
    {
      auto const completedPtr = std::make_shared<std::atomic_bool>(false);
      auto updatedIds = std::vector<LibraryTaskProgressId>{};
      auto finishedIds = std::vector<LibraryTaskProgressId>{};
      bool finishedBeforeCompletion = false;
      std::size_t updatesAtFinish = 0;
      auto const progressSub = fixture.jobs().onProgress([&updatedIds](LibraryTaskProgressUpdated const& event)
                                                         { updatedIds.push_back(event.id); });
      auto const finishedSub = fixture.jobs().onProgressFinished(
        [&](LibraryTaskProgressFinished const& event)
        {
          finishedBeforeCompletion = !isReady(completedPtr);
          updatesAtFinish = updatedIds.size();
          finishedIds.push_back(event.id);
        });
      auto future = spawnFuture(fixture.runtime(), std::move(task), completedPtr);
      REQUIRE(
        executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }, kBackgroundTaskSettlementTimeout));
      executor.drain();
      REQUIRE(finishedIds.size() == 1);
      CHECK(finishedBeforeCompletion);
      CHECK(updatedIds.size() == updatesAtFinish);
      CHECK(finishedIds.front() != kInvalidLibraryTaskProgressId);
      REQUIRE_FALSE(updatedIds.empty());

      for (auto const id : updatedIds)
      {
        CHECK(id == finishedIds.front());
      }

      return future;
    }

    void requireBackgroundTaskLeaseReleased(async::Runtime& runtime, QueuedExecutor& executor, LibraryJobs& jobs)
    {
      auto completedPtr = std::make_shared<std::atomic_bool>(false);
      auto future = spawnFuture(runtime, jobs.backfillAudioIdentityAsync(), completedPtr);
      REQUIRE(
        executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }, kBackgroundTaskSettlementTimeout));
      REQUIRE(future.get());
    }

    // Shared contract for the queued-maintenance-admission retirement: the job's
    // MaintenanceEnter command queues behind an earlier Interactive command
    // whose committed publication delivery is left unpumped, and lane closing
    // retires both the queued admission and the unclaimed publication. The
    // retired job must settle its published progress conversation over the
    // finalization hop before the cancellation reaches its caller.
    template<typename JobTask>
    void requireQueuedMaintenanceAdmissionRetiredByClosing(library::MusicLibrary& storage,
                                                           LibraryChanges& changes,
                                                           LibraryCommandsFixture& fixture,
                                                           ManualExecutor& executor,
                                                           TrackId parkedTarget,
                                                           JobTask jobTask)
    {
      auto const& library = fixture.library();
      auto& runtime = fixture.runtime();
      auto const& jobs = fixture.jobs();
      auto bindingRes = library.bindTrackTargets(std::array{parkedTarget});
      REQUIRE(bindingRes);
      auto const storageRevision = [&storage]
      {
        auto const transaction = storage.readTransaction();
        return storage.libraryRevision(transaction);
      };

      auto publishedIds = std::vector<LibraryTaskProgressId>{};
      auto finishedIds = std::vector<LibraryTaskProgressId>{};
      auto availabilityStates = std::vector<LibraryAuthoringState>{};
      auto observedChanges = std::vector<LibraryChangeSet>{};
      auto const progressSub =
        jobs.onProgress([&publishedIds](LibraryTaskProgressUpdated const& event) { publishedIds.push_back(event.id); });
      auto const finishedSub = jobs.onProgressFinished([&finishedIds](LibraryTaskProgressFinished const& event)
                                                       { finishedIds.push_back(event.id); });
      auto const availabilitySub =
        library.onAuthoringAvailabilityChanged([&availabilityStates](LibraryAuthoringAvailability const& availability)
                                               { availabilityStates.push_back(availability.state); });
      auto const changedSub = changes.onChanged([&observedChanges](LibraryChangeSet const& changeSet)
                                                { observedChanges.push_back(changeSet); });

      auto const initialAvailability = library.authoringAvailability();
      REQUIRE(initialAvailability.state == LibraryAuthoringState::Available);
      auto const initialStorageRevision = storageRevision();

      // The job task spawns first, so its single callback-executor admission hop
      // queues ahead of the interactive publication delivery below; pumping
      // that hop later cannot consume the earlier publication.
      auto jobCompletedPtr = std::make_shared<std::atomic_bool>(false);
      auto jobFuture = spawnFuture(runtime, std::move(jobTask), jobCompletedPtr);
      REQUIRE(executor.tryWaitUntilQueued(kBackgroundTaskSettlementTimeout));
      REQUIRE(executor.queuedCount() == 1);

      // The interactive command commits on a worker and parks with its changeset
      // delivery queued: the durable storage revision is committed while the
      // published revision and authoring state stay put, so the interactive
      // command owns the lane in AwaitingPublication.
      auto parkedPatch = MetadataPatch{.optTitle = "Retitled during queued admission"};
      auto interactiveCompletedPtr = std::make_shared<std::atomic_bool>(false);
      auto interactiveFuture = spawnFuture(
        runtime, fixture.commands().updateMetadataAsync(*bindingRes, std::move(parkedPatch)), interactiveCompletedPtr);
      REQUIRE(executor.tryWaitUntilQueuedCount(2, kBackgroundTaskSettlementTimeout));
      REQUIRE(executor.queuedCount() == 2);
      CHECK(storageRevision() == initialStorageRevision + 1);
      auto const parkedAvailability = library.authoringAvailability();
      CHECK(parkedAvailability.state == LibraryAuthoringState::Available);
      CHECK(parkedAvailability.libraryRevision == initialAvailability.libraryRevision);
      CHECK_FALSE(isReady(jobCompletedPtr));
      CHECK_FALSE(isReady(interactiveCompletedPtr));

      // The job's own admission hop publishes its progress conversation and
      // enqueues its MaintenanceEnter command behind the active interactive
      // command. The lane stays Available because the maintenance admission is
      // queued, not granted, and neither queued delivery is consumed.
      REQUIRE(executor.tryRunOne());
      REQUIRE(executor.queuedCount() == 2);
      CHECK(library.authoringAvailability().state == LibraryAuthoringState::Available);
      CHECK(publishedIds.empty());
      CHECK(observedChanges.empty());
      CHECK_FALSE(isReady(jobCompletedPtr));
      CHECK_FALSE(isReady(interactiveCompletedPtr));

      // Closing retires the queued MaintenanceEnter command request and the
      // unclaimed interactive publication together.
      fixture.beginClosing();

      REQUIRE(executor.tryDrainUntil(
        [&jobCompletedPtr] { return isReady(jobCompletedPtr); }, kBackgroundTaskSettlementTimeout));
      CHECK_THROWS_AS(std::ignore = jobFuture.get(), async::OperationCancelled);

      REQUIRE(executor.tryDrainUntil(
        [&interactiveCompletedPtr] { return isReady(interactiveCompletedPtr); }, kBackgroundTaskSettlementTimeout));
      CHECK_THROWS_AS(std::ignore = interactiveFuture.get(), async::OperationCancelled);

      // The one published conversation id received exactly its status-free
      // finished pulse before the cancellation reached the caller; no
      // availability transition fired and the retired publication never
      // reached change observers.
      REQUIRE(publishedIds.size() == 1);
      REQUIRE(finishedIds.size() == 1);
      CHECK(finishedIds.front() == publishedIds.front());
      CHECK(availabilityStates.empty());
      CHECK(observedChanges.empty());
      CHECK(storageRevision() == initialStorageRevision + 1);
    }

    // Shared contract for the suspended-maintenance-admission retirement: the
    // write lane grants the job's MaintenanceEnter and queues its control
    // delivery, and the coroutine parks inside admission before the guarded
    // region runs. Lane closing retires that delivery, and the job must settle
    // its published progress conversation over the finalization hop.
    template<typename JobTask>
    void requireSuspendedMaintenanceAdmissionRetiredByClosing(LibraryCommandsFixture& fixture,
                                                              ManualExecutor& executor,
                                                              JobTask jobTask)
    {
      auto const& library = fixture.library();
      auto& runtime = fixture.runtime();
      auto const& jobs = fixture.jobs();
      auto publishedIds = std::vector<LibraryTaskProgressId>{};
      auto finishedIds = std::vector<LibraryTaskProgressId>{};
      auto availabilityStates = std::vector<LibraryAuthoringState>{};
      auto const progressSub =
        jobs.onProgress([&publishedIds](LibraryTaskProgressUpdated const& event) { publishedIds.push_back(event.id); });
      auto const finishedSub = jobs.onProgressFinished([&finishedIds](LibraryTaskProgressFinished const& event)
                                                       { finishedIds.push_back(event.id); });
      auto const availabilitySub =
        library.onAuthoringAvailabilityChanged([&availabilityStates](LibraryAuthoringAvailability const& availability)
                                               { availabilityStates.push_back(availability.state); });

      auto completedPtr = std::make_shared<std::atomic_bool>(false);
      auto future = spawnFuture(runtime, std::move(jobTask), completedPtr);

      REQUIRE(executor.tryWaitUntilQueued(kBackgroundTaskSettlementTimeout));
      REQUIRE(executor.tryRunOne());
      REQUIRE(executor.tryWaitUntilQueuedCount(2, kBackgroundTaskSettlementTimeout));
      REQUIRE(library.authoringAvailability().state == LibraryAuthoringState::Maintenance);
      REQUIRE(executor.tryRunOne());
      REQUIRE(publishedIds.size() == 1);
      // The one remaining queued turn is the unrun control delivery; running it
      // would carry the job past the admission under test.
      REQUIRE(executor.queuedCount() == 1);
      CHECK_FALSE(isReady(completedPtr));

      fixture.beginClosing();

      REQUIRE(
        executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }, kBackgroundTaskSettlementTimeout));
      CHECK_THROWS_AS(std::ignore = future.get(), async::OperationCancelled);

      REQUIRE(publishedIds.size() == 1);
      REQUIRE(finishedIds.size() == 1);
      CHECK(finishedIds.front() == publishedIds.front());
      // The retired control delivery never publishes a Maintenance availability
      // transition alongside the settled progress conversation.
      CHECK(availabilityStates.empty());
    }
  } // namespace

  TEST_CASE("LibraryJobs - prepareLibraryImportAsync returns failure for invalid path")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();

    auto const res = runQueuedTask(
      runtime, executor, jobs.prepareLibraryImportAsync(libraryFixture.root() / "absent.yaml", ImportMode::Restore));

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
    CHECK(res.error().message.starts_with("Failed to read '"));
    CHECK(res.error().message.contains("absent.yaml': Failed to open file:"));
    CHECK(std::string_view{res.error().location.file_name()}.ends_with("RymlAdapter.cpp"));
  }

  TEST_CASE("LibraryJobs - fixture unwinding retires a suspended import", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto optFuture = std::optional<async::TaskFuture<Result<LibraryImportPlan>>>{};
    auto const run = [&]
    {
      auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
      optFuture.emplace(spawnFuture(
        runtimeFixture.runtime(),
        runtimeFixture.jobs().prepareLibraryImportAsync(libraryFixture.root() / "absent.yaml", ImportMode::Merge),
        completedPtr));
      executor.checkQueued();
      CHECK_FALSE(completedPtr->load());
      throw std::runtime_error{"test wait failed"};
    };

    REQUIRE_THROWS_AS(run(), std::runtime_error);
    // Runtime shutdown closes delivery; draining retires the already-queued continuation.
    executor.drain();
    REQUIRE(completedPtr->load());
    REQUIRE(optFuture);
    CHECK_THROWS_AS(optFuture->get(), async::OperationCancelled);
    CHECK(library::WritableMusicLibrary::acquire(libraryFixture.library()));
  }

  TEST_CASE("LibraryJobs - fixture unwinding cancels the future and releases admitted maintenance", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto optFuture = std::optional<async::TaskFuture<Result<LibraryImportPlan>>>{};
    std::int32_t availabilityCount = 0;
    std::int32_t finishedCount = 0;
    auto availabilitySub = async::Subscription{};
    auto finishedSub = async::Subscription{};
    auto const run = [&]
    {
      auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
      auto const& library = runtimeFixture.library();
      availabilitySub = library.onAuthoringAvailabilityChanged([&availabilityCount](LibraryAuthoringAvailability const&)
                                                               { ++availabilityCount; });
      finishedSub = runtimeFixture.jobs().onProgressFinished([&finishedCount](LibraryTaskProgressFinished const&)
                                                             { ++finishedCount; });
      optFuture.emplace(spawnFuture(
        runtimeFixture.runtime(),
        runtimeFixture.jobs().prepareLibraryImportAsync(libraryFixture.root() / "absent.yaml", ImportMode::Merge),
        completedPtr));
      REQUIRE(executor.tryWaitUntilQueued(kBackgroundTaskSettlementTimeout));
      REQUIRE(executor.tryRunOne());
      // Progress and maintenance delivery are queued, with the write lane admitted
      // and suspended until that control delivery is completed or retired.
      REQUIRE(executor.tryWaitUntilQueuedCount(2, kBackgroundTaskSettlementTimeout));
      REQUIRE(library.authoringAvailability().state == LibraryAuthoringState::Maintenance);
      CHECK_FALSE(completedPtr->load());
      throw std::runtime_error{"test wait failed after admission"};
    };

    REQUIRE_THROWS_AS(run(), std::runtime_error);
    executor.runUntilIdle();
    REQUIRE(completedPtr->load());
    REQUIRE(optFuture);
    CHECK_THROWS_AS(optFuture->get(), async::OperationCancelled);
    CHECK(availabilityCount == 0);
    CHECK(finishedCount == 0);
    CHECK(library::WritableMusicLibrary::acquire(libraryFixture.library()));
  }

  TEST_CASE("LibraryJobs - lane closing settles import progress when maintenance admission is retired", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};

    requireSuspendedMaintenanceAdmissionRetiredByClosing(
      runtimeFixture,
      executor,
      runtimeFixture.jobs().prepareLibraryImportAsync(libraryFixture.root() / "absent.yaml", ImportMode::Merge));
  }

  TEST_CASE("LibraryJobs - lane closing settles apply progress when maintenance admission is retired", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& library = runtimeFixture.library();
    auto& jobs = runtimeFixture.jobs();

    // One prepared plan is needed up front; the retirement scenario below
    // parks the apply inside maintenance admission before the plan is consumed.
    auto const yamlPath = libraryFixture.root() / "import.yaml";
    writeImportPayload(yamlPath, "Planned");
    auto prepareCompletedPtr = std::make_shared<std::atomic_bool>(false);
    auto prepareFuture =
      spawnFuture(runtime, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Restore), prepareCompletedPtr);
    REQUIRE(executor.tryDrainUntil(
      [&prepareCompletedPtr] { return isReady(prepareCompletedPtr); }, kBackgroundTaskSettlementTimeout));
    auto planRes = prepareFuture.get();
    REQUIRE(planRes);
    REQUIRE(library.authoringAvailability().state == LibraryAuthoringState::Available);

    requireSuspendedMaintenanceAdmissionRetiredByClosing(
      runtimeFixture, executor, jobs.applyLibraryImportPlanAsync(std::move(*planRes)));
  }

  TEST_CASE("LibraryJobs - lane closing settles import progress from a queued maintenance admission", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const parkedTarget = libraryFixture.addTrack("Interactive parking target");
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};

    requireQueuedMaintenanceAdmissionRetiredByClosing(
      libraryFixture.library(),
      changes,
      runtimeFixture,
      executor,
      parkedTarget,
      runtimeFixture.jobs().prepareLibraryImportAsync(libraryFixture.root() / "absent.yaml", ImportMode::Merge));
  }

  TEST_CASE("LibraryJobs - lane closing settles apply progress from a queued maintenance admission", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const parkedTarget = libraryFixture.addTrack("Interactive parking target");
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& library = runtimeFixture.library();
    auto& jobs = runtimeFixture.jobs();

    // One prepared plan is needed up front; the queued-admission scenario
    // below parks the apply before the plan is consumed.
    auto const yamlPath = libraryFixture.root() / "import.yaml";
    writeImportPayload(yamlPath, "Planned");
    auto prepareCompletedPtr = std::make_shared<std::atomic_bool>(false);
    auto prepareFuture =
      spawnFuture(runtime, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Restore), prepareCompletedPtr);
    REQUIRE(executor.tryDrainUntil(
      [&prepareCompletedPtr] { return isReady(prepareCompletedPtr); }, kBackgroundTaskSettlementTimeout));
    auto planRes = prepareFuture.get();
    REQUIRE(planRes);
    REQUIRE(library.authoringAvailability().state == LibraryAuthoringState::Available);

    requireQueuedMaintenanceAdmissionRetiredByClosing(libraryFixture.library(),
                                                      changes,
                                                      runtimeFixture,
                                                      executor,
                                                      parkedTarget,
                                                      jobs.applyLibraryImportPlanAsync(std::move(*planRes)));
  }

  TEST_CASE("LibraryJobs - import plans bind preview bytes and target state")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const existingTrackId =
      libraryFixture.addTrack(library::test::TrackSpec{.title = "Existing", .uri = "existing.flac"});
    auto& storage = libraryFixture.library();
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, storage);
    auto runtimeFixture = LibraryCommandsFixture{storage, changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();
    auto const yamlPath = libraryFixture.root() / "import.yaml";
    writeImportPayload(yamlPath, "Prepared");

    // 64 KiB fills eight 8 KiB reread blocks. Apply must check for EOF after the last full block
    // or it will accept the extra byte in the append case below.
    constexpr std::size_t kFileBytes = 65'536;
    {
      auto const prefixBytes = std::filesystem::file_size(yamlPath);
      REQUIRE(prefixBytes < kFileBytes - 2);
      auto yaml = std::ofstream{yamlPath, std::ios::binary | std::ios::app};
      yaml << '#' << std::string(kFileBytes - static_cast<std::size_t>(prefixBytes) - 2, '.') << '\n';
      yaml.close();
      REQUIRE(yaml.good());
    }

    auto const initialRevision = storage.libraryRevision(storage.readTransaction());
    auto planRes = runQueuedTask(runtime, executor, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Restore));

    REQUIRE(planRes);
    CHECK(planRes->report().payloadVersion == 1);
    CHECK(planRes->report().payloadMode == ExportMode::Full);
    CHECK(planRes->report().targetScope == ImportTargetScope::Library);
    CHECK(planRes->report().tracksCreated == 1);

    SECTION("unchanged multi-block preview applies")
    {
      auto res = runQueuedTask(runtime, executor, jobs.applyLibraryImportPlanAsync(std::move(*planRes)));

      INFO((res ? "import applied" : res.error().message));
      REQUIRE(res);
      CHECK(res->tracksCreated == 1);
      auto const read = storage.readTransaction();
      CHECK(storage.manifest().reader(read).get("imported.flac"));
    }

    SECTION("a changed or inaccessible source is rejected without publication")
    {
      auto expectedCode = Error::Code::Conflict;
#ifdef _WIN32
      auto lockPtr = ImportHandle{nullptr, &::CloseHandle};
#endif

      SECTION("a late comment edit preserves the file length")
      {
        // Change the period in the last comment, leaving its newline intact.
        auto yaml = std::fstream{yamlPath, std::ios::binary | std::ios::in | std::ios::out};
        yaml.seekp(-2, std::ios::end);
        yaml.put('!');
        yaml.close();
        REQUIRE(yaml.good());
      }

      SECTION("the source is truncated after an identical prefix")
      {
        std::filesystem::resize_file(yamlPath, std::filesystem::file_size(yamlPath) - 1);
      }

      SECTION("the source has bytes appended to an identical prefix")
      {
        auto yaml = std::ofstream{yamlPath, std::ios::binary | std::ios::app};
        yaml.put('\n');
        yaml.close();
        REQUIRE(yaml.good());
      }

      SECTION("the source is missing")
      {
        REQUIRE(std::filesystem::remove(yamlPath));
        expectedCode = Error::Code::IoError;
      }

      SECTION("the source is replaced with a directory")
      {
        REQUIRE(std::filesystem::remove(yamlPath));
        REQUIRE(std::filesystem::create_directory(yamlPath));
        expectedCode = Error::Code::IoError;
      }

#ifdef _WIN32
      SECTION("a native read error interrupts rereading the preview bytes")
      {
        lockPtr = lockImportByte(yamlPath, kFileBytes / 2);
        expectedCode = Error::Code::IoError;
      }

      SECTION("a native read error interrupts the EOF check after all preview bytes")
      {
        // Put a real byte at the probe offset; a lock beyond physical EOF need not fail a read.
        auto yaml = std::ofstream{yamlPath, std::ios::binary | std::ios::app};
        yaml.put('\n');
        yaml.close();
        REQUIRE(yaml.good());
        lockPtr = lockImportByte(yamlPath, kFileBytes);
        expectedCode = Error::Code::IoError;
      }
#endif

      bool published = false;
      auto const sub = changes.onChanged([&published](LibraryChangeSet const&) { published = true; });
      auto res = runQueuedTask(runtime, executor, jobs.applyLibraryImportPlanAsync(std::move(*planRes)));

      REQUIRE_FALSE(res);
      CHECK(res.error().code == expectedCode);
      CHECK_FALSE(published);
      auto const read = storage.readTransaction();
      CHECK(storage.libraryRevision(read) == initialRevision);
      CHECK_FALSE(storage.manifest().reader(read).get("imported.flac"));
      auto const optExisting = storage.tracks().reader(read).get(existingTrackId);
      REQUIRE(optExisting);
      CHECK(optExisting->metadata().title() == "Existing");
    }

    SECTION("a changed target revision takes precedence over a missing source")
    {
      auto deleteRes = runQueuedTask(runtime, executor, runtimeFixture.commands().deleteTrackAsync(existingTrackId));
      INFO((deleteRes ? "target changed" : deleteRes.error().message));
      REQUIRE(deleteRes);
      REQUIRE(std::filesystem::remove(yamlPath));
      auto res = runQueuedTask(runtime, executor, jobs.applyLibraryImportPlanAsync(std::move(*planRes)));

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::Conflict);
    }
  }

  TEST_CASE("LibraryJobs - import plans reject a different runtime over the same library")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const yamlPath = libraryFixture.root() / "import.yaml";
    writeImportPayload(yamlPath, "Prepared");
    auto optPlan = std::optional<LibraryImportPlan>{};

    {
      auto executor = QueuedExecutor{};
      auto changes = makeLibraryChanges(executor, libraryFixture.library());
      auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
      auto& runtime = runtimeFixture.runtime();
      auto res = runQueuedTask(
        runtime, executor, runtimeFixture.jobs().prepareLibraryImportAsync(yamlPath, ImportMode::Restore));

      REQUIRE(res);
      optPlan.emplace(std::move(*res));
    }

    auto otherExecutor = QueuedExecutor{};
    auto otherChanges = makeLibraryChanges(otherExecutor, libraryFixture.library());
    auto otherFixture = LibraryCommandsFixture{libraryFixture.library(), otherChanges, otherExecutor};
    auto& otherRuntime = otherFixture.runtime();
    auto res =
      runQueuedTask(otherRuntime, otherExecutor, otherFixture.jobs().applyLibraryImportPlanAsync(std::move(*optPlan)));

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::Conflict);
  }

  TEST_CASE("LibraryJobs - import preparation enforces the alias copy ceilings")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const existingTrackId =
      libraryFixture.addTrack(library::test::TrackSpec{.title = "Existing", .uri = "existing.flac"});
    auto& storage = libraryFixture.library();
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, storage);
    auto runtimeFixture = LibraryCommandsFixture{storage, changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();
    auto const& library = runtimeFixture.library();
    auto const yamlPath = libraryFixture.root() / "import.yaml";
    auto const initialRevision = storage.libraryRevision(storage.readTransaction());
    auto publishedRevisions = std::vector<std::uint64_t>{};
    auto const changeSub = changes.onChanged([&publishedRevisions](LibraryChangeSet const& change)
                                             { publishedRevisions.push_back(change.libraryRevision); });
    auto const writePayload = [&yamlPath](std::size_t references, std::string_view lastArtistYaml)
    {
      constexpr auto kTitleBytes = std::size_t{32} * 1024;
      auto output = std::ofstream{yamlPath};
      output << "version: 1\n"
                "export-mode: full\n"
                "library:\n"
                "  resources: []\n"
                "  tracks:\n"
                "    - uri: source.flac\n"
                "      title: &shared '"
             << std::string(kTitleBytes, 'a')
             << "'\n"
                "      artist: &initial A\n";

      for (std::size_t index = 0; index < references; ++index)
      {
        output << "    - uri: copy-" << index << ".flac\n"
               << "      title: *shared\n";

        if (index + 1 == references)
        {
          output << "      artist: " << lastArtistYaml << '\n';
        }
      }

      output << "  lists: []\n";
      output.close();
      REQUIRE(output.good());
    };

    auto const checkUnchanged = [&]
    {
      CHECK(library.authoringAvailability().state == LibraryAuthoringState::Available);
      CHECK(publishedRevisions.empty());
      auto const read = storage.readTransaction();
      CHECK(storage.libraryRevision(read) == initialRevision);
      auto const manifest = storage.manifest().reader(read);
      auto it = manifest.begin();
      REQUIRE(it != manifest.end());
      auto const [uri, file] = *it;
      CHECK(uri == "existing.flac");
      CHECK(file.trackId() == existingTrackId);
      ++it;
      CHECK(it == manifest.end());
      auto const tracks = storage.tracks().reader(read);
      CHECK(tracks.entryCount() == 1);
      auto const optExisting = tracks.get(existingTrackId);
      REQUIRE(optExisting);
      CHECK(optExisting->metadata().title() == "Existing");
    };

    auto const expectPreview = [&](std::size_t expectedTracks)
    {
      auto const previewRes =
        runQueuedTask(runtime, executor, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Restore));

      INFO((previewRes ? "import prepared" : previewRes.error().message));
      REQUIRE(previewRes);
      CHECK(previewRes->report().tracksCreated == expectedTracks);
      checkUnchanged();
    };
    auto const expectBudgetRejection = [&]
    {
      auto const rejectedRes =
        runQueuedTask(runtime, executor, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Restore));

      REQUIRE_FALSE(rejectedRes);
      INFO(rejectedRes.error().message);
      CHECK(rejectedRes.error().code == Error::Code::FormatRejected);
      CHECK(rejectedRes.error().message.contains("alias expansion exceeds the copy budget"));
      checkUnchanged();
    };

    // These independent 32 KiB title references consume exactly 8 MiB of copy credits.
    constexpr std::size_t kTitleReferencesAtLimit = 256;

    SECTION("exactly 8 MiB of copied scalar bytes is accepted")
    {
      writePayload(kTitleReferencesAtLimit, "A");
      expectPreview(257);
    }

    SECTION("one more copied scalar byte is rejected and a smaller retry is accepted")
    {
      // The artist has the same value as the literal above, but this reference copies one byte.
      writePayload(kTitleReferencesAtLimit, "*initial");
      expectBudgetRejection();
      writePayload(1, "*initial");
      expectPreview(2);
    }

    SECTION("65,536 copied nodes are accepted, one more is rejected, and an exact retry succeeds")
    {
      // Each of 256 independent aliases copies one sequence and its 255 tag nodes.
      auto tags = std::string{"[Tag0"};

      for (std::size_t tag = 1; tag < 255; ++tag)
      {
        tags += std::format(", Tag{}", tag);
      }

      tags += ']';

      auto const writeNodePayload = [&](std::string_view lastTitleYaml)
      {
        auto output = std::ofstream{yamlPath};
        output << "version: 1\nexport-mode: metadata\nlibrary:\n  tracks:\n";

        for (std::size_t pair = 0; pair < 256; ++pair)
        {
          output << "    - uri: Album-" << pair << "/a.flac\n"
                 << "      tags: &pair" << pair << ' ' << tags << '\n';

          if (pair == 255)
          {
            output << "      title: &last Title\n";
          }

          output << "    - uri: Album-" << pair << "/b.flac\n"
                 << "      tags: *pair" << pair << '\n';
        }

        output << "      title: " << lastTitleYaml << "\n  lists: []\n";
        output.close();
        REQUIRE(output.good());
      };

      writeNodePayload("Title");
      expectPreview(512);
      // Same input length and resolved title, but the alias spends one additional node.
      writeNodePayload("*last");
      expectBudgetRejection();
      writeNodePayload("Title");
      expectPreview(512);
    }
  }

  TEST_CASE("LibraryJobs - cancelled import preparation never enters maintenance", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& runtimeLibrary = runtimeFixture.library();
    auto const yamlPath = libraryFixture.root() / "import.yaml";
    writeImportPayload(yamlPath, "Prepared");
    auto stopSource = std::stop_source{};

    SECTION("before start")
    {
      REQUIRE(stopSource.request_stop());
      auto future = runtime.spawn(
        runtimeFixture.jobs().prepareLibraryImportAsync(yamlPath, ImportMode::Restore, stopSource.get_token()));
      CHECK_THROWS_AS(std::ignore = future.get(), async::OperationCancelled);
    }

    SECTION("while callback admission is suspended")
    {
      auto completedPtr = std::make_shared<std::atomic_bool>(false);
      auto future = spawnFuture(
        runtime,
        runtimeFixture.jobs().prepareLibraryImportAsync(yamlPath, ImportMode::Restore, stopSource.get_token()),
        completedPtr);
      executor.checkQueued();

      REQUIRE(stopSource.request_stop());
      REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
      CHECK_THROWS_AS(std::ignore = future.get(), async::OperationCancelled);
    }

    CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
  }

  TEST_CASE("LibraryJobs - import preview cancellation finishes maintenance on the callback owner", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& runtimeLibrary = runtimeFixture.library();
    auto const yamlPath = libraryFixture.root() / "import.yaml";
    writeImportPayload(yamlPath, "Prepared");
    auto stopSource = std::stop_source{};
    auto observed = std::vector<LibraryAuthoringState>{};
    auto const availabilitySubscription = runtimeLibrary.onAuthoringAvailabilityChanged(
      [&](LibraryAuthoringAvailability const& availability) noexcept
      {
        observed.push_back(availability.state);

        if (availability.state == LibraryAuthoringState::Maintenance)
        {
          std::ignore = stopSource.request_stop();
        }
      });
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future = spawnFuture(
      runtime,
      runtimeFixture.jobs().prepareLibraryImportAsync(yamlPath, ImportMode::Restore, stopSource.get_token()),
      completedPtr);

    REQUIRE(executor.tryDrainUntil([&] { return isReady(completedPtr); }));
    CHECK_THROWS_AS(std::ignore = future.get(), async::OperationCancelled);
    CHECK(observed == std::vector{LibraryAuthoringState::Maintenance, LibraryAuthoringState::Available});
    CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
  }

  TEST_CASE("LibraryJobs - caller stop before worker admission leaves the prepared restore unapplied", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const existingTrackId =
      libraryFixture.addTrack(library::test::TrackSpec{.title = "Existing", .uri = "existing.flac"});
    auto& storage = libraryFixture.library();
    auto executor = QueuedExecutor{};
    auto stopSource = std::stop_source{};
    auto changes = makeLibraryChanges(executor, storage);
    auto runtimeFixture = LibraryCommandsFixture{storage, changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& library = runtimeFixture.library();
    auto& jobs = runtimeFixture.jobs();
    auto const yamlPath = libraryFixture.root() / "import.yaml";
    writeImportPayload(yamlPath, "Restored");
    auto planRes = runQueuedTask(runtime, executor, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Restore));
    REQUIRE(planRes);
    auto const initialRevision = storage.libraryRevision(storage.readTransaction());

    auto publishedRevisions = std::vector<std::uint64_t>{};
    auto const changeSub = changes.onChanged([&publishedRevisions](LibraryChangeSet const& change)
                                             { publishedRevisions.push_back(change.libraryRevision); });
    auto const availabilitySub = library.onAuthoringAvailabilityChanged(
      [&stopSource](LibraryAuthoringAvailability const& availability)
      {
        if (availability.state == LibraryAuthoringState::Maintenance)
        {
          std::ignore = stopSource.request_stop();
        }
      });
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future =
      spawnFuture(runtime, jobs.applyLibraryImportPlanAsync(std::move(*planRes), stopSource.get_token()), completedPtr);

    REQUIRE(executor.tryDrainUntil([&] { return isReady(completedPtr); }));
    CHECK(stopSource.stop_requested());
    CHECK_THROWS_AS(std::ignore = future.get(), async::OperationCancelled);
    CHECK(library.authoringAvailability().state == LibraryAuthoringState::Available);
    CHECK(publishedRevisions.empty());
    auto const read = storage.readTransaction();
    CHECK(storage.libraryRevision(read) == initialRevision);
    CHECK_FALSE(storage.manifest().reader(read).get("imported.flac"));
    auto const optExisting = storage.tracks().reader(read).get(existingTrackId);
    REQUIRE(optExisting);
    CHECK(optExisting->metadata().title() == "Existing");
  }

  TEST_CASE("LibraryJobs - cancellation after import commit preserves mandatory completion", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& runtimeLibrary = runtimeFixture.library();
    auto& jobs = runtimeFixture.jobs();
    auto const yamlPath = libraryFixture.root() / "import.yaml";
    writeImportPayload(yamlPath, "Committed");
    auto prepareCompletedPtr = std::make_shared<std::atomic_bool>(false);
    auto prepareFuture =
      spawnFuture(runtime, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Restore), prepareCompletedPtr);

    REQUIRE(executor.tryDrainUntil([&prepareCompletedPtr] { return isReady(prepareCompletedPtr); }));
    auto planRes = prepareFuture.get();
    REQUIRE(planRes);
    executor.drain();
    REQUIRE(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);

    auto committed = AsyncTestState<bool>::create(false);
    auto const changeSubscription =
      changes.onChanged([committed](LibraryChangeSet const&) noexcept { committed.set(true); });
    auto stopSource = std::stop_source{};
    auto applyCompletedPtr = std::make_shared<std::atomic_bool>(false);
    auto applyFuture = spawnFuture(
      runtime, jobs.applyLibraryImportPlanAsync(std::move(*planRes), stopSource.get_token()), applyCompletedPtr);

    REQUIRE(executor.tryDrainUntil([&committed] { return committed.load(); }));
    REQUIRE(stopSource.request_stop());
    REQUIRE(executor.tryDrainUntil([&applyCompletedPtr] { return isReady(applyCompletedPtr); }));
    auto res = applyFuture.get();

    REQUIRE(res);
    CHECK(res->tracksCreated == 1);
    executor.drain();
    CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
  }

  TEST_CASE("LibraryJobs - a refused export leaves the writer lease exclusive", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto& storage = libraryFixture.library();
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, storage);
    auto runtimeFixture = LibraryCommandsFixture{storage, changes, executor};
    auto const target = storage.databasePath() / ".aobus-writer.lock";
    auto const res = runQueuedTask(
      runtimeFixture.runtime(), executor, runtimeFixture.jobs().exportLibraryAsync(target, ExportMode::Full));
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    auto const writerRes = library::WritableMusicLibrary::acquire(storage);
    REQUIRE_FALSE(writerRes);
    CHECK(writerRes.error().code == Error::Code::Conflict);
  }

  TEST_CASE("LibraryJobs - export reports successful replacement when a finished observer requests stop",
            "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    std::ignore = libraryFixture.addTrack(library::test::TrackSpec{.title = "Exported", .uri = "exported.flac"});
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();
    auto const controlPath = libraryFixture.root() / "control.yaml";
    auto const backupPath = libraryFixture.root() / "backup.yaml";
    auto const previous = std::string{"# previous backup"};
    std::ofstream{backupPath} << previous;
    REQUIRE(ao::test::readFile(backupPath) == previous);
    REQUIRE(runQueuedTask(runtime, executor, jobs.exportLibraryAsync(controlPath, ExportMode::Full)));
    auto const expected = ao::test::readFile(controlPath);
    REQUIRE(expected.contains("Exported"));

    auto stopSource = std::stop_source{};
    std::int32_t finishedCount = 0;
    auto bytesAtFinish = std::string{};
    auto const finishedSub = jobs.onProgressFinished(
      [&](LibraryTaskProgressFinished const&)
      {
        ++finishedCount;
        bytesAtFinish = ao::test::readFile(backupPath);
        std::ignore = stopSource.request_stop();
      });
    auto const res =
      runQueuedTask(runtime, executor, jobs.exportLibraryAsync(backupPath, ExportMode::Full, stopSource.get_token()));

    CHECK(res.has_value());
    CHECK(stopSource.stop_requested());
    CHECK(finishedCount == 1);
    CHECK(bytesAtFinish == expected);
    CHECK(ao::test::readFile(backupPath) == expected);
  }

  TEST_CASE("LibraryJobs - export reports IoError when a finished observer requests stop", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();
    auto const outputDir = libraryFixture.root() / "exports";
    REQUIRE(std::filesystem::create_directory(outputDir));
    auto const target = outputDir / "backup.yaml";
    auto const previous = std::string{"# previous backup"};
    std::ofstream{target} << previous;
    REQUIRE(ao::test::readFile(target) == previous);
    auto const denied = ao::test::ScopedDirectoryAccessGuard{outputDir, ao::test::DeniedDirectoryAccess::Write};

    if (!denied.isEffective())
    {
      SKIP("the current process bypasses directory write restrictions");
    }

    REQUIRE(validateLibraryExportDestination(libraryFixture.library(), target));
    auto const controlRes = runQueuedTask(runtime, executor, jobs.exportLibraryAsync(target, ExportMode::Full));
    REQUIRE_FALSE(controlRes);
    CHECK(controlRes.error().code == Error::Code::IoError);
    REQUIRE(ao::test::readFile(target) == previous);

    auto stopSource = std::stop_source{};
    std::int32_t finishedCount = 0;
    auto const finishedSub = jobs.onProgressFinished(
      [&](LibraryTaskProgressFinished const&) noexcept
      {
        ++finishedCount;
        std::ignore = stopSource.request_stop();
      });
    auto const res =
      runQueuedTask(runtime, executor, jobs.exportLibraryAsync(target, ExportMode::Full, stopSource.get_token()));

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
    CHECK(stopSource.stop_requested());
    CHECK(finishedCount == 1);
    CHECK(ao::test::readFile(target) == previous);

    for (auto const& entry : std::filesystem::directory_iterator{outputDir})
    {
      CHECK(entry.path() == target);
    }
  }

  TEST_CASE("LibraryJobs - YAML transfers publish coarse progress and one terminal pulse")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();
    auto events = std::vector<LibraryTaskProgressUpdated>{};
    auto finishedEvents = std::vector<LibraryTaskProgressFinished>{};
    auto const progressSubscription =
      jobs.onProgress([&events](LibraryTaskProgressUpdated const& event) noexcept { events.push_back(event); });
    auto const finishedSubscription = jobs.onProgressFinished(
      [&finishedEvents](LibraryTaskProgressFinished const& event) noexcept { finishedEvents.push_back(event); });
    auto const importPath = libraryFixture.root() / utility::pathFromUtf8("\xE5\xA4\x87\xE4\xBB\xBD.yaml");
    auto const exportPath = libraryFixture.root() / utility::pathFromUtf8("\xE5\xAF\xBC\xE5\x87\xBA.yaml");
    writeImportPayload(importPath, "Prepared");

    auto planRes = runQueuedTask(runtime, executor, jobs.prepareLibraryImportAsync(importPath, ImportMode::Merge));
    executor.drain();

    REQUIRE(planRes);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == LibraryTaskProgressKind::PreparingImport);
    CHECK(events[0].subject == "\xE5\xA4\x87\xE4\xBB\xBD.yaml");
    CHECK(events[0].fraction == 0.0);
    REQUIRE(finishedEvents.size() == 1);
    CHECK(events[0].id != kInvalidLibraryTaskProgressId);
    CHECK(finishedEvents[0].id == events[0].id);
    auto const preparationId = events[0].id;

    events.clear();
    auto importRes = runQueuedTask(runtime, executor, jobs.applyLibraryImportPlanAsync(std::move(*planRes)));
    executor.drain();

    REQUIRE(importRes);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == LibraryTaskProgressKind::Importing);
    CHECK(events[0].subject == "\xE5\xA4\x87\xE4\xBB\xBD.yaml");
    REQUIRE(finishedEvents.size() == 2);
    CHECK(events[0].id != preparationId);
    CHECK(finishedEvents[1].id == events[0].id);
    auto const importId = events[0].id;

    events.clear();
    auto exportRes = runQueuedTask(runtime, executor, jobs.exportLibraryAsync(exportPath, ExportMode::Full));
    executor.drain();

    REQUIRE(exportRes);
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == LibraryTaskProgressKind::Exporting);
    CHECK(events[0].subject == "\xE5\xAF\xBC\xE5\x87\xBA.yaml");
    REQUIRE(finishedEvents.size() == 3);
    CHECK(events[0].id != importId);
    CHECK(finishedEvents[2].id == events[0].id);
    CHECK(std::filesystem::exists(exportPath));
  }

  TEST_CASE("LibraryJobs - buildScanPlanAsync succeeds")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();
    std::int32_t progressFinishedCount = 0;
    auto const progressFinishedSub = jobs.onProgressFinished(
      [&progressFinishedCount](LibraryTaskProgressFinished const&) noexcept { ++progressFinishedCount; });

    auto const res = runQueuedTask(runtime, executor, jobs.buildScanPlanAsync());

    REQUIRE(res);
    CHECK(progressFinishedCount == 1);
  }

  TEST_CASE("LibraryJobs - pre-admission cancellation publishes no progress conversation", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& runtimeLibrary = runtimeFixture.library();
    auto& jobs = runtimeFixture.jobs();
    std::int32_t progressCount = 0;
    std::int32_t progressFinishedCount = 0;
    std::int32_t availabilityCount = 0;
    auto const progressSubscription =
      jobs.onProgress([&progressCount](LibraryTaskProgressUpdated const&) noexcept { ++progressCount; });
    auto const progressFinishedSubscription = jobs.onProgressFinished(
      [&progressFinishedCount](LibraryTaskProgressFinished const&) noexcept { ++progressFinishedCount; });
    auto const availabilitySubscription = runtimeLibrary.onAuthoringAvailabilityChanged(
      [&availabilityCount](LibraryAuthoringAvailability const&) noexcept { ++availabilityCount; });
    auto stopSource = std::stop_source{};
    REQUIRE(stopSource.request_stop());
    auto completedPtr = std::make_shared<std::atomic_bool>(false);

    SECTION("scan plan build")
    {
      auto future = spawnFuture(runtime, jobs.buildScanPlanAsync(stopSource.get_token()), completedPtr);

      REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
      CHECK(progressCount == 0);
      CHECK(progressFinishedCount == 0);
      CHECK(availabilityCount == 0);
      CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
      requireCancellation(future);
    }

    SECTION("scan plan apply")
    {
      auto planRes = LibraryScan{libraryFixture.library()}.buildPlan();
      REQUIRE(planRes);
      auto future =
        spawnFuture(runtime, jobs.applyScanPlanAsync(std::move(*planRes), {}, stopSource.get_token()), completedPtr);

      REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
      CHECK(progressCount == 0);
      CHECK(progressFinishedCount == 0);
      CHECK(availabilityCount == 0);
      CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
      requireCancellation(future);
    }

    SECTION("audio identity backfill")
    {
      auto future = spawnFuture(runtime, jobs.backfillAudioIdentityAsync(stopSource.get_token()), completedPtr);

      REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
      CHECK(progressCount == 0);
      CHECK(progressFinishedCount == 0);
      CHECK(availabilityCount == 0);
      CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
      requireCancellation(future);
    }

    SECTION("import preview")
    {
      auto const yamlPath = libraryFixture.root() / "import.yaml";
      writeImportPayload(yamlPath, "Prepared");
      auto future = spawnFuture(
        runtime, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Merge, stopSource.get_token()), completedPtr);

      REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
      CHECK(progressCount == 0);
      CHECK(progressFinishedCount == 0);
      CHECK(availabilityCount == 0);
      CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
      requireCancellation(future);
    }

    SECTION("import apply")
    {
      auto const yamlPath = libraryFixture.root() / "import.yaml";
      writeImportPayload(yamlPath, "Prepared");
      auto planRes = runQueuedTask(runtime, executor, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Merge));
      REQUIRE(planRes);
      executor.drain();
      progressCount = 0;
      progressFinishedCount = 0;
      availabilityCount = 0;
      auto future = spawnFuture(
        runtime, jobs.applyLibraryImportPlanAsync(std::move(*planRes), stopSource.get_token()), completedPtr);

      REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
      CHECK(progressCount == 0);
      CHECK(progressFinishedCount == 0);
      CHECK(availabilityCount == 0);
      CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
      requireCancellation(future);
    }

    SECTION("export")
    {
      auto future = spawnFuture(
        runtime,
        jobs.exportLibraryAsync(libraryFixture.root() / "export.yaml", ExportMode::Full, stopSource.get_token()),
        completedPtr);

      REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
      CHECK(progressCount == 0);
      CHECK(progressFinishedCount == 0);
      CHECK(availabilityCount == 0);
      CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
      requireCancellation(future);
    }
  }

  TEST_CASE("LibraryJobs - scan plan preserves UTF-8 filenames")
  {
    auto const expected = std::string{"\xE8\xAA\xB0\xE3\x81\x8B\xE3\x80\x81\xE6\xB5\xB7\xE3\x82\x92\xE3\x80\x82.flac"};
    auto libraryFixture = MusicLibraryFixture{};
    std::filesystem::copy_file(
      audio::test::requireAudioFixture("basic_metadata.flac"), libraryFixture.root() / utility::pathFromUtf8(expected));
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();

    // Scanning progress is phase-coalesced, so a later path under the same
    // music root may replace this filename before callback delivery. The scan
    // plan is the durable per-file result and therefore owns this assertion.
    auto const res = runQueuedTask(runtime, executor, jobs.buildScanPlanAsync());

    REQUIRE(res);
    REQUIRE(res->size() == 1);
    CHECK(res->items().front().uri == expected);
  }

  TEST_CASE("LibraryJobs - applyScanPlanAsync succeeds with empty plan")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto observed = std::vector<LibraryChangeSet>{};
    auto const changedSubscription =
      changes.onChanged([&observed](LibraryChangeSet const& changeSet) noexcept { observed.push_back(changeSet); });
    auto& jobs = runtimeFixture.jobs();

    auto plan = LibraryScan{libraryFixture.library()}.buildPlan().value();
    auto const res = runQueuedTask(runtime, executor, jobs.applyScanPlanAsync(std::move(plan)));

    REQUIRE(res);
    CHECK(res->insertedIds.empty());
    CHECK(res->mutatedIds.empty());
    CHECK(res->relinkedIds.empty());
    CHECK(res->failureCount == 0);
    CHECK(res->libraryRevision == 0);
    CHECK(observed.empty());
    auto const transaction = libraryFixture.library().readTransaction();
    CHECK(libraryFixture.library().libraryRevision(transaction) == 0);
  }

  TEST_CASE("LibraryJobs - a scan that finds a file missing publishes its Track as mutated")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    std::filesystem::copy_file(sourceFile, libraryFixture.root() / "song.flac");
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();
    auto const importRes = runQueuedTask(
      runtime, executor, jobs.applyScanPlanAsync(LibraryScan{libraryFixture.library()}.buildPlan().value()));
    REQUIRE(importRes);
    REQUIRE(importRes->insertedIds.size() == 1);
    auto observed = std::vector<LibraryChangeSet>{};
    auto const changedSubscription =
      changes.onChanged([&observed](LibraryChangeSet const& changeSet) noexcept { observed.push_back(changeSet); });
    std::filesystem::remove(libraryFixture.root() / "song.flac");

    auto const res = runQueuedTask(
      runtime, executor, jobs.applyScanPlanAsync(LibraryScan{libraryFixture.library()}.buildPlan().value()));

    REQUIRE(res);
    CHECK(res->missingCount == 1);
    CHECK(res->statusChangedIds == importRes->insertedIds);
    CHECK(res->mutatedIds.empty());
    REQUIRE(observed.size() == 1);
    CHECK(observed.front().tracksMutated == importRes->insertedIds);
    CHECK(observed.front().tracksInserted.empty());
    CHECK(observed.front().tracksDeleted.empty());

    // The file is already recorded as missing, so a repeated scan commits nothing.
    auto const repeatedRes = runQueuedTask(
      runtime, executor, jobs.applyScanPlanAsync(LibraryScan{libraryFixture.library()}.buildPlan().value()));
    REQUIRE(repeatedRes);
    CHECK(repeatedRes->statusChangedIds.empty());
    CHECK(observed.size() == 1);
  }

  TEST_CASE("LibraryJobs - applyScanPlanAsync can defer new audio identity")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    std::filesystem::copy_file(sourceFile, libraryFixture.root() / "song.flac");

    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();

    auto scanService = LibraryScan{libraryFixture.library()};
    auto plan = scanService.buildPlan().value();
    REQUIRE(plan.count(ScanClassification::New) == 1);

    auto const res = runQueuedTask(
      runtime,
      executor,
      jobs.applyScanPlanAsync(std::move(plan), ScanApplyOptions{.audioIdentityPolicy = AudioIdentityPolicy::DeferNew}));

    REQUIRE(res);
    REQUIRE(res->insertedIds.size() == 1);
    auto const transaction = libraryFixture.library().readTransaction();
    auto optManifest = libraryFixture.library().manifest().reader(transaction).get("song.flac");
    REQUIRE(optManifest);
    CHECK_FALSE(library::hasAudioIdentity(optManifest->audioPayloadLength(), optManifest->audioSignature()));
  }

  TEST_CASE("LibraryJobs - scan preparation permits unrelated interactive authoring", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const authoringTarget = libraryFixture.addTrack("Before");
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    std::filesystem::copy_file(sourceFile, libraryFixture.root() / "song.flac");
    auto scanService = LibraryScan{libraryFixture.library()};
    auto planRes = scanService.buildPlan();
    REQUIRE(planRes);

    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& runtimeLibrary = runtimeFixture.library();
    auto bindingRes = runtimeLibrary.bindTrackTargets(std::array{authoringTarget});
    REQUIRE(bindingRes);
    auto preparationStarted = AsyncTestState<bool>::create(false);
    auto releasePreparation = AsyncBarrier{};
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future = spawnFuture(
      runtime,
      runtimeFixture.jobs().applyScanPlanAsync(std::move(*planRes),
                                               {},
                                               {},
                                               [&preparationStarted, &releasePreparation](ScanApplyProgress const&)
                                               {
                                                 if (!preparationStarted.load())
                                                 {
                                                   preparationStarted.set(true);
                                                   releasePreparation.wait();
                                                 }
                                               }),
      completedPtr);

    auto const startedInTime = executor.tryDrainUntil([&preparationStarted] { return preparationStarted.load(); });

    if (startedInTime)
    {
      auto const availability = runtimeLibrary.authoringAvailability();
      CHECK(availability.state == LibraryAuthoringState::Available);

      auto authoringRes = runQueuedTask(
        runtime,
        executor,
        runtimeFixture.commands().updateMetadataAsync(*bindingRes, MetadataPatch{.optTitle = "Edited during scan"}));
      CHECK(authoringRes);

      if (authoringRes)
      {
        CHECK(authoringRes->status == AuthoringStatus::Applied);
      }

      executor.drain();

      auto listRes = runQueuedTask(
        runtime, executor, runtimeFixture.commands().createListAsync(ListDraft{.name = "Created during scan"}));
      CHECK(listRes);

      auto overlapCompletedPtr = std::make_shared<std::atomic_bool>(false);
      auto overlapFuture =
        spawnFuture(runtime, runtimeFixture.jobs().backfillAudioIdentityAsync(), overlapCompletedPtr);
      auto const overlapCompleted =
        executor.tryDrainUntil([&overlapCompletedPtr] { return isReady(overlapCompletedPtr); });
      CHECK(overlapCompleted);

      if (overlapCompleted)
      {
        auto overlapRes = overlapFuture.get();
        CHECK_FALSE(overlapRes);

        if (!overlapRes)
        {
          CHECK(overlapRes.error().code == Error::Code::ResourceBusy);
        }
      }
    }

    releasePreparation.release();
    REQUIRE(startedInTime);
    REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
    auto res = future.get();
    REQUIRE(res);
    REQUIRE(res->insertedIds.size() == 1);
    CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
    {
      auto const transaction = libraryFixture.library().readTransaction();
      auto const optTrack = libraryFixture.library().tracks().reader(transaction).get(authoringTarget);
      REQUIRE(optTrack);
      CHECK(optTrack->metadata().title() == "Edited during scan");
    }

    auto postScanBindingRes = runtimeLibrary.bindTrackTargets(std::array{authoringTarget});
    REQUIRE(postScanBindingRes);
    auto postScanAuthoringRes = runQueuedTask(runtime,
                                              executor,
                                              runtimeFixture.commands().updateMetadataAsync(
                                                *postScanBindingRes, MetadataPatch{.optTitle = "Edited after scan"}));
    REQUIRE(postScanAuthoringRes);
    CHECK(postScanAuthoringRes->status == AuthoringStatus::Applied);
  }

  TEST_CASE("LibraryJobs - backfillAudioIdentityAsync fills pending rows")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    std::filesystem::copy_file(sourceFile, libraryFixture.root() / "song.flac");

    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();

    auto scanService = LibraryScan{libraryFixture.library()};
    auto plan = scanService.buildPlan().value();
    auto const applyRes = runQueuedTask(
      runtime,
      executor,
      jobs.applyScanPlanAsync(std::move(plan), ScanApplyOptions{.audioIdentityPolicy = AudioIdentityPolicy::DeferNew}));
    REQUIRE(applyRes);

    auto const backfillRes = runQueuedTask(runtime, executor, jobs.backfillAudioIdentityAsync());

    REQUIRE(backfillRes);
    CHECK(backfillRes->completedCount == 1);
    CHECK(backfillRes->skippedCount == 0);
    CHECK(backfillRes->failureCount == 0);

    auto const transaction = libraryFixture.library().readTransaction();
    auto optManifest = libraryFixture.library().manifest().reader(transaction).get("song.flac");
    REQUIRE(optManifest);
    CHECK(library::hasAudioIdentity(optManifest->audioPayloadLength(), optManifest->audioSignature()));
  }

  TEST_CASE("LibraryJobs - applyScanPlanAsync reports progress while applying plan")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    auto const firstFile =
      libraryFixture.root() /
      utility::pathFromUtf8("\xE8\xAA\xB0\xE3\x81\x8B\xE3\x80\x81\xE6\xB5\xB7\xE3\x82\x92\xE3\x80\x82.flac");
    auto const secondFile = libraryFixture.root() / "second.flac";
    std::filesystem::copy_file(sourceFile, firstFile);
    std::filesystem::copy_file(sourceFile, secondFile);
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();

    auto progressEvents = std::vector<LibraryTaskProgressUpdated>{};
    auto const sub = jobs.onProgress([&](auto const& ev) noexcept { progressEvents.push_back(ev); });
    auto plan = LibraryScan{libraryFixture.library()}.buildPlan().value();
    auto expectedNames = std::vector<std::string>{};
    std::int32_t failureCallbackCount = 0;

    for (auto const& item : plan.items())
    {
      expectedNames.push_back(utility::pathToUtf8(item.fullPath.filename()));
    }

    std::filesystem::remove(firstFile);
    std::filesystem::remove(secondFile);

    auto const res = runQueuedTask(
      runtime,
      executor,
      jobs.applyScanPlanAsync(
        std::move(plan), {}, {}, {}, [&failureCallbackCount](ScanFailure const&) { ++failureCallbackCount; }));

    REQUIRE(res);
    CHECK(res->insertedIds.empty());
    CHECK(res->mutatedIds.empty());
    CHECK(res->relinkedIds.empty());
    CHECK(res->failureCount == 2);
    CHECK(failureCallbackCount == 2);

    REQUIRE(expectedNames.size() == 2);
    REQUIRE_FALSE(progressEvents.empty());
    CHECK(progressEvents.size() <= expectedNames.size());
    CHECK(progressEvents.back().kind == LibraryTaskProgressKind::Updating);
    CHECK(progressEvents.back().subject == expectedNames.back());
    CHECK(progressEvents.back().fraction == 0.5);

    for (auto const& event : progressEvents)
    {
      CHECK(event.fraction >= 0.0);
      CHECK(event.fraction <= 1.0);
      CHECK_FALSE(event.subject.empty());
    }
  }

  TEST_CASE("LibraryJobs - scan progress coalesces while callback delivery is backlogged", "[concurrency]")
  {
    constexpr std::size_t kFileCount = 64;
    auto libraryFixture = MusicLibraryFixture{};
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");

    for (std::size_t index = 0; index < kFileCount; ++index)
    {
      std::filesystem::copy_file(sourceFile, libraryFixture.root() / std::format("track-{:02}.flac", index));
    }

    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();
    auto plan = LibraryScan{libraryFixture.library()}.buildPlan().value();
    REQUIRE(plan.size() == kFileCount);
    auto const expectedLastSubject = utility::pathToUtf8(plan.items().back().fullPath.filename());

    for (auto const& item : plan.items())
    {
      std::filesystem::remove(item.fullPath);
    }

    auto progressEvents = std::vector<LibraryTaskProgressUpdated>{};
    auto eventOrder = std::vector<std::string>{};
    auto const progressSubscription = jobs.onProgress(
      [&progressEvents, &eventOrder](LibraryTaskProgressUpdated const& event)
      {
        progressEvents.push_back(event);
        eventOrder.emplace_back("progress");
      });
    auto const finishedSubscription = jobs.onProgressFinished([&eventOrder](LibraryTaskProgressFinished const&)
                                                              { eventOrder.emplace_back("finished"); });
    auto const firstProgressEntered = AsyncTestState<bool>::create(false);
    auto const progressCount = AsyncTestState<std::size_t>::create(0);
    auto firstProgressRelease = AsyncBarrier{};
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future = spawnFuture(
      runtime,
      jobs.applyScanPlanAsync(std::move(plan),
                              {},
                              {},
                              [firstProgressEntered, progressCount, &firstProgressRelease](ScanApplyProgress const&)
                              {
                                if (progressCount.increment() == 1)
                                {
                                  firstProgressEntered.set(true);
                                  firstProgressRelease.wait();
                                }
                              }),
      completedPtr);

    REQUIRE(executor.tryDrainUntil([firstProgressEntered] { return firstProgressEntered.load(); }));
    firstProgressRelease.release();
    REQUIRE(progressCount.tryWaitUntil(kFileCount));

    // One progress delivery may already have run before the worker barrier;
    // the remaining burst owns at most one queued delivery plus its completion.
    CHECK(executor.queuedCount() <= 2);
    REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
    auto const res = future.get();
    executor.drain();

    REQUIRE(res);
    CHECK(std::cmp_equal(res->failureCount, kFileCount));
    REQUIRE_FALSE(progressEvents.empty());
    CHECK(progressEvents.size() <= 2);
    CHECK(progressEvents.back().subject == expectedLastSubject);
    CHECK(progressEvents.back().fraction == static_cast<double>(kFileCount - 1) / static_cast<double>(kFileCount));
    REQUIRE_FALSE(eventOrder.empty());
    CHECK(eventOrder.back() == "finished");
  }

  TEST_CASE("LibraryJobs - fingerprint progress coalesces only before delivery", "[concurrency]")
  {
    bool const deliverInitial = GENERATE(false, true);
    CAPTURE(deliverInitial);
    auto libraryFixture = MusicLibraryFixture{};
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    std::filesystem::copy_file(sourceFile, libraryFixture.root() / "song.flac");
    auto const updatingEntered = AsyncTestState<bool>::create(false);
    auto const initialEntered = AsyncTestState<bool>::create(false);
    auto const finalEntered = AsyncTestState<bool>::create(false);
    auto updatingRelease = AsyncBarrier{};
    auto initialRelease = AsyncBarrier{};
    auto finalRelease = AsyncBarrier{};
    auto progressEvents = std::vector<LibraryTaskProgressUpdated>{};
    auto finishedIds = std::vector<LibraryTaskProgressId>{};
    auto eventOrder = std::vector<std::string>{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    // Release before runtime teardown joins workers; the barriers and captures
    // above remain alive until that join, including assertion-unwinding paths.
    auto const releaseWorkers = utility::ScopedRegistration{[&updatingRelease, &initialRelease, &finalRelease]
                                                            {
                                                              updatingRelease.release();
                                                              initialRelease.release();
                                                              finalRelease.release();
                                                            }};
    auto& runtime = runtimeFixture.runtime();
    auto& jobs = runtimeFixture.jobs();
    auto const progressSub = jobs.onProgress(
      [&progressEvents, &eventOrder](LibraryTaskProgressUpdated const& event)
      {
        progressEvents.push_back(event);
        eventOrder.emplace_back("progress");
      });
    auto const finishedSub = jobs.onProgressFinished(
      [&finishedIds, &eventOrder](LibraryTaskProgressFinished const& event)
      {
        finishedIds.push_back(event.id);
        eventOrder.emplace_back("finished");
      });
    auto plan = LibraryScan{libraryFixture.library()}.buildPlan().value();
    REQUIRE(plan.size() == 1);
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future =
      spawnFuture(runtime,
                  jobs.applyScanPlanAsync(
                    std::move(plan),
                    {},
                    {},
                    [updatingEntered, initialEntered, finalEntered, &updatingRelease, &initialRelease, &finalRelease](
                      ScanApplyProgress const& progress)
                    {
                      if (progress.stage == ScanApplyProgressStage::Updating)
                      {
                        updatingEntered.set(true);
                        updatingRelease.wait();
                      }
                      else if (progress.stage == ScanApplyProgressStage::Fingerprinting && progress.itemFraction == 0.0)
                      {
                        initialEntered.set(true);
                        initialRelease.wait();
                      }
                      else if (progress.stage == ScanApplyProgressStage::Fingerprinting && progress.itemFraction == 1.0)
                      {
                        finalEntered.set(true);
                        finalRelease.wait();
                      }
                    }),
                  completedPtr);

    REQUIRE(executor.tryDrainUntil([updatingEntered] { return updatingEntered.load(); }));
    executor.drain();
    REQUIRE(progressEvents.size() == 1);
    CHECK(progressEvents[0].kind == LibraryTaskProgressKind::Updating);
    CHECK(progressEvents[0].fraction == 0.0);
    updatingRelease.release();
    REQUIRE(initialEntered.tryWaitUntil(true));

    if (deliverInitial)
    {
      executor.drain();
      REQUIRE(progressEvents.size() == 2);
      CHECK(progressEvents[1].kind == LibraryTaskProgressKind::Fingerprinting);
      CHECK(progressEvents[1].fraction == 0.0);
    }

    initialRelease.release();
    REQUIRE(finalEntered.tryWaitUntil(true));
    executor.drain();
    REQUIRE(progressEvents.size() == (deliverInitial ? 3U : 2U));
    CHECK(progressEvents.back().kind == LibraryTaskProgressKind::Fingerprinting);
    CHECK(progressEvents.back().fraction == 1.0);
    CHECK(finishedIds.empty());
    CHECK_FALSE(isReady(completedPtr));

    finalRelease.release();
    REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
    auto const res = future.get();
    executor.drain();
    REQUIRE(res);
    CHECK(res->insertedIds.size() == 1);
    CHECK(res->failureCount == 0);
    REQUIRE(progressEvents.size() == (deliverInitial ? 3U : 2U));
    CHECK(progressEvents.front().id != kInvalidLibraryTaskProgressId);

    for (auto const& event : progressEvents)
    {
      CHECK(event.id == progressEvents.front().id);
      CHECK(event.subject == "song.flac");
    }

    CHECK(finishedIds == std::vector{progressEvents.front().id});
    REQUIRE(eventOrder.size() == progressEvents.size() + 1);
    CHECK(eventOrder.back() == "finished");
  }

  TEST_CASE("LibraryJobs - applyScanPlanAsync forwards cancellation to scan executor", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    std::filesystem::copy_file(sourceFile, libraryFixture.root() / "song.flac");

    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto observed = std::vector<LibraryChangeSet>{};
    auto const changedSubscription =
      changes.onChanged([&observed](LibraryChangeSet const& changeSet) noexcept { observed.push_back(changeSet); });
    auto const& runtimeLibrary = runtimeFixture.library();
    auto& jobs = runtimeFixture.jobs();

    auto scanService = LibraryScan{libraryFixture.library()};
    auto plan = scanService.buildPlan().value();
    REQUIRE(plan.count(ScanClassification::New) == 1);

    auto fingerprintingEntered = AsyncTestState<bool>::create(false);
    auto fingerprintingRelease = AsyncBarrier{};
    auto sawCancellation = AsyncTestState<bool>::create(false);
    auto const progressFinished = AsyncTestState<bool>::create(false);
    auto const progressFinishedSub = jobs.onProgressFinished(
      [progressFinished](LibraryTaskProgressFinished const&) noexcept { progressFinished.set(true); });

    auto taskHandle = runtime.spawnCancellable(
      [jobs = &jobs,
       plan = std::move(plan),
       fingerprintingEntered,
       fingerprintingBarrier = &fingerprintingRelease,
       sawCancellation](std::stop_token const stopToken) mutable
      {
        return applyScanPlanAndRecordCancellationAsync(
          jobs, std::move(plan), fingerprintingEntered, fingerprintingBarrier, sawCancellation, stopToken);
      });

    REQUIRE(executor.tryDrainUntil([&fingerprintingEntered] { return fingerprintingEntered.load(); }));
    taskHandle.reset();
    fingerprintingRelease.release();
    REQUIRE(executor.tryDrainUntil([&sawCancellation] { return sawCancellation.load(); }));
    CHECK(fingerprintingEntered.load());
    CHECK(progressFinished.load());

    auto const transaction = libraryFixture.library().readTransaction();
    auto const trackReader = libraryFixture.library().tracks().reader(transaction);
    auto const manifestReader = libraryFixture.library().manifest().reader(transaction);
    CHECK(trackReader.begin() == trackReader.end());
    CHECK(manifestReader.begin() == manifestReader.end());
    CHECK(libraryFixture.library().libraryRevision(transaction) == 0);
    CHECK(observed.empty());
    CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
    requireBackgroundTaskLeaseReleased(runtime, executor, jobs);
  }

  TEST_CASE("LibraryJobs - a foreign scan plan returns its validation error even if the finished observer stops",
            "[concurrency]")
  {
    auto other = MusicLibraryFixture{};
    auto plan = ao::test::requireValue(LibraryScan{other.library()}.buildPlan());
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto fixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& jobs = fixture.jobs();
    auto stopSource = std::stop_source{};
    std::size_t finished = 0;
    auto const finishedSub = jobs.onProgressFinished(
      [&](LibraryTaskProgressFinished const&)
      {
        ++finished;
        std::ignore = stopSource.request_stop();
      });
    auto const res = fixture.runTask(jobs.applyScanPlanAsync(std::move(plan), {}, stopSource.get_token()));
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(finished == 1);
    requireBackgroundTaskLeaseReleased(fixture.runtime(), executor, jobs);
  }

  TEST_CASE("LibraryJobs - scan cancellation and evidence failures leave a planned move uncommitted", "[concurrency]")
  {
    bool const cancel = GENERATE(false, true);
    CAPTURE(cancel);
    auto libraryFixture = MusicLibraryFixture{};
    auto& storage = libraryFixture.library();
    auto const source = libraryFixture.root() / "song.flac";
    auto const destination = libraryFixture.root() / "renamed.flac";
    auto const peer = libraryFixture.root() / "peer.flac";
    std::filesystem::copy_file(audio::test::requireAudioFixture("basic_metadata.flac"), source);
    std::filesystem::copy_file(audio::test::requireAudioFixture("hires.flac"), peer);
    auto failureStages = std::vector<std::string>{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, storage);
    auto runtimeFixture = LibraryCommandsFixture{storage, changes, executor};
    auto& jobs = runtimeFixture.jobs();
    auto scan = LibraryScan{storage};
    auto const importRes = runtimeFixture.runTask(jobs.applyScanPlanAsync(scan.buildPlan().value()));
    REQUIRE(importRes);
    REQUIRE(importRes->insertedIds.size() == 2);
    std::filesystem::rename(source, destination);
    std::filesystem::remove(peer);
    auto plan = scan.buildPlan().value();
    REQUIRE(plan.size() == 2);
    REQUIRE(plan.items()[0].classification == ScanClassification::Moved);
    REQUIRE(plan.items()[1].classification == ScanClassification::Missing);

    auto stopSource = std::stop_source{};
    auto progress = LibraryJobs::ScanProgressCallback{};
    auto expectedStages = std::vector<std::string>{};
    bool deletedSource = false;

    SECTION("file revalidation of a restamped destination")
    {
      progress = [destination, cancel, stopSource](ScanApplyProgress const& event) mutable
      {
        if (event.stage == ScanApplyProgressStage::Updating && event.itemIndex == 1)
        {
          std::filesystem::last_write_time(
            destination, std::filesystem::last_write_time(destination) + std::chrono::seconds{2});

          if (cancel)
          {
            std::ignore = stopSource.request_stop();
          }
        }
      };

      if (!cancel)
      {
        expectedStages.emplace_back("revalidate relink destination");
      }
    }

    SECTION("database admission of a deleted source")
    {
      REQUIRE(runtimeFixture.runTask(runtimeFixture.commands().deleteTrackAsync(plan.items()[0].trackId)));
      deletedSource = true;
      expectedStages.emplace_back("validate library evidence");
    }

    auto const revision = changes.appliedRevision();
    auto observed = std::vector<LibraryChangeSet>{};
    auto const changedSub =
      changes.onChanged([&observed](LibraryChangeSet const& change) { observed.push_back(change); });
    auto onFailure = [&failureStages, cancel, stopSource](ScanFailure const& failure) mutable
    {
      failureStages.emplace_back(failure.stage);

      if (cancel && failure.stage == "validate library evidence")
      {
        std::ignore = stopSource.request_stop();
      }
    };
    auto task =
      jobs.applyScanPlanAsync(std::move(plan), {}, stopSource.get_token(), std::move(progress), std::move(onFailure));
    auto future = settleScanAndRequireFinished(runtimeFixture, executor, std::move(task));

    if (cancel)
    {
      CHECK(stopSource.stop_requested());
      CHECK_THROWS_AS(future.get(), async::OperationCancelled);
    }
    else
    {
      auto const res = future.get();
      REQUIRE(res);
      CHECK(res->failureCount == 1);
      CHECK(res->libraryRevision == 0);
    }

    CHECK(failureStages == expectedStages);
    CHECK(observed.empty());
    CHECK(changes.appliedRevision() == revision);
    {
      auto const transaction = storage.readTransaction();
      CHECK(storage.libraryRevision(transaction) == revision);
      auto const manifest = storage.manifest().reader(transaction);
      CHECK(manifest.get("song.flac").has_value() == !deletedSource);
      CHECK_FALSE(manifest.get("renamed.flac"));
      auto const optPeer = manifest.get("peer.flac");
      REQUIRE(optPeer);
      CHECK(optPeer->status() == library::FileStatus::Available);
    }
    CHECK(runtimeFixture.library().authoringAvailability().state == LibraryAuthoringState::Available);
    requireBackgroundTaskLeaseReleased(runtimeFixture.runtime(), executor, jobs);
  }

  TEST_CASE("LibraryJobs - a stop during scan publication or completion preserves the committed revision",
            "[concurrency]")
  {
    bool const stopOnPublication = GENERATE(false, true);
    CAPTURE(stopOnPublication);
    auto libraryFixture = MusicLibraryFixture{};
    std::filesystem::copy_file(
      audio::test::requireAudioFixture("basic_metadata.flac"), libraryFixture.root() / "song.flac");
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& jobs = runtimeFixture.jobs();
    auto stopSource = std::stop_source{};
    auto observed = std::vector<LibraryChangeSet>{};
    auto const changedSub =
      changes.onChanged([&observed](LibraryChangeSet const& change) { observed.push_back(change); });
    auto const requestStop = [&stopSource](auto const&) { std::ignore = stopSource.request_stop(); };
    auto const stopSub = stopOnPublication ? changes.onChanged(requestStop) : jobs.onProgressFinished(requestStop);
    auto const revision = changes.appliedRevision();
    auto plan = LibraryScan{libraryFixture.library()}.buildPlan().value();
    auto future = settleScanAndRequireFinished(
      runtimeFixture, executor, jobs.applyScanPlanAsync(std::move(plan), {}, stopSource.get_token()));
    auto const res = future.get();

    REQUIRE(res);
    CHECK(stopSource.stop_requested());
    REQUIRE(res->insertedIds.size() == 1);
    REQUIRE(observed.size() == 1);
    CHECK(observed.front().tracksInserted == res->insertedIds);
    CHECK(res->libraryRevision == revision + 1);
    CHECK(res->libraryRevision == observed.front().libraryRevision);
    CHECK(res->libraryRevision == changes.appliedRevision());
  }

  TEST_CASE("LibraryJobs - throwing scan progress callback propagates after background lease cleanup", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& runtimeLibrary = runtimeFixture.library();
    auto& jobs = runtimeFixture.jobs();
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    auto const targetFile = libraryFixture.root() / "song.flac";
    std::filesystem::copy_file(sourceFile, targetFile);
    auto plan = LibraryScan{libraryFixture.library()}.buildPlan().value();
    auto const callbackCount = AsyncTestState<std::int32_t>::create(0);
    auto task = jobs.applyScanPlanAsync(std::move(plan),
                                        {},
                                        {},
                                        [callbackCount](ScanApplyProgress const&)
                                        {
                                          callbackCount.increment();
                                          throw std::runtime_error{"injected library task callback failure"};
                                        });
    auto future = settleScanAndRequireFinished(runtimeFixture, executor, std::move(task));
    CAPTURE(callbackCount.load(), executor.queuedCount());
    CHECK_THROWS_AS(future.get(), std::runtime_error);
    CHECK(callbackCount.load() > 0);
    CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
    requireBackgroundTaskLeaseReleased(runtime, executor, jobs);
  }

  TEST_CASE("LibraryJobs - throwing backfill progress callback propagates after background lease cleanup",
            "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    std::filesystem::copy_file(sourceFile, libraryFixture.root() / "song.flac");
    auto scanService = LibraryScan{libraryFixture.library()};
    auto planRes = scanService.buildPlan();
    REQUIRE(planRes);
    auto applyRes = ScanApplyOperation{libraryFixture.library(),
                                       std::move(*planRes),
                                       {},
                                       {},
                                       ScanApplyOptions{.audioIdentityPolicy = AudioIdentityPolicy::DeferNew}}
                      .run();
    REQUIRE(applyRes);
    REQUIRE(applyRes->insertedIds.size() == 1);

    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& runtimeLibrary = runtimeFixture.library();
    auto& jobs = runtimeFixture.jobs();
    auto const callbackCount = AsyncTestState<std::int32_t>::create(0);
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future =
      spawnFuture(runtime,
                  jobs.backfillAudioIdentityAsync({},
                                                  [callbackCount](AudioIdentityIndexProgress const&)
                                                  {
                                                    callbackCount.increment();
                                                    throw std::runtime_error{"injected library task callback failure"};
                                                  }),
                  completedPtr);

    auto const completed =
      executor.tryDrainUntil([&] { return isReady(completedPtr); }, kBackgroundTaskSettlementTimeout);
    CAPTURE(callbackCount.load(), executor.queuedCount());
    REQUIRE(completed);
    CHECK_THROWS_AS(future.get(), std::runtime_error);
    CHECK(callbackCount.load() > 0);
    CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
    requireBackgroundTaskLeaseReleased(runtime, executor, jobs);
  }

  TEST_CASE("LibraryJobs - apply cancellation finishes the background lease before propagation", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& runtimeLibrary = runtimeFixture.library();
    auto& jobs = runtimeFixture.jobs();
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    auto const targetFile = libraryFixture.root() / "song.flac";
    std::filesystem::copy_file(sourceFile, targetFile);
    auto plan = LibraryScan{libraryFixture.library()}.buildPlan().value();
    auto stopSource = std::stop_source{};
    auto task = jobs.applyScanPlanAsync(std::move(plan),
                                        {},
                                        stopSource.get_token(),
                                        [stopSource](ScanApplyProgress const&) mutable
                                        { std::ignore = stopSource.request_stop(); });
    auto future = settleScanAndRequireFinished(runtimeFixture, executor, std::move(task));

    CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
    CHECK_THROWS_AS(future.get(), async::OperationCancelled);
    requireBackgroundTaskLeaseReleased(runtime, executor, jobs);
  }

  TEST_CASE("LibraryJobs - backfill cancellation finishes the background lease before propagation", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const sourceFile = audio::test::requireAudioFixture("basic_metadata.flac");
    std::filesystem::copy_file(sourceFile, libraryFixture.root() / "song.flac");
    auto planRes = LibraryScan{libraryFixture.library()}.buildPlan();
    REQUIRE(planRes);
    auto applyRes = ScanApplyOperation{libraryFixture.library(),
                                       std::move(*planRes),
                                       {},
                                       {},
                                       ScanApplyOptions{.audioIdentityPolicy = AudioIdentityPolicy::DeferNew}}
                      .run();
    REQUIRE(applyRes);
    REQUIRE(applyRes->insertedIds.size() == 1);

    auto executor = QueuedExecutor{};
    auto changes = makeLibraryChanges(executor, libraryFixture.library());
    auto runtimeFixture = LibraryCommandsFixture{libraryFixture.library(), changes, executor};
    auto& runtime = runtimeFixture.runtime();
    auto const& runtimeLibrary = runtimeFixture.library();
    auto& jobs = runtimeFixture.jobs();
    auto stopSource = std::stop_source{};
    auto const progressFinished = AsyncTestState<bool>::create(false);
    auto const progressFinishedSub = jobs.onProgressFinished(
      [progressFinished](LibraryTaskProgressFinished const&) noexcept { progressFinished.set(true); });
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future = spawnFuture(runtime,
                              jobs.backfillAudioIdentityAsync(stopSource.get_token(),
                                                              [&stopSource](AudioIdentityIndexProgress const&)
                                                              { std::ignore = stopSource.request_stop(); }),
                              completedPtr);

    REQUIRE(executor.tryDrainUntil([&] { return isReady(completedPtr); }));
    CHECK(runtimeLibrary.authoringAvailability().state == LibraryAuthoringState::Available);
    CHECK(progressFinished.load());
    CHECK_THROWS_AS(future.get(), async::OperationCancelled);
    requireBackgroundTaskLeaseReleased(runtime, executor, jobs);
  }
} // namespace ao::rt::test
