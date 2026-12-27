// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/test/fatal/RuntimeFatalProbeScenario.h"

#include "audio/NullBackend.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/PhysicalStoreTestSupport.h"
#include "library/testing/ResourceStoreTestSupport.h"
#include "runtime/library/LibraryOwner.h"
#include "runtime/library/LibraryWriteLane.h"
#include "runtime/library/LibraryYamlExporter.h"
#include "runtime/playback/PlaybackTransport.h"
#include "runtime/playback/PreparedNextContract.h"
#include "runtime/testing/library/LibraryChangesTestAccess.h"
#include "runtime/testing/source/TrackSourceTestSupport.h"
#include <ao/AudioScalars.h>
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/PictureType.h>
#include <ao/async/Executor.h>
#include <ao/async/LifetimeScope.h>
#include <ao/async/LoopExecutor.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/QueuedExecutorBase.h>
#include <ao/async/Runtime.h>
#include <ao/async/Signal.h>
#include <ao/async/Task.h>
#include <ao/async/TaskFuture.h>
#include <ao/audio/Backend.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/Device.h>
#include <ao/audio/Player.h>
#include <ao/audio/Property.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/WritableMusicLibrary.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/TrackEditScript.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/rt/resource/ResourceByteMemoryCache.h>
#include <ao/rt/resource/ResourceBytes.h>
#include <ao/rt/source/TrackSourceLease.h>
#include <ao/utility/Path.h>
#include <ao/utility/ScopedRegistration.h>
#include <ao/yaml/Serialization.h>

#include <ryml.hpp>

#ifdef _WIN32
#include <ao/winui/app/DestructiveLibraryRestart.h>
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    struct FatalProbeState final
    {
      async::LifetimeScope* scope = nullptr;
      std::atomic_bool* shutdownStarted = nullptr;
      std::atomic_uint32_t* queueWakeCount = nullptr;
      std::atomic_bool* successorLaunched = nullptr;
      PlaybackCommands* playbackCommands = nullptr;
    };

    FatalProbeState& fatalProbeState() noexcept
    {
      static auto state = FatalProbeState{};
      return state;
    }

    bool tryAcceptProbeFatal(FatalDiagnostic const& /*diagnostic*/)
    {
      auto const& state = fatalProbeState();

      if (state.scope != nullptr)
      {
        std::fputs(state.scope->empty() ? "probe-scope-empty=true\n" : "probe-scope-empty=false\n", stderr);
      }

      if (state.shutdownStarted != nullptr)
      {
        std::fputs(
          state.shutdownStarted->load() ? "probe-shutdown-started=true\n" : "probe-shutdown-started=false\n", stderr);
      }

      if (state.queueWakeCount != nullptr)
      {
        std::fputs(
          state.queueWakeCount->load() == 2 ? "probe-queue-bookkeeping=true\n" : "probe-queue-bookkeeping=false\n",
          stderr);
      }

      if (state.playbackCommands != nullptr)
      {
        auto const rejectedRes = state.playbackCommands->startFromView(kInvalidViewId, kInvalidTrackId);
        auto const closed = !rejectedRes && rejectedRes.error().code == Error::Code::InvalidState;
        std::fputs(closed ? "probe-playback-closed=true\n" : "probe-playback-closed=false\n", stderr);
      }

      if (state.successorLaunched != nullptr)
      {
        std::fputs(
          state.successorLaunched->load() ? "probe-successor-launched=true\n" : "probe-successor-launched=false\n",
          stderr);
      }

      std::fflush(stderr);
      return true;
    }

    class ProbeQueuedExecutor final : public async::QueuedExecutorBase
    {
    public:
      void drain() { drainQueuedTasks(); }
      void finish() { drainQueuedTasksUntilIdle(); }
      std::atomic_uint32_t& wakeCount() noexcept { return _wakeCount; }

    private:
      void wake() noexcept override { ++_wakeCount; }

      std::atomic_uint32_t _wakeCount{0};
    };

    void enqueueFinalDrainContinuation(ProbeQueuedExecutor& executor)
    {
      executor.defer([&executor] { enqueueFinalDrainContinuation(executor); });
    }

    class RejectingDeferExecutor final : public async::QueuedExecutorBase
    {
    public:
      void defer(compat::MoveOnlyFunction<void()> task) override
      {
        if (_rejectNext.exchange(false))
        {
          throw std::runtime_error{"probe defer rejection"};
        }

        QueuedExecutorBase::defer(std::move(task));
      }

      void rejectNext() noexcept { _rejectNext.store(true); }
      void drain() { drainQueuedTasks(); }

    private:
      void wake() noexcept override {}

      std::atomic_bool _rejectNext{false};
    };

    class ImmediateProbeExecutor final : public async::Executor
    {
    public:
      bool isCurrent() const noexcept override { return true; }
      void dispatch(compat::MoveOnlyFunction<void()> task) override { task(); }
      void defer(compat::MoveOnlyFunction<void()> task) override { task(); }
    };

    class RejectingDispatchExecutor final : public async::Executor
    {
    public:
      explicit RejectingDispatchExecutor(char const* rejectionMessage)
        : _rejectionMessage{rejectionMessage}
      {
      }

      bool isCurrent() const noexcept override { return false; }
      void dispatch(compat::MoveOnlyFunction<void()> /*task*/) override { throw std::runtime_error{_rejectionMessage}; }
      void defer(compat::MoveOnlyFunction<void()> /*task*/) override {}

    private:
      char const* _rejectionMessage;
    };

    class ClosingRaceRejectingExecutor final : public async::Executor
    {
    public:
      bool isCurrent() const noexcept override { return true; }

      void dispatch(compat::MoveOnlyFunction<void()> /*task*/) override
      {
        auto lock = std::unique_lock{_mutex};
        _dispatchStarted = true;
        _cv.notify_all();
        _cv.wait(lock, [this] { return _releaseRejection; });
        throw std::runtime_error{"probe control-delivery rejection"};
      }

      void defer(compat::MoveOnlyFunction<void()> task) override { task(); }

      bool tryWaitUntilDispatchStarted()
      {
        auto lock = std::unique_lock{_mutex};
        return _cv.wait_for(lock, std::chrono::seconds{5}, [this] { return _dispatchStarted; });
      }

      void releaseRejection()
      {
        auto const lock = std::scoped_lock{_mutex};
        _releaseRejection = true;
        _cv.notify_all();
      }

    private:
      std::mutex _mutex;
      std::condition_variable _cv;
      bool _dispatchStarted = false;
      bool _releaseRejection = false;
    };

    class ThrowingVolumeArm final
    {
    public:
      void arm() noexcept { _armed = true; }
      bool tryConsume() noexcept { return std::exchange(_armed, false); }

    private:
      bool _armed = false;
    };

    class ThrowingVolumeBackend final : public audio::NullBackend
    {
    public:
      explicit ThrowingVolumeBackend(ThrowingVolumeArm& arm)
        : _arm{&arm}
      {
      }

      audio::BackendId backendId() const override { return audio::BackendId{"probe_throwing_backend"}; }
      audio::ProfileId profileId() const override { return audio::ProfileId{audio::kProfileShared}; }

      Result<> setProperty(audio::PropertyId const id, audio::PropertyValue const& value) override
      {
        if (id == audio::PropertyId::Volume && _arm->tryConsume())
        {
          throw std::runtime_error{"probe playback command exception"};
        }

        return NullBackend::setProperty(id, value);
      }

    private:
      ThrowingVolumeArm* _arm;
    };

    class ThrowingVolumeProvider final : public audio::BackendProvider
    {
    public:
      explicit ThrowingVolumeProvider(ThrowingVolumeArm& arm)
        : _arm{&arm}
      {
        _status.descriptor.id = audio::BackendId{"probe_throwing_backend"};
        _status.descriptor.supportedProfiles.push_back({.id = audio::kProfileShared});
        _status.devices.push_back(audio::Device{
          .id = audio::DeviceId{"probe_throwing_device"},
          .displayName = "Probe Throwing Device",
          .description = "Fatal probe output",
          .isDefault = false,
          .backendId = audio::BackendId{"probe_throwing_backend"},
        });
      }

      void shutdown() noexcept override {}

      utility::ScopedRegistration subscribeDevices(OnDevicesChangedCallback callback) override
      {
        callback(_status.devices);
        return {};
      }

      Status status() const override { return _status; }

      std::unique_ptr<audio::Backend> createBackend([[maybe_unused]] audio::Device const& device,
                                                    [[maybe_unused]] audio::ProfileId const& profile) override
      {
        return std::make_unique<ThrowingVolumeBackend>(*_arm);
      }

      utility::ScopedRegistration subscribeGraph([[maybe_unused]] std::string_view routeAnchor,
                                                 [[maybe_unused]] OnGraphChangedCallback callback) override
      {
        return {};
      }

    private:
      ThrowingVolumeArm* _arm;
      Status _status;
    };

    struct BlockingTaskState final
    {
      bool tryWaitUntilStarted()
      {
        auto lock = std::unique_lock{mutex};
        return cv.wait_for(lock, std::chrono::seconds{5}, [this] { return started; });
      }

      void markStartedAndWait()
      {
        auto lock = std::unique_lock{mutex};
        started = true;
        cv.notify_all();
        cv.wait(lock, [this] { return released; });
      }

      void release()
      {
        auto const lock = std::scoped_lock{mutex};
        released = true;
        cv.notify_all();
      }

      std::mutex mutex;
      std::condition_variable cv;
      bool started = false;
      bool released = false;
    };

    async::Task<void> failingTaskAsync(async::Runtime* const runtime)
    {
      co_await runtime->resumeOnWorkerAsync();
      throw std::runtime_error{"probe exception"};
    }

    async::Task<void> failingCancellableTaskAsync(async::Runtime* const runtime, std::stop_token const stopToken)
    {
      co_await runtime->resumeOnWorkerAsync(stopToken);
      throw std::runtime_error{"probe exception"};
    }

    async::Task<void> failAfterReleaseAsync(std::shared_ptr<BlockingTaskState> statePtr, std::stop_token /*stopToken*/)
    {
      statePtr->markStartedAndWait();
      throw std::runtime_error{"probe exception"};
      co_return;
    }

    async::Task<void> cancelAfterReleaseAsync(std::shared_ptr<BlockingTaskState> statePtr,
                                              std::stop_token const stopToken)
    {
      auto const stopCallback = std::stop_callback{stopToken, [statePtr] { statePtr->release(); }};
      statePtr->markStartedAndWait();
      async::throwIfStopRequested(stopToken);
      co_return;
    }

    std::pair<std::string_view, std::string_view> splitScenario(std::string_view const scenario)
    {
      auto const delimiter = scenario.find(':');

      if (delimiter == std::string_view::npos)
      {
        return {scenario, {}};
      }

      return {scenario.substr(0, delimiter), scenario.substr(delimiter + 1U)};
    }

    Result<std::unique_ptr<AppRuntimeOwner>> makePlaybackProbeRuntime(std::string_view const scratchName,
                                                                      std::unique_ptr<async::Executor> executorPtr)
    {
      if (scratchName.empty())
      {
        return makeError(Error::Code::InvalidInput, "Playback probe scratch directory is missing");
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto directoryError = std::error_code{};
      std::filesystem::create_directories(scratchPath, directoryError);

      if (directoryError)
      {
        return makeError(Error::Code::IoError, directoryError.message());
      }

      auto runtimeRes = AppRuntimeOwner::open(AppRuntimeDependencies{
        .executorPtr = std::move(executorPtr),
        .musicRoot = scratchPath,
        .databasePath = scratchPath / "db",
        .musicLibraryPinnedMapBytes = std::size_t{16} * 1024U * 1024U,
        .workspaceConfigStorePtr = std::make_unique<ConfigStore>(scratchPath / "workspace.yaml"),
      });

      if (!runtimeRes)
      {
        return std::unexpected{runtimeRes.error()};
      }

      return std::make_unique<AppRuntimeOwner>(std::move(*runtimeRes));
    }

    std::int32_t runYamlExportMissingCoverResource(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes =
        library::MusicLibrary::open(scratchPath,
                                    scratchPath / "db",
                                    library::MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto musicLibrary = std::move(*libraryRes);
      auto writableRes = library::WritableMusicLibrary::acquire(musicLibrary);

      if (!writableRes)
      {
        return 3;
      }

      auto transaction = writableRes->writeTransaction();
      auto const resourceBytes = std::array{std::byte{1}, std::byte{2}, std::byte{3}};
      auto resourceIdRes = library::test::physicalWriter(musicLibrary.resources(), transaction)
                             .create(std::span<std::byte const>{resourceBytes});

      if (!resourceIdRes)
      {
        return 3;
      }

      auto track = library::TrackBuilder::makeEmpty();
      track.property().uri("probe.flac");
      track.coverArt().add(PictureType::FrontCover, *resourceIdRes);
      auto const createRes =
        transaction.apply([&track](library::LibraryWrite& write)
                          { return write.tracks().create(track, library::FileManifestBuilder::makeEmpty()); });

      if (!createRes ||
          !library::test::physicalWriter(musicLibrary.resources(), transaction).tryRemove(*resourceIdRes) ||
          !transaction.commit())
      {
        return 3;
      }

      std::ignore = LibraryYamlExporter{musicLibrary}.exportToYaml(scratchPath / "probe.yaml", ExportMode::Full);
      return 3;
    }

    enum class BrokenBinding : std::uint8_t
    {
      RowWithoutManifest,
      FileSizeWithoutManifest,
      ModifiedTimeWithoutManifest,
      MissingMember,
      WholeFileMember,
    };

    std::int32_t runSnapshotBrokenBinding(std::string_view const scratchName, BrokenBinding const fault)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes = library::test::openTestMusicLibrary(scratchPath, scratchPath / "db");

      if (!libraryRes)
      {
        return 3;
      }

      auto writableRes = library::WritableMusicLibrary::acquire(*libraryRes);

      if (!writableRes)
      {
        return 3;
      }

      constexpr auto kUri = std::string_view{"disc.flac"};
      auto tracks = std::array{library::TrackBuilder::makeEmpty()};
      tracks.front()
        .property()
        .uri(kUri)
        .sampleRate(SampleRate{44100})
        .segment(library::TrackSegment{.startFrame = 0, .frameCount = 588, .ordinal = 1});
      auto transaction = writableRes->writeTransaction();
      auto const idsRes = transaction.apply(
        [&tracks](library::LibraryWrite& write)
        { return write.tracks().createCarrier(tracks, library::FileManifestBuilder::makeEmpty(), 588); });

      if (!idsRes || idsRes->size() != tracks.size())
      {
        return 3;
      }

      auto const id = idsRes->front();
      bool injected = false;

      switch (fault)
      {
        case BrokenBinding::RowWithoutManifest:
        case BrokenBinding::FileSizeWithoutManifest:
        case BrokenBinding::ModifiedTimeWithoutManifest:
          injected = library::test::tryRemoveManifestRecord(libraryRes->manifest(), transaction, kUri);
          break;
        case BrokenBinding::MissingMember:
          injected = library::test::tryRemoveColdTrackRecord(libraryRes->tracks(), transaction, id);
          break;
        case BrokenBinding::WholeFileMember:
          tracks.front().property().segment(std::nullopt);
          injected = library::test::tryReplaceColdTrackRecord(
            libraryRes->tracks(), transaction, id, tracks.front(), libraryRes->resources());
          break;
      }

      if (!injected || !transaction.commit())
      {
        return 3;
      }

      auto executor = ImmediateProbeExecutor{};
      auto changes =
        LibraryChanges{executor, libraryRes->libraryRevision(libraryRes->readTransaction()), "snapshot-probe"};
      auto asyncRuntime = async::Runtime{executor, 1};
      auto const owner = LibraryOwner{asyncRuntime, std::move(*writableRes), changes};

      switch (auto const snapshot = owner.library().snapshot(); fault)
      {
        case BrokenBinding::RowWithoutManifest: std::ignore = snapshot.trackRow(id); break;
        case BrokenBinding::FileSizeWithoutManifest: std::ignore = snapshot.trackField(id, TrackField::FileSize); break;
        case BrokenBinding::ModifiedTimeWithoutManifest:
          std::ignore = snapshot.trackField(id, TrackField::ModifiedTime);
          break;
        case BrokenBinding::MissingMember:
        case BrokenBinding::WholeFileMember: std::ignore = snapshot.containsTrackUri(kUri, 1); break;
      }

      return 3;
    }

    std::int32_t runProjectionSourceOrderMismatch(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes =
        library::MusicLibrary::open(scratchPath,
                                    scratchPath / "db",
                                    library::MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto writableRes = library::WritableMusicLibrary::acquire(*libraryRes);

      if (!writableRes)
      {
        return 3;
      }

      auto transaction = writableRes->writeTransaction();
      auto track = library::TrackBuilder::makeEmpty();
      track.property().uri("projection-probe.flac");
      auto trackRes =
        transaction.apply([&track](library::LibraryWrite& write)
                          { return write.tracks().create(track, library::FileManifestBuilder::makeEmpty()); });

      if (!trackRes || !transaction.commit())
      {
        return 3;
      }

      auto const sourcePtr = makeMutableTrackSource({*trackRes});
      auto const projection = TrackListProjection{ViewId{1}, TrackSourceLease{sourcePtr}, *libraryRes};
      // The update is valid against the old one-row view but cannot explain the
      // now-empty source. A consumer must not silently replace it with a reset.
      sourcePtr->replaceWithBatch(
        {}, delta::RegularTrackEditScript{.edits = {delta::UpdateRange{.start = 0, .trackIds = {*trackRes}}}});
      return 3;
    }

    enum class PublicationFailurePhase : std::uint8_t
    {
      Admission,
      Replica,
      Observer,
      Completion,
    };

    std::int32_t runLibraryPublicationFailure(std::string_view const scratchName, PublicationFailurePhase const phase)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto const databasePath = scratchPath / "slice-h-publication-library";
      auto libraryRes = library::MusicLibrary::open(
        scratchPath, databasePath, library::MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto musicLibrary = std::move(*libraryRes);
      auto writableRes = library::WritableMusicLibrary::acquire(musicLibrary);

      if (!writableRes)
      {
        return 3;
      }

      auto callbackExecutor = async::LoopExecutor{};
      auto rejectingExecutor = RejectingDispatchExecutor{"probe publication admission rejection"};
      auto& executor = phase == PublicationFailurePhase::Admission ? static_cast<async::Executor&>(rejectingExecutor)
                                                                   : static_cast<async::Executor&>(callbackExecutor);
      auto const transaction = musicLibrary.readTransaction();
      auto changes =
        LibraryChanges{executor, musicLibrary.libraryRevision(transaction), utility::pathToUtf8(databasePath)};
      auto asyncRuntime = async::Runtime{executor, 1};
      auto const writeLane = LibraryWriteLane{asyncRuntime.callbackExecutor(), std::move(*writableRes), changes};
      auto const replicaBinding =
        LibraryChangesAccess::bindReplica(changes,
                                          "ProbeReplica",
                                          [phase](LibraryChangeSet const&)
                                          {
                                            if (phase == PublicationFailurePhase::Replica)
                                            {
                                              throw std::runtime_error{"probe publication replica exception"};
                                            }
                                          });
      auto const observerSubscription = changes.onChanged(
        [phase](LibraryChangeSet const&)
        {
          if (phase == PublicationFailurePhase::Observer)
          {
            throw std::runtime_error{"probe publication observer exception"};
          }
        });
      auto const availabilitySubscription = writeLane.onAvailabilityChanged(
        [phase](LibraryAuthoringAvailability const&)
        {
          if (phase == PublicationFailurePhase::Completion)
          {
            throw std::runtime_error{"probe publication completion exception"};
          }
        });
      auto submission = writeLane.captureSubmission();
      auto task = [](LibraryWriteLane::Submission submission) -> async::Task<void>
      {
        auto mutationRes = co_await LibraryWriteLane::beginInteractiveMutationAsync(std::move(submission));

        if (!mutationRes)
        {
          co_return;
        }

        std::ignore =
          co_await mutationRes->executeAsync([](library::LibraryWrite&) -> Result<OperationOutcome<std::uint8_t>>
                                             { return Changed<std::uint8_t>{.value = 1, .changeSet = {}}; });
      }(std::move(submission));
      auto future = asyncRuntime.spawn(std::move(task));

      if (phase != PublicationFailurePhase::Admission)
      {
        callbackExecutor.runOneTurn();
      }

      future.get();
      return 3;
    }

    std::int32_t runLibraryNestedDeliveryDestruction()
    {
      auto executor = ImmediateProbeExecutor{};
      auto outerChangesPtr = std::make_unique<LibraryChanges>(executor, 0, "outer-library");
      auto innerChanges = LibraryChanges{executor, 0, "inner-library"};
      auto const innerBinding = LibraryChangesAccess::bindReplica(
        innerChanges, "InnerReplica", [&outerChangesPtr](LibraryChangeSet const&) { outerChangesPtr.reset(); });
      auto const outerBinding = LibraryChangesAccess::bindReplica(
        *outerChangesPtr,
        "OuterReplica",
        [&innerChanges](LibraryChangeSet const&)
        { LibraryChangesAccess::publish(innerChanges, LibraryChangeSet{.libraryRevision = 1}); });

      LibraryChangesAccess::publish(*outerChangesPtr, LibraryChangeSet{.libraryRevision = 1});
      return 3;
    }

    std::int32_t runLibraryMutationExecuteContract(std::string_view const scratchName, bool const applyFirst)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes =
        library::MusicLibrary::open(scratchPath,
                                    scratchPath / "db",
                                    library::MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto writableRes = library::WritableMusicLibrary::acquire(*libraryRes);

      if (!writableRes)
      {
        return 3;
      }

      auto executor = ImmediateProbeExecutor{};
      auto const transaction = libraryRes->readTransaction();
      auto changes = LibraryChanges{executor, libraryRes->libraryRevision(transaction), "mutation-execute-probe"};
      auto asyncRuntime = async::Runtime{executor, 1};
      auto const writeLane = LibraryWriteLane{asyncRuntime.callbackExecutor(), std::move(*writableRes), changes};
      auto submission = writeLane.captureSubmission();
      auto task = [](LibraryWriteLane::Submission submission, bool const applyFirst) -> async::Task<void>
      {
        auto mutationRes = co_await LibraryWriteLane::beginInteractiveMutationAsync(std::move(submission));

        if (!mutationRes)
        {
          co_return;
        }

        if (applyFirst)
        {
          auto const applyRes = mutationRes->apply([](library::LibraryWrite&) -> Result<> { return {}; });

          if (!applyRes)
          {
            co_return;
          }
        }

        std::ignore = co_await mutationRes->executeAsync(
          [applyFirst](library::LibraryWrite&) -> Result<OperationOutcome<std::uint8_t>>
          {
            return Changed<std::uint8_t>{
              .value = 1,
              .changeSet = LibraryChangeSet{.libraryRevision = applyFirst ? 0U : 1U},
            };
          });
      }(std::move(submission), applyFirst);
      asyncRuntime.spawn(std::move(task)).get();
      return 3;
    }

    std::int32_t runLibraryPublicationCompletionAckFailure()
    {
      detail::requireMatchingPublicationCompletion(false, 1, 1, "slice-h-publication-library", "ProbeReplica");
      return 3;
    }

    std::int32_t runControlDeliveryClosingRace(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes =
        library::MusicLibrary::open(scratchPath,
                                    scratchPath / "db",
                                    library::MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto writableRes = library::WritableMusicLibrary::acquire(*libraryRes);

      if (!writableRes)
      {
        return 3;
      }

      auto executor = ClosingRaceRejectingExecutor{};
      auto const transaction = libraryRes->readTransaction();
      auto changes = LibraryChanges{executor, libraryRes->libraryRevision(transaction), "control-delivery-close-probe"};
      auto asyncRuntime = async::Runtime{executor, 1};
      auto probeRuntime = async::Runtime{executor, 1};
      auto lanePtr =
        std::make_unique<LibraryWriteLane>(asyncRuntime.callbackExecutor(), std::move(*writableRes), changes);
      auto* const lane = lanePtr.get();
      auto backgroundTaskRes = lane->beginBackgroundTask(LibraryWriteLane::BackgroundTaskKind::Import);

      if (!backgroundTaskRes)
      {
        return 3;
      }

      auto backgroundTask = std::move(*backgroundTaskRes);
      auto const probeSubmission = lane->captureSubmission();
      constexpr std::size_t kProbeAttemptCount = 32;
      bool closingObserved = false;

      auto task = [](LibraryWriteLane::Submission submission) -> async::Task<void>
      {
        auto guardRes = co_await LibraryWriteLane::beginMaintenanceAsync(std::move(submission));

        if (guardRes)
        {
          co_await guardRes->finishAsync();
        }
      }(lane->captureSubmission());
      auto future = asyncRuntime.spawn(std::move(task));

      if (!executor.tryWaitUntilDispatchStarted())
      {
        executor.releaseRejection();
        return 3;
      }

      {
        auto const coordinator = std::jthread{
          [&]
          {
            for (std::size_t attempt = 0; attempt < kProbeAttemptCount; ++attempt)
            {
              auto probeFuture =
                probeRuntime.spawn(LibraryWriteLane::beginBackgroundMutationAsync(probeSubmission, backgroundTask));

              if (auto probeRes = probeFuture.get(); !probeRes && probeRes.error().message.contains("while closing"))
              {
                closingObserved = true;
                break;
              }

              std::this_thread::yield();
            }

            executor.releaseRejection();
          }};

        lanePtr.reset();
      }

      bool cancelled = false;

      try
      {
        future.get();
      }
      catch (async::OperationCancelled const&)
      {
        cancelled = true;
      }

      return closingObserved && cancelled && lanePtr == nullptr ? 0 : 3;
    }

    std::int32_t runEmptyExceptionRethrow()
    {
      async::rethrowException({});
    }

    std::int32_t runCallbackHopDispatchException()
    {
      auto executor = RejectingDispatchExecutor{"probe callback hop dispatch rejection"};
      auto runtime = async::Runtime{executor, 1};

      if (!tryRegisterFatalSink(
            [](FatalDiagnostic const&)
            {
              std::fputs("AOBUS_TEST sink=accepted\n", stderr);
              std::fflush(stderr);
              return true;
            }))
      {
        return 3;
      }

      runtime.spawn(runtime.resumeOnCallbackExecutorAsync()).get();
      return 3;
    }

    std::int32_t runSpawnLoggedException()
    {
      auto executor = async::LoopExecutor{};
      auto runtime = async::Runtime{executor, 1};
      runtime.spawnLogged(failingTaskAsync(&runtime), "runtime spawnLogged probe");
      runtime.join();
      return 3;
    }

    std::int32_t runCancellableException()
    {
      auto executor = async::LoopExecutor{};
      auto runtime = async::Runtime{executor, 1};
      [[maybe_unused]] auto const task = runtime.spawnCancellable(
        [&runtime](std::stop_token const stopToken) { return failingCancellableTaskAsync(&runtime, stopToken); },
        "runtime cancellable probe");
      runtime.join();
      return 3;
    }

    std::int32_t runLifetimeException()
    {
      auto executor = async::LoopExecutor{};
      auto runtime = async::Runtime{executor, 1};
      auto scope = async::LifetimeScope{};
      fatalProbeState().scope = &scope;

      if (!tryRegisterFatalSink(tryAcceptProbeFatal))
      {
        return 3;
      }

      runtime.spawnWithLifetime(
        scope,
        [&runtime](std::stop_token const stopToken) { return failingCancellableTaskAsync(&runtime, stopToken); },
        "runtime lifetime probe");
      runtime.join();
      return 3;
    }

    using ResourceProbeReadResult = Result<std::optional<std::vector<std::byte>>>;

    [[noreturn]] ResourceProbeReadResult failResourceReadAllocation()
    {
      throw std::bad_alloc{};
    }

    async::Task<ResourceProbeReadResult> failResourceReadAllocationAsync()
    {
      co_return failResourceReadAllocation();
    }

    std::int32_t runResourceReaderAllocationFailure(bool const onInvoke)
    {
      auto executor = async::LoopExecutor{};
      auto runtime = async::Runtime{executor, 1};
      auto cache = ResourceByteMemoryCache{
        runtime,
        [onInvoke](ResourceId, std::stop_token)
        {
          if (onInvoke)
          {
            std::ignore = failResourceReadAllocation();
          }

          return failResourceReadAllocationAsync();
        },
      };
      auto const waiter = cache.request(ResourceId{1},
                                        [](ResourceBytes)
                                        {
                                          std::fputs("probe-resource-waiter-delivered\n", stderr);
                                          std::fflush(stderr);
                                        });

      if (waiter)
      {
        // Drive callback delivery so an incorrect empty-result fallback is observable.
        std::ignore = executor.tryRunOneTurnUntil(std::chrono::steady_clock::now() + std::chrono::seconds{5});
      }

      return 3;
    }

    std::int32_t runShutdownException()
    {
      auto executor = async::LoopExecutor{};
      auto runtime = async::Runtime{executor, 1};
      auto scope = async::LifetimeScope{};
      auto const statePtr = std::make_shared<BlockingTaskState>();
      auto shutdown = std::atomic_bool{false};
      fatalProbeState().scope = &scope;
      fatalProbeState().shutdownStarted = &shutdown;

      if (!tryRegisterFatalSink(tryAcceptProbeFatal))
      {
        return 3;
      }

      runtime.spawnWithLifetime(
        scope,
        [statePtr](std::stop_token const stopToken) { return failAfterReleaseAsync(statePtr, stopToken); },
        "runtime shutdown probe");

      if (!statePtr->tryWaitUntilStarted())
      {
        return 3;
      }

      shutdown.store(true);
      runtime.requestStop();
      statePtr->release();
      runtime.join();
      return 3;
    }

    std::int32_t runShutdownCancellation()
    {
      auto executor = async::LoopExecutor{};
      auto runtime = async::Runtime{executor, 1};
      auto scope = async::LifetimeScope{};
      auto const statePtr = std::make_shared<BlockingTaskState>();
      runtime.spawnWithLifetime(
        scope,
        [statePtr](std::stop_token const stopToken) { return cancelAfterReleaseAsync(statePtr, stopToken); },
        "runtime shutdown cancellation probe");

      if (!statePtr->tryWaitUntilStarted())
      {
        return 3;
      }

      scope.cancelAll();
      runtime.requestStop();
      runtime.join();
      return scope.empty() ? 0 : 3;
    }

    std::int32_t runQueuedExecutorException()
    {
      auto executor = ProbeQueuedExecutor{};
      fatalProbeState().queueWakeCount = &executor.wakeCount();

      if (!tryRegisterFatalSink(tryAcceptProbeFatal))
      {
        return 3;
      }

      executor.defer([] { throw std::runtime_error{"probe exception"}; });
      executor.defer([] {});
      executor.drain();
      return 3;
    }

    std::int32_t runQueuedExecutorFinalDrainLimit()
    {
      auto executor = ProbeQueuedExecutor{};

      if (!tryRegisterFatalSink(tryAcceptProbeFatal))
      {
        return 3;
      }

      enqueueFinalDrainContinuation(executor);
      executor.finish();
      return 3;
    }

    std::int32_t runPlaybackPublicationAdmissionException(std::string_view const scratchName)
    {
      auto executorPtr = std::make_unique<RejectingDeferExecutor>();
      auto* const executor = executorPtr.get();
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::move(executorPtr));

      if (!runtimeRes)
      {
        return 3;
      }

      auto const runtimePtr = std::move(*runtimeRes);
      auto arm = ThrowingVolumeArm{};
      executor->rejectNext();
      runtimePtr->runtime().addAudioProvider(std::make_unique<ThrowingVolumeProvider>(arm));
      return 3;
    }

    std::int32_t runPlaybackCommandDrainAdmissionException(std::string_view const scratchName)
    {
      auto executorPtr = std::make_unique<RejectingDeferExecutor>();
      auto* const executor = executorPtr.get();
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::move(executorPtr));

      if (!runtimeRes)
      {
        return 3;
      }

      auto const runtimePtr = std::move(*runtimeRes);
      auto& playback = runtimePtr->runtime().playback();
      bool queuedObserverCommand = false;
      auto const subscription = playback.events().onSnapshot(
        [&playback, &queuedObserverCommand](PlaybackSnapshot const& snapshot)
        {
          if (!queuedObserverCommand && snapshot.succession.shuffle == ShuffleMode::On)
          {
            queuedObserverCommand = true;
            playback.commands().setRepeatMode(RepeatMode::All);
          }
        });

      executor->rejectNext();
      playback.commands().setShuffleMode(ShuffleMode::On);
      return 3;
    }

    std::int32_t runPlaybackCommandException(std::string_view const scratchName)
    {
      auto arm = ThrowingVolumeArm{};
      auto executorPtr = std::make_unique<ProbeQueuedExecutor>();
      auto* const executor = executorPtr.get();
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::move(executorPtr));

      if (!runtimeRes)
      {
        return 3;
      }

      auto const runtimePtr = std::move(*runtimeRes);
      runtimePtr->runtime().addAudioProvider(std::make_unique<ThrowingVolumeProvider>(arm));
      executor->drain();
      auto& playback = runtimePtr->runtime().playback();
      playback.commands().setOutputDevice(audio::BackendId{"probe_throwing_backend"},
                                          audio::DeviceId{"probe_throwing_device"},
                                          audio::ProfileId{audio::kProfileShared});
      executor->drain();

      fatalProbeState().playbackCommands = &playback.commands();

      if (!tryRegisterFatalSink(tryAcceptProbeFatal))
      {
        return 3;
      }

      arm.arm();
      executor->defer([commands = &playback.commands()] { commands->setVolume(0.25F); });
      executor->drain();
      return 3;
    }

    std::int32_t runPlaybackRevealOffExecutor(std::string_view const scratchName)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto const scratchPath = std::filesystem::temp_directory_path() / std::string{scratchName};
      auto libraryRes =
        library::MusicLibrary::open(scratchPath,
                                    scratchPath / "db",
                                    library::MusicLibrary::Options{.pinnedMapBytes = std::size_t{16} * 1024U * 1024U});

      if (!libraryRes)
      {
        return 3;
      }

      auto const library = std::move(*libraryRes);
      auto executor = ProbeQueuedExecutor{};
      auto runtime = async::Runtime{executor};
      auto notifications = NotificationService{runtime};
      auto transport = PlaybackTransport{executor, library, notifications, std::make_unique<audio::Player>(runtime)};
      auto worker = std::jthread{[&transport] { transport.revealPlayingTrack(); }};
      worker.join();
      return 3;
    }

    std::int32_t runPlaybackServiceTeardownFromSnapshot(std::string_view const scratchName, bool const destroy)
    {
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::make_unique<ProbeQueuedExecutor>());

      if (!runtimeRes)
      {
        return 3;
      }

      auto runtimePtr = std::move(*runtimeRes);
      auto const subscription = runtimePtr->runtime().playback().events().onSnapshot(
        [&](PlaybackSnapshot const&)
        {
          if (destroy)
          {
            runtimePtr.reset();
          }
          else
          {
            runtimePtr->shutdown();
          }
        });
      runtimePtr->runtime().playback().commands().setMuted(true);
      return 3;
    }

    std::int32_t runPlaybackServiceSnapshotOffExecutor(std::string_view const scratchName)
    {
      auto executorPtr = std::make_unique<ProbeQueuedExecutor>();
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::move(executorPtr));

      if (!runtimeRes)
      {
        return 3;
      }

      auto const runtimePtr = std::move(*runtimeRes);
      auto const* const playback = &runtimePtr->runtime().playback();
      auto worker = std::jthread{[playback] { [[maybe_unused]] auto const& snapshot = playback->snapshot(); }};
      worker.join();
      return 3;
    }

    std::int32_t runPlaybackServiceCommandOffExecutor(std::string_view const scratchName)
    {
      auto executorPtr = std::make_unique<ProbeQueuedExecutor>();
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::move(executorPtr));

      if (!runtimeRes)
      {
        return 3;
      }

      auto const runtimePtr = std::move(*runtimeRes);
      auto* const commands = &runtimePtr->runtime().playback().commands();
      auto worker = std::jthread{[commands] { commands->setMuted(true); }};
      worker.join();
      return 3;
    }

    std::int32_t runPlaybackServiceEventOffExecutor(std::string_view const scratchName)
    {
      auto executorPtr = std::make_unique<ProbeQueuedExecutor>();
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::move(executorPtr));

      if (!runtimeRes)
      {
        return 3;
      }

      auto const runtimePtr = std::move(*runtimeRes);
      auto* const events = &runtimePtr->runtime().playback().events();
      auto worker = std::jthread{
        [events]
        { [[maybe_unused]] auto const subscription = events->onSnapshot([](PlaybackSnapshot const&) noexcept {}); }};
      worker.join();
      return 3;
    }

    std::int32_t runViewServiceReadOffExecutor(std::string_view const scratchName)
    {
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::make_unique<ProbeQueuedExecutor>());

      if (!runtimeRes)
      {
        return 3;
      }

      auto const runtimePtr = std::move(*runtimeRes);
      auto const* const views = &runtimePtr->runtime().views();
      auto worker = std::jthread{[views] { std::ignore = views->findTrackListState(kInvalidViewId); }};
      worker.join();
      return 3;
    }

    std::int32_t runRuntimeOrderingOffExecutor(std::string_view const scratchName)
    {
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::make_unique<ProbeQueuedExecutor>());

      if (!runtimeRes)
      {
        return 3;
      }

      auto runtimePtr = std::move(*runtimeRes);
      auto worker = std::jthread{[&runtimePtr] { runtimePtr->runtime().setTextOrderingPolicy(nullptr); }};
      worker.join();
      return 3;
    }

    // A protected schema whose serializer writes another version than its own,
    // or none when optWrittenVersion is empty.
    struct MisversionedProtectedSchema final
    {
      static constexpr std::uint32_t kVersion = 1;

      std::optional<std::uint32_t> optWrittenVersion;

      Result<> serialize(ryml::NodeRef node, std::uint32_t const& value) const
      {
        auto writer = yaml::MapWriter{node};

        if (optWrittenVersion)
        {
          writer.scalar("version", *optWrittenVersion);
        }

        writer.scalar("value", value);
        return std::move(writer).finish();
      }

      Result<std::uint32_t> deserialize(ryml::ConstNodeRef /*node*/, std::uint32_t const& seed) const { return seed; }
    };

    std::int32_t runConfigProtectedSchemaSave(std::string_view const scratchName,
                                              std::optional<std::uint32_t> const optWrittenVersion)
    {
      if (scratchName.empty())
      {
        return 3;
      }

      auto store = ConfigStore{std::filesystem::temp_directory_path() / std::string{scratchName} / "config.yaml"};
      std::ignore =
        store.save("probe", std::uint32_t{1}, MisversionedProtectedSchema{.optWrittenVersion = optWrittenVersion});
      return 3;
    }

    std::int32_t runWorkspaceObservationAdmissionException(std::string_view const scratchName)
    {
      auto executorPtr = std::make_unique<RejectingDeferExecutor>();
      auto* const executor = executorPtr.get();
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::move(executorPtr));

      if (!runtimeRes)
      {
        return 3;
      }

      auto const runtimePtr = std::move(*runtimeRes);
      auto preset = CustomTrackPresentationPreset{};
      preset.label = "probe";
      preset.spec.presetId = CustomPresetId{1};
      executor->rejectNext();
      std::ignore = runtimePtr->runtime().workspace().addCustomPreset(preset);
      return 3;
    }

    std::optional<ViewId> createProbeView(AppRuntime& runtime)
    {
      auto viewRes = runtime.workspace().navigate(NavigationRequest{.target = GlobalViewKind::AllTracks});

      if (!viewRes)
      {
        return std::nullopt;
      }

      return *viewRes;
    }

    std::int32_t runViewProjectionObservationAdmissionException(std::string_view const scratchName)
    {
      auto executorPtr = std::make_unique<RejectingDeferExecutor>();
      auto* const executor = executorPtr.get();
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::move(executorPtr));

      if (!runtimeRes)
      {
        return 3;
      }

      auto const runtimePtr = std::move(*runtimeRes);
      auto& runtime = runtimePtr->runtime();
      auto const optViewId = createProbeView(runtime);

      if (!optViewId)
      {
        return 3;
      }

      executor->rejectNext();
      std::ignore = runtime.views().setFilter(*optViewId, "$year > 2000");
      return 3;
    }

    std::int32_t runViewPresentationObservationAdmissionException(std::string_view const scratchName)
    {
      auto executorPtr = std::make_unique<RejectingDeferExecutor>();
      auto* const executor = executorPtr.get();
      auto runtimeRes = makePlaybackProbeRuntime(scratchName, std::move(executorPtr));

      if (!runtimeRes)
      {
        return 3;
      }

      auto const runtimePtr = std::move(*runtimeRes);
      auto& runtime = runtimePtr->runtime();
      auto const optViewId = createProbeView(runtime);

      if (!optViewId)
      {
        return 3;
      }

      auto const sort = TrackColumnSort{.column = TrackField::Title, .ascending = false};
      executor->rejectNext();
      std::ignore = runtime.views().setColumnSort(*optViewId, sort);
      return 3;
    }

    std::int32_t runSignalObserverException()
    {
      auto signal = async::Signal<>{};
      [[maybe_unused]] auto const subscription = signal.connect([] { throw std::runtime_error{"probe exception"}; });
      signal.emit();
      return 3;
    }

    std::int32_t runSignalPayloadCopyException(bool const terminal)
    {
      struct Payload final
      {
        Payload() = default;
        Payload(Payload const& /*other*/) { throw std::runtime_error{"probe payload copy"}; }
        Payload(Payload&&) noexcept = default;
        Payload& operator=(Payload const&) = delete;
        Payload& operator=(Payload&&) = delete;
        ~Payload() = default;
      };

      auto signal = async::Signal<Payload>{};
      auto const subscription = signal.connect([](Payload const&) {});
      // A prvalue enters either public call without copying. Only delivery can throw.
      if (terminal)
      {
        signal.emitAndDisconnect(Payload{});
      }
      else
      {
        signal.emit(Payload{});
      }

      return 3;
    }

    std::int32_t runSignalConnectOffOwner()
    {
      auto signal = async::Signal<>{};
      auto worker =
        std::jthread{[&signal] { [[maybe_unused]] auto const subscription = signal.connect([] noexcept {}); }};
      worker.join();
      return 3;
    }

    std::int32_t runSignalDisconnectOffOwner()
    {
      auto signal = async::Signal<>{};
      auto subscription = signal.connect([] noexcept {});
      auto worker = std::jthread{[&subscription] { subscription.reset(); }};
      worker.join();
      return 3;
    }

    std::int32_t runSignalEmitOffOwner()
    {
      auto signal = async::Signal<>{};
      auto worker = std::jthread{[&signal] { signal.emit(); }};
      worker.join();
      return 3;
    }

    std::int32_t runTaskFutureMissingResult()
    {
      auto promise = std::promise<async::detail::TaskFuturePayload<std::int32_t>>{};
      auto future = async::TaskFuture<std::int32_t>{promise.get_future()};
      promise.set_value(async::detail::TaskFuturePayload<std::int32_t>{});
      std::ignore = future.get();
      return 3;
    }

#ifdef _WIN32
    std::int32_t runDestructiveRestartReleaseException()
    {
      auto launched = std::atomic_bool{false};
      fatalProbeState().successorLaunched = &launched;

      if (!tryRegisterFatalSink(tryAcceptProbeFatal))
      {
        return 3;
      }

      std::ignore = winui::executeDestructiveLibraryRestart({
        .prepareActiveGraph = [] -> Result<> { return {}; },
        .releaseActiveGraph = [] { throw std::runtime_error{"probe exception"}; },
        .launchSuccessor = [&launched] -> Result<>
        {
          launched.store(true);
          return {};
        },
        .reportPreparationFailure = {},
        .reportLaunchFailure = {},
        .exitProcess = {},
      });
      return 3;
    }

    std::int32_t runDestructiveRestartLaunchException()
    {
      std::ignore = winui::executeDestructiveLibraryRestart({
        .prepareActiveGraph = [] -> Result<> { return {}; },
        .releaseActiveGraph = [] {},
        .launchSuccessor = [] -> Result<> { throw std::runtime_error{"probe exception"}; },
        .reportPreparationFailure = {},
        .reportLaunchFailure = {},
        .exitProcess = {},
      });
      return 3;
    }
#endif
  } // namespace

  std::int32_t runRuntimeFatalProbeScenario(std::string_view const scenario)
  {
    auto const [name, scratchName] = splitScenario(scenario);

    if (name == "duplicate-prepared-next")
    {
      detail::expectPreparedNextSlotAvailable(true);
    }

    if (name == "yaml-export-missing-cover-resource")
    {
      return runYamlExportMissingCoverResource(scratchName);
    }

    if (name == "snapshot-missing-manifest")
    {
      return runSnapshotBrokenBinding(scratchName, BrokenBinding::RowWithoutManifest);
    }

    if (name == "snapshot-file-size-missing-manifest")
    {
      return runSnapshotBrokenBinding(scratchName, BrokenBinding::FileSizeWithoutManifest);
    }

    if (name == "snapshot-modified-time-missing-manifest")
    {
      return runSnapshotBrokenBinding(scratchName, BrokenBinding::ModifiedTimeWithoutManifest);
    }

    if (name == "snapshot-missing-carrier-member")
    {
      return runSnapshotBrokenBinding(scratchName, BrokenBinding::MissingMember);
    }

    if (name == "snapshot-whole-file-member")
    {
      return runSnapshotBrokenBinding(scratchName, BrokenBinding::WholeFileMember);
    }

    if (name == "projection-source-order-mismatch")
    {
      return runProjectionSourceOrderMismatch(scratchName);
    }

    if (name == "library-publication-admission-exception")
    {
      return runLibraryPublicationFailure(scratchName, PublicationFailurePhase::Admission);
    }

    if (name == "library-publication-replica-exception")
    {
      return runLibraryPublicationFailure(scratchName, PublicationFailurePhase::Replica);
    }

    if (name == "library-publication-observer-exception")
    {
      return runLibraryPublicationFailure(scratchName, PublicationFailurePhase::Observer);
    }

    if (name == "library-publication-completion-exception")
    {
      return runLibraryPublicationFailure(scratchName, PublicationFailurePhase::Completion);
    }

    if (name == "library-publication-completion-ack-invariant")
    {
      return runLibraryPublicationCompletionAckFailure();
    }

    if (name == "library-control-delivery-closing-race")
    {
      return runControlDeliveryClosingRace(scratchName);
    }

    if (name == "library-nested-delivery-destruction")
    {
      return runLibraryNestedDeliveryDestruction();
    }

    if (name == "library-mutation-execute-after-apply")
    {
      return runLibraryMutationExecuteContract(scratchName, true);
    }

    if (name == "library-mutation-prestamped-changeset")
    {
      return runLibraryMutationExecuteContract(scratchName, false);
    }

    if (name == "operation-cancelled-empty-rethrow")
    {
      return runEmptyExceptionRethrow();
    }

    if (name == "runtime-callback-hop-dispatch-exception")
    {
      return runCallbackHopDispatchException();
    }

    if (name == "runtime-spawn-logged-exception")
    {
      return runSpawnLoggedException();
    }

    if (name == "runtime-cancellable-exception")
    {
      return runCancellableException();
    }

    if (name == "runtime-lifetime-exception")
    {
      return runLifetimeException();
    }

    if (name == "resource-byte-reader-invoke-allocation-failure")
    {
      return runResourceReaderAllocationFailure(true);
    }

    if (name == "resource-byte-reader-await-allocation-failure")
    {
      return runResourceReaderAllocationFailure(false);
    }

    if (name == "runtime-shutdown-exception")
    {
      return runShutdownException();
    }

    if (name == "runtime-shutdown-cancellation")
    {
      return runShutdownCancellation();
    }

    if (name == "queued-executor-callback-exception")
    {
      return runQueuedExecutorException();
    }

    if (name == "queued-executor-final-drain-limit")
    {
      return runQueuedExecutorFinalDrainLimit();
    }

    if (name == "playback-publication-admission-exception")
    {
      return runPlaybackPublicationAdmissionException(scratchName);
    }

    if (name == "playback-command-drain-admission-exception")
    {
      return runPlaybackCommandDrainAdmissionException(scratchName);
    }

    if (name == "playback-command-exception")
    {
      return runPlaybackCommandException(scratchName);
    }

    if (name == "playback-reveal-off-executor")
    {
      return runPlaybackRevealOffExecutor(scratchName);
    }

    if (name == "playback-service-destroy-from-snapshot" || name == "playback-service-shutdown-from-snapshot")
    {
      return runPlaybackServiceTeardownFromSnapshot(scratchName, name == "playback-service-destroy-from-snapshot");
    }

    if (name == "playback-service-snapshot-off-executor")
    {
      return runPlaybackServiceSnapshotOffExecutor(scratchName);
    }

    if (name == "playback-service-command-off-executor")
    {
      return runPlaybackServiceCommandOffExecutor(scratchName);
    }

    if (name == "playback-service-event-off-executor")
    {
      return runPlaybackServiceEventOffExecutor(scratchName);
    }

    if (name == "runtime-ordering-off-executor")
    {
      return runRuntimeOrderingOffExecutor(scratchName);
    }

    if (name == "view-service-read-off-executor")
    {
      return runViewServiceReadOffExecutor(scratchName);
    }

    if (name == "workspace-observation-admission-exception")
    {
      return runWorkspaceObservationAdmissionException(scratchName);
    }

    if (name == "config-protected-schema-without-version")
    {
      return runConfigProtectedSchemaSave(scratchName, std::nullopt);
    }

    if (name == "config-protected-schema-other-version")
    {
      return runConfigProtectedSchemaSave(scratchName, MisversionedProtectedSchema::kVersion + 1);
    }

    if (name == "view-projection-observation-admission-exception")
    {
      return runViewProjectionObservationAdmissionException(scratchName);
    }

    if (name == "view-presentation-observation-admission-exception")
    {
      return runViewPresentationObservationAdmissionException(scratchName);
    }

    if (name == "signal-observer-exception")
    {
      return runSignalObserverException();
    }

    if (name == "signal-emit-payload-copy-exception" || name == "signal-terminal-payload-copy-exception")
    {
      return runSignalPayloadCopyException(name == "signal-terminal-payload-copy-exception");
    }

    if (name == "signal-connect-off-owner")
    {
      return runSignalConnectOffOwner();
    }

    if (name == "signal-disconnect-off-owner")
    {
      return runSignalDisconnectOffOwner();
    }

    if (name == "signal-emit-off-owner")
    {
      return runSignalEmitOffOwner();
    }

    if (name == "task-future-missing-result")
    {
      return runTaskFutureMissingResult();
    }

#ifdef _WIN32
    if (name == "destructive-restart-release-exception")
    {
      return runDestructiveRestartReleaseException();
    }

    if (name == "destructive-restart-launch-exception")
    {
      return runDestructiveRestartLaunchException();
    }
#endif

    return 2;
  }
} // namespace ao::rt::test
