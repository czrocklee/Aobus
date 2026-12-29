// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "audio/NullBackend.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/PlaybackSessionPersistence.h"
#include "runtime/PlaybackSessionState.h"
#include "runtime/PlaybackSessionYamlSchema.h"
#include "runtime/playback/PlaybackCursor.h"
#include "runtime/playback/PlaybackCursorSession.h"
#include "runtime/playback/PlaybackSuccession.h"
#include "runtime/playback/PlaybackTransport.h"
#include "runtime/playback/ShuffleHistory.h"
#include "runtime/test/PlaybackSuccessionTransportTestSupport.h"
#include "runtime/test/PlaybackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Sleeper.h>
#include <ao/audio/Backend.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/Device.h>
#include <ao/audio/Property.h>
#include <ao/audio/RenderTarget.h>
#include <ao/audio/SignalFormat.h>
#include <ao/audio/Transport.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/i18n/IcuTextOrdering.h>
#include <ao/library/LibraryUri.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/PlaybackLaunchSpec.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/PreparedPlayback.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibraryImportPlan.h>
#include <ao/rt/library/LibraryJobs.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/rt/library/ScanPlan.h>
#include <ao/rt/ordering/TextOrderingPolicy.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackEvents.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/utility/ScopedRegistration.h>
#include <ao/utility/Uuid.h>
#include <ao/yaml/RymlAdapter.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <ios>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    constexpr auto kPlaybackSessionV1SortFieldOrdinals = std::to_array<std::pair<TrackSortField, std::int32_t>>({
      {TrackSortField::Artist, 0},
      {TrackSortField::Album, 1},
      {TrackSortField::AlbumArtist, 2},
      {TrackSortField::Genre, 3},
      {TrackSortField::Composer, 4},
      {TrackSortField::Conductor, 5},
      {TrackSortField::Ensemble, 6},
      {TrackSortField::Work, 7},
      {TrackSortField::Movement, 8},
      {TrackSortField::Soloist, 9},
      {TrackSortField::Year, 10},
      {TrackSortField::DiscNumber, 11},
      {TrackSortField::TrackNumber, 12},
      {TrackSortField::Title, 13},
      {TrackSortField::Duration, 14},
      {TrackSortField::RecordingYear, 15},
      {TrackSortField::RecordingDate, 16},
    });

    TrackId addPlayableTrack(AppRuntimeOwner& owner,
                             std::string title,
                             std::uint16_t const year = 2020,
                             compat::MoveOnlyFunction<void()> settlePublication = {})
    {
      auto const uri =
        audio::test::installAudioFixture(owner.runtime().musicRoot(), "basic_metadata.flac", "session-playable.flac");
      return addRuntimeTrack(owner,
                             library::test::TrackSpec{
                               .title = std::move(title),
                               .uri = uri,
                               .year = year,
                               .duration = std::chrono::seconds{10},
                             },
                             std::move(settlePublication));
    }

    void settlePublication(QueuedExecutor& executor)
    {
      executor.drain();
    }
    void settlePublication(ManualExecutor& executor)
    {
      executor.runUntilIdle();
    }

    template<typename ExecutorT>
    TrackId addPlayableTrack(AppRuntimeOwner& owner,
                             ExecutorT& executor,
                             std::string title,
                             std::uint16_t const year = 2020)
    {
      return addPlayableTrack(owner, std::move(title), year, [&executor] { settlePublication(executor); });
    }

    // Creates a track whose media file stays at a test-chosen path under the
    // music root, so a test can withdraw and restore that exact file around a
    // playback attempt.
    template<typename ExecutorT>
    TrackId addTrackWithOwnedMedia(AppRuntimeOwner& owner,
                                   ExecutorT& executor,
                                   std::string_view const mediaName,
                                   std::string title)
    {
      auto& runtime = owner.runtime();
      auto& commands = owner.libraryCommands();
      audio::test::installAudioFixture(runtime.musicRoot(), "basic_metadata.flac", mediaName);
      auto const createdRes =
        runRuntimeTask(runtime, commands.createTrackFromFileAsync(runtime.musicRoot() / mediaName));
      REQUIRE(createdRes);
      auto const trackId = createdRes->trackId;
      auto const targetsRes = runtime.library().bindTrackTargets(std::span{&trackId, std::size_t{1}});
      REQUIRE(targetsRes);
      auto const patchRes = runRuntimeTask(
        runtime,
        commands.updateMetadataAsync(
          *targetsRes,
          metadataPatch(library::test::TrackSpec{.title = std::move(title), .duration = std::chrono::seconds{10}})));
      REQUIRE(patchRes);
      REQUIRE((patchRes->status == AuthoringStatus::Applied || patchRes->status == AuthoringStatus::NoOp));
      settlePublication(executor);
      return trackId;
    }

    // Moves a track's file under the music root and relinks it with a scan,
    // which matches the moved file by its indexed audio identity.
    template<typename ExecutorT>
    void relinkByScan(AppRuntimeOwner& owner,
                      ExecutorT& executor,
                      std::string_view const fromName,
                      std::string_view const toName,
                      TrackId const trackId)
    {
      auto& runtime = owner.runtime();
      auto& jobs = owner.libraryJobs();
      REQUIRE(runRuntimeTask(runtime, jobs.backfillAudioIdentityAsync()));
      auto const destination = runtime.musicRoot() / toName;
      std::filesystem::create_directories(destination.parent_path());
      std::filesystem::rename(runtime.musicRoot() / fromName, destination);
      auto planRes = runRuntimeTask(runtime, jobs.buildScanPlanAsync());
      REQUIRE(planRes);
      REQUIRE(planRes->count(ScanClassification::Moved) == 1);
      auto const appliedRes = runRuntimeTask(runtime, jobs.applyScanPlanAsync(std::move(*planRes)));
      REQUIRE(appliedRes);
      REQUIRE(appliedRes->relinkedIds == std::vector{trackId});
      settlePublication(executor);
    }

    ViewId createView(AppRuntime& runtime, std::string filterExpression = {}, std::vector<TrackSortTerm> sortBy = {})
    {
      runtime.sources().reloadAllTracks();
      auto request = NavigationRequest{
        .target =
          FilteredListTarget{
            .listId = kAllTracksListId,
            .filterExpression = std::move(filterExpression),
          },
      };

      if (!sortBy.empty())
      {
        request.optPresentation = NavigationPresentation{.spec = TrackPresentationSpec{.sortBy = std::move(sortBy)}};
      }

      auto const createdRes = runtime.workspace().navigate(request);
      REQUIRE(createdRes);
      return *createdRes;
    }

    auto makePlaybackSessionRuntime(ao::test::TempDir const& tempDir,
                                    QueuedExecutor*& executor,
                                    ConfigStore* playbackSessionConfigStore = nullptr,
                                    async::Sleeper* sleeper = nullptr,
                                    TextOrderingPolicy const* textOrderingPolicy = nullptr)
    {
      auto executorPtr = std::make_unique<QueuedExecutor>();
      executor = executorPtr.get();
      return makeRuntime(tempDir, std::move(executorPtr), playbackSessionConfigStore, sleeper, textOrderingPolicy);
    }

    template<typename ExecutorT>
    Result<> startFromViewAndWait(AppRuntime& runtime, ExecutorT& executor, ViewId const viewId, TrackId const trackId)
    {
      std::ignore = executor.tryDrainUntil([&] { return runtime.playback().snapshot().transport.ready; });
      return admitPlaybackAndWait(
        executor,
        [&] { return runtime.playback().commands().startFromView(viewId, trackId); },
        [&] { return runtime.playback().snapshot().transport.positionRevision; });
    }

    PlaybackSessionState storedSession(ConfigStore& store)
    {
      auto session = PlaybackSessionState{};
      auto const loadedRes = store.load(kPlaybackSessionConfigGroup, session, PlaybackSessionYamlSchema{});
      REQUIRE(loadedRes);
      REQUIRE(*loadedRes);
      return session;
    }

    void storeSession(ConfigStore& store, PlaybackSessionState const& session)
    {
      REQUIRE(store.save(kPlaybackSessionConfigGroup, session, PlaybackSessionYamlSchema{}));
    }

    // Stamps a payload with the identity a save on @p runtime records, so the
    // restore reaches the restore matrix instead of failing the identity check.
    PlaybackSessionState savedFor(AppRuntime const& runtime, PlaybackSessionState session)
    {
      auto const reader = runtime.library().snapshot();
      session.libraryId = reader.libraryId();
      // An absent track keeps a file no track holds, as an ordinary deletion does.
      session.currentTrackUri = reader.trackUri(session.currentTrackId).value_or("deleted.flac");
      return session;
    }

    void storeSavedSession(AppRuntime const& runtime, ConfigStore& store, PlaybackSessionState const& session)
    {
      storeSession(store, savedFor(runtime, session));
    }

    struct OrderedListView final
    {
      ListId listId = kInvalidListId;
      ViewId viewId = kInvalidViewId;
    };

    OrderedListView createOrderedListView(AppRuntimeOwner& owner,
                                          QueuedExecutor& executor,
                                          std::vector<TrackId> trackIds,
                                          std::vector<TrackSortTerm> sortBy = {})
    {
      auto& runtime = owner.runtime();
      auto& commands = owner.libraryCommands();
      auto const membershipTag = std::array{std::string{"playbacksessionorder"}};
      auto targetsRes = runtime.library().bindTrackTargets(trackIds);
      INFO((targetsRes ? "initial membership targets bound" : targetsRes.error().message));
      REQUIRE(targetsRes);
      auto membershipResultValueRes =
        runRuntimeTask(runtime, commands.editTagsAsync(*targetsRes, {membershipTag.begin(), membershipTag.end()}, {}));
      INFO((membershipResultValueRes ? "initial membership updated" : membershipResultValueRes.error().message));
      REQUIRE(membershipResultValueRes);
      auto const& membershipRes = *membershipResultValueRes;
      REQUIRE((membershipRes.status == AuthoringStatus::Applied || membershipRes.status == AuthoringStatus::NoOp));
      executor.drain();
      runtime.sources().reloadAllTracks();
      auto listRes = runRuntimeTask(runtime,
                                    commands.createListAsync(ListDraft{
                                      .name = "Playback session order",
                                      .expression = "#playbacksessionorder",
                                    }));
      INFO((listRes ? "playback List created" : listRes.error().message));
      REQUIRE(listRes);
      auto const listId = *listRes;
      executor.drain();
      auto request = NavigationRequest{
        .target = FilteredListTarget{.listId = listId, .filterExpression = {}},
        .optPresentation = NavigationPresentation{.spec = TrackPresentationSpec{.presetId = BuiltinPreset::ListOrder}},
      };

      if (!sortBy.empty())
      {
        request.optPresentation = NavigationPresentation{.spec = TrackPresentationSpec{.sortBy = std::move(sortBy)}};
      }

      auto const createdRes = runtime.workspace().navigate(request);
      REQUIRE(createdRes);
      return OrderedListView{.listId = listId, .viewId = *createdRes};
    }

    void setOrderedListViewMembership(AppRuntimeOwner& owner,
                                      std::span<TrackId const> const trackIds,
                                      bool const included)
    {
      auto& runtime = owner.runtime();
      auto& commands = owner.libraryCommands();
      auto const membershipTag = std::array{std::string{"playbacksessionorder"}};
      auto targetsRes = runtime.library().bindTrackTargets(trackIds);
      INFO((targetsRes ? "membership targets bound" : targetsRes.error().message));
      REQUIRE(targetsRes);
      auto task = included ? commands.editTagsAsync(*targetsRes, {membershipTag.begin(), membershipTag.end()}, {})
                           : commands.editTagsAsync(*targetsRes, {}, {membershipTag.begin(), membershipTag.end()});
      auto resultValueRes = runRuntimeTask(runtime, std::move(task));
      INFO((resultValueRes ? "membership updated" : resultValueRes.error().message));
      REQUIRE(resultValueRes);
      auto const& result = *resultValueRes;
      REQUIRE((result.status == AuthoringStatus::Applied || result.status == AuthoringStatus::NoOp));
    }

    AuthoringResult<MoveListOrderReply> moveOrderedListViewOrder(AppRuntimeOwner& owner,
                                                                 OrderedListView const& view,
                                                                 std::span<TrackId const> const selectedTrackIds,
                                                                 std::optional<TrackId> const optBeforeTrackId)
    {
      auto& runtime = owner.runtime();
      auto const effectiveTrackIds = ao::test::requireValue(runtime.views().listSourceTrackIds(view.viewId));
      auto const binding = ao::test::requireValue(runtime.library().bindListOrder(view.listId, effectiveTrackIds));
      return ao::test::requireValue(
        runRuntimeTask(runtime,
                       owner.libraryCommands().moveListOrderAsync(
                         binding, {selectedTrackIds.begin(), selectedTrackIds.end()}, optBeforeTrackId)));
    }

    std::vector<TrackId> projectionTrackIds(TrackListProjection const& projection)
    {
      auto trackIds = std::vector<TrackId>{};
      trackIds.reserve(projection.size());

      for (std::size_t index = 0; index < projection.size(); ++index)
      {
        trackIds.push_back(projection.trackIdAt(index));
      }

      return trackIds;
    }

    std::vector<TrackId> playbackProjectionTrackIds(AppRuntime& runtime, ViewId const viewId)
    {
      auto launchSpec = ao::test::requireValue(runtime.views().capturePlaybackLaunchSpec(viewId));
      auto const viewProjectionPtr = ao::test::requireValue(runtime.views().findTrackListProjection(viewId));
      REQUIRE(viewProjectionPtr->size() > 0);
      auto sessionPtr = ao::test::requireValue(
        PlaybackCursorSession::create(std::move(launchSpec),
                                      viewProjectionPtr->trackIdAt(0),
                                      runtime.sources(),
                                      runtime.views(),
                                      RepeatMode::Off,
                                      ShuffleMode::Off,
                                      [](std::span<TrackId const> const candidates)
                                      { return candidates.empty() ? kInvalidTrackId : candidates.front(); }));

      auto trackIds = std::vector<TrackId>{};
      trackIds.reserve(sessionPtr->projectionSize());

      for (std::size_t index = 0; index < sessionPtr->projectionSize(); ++index)
      {
        trackIds.push_back(sessionPtr->trackIdAt(index));
      }

      return trackIds;
    }

    std::string rawPlaybackSessionYaml(TrackId const trackId,
                                       std::string_view const schemaLine,
                                       std::string_view const sortBy,
                                       std::string_view const libraryIdLine)
    {
      return std::format("playback-session:\n"
                         "{}"
                         "{}"
                         "  sourceListId: {}\n"
                         "  quickFilterExpression: ''\n"
                         "  sortBy: {}\n"
                         "  currentTrackId: {}\n"
                         "  currentTrackUri: current.flac\n"
                         "  anchorIndex: 0\n"
                         "  positionMs: 0\n"
                         "  shuffleMode: 0\n"
                         "  repeatMode: 0\n"
                         "  volume: 1\n"
                         "  muted: false\n",
                         schemaLine,
                         libraryIdLine,
                         kAllTracksListId.raw(),
                         sortBy,
                         trackId.raw());
    }

    void writeWorkspaceYaml(ao::test::TempDir const& tempDir, std::string_view const yaml)
    {
      auto output = std::ofstream{tempDir.path() / "workspace.yaml", std::ios::binary};
      REQUIRE(output);
      output << yaml;
      REQUIRE(output.good());
    }

    // A ready audio provider whose backend can be armed to reject setProperty for
    // one property. Session restore applies volume then mute, so the fixture
    // exposes the resulting sequential partial state through the public restore
    // workflow. The arm outlives the backends that borrow it.
    class PropertyFailArm final
    {
    public:
      void arm(audio::PropertyId const id) { _optFailing = id; }
      std::optional<audio::PropertyId> failing() const { return _optFailing; }

    private:
      std::optional<audio::PropertyId> _optFailing{};
    };

    class ArmedFailBackend final : public audio::NullBackend
    {
    public:
      ArmedFailBackend(audio::BackendId backendId, audio::ProfileId profileId, PropertyFailArm const& arm)
        : _backendId{std::move(backendId)}, _profileId{std::move(profileId)}, _arm{&arm}
      {
      }

      audio::BackendId backendId() const override { return _backendId; }
      audio::ProfileId profileId() const override { return _profileId; }

      Result<> setProperty(audio::PropertyId const id, audio::PropertyValue const& value) override
      {
        if (_arm->failing() == id)
        {
          return makeFailure(Error::Code::IoError, "property rejected");
        }

        return NullBackend::setProperty(id, value);
      }

    private:
      audio::BackendId _backendId;
      audio::ProfileId _profileId;
      PropertyFailArm const* _arm;
    };

    class PropertyFailProvider final : public audio::BackendProvider
    {
    public:
      explicit PropertyFailProvider(PropertyFailArm const& arm)
        : _arm{&arm}
      {
      }

      void shutdown() noexcept override {}

      utility::ScopedRegistration subscribeDevices(OnDevicesChangedCallback callback) override
      {
        if (callback)
        {
          callback(_status.devices);
        }

        return utility::ScopedRegistration{};
      }

      Status status() const override { return _status; }

      std::unique_ptr<audio::Backend> createBackend(audio::Device const& device,
                                                    audio::ProfileId const& profile) override
      {
        return std::make_unique<ArmedFailBackend>(device.backendId, profile, *_arm);
      }

      utility::ScopedRegistration subscribeGraph(std::string_view /*routeAnchor*/,
                                                 OnGraphChangedCallback /*callback*/) override
      {
        return utility::ScopedRegistration{};
      }

    private:
      PropertyFailArm const* _arm;
      Status _status = makeReadyAudioStatus();
    };

    class VolumeCapabilityBackend final : public audio::NullBackend
    {
    public:
      VolumeCapabilityBackend(audio::BackendId backendId, audio::ProfileId profileId, bool const hardwareAssisted)
        : _backendId{std::move(backendId)}, _profileId{std::move(profileId)}, _hardwareAssisted{hardwareAssisted}
      {
      }

      audio::BackendId backendId() const override { return _backendId; }
      audio::ProfileId profileId() const override { return _profileId; }

      audio::PropertyInfo queryProperty(audio::PropertyId const id) const noexcept override
      {
        auto info = NullBackend::queryProperty(id);

        if (id == audio::PropertyId::Volume)
        {
          info.isHardwareAssisted = _hardwareAssisted;
        }

        return info;
      }

    private:
      audio::BackendId _backendId;
      audio::ProfileId _profileId;
      bool _hardwareAssisted = false;
    };

    class VolumeCapabilityProvider final : public audio::BackendProvider
    {
    public:
      VolumeCapabilityProvider()
        : _status{makeReadyAudioStatus()}
      {
        _status.devices.push_back(audio::Device{
          .id = audio::DeviceId{"hardware_volume_device"},
          .displayName = "Hardware volume device",
          .description = "Test output with hardware-assisted volume",
          .backendId = _status.descriptor.id,
        });
      }

      void shutdown() noexcept override {}

      utility::ScopedRegistration subscribeDevices(OnDevicesChangedCallback callback) override
      {
        if (callback)
        {
          callback(_status.devices);
        }

        return {};
      }

      Status status() const override { return _status; }

      std::unique_ptr<audio::Backend> createBackend(audio::Device const& device,
                                                    audio::ProfileId const& profile) override
      {
        return std::make_unique<VolumeCapabilityBackend>(
          device.backendId, profile, device.id == audio::DeviceId{"hardware_volume_device"});
      }

      utility::ScopedRegistration subscribeGraph(std::string_view /*routeAnchor*/,
                                                 OnGraphChangedCallback /*callback*/) override
      {
        return {};
      }

    private:
      Status _status;
    };

    struct RenderCaptureState final
    {
      audio::RenderTarget* renderTarget = nullptr;
    };

    class RenderCaptureBackend final : public audio::NullBackend
    {
    public:
      explicit RenderCaptureBackend(std::shared_ptr<RenderCaptureState> statePtr)
        : _statePtr{std::move(statePtr)}
      {
      }

      audio::BackendOpenResult open(audio::SignalFormat const& sourceFormat, audio::RenderTarget& renderTarget) override
      {
        _statePtr->renderTarget = &renderTarget;
        return audio::NullBackend::open(sourceFormat, renderTarget);
      }

      audio::BackendId backendId() const override { return audio::BackendId{"test_backend"}; }
      audio::ProfileId profileId() const override { return audio::kProfileShared; }

    private:
      std::shared_ptr<RenderCaptureState> _statePtr;
    };

    class RenderCaptureProvider final : public audio::BackendProvider
    {
    public:
      explicit RenderCaptureProvider(std::shared_ptr<RenderCaptureState> statePtr)
        : _statePtr{std::move(statePtr)}
      {
      }

      void shutdown() noexcept override {}

      utility::ScopedRegistration subscribeDevices(OnDevicesChangedCallback callback) override
      {
        if (callback)
        {
          callback(_status.devices);
        }

        return {};
      }

      Status status() const override { return _status; }

      std::unique_ptr<audio::Backend> createBackend(audio::Device const& /*device*/,
                                                    audio::ProfileId const& /*profile*/) override
      {
        return std::make_unique<RenderCaptureBackend>(_statePtr);
      }

      utility::ScopedRegistration subscribeGraph(std::string_view /*routeAnchor*/,
                                                 OnGraphChangedCallback /*callback*/) override
      {
        return {};
      }

    private:
      std::shared_ptr<RenderCaptureState> _statePtr;
      Status _status = makeReadyAudioStatus();
    };
  } // namespace

  TEST_CASE("PlaybackCursorSession - invalid stored source filter rejects launch and restore")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Not playable through invalid source");
    auto listId = kInvalidListId;

    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto builder = library::ListBuilder::makeEmpty().name("Invalid source").filter("(");
      listId = ao::test::requireValue(
        transaction.apply([&builder](library::LibraryWrite& write) { return write.lists().create(builder); }));
      REQUIRE(transaction.commit());
    }

    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto sources = TrackSourceCache{libraryFixture.library(), changes};
    sources.reloadAllTracks();
    auto const views = ViewService{stateOnlyLibraryExecutor(), libraryFixture.library(), sources, changes};

    SECTION("fresh launch")
    {
      auto const res = PlaybackCursorSession::create(
        PlaybackLaunchSpec{.sourceListId = listId}, trackId, sources, views, RepeatMode::Off, ShuffleMode::Off, {});

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK(res.error().message.contains("List " + std::to_string(listId.raw()) + " stored filter"));
    }

    SECTION("restore rejects the source even if the saved track is gone")
    {
      for (auto const optCurrentTrackId : {std::optional{trackId}, std::optional<TrackId>{}})
      {
        CAPTURE(optCurrentTrackId.has_value());
        auto const res = PlaybackCursorSession::createForRestore(PlaybackLaunchSpec{.sourceListId = listId},
                                                                 optCurrentTrackId,
                                                                 0,
                                                                 sources,
                                                                 views,
                                                                 RepeatMode::Off,
                                                                 ShuffleMode::Off,
                                                                 {});

        REQUIRE_FALSE(res);
        CHECK(res.error().code == Error::Code::FormatRejected);
        CHECK(res.error().message.contains("List " + std::to_string(listId.raw()) + " stored filter"));
      }
    }
  }

  TEST_CASE("PlaybackCursorSession - shuffle tries the remaining track when its successor already ended empty")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack("A");
    auto const second = libraryFixture.addTrack("B");
    auto const third = libraryFixture.addTrack("C");
    auto const& library = libraryFixture.library();
    auto const changes = makeStateOnlyLibraryChanges(library);
    auto sources = TrackSourceCache{library, changes};
    sources.reloadAllTracks();
    auto const views = ViewService{stateOnlyLibraryExecutor(), library, sources, changes};
    auto const launchSpec = PlaybackLaunchSpec{
      .sourceListId = kAllTracksListId,
      .order = {.sortBy = {{.field = TrackSortField::Title, .ascending = true}}},
    };
    auto sessionPtr = ao::test::requireValue(PlaybackCursorSession::create(launchSpec,
                                                                           first,
                                                                           sources,
                                                                           views,
                                                                           RepeatMode::Off,
                                                                           ShuffleMode::On,
                                                                           [](std::span<TrackId const> const candidates)
                                                                           { return candidates.front(); }));
    auto const endCurrent = [&]
    {
      auto const request =
        ao::test::requireValue(playbackRequestForTrack(library, sessionPtr->cursor().currentTrackId()));
      return sessionPtr->resolveAfterEmpty(request.input, library);
    };
    auto const start = [](TrackId const id)
    { return PlaybackCursor::CommandResolution{.action = PlaybackCursor::CommandAction::StartTrack, .trackId = id}; };

    REQUIRE(endCurrent() == start(second));
    REQUIRE(sessionPtr->adoptCurrent(second, std::nullopt, ShuffleHistory::TransitionOrigin::Forward));
    REQUIRE(sessionPtr->cursor().resolveNext() == start(first));
    REQUIRE(endCurrent() == start(third));
    REQUIRE(sessionPtr->adoptCurrent(third, std::nullopt, ShuffleHistory::TransitionOrigin::Forward));
    CHECK(endCurrent().action == PlaybackCursor::CommandAction::Stop);
  }

  TEST_CASE("PlaybackCursorSession - an exhausted shuffle reservation survives foreground resolution")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const a = libraryFixture.addTrack("A");
    auto const b = libraryFixture.addTrack("B");
    auto const c = libraryFixture.addTrack("C");
    auto const& library = libraryFixture.library();
    auto const changes = makeStateOnlyLibraryChanges(library);
    auto sources = TrackSourceCache{library, changes};
    sources.reloadAllTracks();
    auto const views = ViewService{stateOnlyLibraryExecutor(), library, sources, changes};
    std::size_t draws = 0;
    auto sessionPtr = ao::test::requireValue(
      PlaybackCursorSession::create(PlaybackLaunchSpec{.sourceListId = kAllTracksListId},
                                    a,
                                    sources,
                                    views,
                                    RepeatMode::Off,
                                    ShuffleMode::On,
                                    [&](std::span<TrackId const> candidates)
                                    {
                                      ++draws;
                                      return std::ranges::contains(candidates, b) ? b : candidates.front();
                                    }));
    REQUIRE(sessionPtr->cursor().resolveNext().trackId == b);
    auto const keep = ShuffleHistory::OnExhaustion::KeepCandidate;
    REQUIRE(sessionPtr->rerollShuffleForward(std::array{b}, keep) == c);
    REQUIRE(sessionPtr->refreshSemanticState().semanticChanged);
    REQUIRE(sessionPtr->cursor().resolveNext().trackId == c);
    REQUIRE(draws == 2);

    REQUIRE_FALSE(sessionPtr->rerollShuffleForward(std::array{b, c}, keep));
    CHECK_FALSE(sessionPtr->refreshSemanticState().semanticChanged);
    CHECK(sessionPtr->cursor().resolveNext().trackId == c);
    CHECK(draws == 2);
  }

  TEST_CASE("PlaybackCursorSession - stale lookahead keeps a latched prepared winner resolvable", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const firstTrackId = libraryFixture.addTrack("First");
    auto const secondTrackId = libraryFixture.addTrack("Second");
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto sources = TrackSourceCache{libraryFixture.library(), changes};
    sources.reloadAllTracks();
    auto const views = ViewService{stateOnlyLibraryExecutor(), libraryFixture.library(), sources, changes};
    auto sessionPtr = ao::test::requireValue(
      PlaybackCursorSession::create(PlaybackLaunchSpec{.sourceListId = kAllTracksListId},
                                    firstTrackId,
                                    sources,
                                    views,
                                    RepeatMode::Off,
                                    ShuffleMode::Off,
                                    [](std::span<TrackId const> const candidates)
                                    { return candidates.empty() ? kInvalidTrackId : candidates.front(); }));
    auto const token = PreparedNextToken{.value = 17, .issuedGeneration = 3};
    auto const anchor = sessionPtr->anchorFor(secondTrackId, sessionPtr->cursor().anchor().anchorIndex());

    // A stale completion must register before attempting to disarm. If render
    // already latched the token, invalidation retires it until natural advance.
    sessionPtr->preparedNextRegistry().activate(token, anchor);
    sessionPtr->invalidatePreparedNext(std::nullopt);

    REQUIRE(sessionPtr->preparedNextRegistry().isRetired(token));
    auto const adoptedRes = sessionPtr->adoptCurrent(secondTrackId, token, ShuffleHistory::TransitionOrigin::Forward);

    REQUIRE(adoptedRes);
    CHECK(sessionPtr->cursor().currentTrackId() == secondTrackId);
    CHECK(sessionPtr->preparedNextRegistry().size() == 0);
  }

  TEST_CASE("PlaybackSession - schema v1 freezes numeric sort-field ordinals")
  {
    static_assert(kPlaybackSessionV1SortFieldOrdinals.size() == kTrackSortFieldCount);
    CHECK(kPlaybackSessionSchemaVersion == 1);

    for (auto const& [field, ordinal] : kPlaybackSessionV1SortFieldOrdinals)
    {
      CHECK(static_cast<std::int32_t>(field) == ordinal);
    }
  }

  TEST_CASE("PlaybackSessionYamlSchema - owns the exact YAML mapping")
  {
    auto const state = PlaybackSessionState{
      .libraryId = utility::parseUuid("123e4567-e89b-12d3-a456-426614174000").value(),
      .sourceListId = kAllTracksListId,
      .quickFilterExpression = "$year > 2000",
      .sortBy = {{.field = TrackSortField::Title, .ascending = false}},
      .currentTrackId = TrackId{42},
      .currentTrackUri = "albums/first.flac",
      .currentTrackOrdinal = 7,
      .anchorIndex = 3,
      .positionMs = 900,
      .shuffleMode = ShuffleMode::On,
      .repeatMode = RepeatMode::All,
      .volume = 0.75F,
      .muted = true,
    };
    auto tree = ryml::Tree{yaml::callbacks()};

    REQUIRE(PlaybackSessionYamlSchema{}.serialize(tree.rootref(), state));
    CHECK(yaml::scalarView(tree.rootref()["schemaVersion"]) == "1");
    CHECK(yaml::scalarView(tree.rootref()["libraryId"]) == "123e4567-e89b-12d3-a456-426614174000");
    CHECK(yaml::scalarView(tree.rootref()["currentTrackUri"]) == "albums/first.flac");
    CHECK(yaml::scalarView(tree.rootref()["currentTrackOrdinal"]) == "7");
    CHECK(yaml::scalarView(tree.rootref()["sortBy"][0]["field"]) == "13");

    auto const decodedRes = PlaybackSessionYamlSchema{}.deserialize(tree.rootref(), PlaybackSessionState{});
    REQUIRE(decodedRes);
    CHECK(*decodedRes == state);
  }

  TEST_CASE("PlaybackSessionYamlSchema - out-of-range wire values cannot alias sort or playback settings")
  {
    auto const state = PlaybackSessionState{
      .sourceListId = kAllTracksListId,
      .sortBy = {{.field = TrackSortField::Title}},
      .currentTrackId = TrackId{1},
      .currentTrackUri = "first.flac",
    };

    auto const schema = PlaybackSessionYamlSchema{};

    for (auto const key : std::to_array<std::string_view>({"field", "ascending", "shuffleMode", "repeatMode"}))
    {
      for (std::string_view const value : {"256", "-256"})
      {
        CAPTURE(key, value);
        auto tree = ryml::Tree{yaml::callbacks()};
        auto root = tree.rootref();
        REQUIRE(schema.serialize(root, state));
        REQUIRE(schema.deserialize(root, {}));
        auto parent = key == "field" || key == "ascending" ? root["sortBy"][0] : root;
        yaml::setValue(parent[yaml::toCsubstr(key)], value);

        auto const res = schema.deserialize(root, {});
        REQUIRE_FALSE(res);
        CHECK(res.error().code == (key == "ascending" ? Error::Code::FormatRejected : Error::Code::CorruptData));
      }
    }
  }

  TEST_CASE("PlaybackSessionYamlSchema - rejects future and unknown YAML structure")
  {
    SECTION("Version zero is rejected before interpreting its payload")
    {
      auto const* source = "schemaVersion: 0\nsortBy: malformed\n";
      auto tree = ryml::Tree{yaml::callbacks()};
      ryml::parse_in_arena(ryml::to_csubstr(source), &tree);
      auto const decodedRes = PlaybackSessionYamlSchema{}.deserialize(tree.rootref(), PlaybackSessionState{});

      REQUIRE_FALSE(decodedRes);
      CHECK(decodedRes.error().code == Error::Code::NotSupported);
    }

    SECTION("Future version is reported before interpreting its payload")
    {
      auto const* source = "schemaVersion: 99\nsortBy: malformed\nfuture: true\n";
      auto tree = ryml::Tree{yaml::callbacks()};
      ryml::parse_in_arena(ryml::to_csubstr(source), &tree);
      auto const decodedRes = PlaybackSessionYamlSchema{}.deserialize(tree.rootref(), PlaybackSessionState{});

      REQUIRE_FALSE(decodedRes);
      CHECK(decodedRes.error().code == Error::Code::NotSupported);
    }

    SECTION("Unknown structural keys are rejected")
    {
      auto const* source = R"(
        schemaVersion: 1
        libraryId: 123e4567-e89b-12d3-a456-426614174000
        sourceListId: 1
        quickFilterExpression: ""
        sortBy: []
        currentTrackId: 42
        currentTrackUri: first.flac
        anchorIndex: 0
        positionMs: 0
        shuffleMode: 0
        repeatMode: 0
        volume: 1
        muted: false
        future: true
      )";
      auto tree = ryml::Tree{yaml::callbacks()};
      ryml::parse_in_arena(ryml::to_csubstr(source), &tree);
      auto const decodedRes = PlaybackSessionYamlSchema{}.deserialize(tree.rootref(), PlaybackSessionState{});

      REQUIRE_FALSE(decodedRes);
      CHECK(decodedRes.error().code == Error::Code::FormatRejected);
      CHECK(decodedRes.error().message.contains("future"));
    }
  }

  TEST_CASE("PlaybackSession - cursor payload round-trips without autoplay")
  {
    auto const tempDir = ao::test::TempDir{};
    auto playbackSessionStore = ConfigStore{tempDir.path() / "application.yaml"};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor, &playbackSessionStore);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const alpha = addPlayableTrack(*ownerPtr, *executor, "Alpha", 2022);
    std::ignore = addPlayableTrack(*ownerPtr, *executor, "Filtered", 1990);
    std::ignore = addPlayableTrack(*ownerPtr, *executor, "Zulu", 2023);
    auto const sortBy = std::vector{TrackSortTerm{.field = TrackSortField::Title, .ascending = false}};
    auto const viewId = createView(runtime, "$year > 2000", sortBy);

    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, alpha));
    runtime.playback().commands().seek(std::chrono::milliseconds{500});
    runtime.playback().commands().setShuffleMode(ShuffleMode::On);
    runtime.playback().commands().setRepeatMode(RepeatMode::All);
    runtime.playback().commands().setVolume(0.5F);
    runtime.playback().commands().setMuted(true);
    REQUIRE(runtime.savePlaybackSession());

    CHECK_FALSE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));
    CHECK(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));

    auto const saved = storedSession(playbackSessionStore);
    CHECK(saved.schemaVersion == 1);
    CHECK(saved.libraryId == runtime.library().snapshot().libraryId());
    CHECK(saved.sourceListId == kAllTracksListId);
    CHECK(saved.quickFilterExpression == "$year > 2000");
    CHECK(saved.sortBy == sortBy);
    CHECK(saved.currentTrackId == alpha);
    CHECK(saved.currentTrackUri == runtime.library().snapshot().trackUri(alpha));
    CHECK(saved.anchorIndex == 1);
    CHECK(saved.positionMs == 500);
    CHECK(saved.shuffleMode == ShuffleMode::On);
    CHECK(saved.repeatMode == RepeatMode::All);
    CHECK(saved.volume == 0.5F);
    CHECK(saved.muted);

    runtime.playback().commands().stop();
    auto const restoredRes = runtime.restorePlaybackSession();

    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    CHECK(restoredRes->trackId == alpha);
    auto const restoredSnapshot = runtime.playback().snapshot();
    CHECK(restoredSnapshot.transport.transport == audio::Transport::Idle);
    CHECK(restoredSnapshot.transport.nowPlaying.trackId == alpha);
    CHECK(restoredSnapshot.transport.elapsed == std::chrono::milliseconds{500});
    CHECK(restoredSnapshot.transport.volume.level == 0.5F);
    CHECK(restoredSnapshot.transport.volume.muted);
    CHECK(restoredSnapshot.succession.shuffle == ShuffleMode::On);
    CHECK(restoredSnapshot.succession.repeat == RepeatMode::All);
    REQUIRE(restoredSnapshot.transport.occurrenceId.value != 0);
    REQUIRE(restoredSnapshot.transport.duration > std::chrono::milliseconds{750});

    CHECK(
      runtime.playback().commands().trySeek(restoredSnapshot.transport.occurrenceId, std::chrono::milliseconds{750}));
    auto const soughtSnapshot = runtime.playback().snapshot();
    CHECK(soughtSnapshot.transport.transport == audio::Transport::Idle);
    CHECK(soughtSnapshot.transport.occurrenceId == restoredSnapshot.transport.occurrenceId);
    CHECK(soughtSnapshot.transport.elapsed == std::chrono::milliseconds{750});
    CHECK(runtime.playback().elapsed() == soughtSnapshot.transport.elapsed);
    CHECK(soughtSnapshot.transport.finalSeekRevision.value == restoredSnapshot.transport.finalSeekRevision.value + 1);

    // A restored sequence owns an exact runtime occurrence while Engine is
    // intentionally stopped, so guarded navigation may resume from that cursor.
    REQUIRE(runtime.playback().commands().tryNext(soughtSnapshot.transport.occurrenceId));
    REQUIRE(executor->tryDrainUntil(
      [&] { return runtime.playback().snapshot().transport.transport == audio::Transport::Playing; }));
    auto const advancedSnapshot = runtime.playback().snapshot();
    CHECK(advancedSnapshot.transport.occurrenceId.value != 0);
    CHECK(advancedSnapshot.transport.occurrenceId != soughtSnapshot.transport.occurrenceId);
    CHECK(advancedSnapshot.transport.nowPlaying.trackId != kInvalidTrackId);
    CHECK(advancedSnapshot.transport.nowPlaying.trackId == advancedSnapshot.succession.currentTrackId);
  }

  TEST_CASE("PlaybackSession - cold restore keeps output unopened until explicit playback")
  {
    auto const tempDir = ao::test::TempDir{};
    auto playbackSessionStore = ConfigStore{tempDir.path() / "application.yaml"};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor, &playbackSessionStore);
    auto& runtime = ownerPtr->runtime();
    auto const captureStatePtr = std::make_shared<RenderCaptureState>();
    runtime.addAudioProvider(std::make_unique<RenderCaptureProvider>(captureStatePtr));
    executor->drain();
    auto const trackId = addPlayableTrack(*ownerPtr, *executor, "Deferred output");
    auto const viewId = createView(runtime);
    auto const session = PlaybackSessionState{
      .sourceListId = kAllTracksListId,
      .currentTrackId = trackId,
      .positionMs = 250,
      .volume = 0.999F,
      .muted = true,
    };
    storeSavedSession(runtime, playbackSessionStore, session);

    auto const restoredRes = runtime.restorePlaybackSession();
    executor->drain();

    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    auto const snapshot = runtime.playback().snapshot();
    CHECK(snapshot.transport.transport == audio::Transport::Idle);
    CHECK(snapshot.transport.elapsed == std::chrono::milliseconds{250});
    CHECK(snapshot.transport.volume.level == session.volume);
    CHECK(snapshot.transport.volume.muted);
    // The capture backend records its render target only when open is called.
    CHECK(captureStatePtr->renderTarget == nullptr);

    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, trackId));
    CHECK(captureStatePtr->renderTarget != nullptr);
  }

  TEST_CASE("PlaybackSession - explicit checkpoint starts event-driven debounce", "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
    auto playbackSessionStore = ConfigStore{tempDir.path() / "application.yaml"};
    auto sleeper = ControlledSleeper{};
    auto executorPtr = std::make_unique<ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr), &playbackSessionStore, &sleeper);
    auto& runtime = ownerPtr->runtime();

    addReadyAudioProvider(runtime);
    executor->runUntilIdle();
    auto const trackId = addPlayableTrack(*ownerPtr, *executor, "Debounced Track", 2020);
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, trackId));
    REQUIRE(runtime.savePlaybackSession());
    executor->runUntilIdle();

    runtime.playback().commands().setVolume(0.4F);
    REQUIRE(sleeper.tryFireNext(std::chrono::seconds{1}));
    executor->checkQueued();
    REQUIRE(executor->tryRunOne());

    CHECK(storedSession(playbackSessionStore).volume == 0.4F);

    runtime.playback().commands().setVolume(0.6F);
    REQUIRE(sleeper.tryFireNext(std::chrono::seconds{1}));
    executor->checkQueued();
    REQUIRE(executor->tryRunOne());
    CHECK(storedSession(playbackSessionStore).volume == 0.6F);
  }

  TEST_CASE("PlaybackSession - replacing a debounce suppresses its queued callback", "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
    auto playbackSessionStore = ConfigStore{tempDir.path() / "application.yaml"};
    auto sleeper = ControlledSleeper{};
    auto executorPtr = std::make_unique<ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr), &playbackSessionStore, &sleeper);
    auto& runtime = ownerPtr->runtime();

    addReadyAudioProvider(runtime);
    executor->runUntilIdle();
    auto const trackId = addPlayableTrack(*ownerPtr, *executor, "Replaced debounce", 2020);
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, trackId));
    REQUIRE(runtime.savePlaybackSession());
    executor->runUntilIdle();

    runtime.playback().commands().setVolume(0.4F);
    REQUIRE(sleeper.tryFireNext(std::chrono::seconds{1}));
    executor->checkQueued();

    runtime.playback().commands().setVolume(0.6F);
    REQUIRE(executor->tryRunOne());
    CHECK(storedSession(playbackSessionStore).volume == 1.0F);

    REQUIRE(sleeper.tryFireNext(std::chrono::seconds{1}));
    executor->checkQueued();
    REQUIRE(executor->tryRunOne());
    CHECK(storedSession(playbackSessionStore).volume == 0.6F);
  }

  TEST_CASE("PlaybackSession - shuffle debounce samples the latest elapsed position", "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
    auto playbackSessionStore = ConfigStore{tempDir.path() / "application.yaml"};
    auto sleeper = ControlledSleeper{};
    auto executorPtr = std::make_unique<ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr), &playbackSessionStore, &sleeper);
    auto& runtime = ownerPtr->runtime();
    REQUIRE(runtime.restorePlaybackSession());

    auto const captureStatePtr = std::make_shared<RenderCaptureState>();
    runtime.addAudioProvider(std::make_unique<RenderCaptureProvider>(captureStatePtr));
    executor->runUntilIdle();
    auto const trackId = addPlayableTrack(*ownerPtr, *executor, "Latent elapsed", 2020);
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, trackId));
    executor->runUntilIdle();
    REQUIRE(captureStatePtr->renderTarget != nullptr);

    auto output = std::array<std::byte, 4096>{};
    auto const renderRes = captureStatePtr->renderTarget->renderPcm(output);
    REQUIRE(renderRes.bytesWritten > 0);
    captureStatePtr->renderTarget->handlePositionAdvanced(renderRes.positionFrames);
    REQUIRE(runtime.savePlaybackSession());

    auto sentinel = storedSession(playbackSessionStore);
    sentinel.positionMs = 0;
    sentinel.shuffleMode = ShuffleMode::Off;
    storeSavedSession(runtime, playbackSessionStore, sentinel);

    runtime.playback().commands().setShuffleMode(ShuffleMode::On);

    auto const beforeDebounce = storedSession(playbackSessionStore);
    CHECK(beforeDebounce.positionMs == 0);
    CHECK(beforeDebounce.shuffleMode == ShuffleMode::Off);

    REQUIRE(sleeper.tryFireNext(std::chrono::seconds{1}));
    executor->checkQueued();
    REQUIRE(executor->tryRunOne());
    auto const afterDebounce = storedSession(playbackSessionStore);
    CHECK(afterDebounce.positionMs > 0);
    CHECK(afterDebounce.shuffleMode == ShuffleMode::On);
  }

  TEST_CASE("PlaybackSession - next restorable state change saves after a failed debounce", "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "application.yaml";
    auto playbackSessionStore = ConfigStore{configPath};
    auto sleeper = ControlledSleeper{};
    auto executorPtr = std::make_unique<ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr), &playbackSessionStore, &sleeper);
    auto& runtime = ownerPtr->runtime();
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    CHECK_FALSE(restoredRes->restored);

    addReadyAudioProvider(runtime);
    executor->runUntilIdle();
    auto const trackId = addPlayableTrack(*ownerPtr, *executor, "Deferred Save", 2020);
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, trackId));
    REQUIRE(runtime.savePlaybackSession());
    executor->runUntilIdle();
    REQUIRE(std::filesystem::remove(configPath));
    REQUIRE(std::filesystem::create_directory(configPath));
    runtime.playback().commands().setVolume(0.4F);

    REQUIRE(sleeper.tryFireNext(std::chrono::seconds{1}));
    executor->checkQueued();
    REQUIRE(executor->tryRunOne());

    REQUIRE(std::filesystem::remove(configPath));
    runtime.playback().commands().setVolume(0.6F);
    REQUIRE(sleeper.tryFireNext(std::chrono::seconds{1}));
    executor->checkQueued();
    REQUIRE(executor->tryRunOne());
    CHECK(storedSession(playbackSessionStore).volume == 0.6F);
  }

  TEST_CASE("PlaybackSession - launch publishes one coherent final live state")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const insertedBeforeCurrent = addPlayableTrack(*ownerPtr, *executor, "Inserted before current");
    auto const current = addPlayableTrack(*ownerPtr, *executor, "Current");
    auto const removedSuccessor = addPlayableTrack(*ownerPtr, *executor, "Removed successor");
    auto const finalSuccessor = addPlayableTrack(*ownerPtr, *executor, "Final successor");
    auto const orderedList = createOrderedListView(*ownerPtr, *executor, {current, removedSuccessor, finalSuccessor});
    executor->drain();
    auto const insertedIds = std::vector{insertedBeforeCurrent};
    auto const removedIds = std::vector{removedSuccessor};
    auto changedStates = std::vector<PlaybackSnapshot>{};
    auto const changedSubscription = runtime.playback().events().onSnapshot(
      [&](PlaybackSnapshot const& snapshot) noexcept { changedStates.push_back(snapshot); });

    setOrderedListViewMembership(*ownerPtr, insertedIds, true);
    executor->drain();
    setOrderedListViewMembership(*ownerPtr, removedIds, false);

    auto const launchedRes = startFromViewAndWait(runtime, *executor, orderedList.viewId, current);

    REQUIRE(launchedRes);
    auto const accepted = runtime.playback().snapshot().succession;
    CHECK(accepted.sourceState == PlaybackSourceState::Live);
    CHECK(accepted.currentTrackId == current);
    CHECK(accepted.shuffle == ShuffleMode::Off);
    CHECK(accepted.repeat == RepeatMode::Off);
    CHECK(accepted.hasPrevious);
    CHECK(accepted.hasNext);
    REQUIRE(changedStates.size() == 1);
    CHECK(changedStates.front() == runtime.playback().snapshot());
    CHECK(runtime.playback().snapshot().transport.nowPlaying.trackId == current);
    CHECK(runtime.playback().snapshot().transport.transport == audio::Transport::Playing);

    runtime.playback().commands().next();

    CHECK(runtime.playback().snapshot().succession.currentTrackId == finalSuccessor);
    CHECK(runtime.playback().snapshot().transport.nowPlaying.trackId == finalSuccessor);
    CHECK(runtime.playback().snapshot().transport.transport == audio::Transport::Playing);
  }

  TEST_CASE("PlaybackSession - restore defers nested playback commands issued by a snapshot observer")
  {
    auto const tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<QueuedExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr));
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    executor->drain();
    auto const firstTrackId = addPlayableTrack(*ownerPtr, *executor, "First", 2020);
    auto const secondTrackId = addPlayableTrack(*ownerPtr, *executor, "Second", 2020);
    auto const viewId = createView(runtime, {}, {{.field = TrackSortField::Title, .ascending = true}});
    executor->drain();
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, firstTrackId));
    REQUIRE(runtime.savePlaybackSession());
    runtime.playback().commands().stop();
    executor->drain();
    auto normalizedPayload = storedSession(runtime.workspaceConfigStore());
    normalizedPayload.anchorIndex = 999;
    normalizedPayload.positionMs = 400;
    storeSavedSession(runtime, runtime.workspaceConfigStore(), normalizedPayload);

    std::uint32_t snapshotCount = 0;
    bool nestedCommandRequested = false;
    bool nestedRestoreAccepted = false;
    auto nestedRestoreError = Error::Code::Generic;
    bool nestedLaunchAccepted = false;
    auto observedSuccessionTrackId = kInvalidTrackId;
    auto observedTransportTrackId = kInvalidTrackId;
    auto observedElapsed = std::chrono::milliseconds{};
    auto snapshotSubscription = runtime.playback().events().onSnapshot(
      [&](PlaybackSnapshot const& snapshot) noexcept
      {
        ++snapshotCount;
        observedSuccessionTrackId = snapshot.succession.currentTrackId;
        observedTransportTrackId = snapshot.transport.nowPlaying.trackId;
        observedElapsed = snapshot.transport.elapsed;

        if (!nestedCommandRequested)
        {
          nestedCommandRequested = true;
          auto const nestedRestoreRes = runtime.restorePlaybackSession();
          nestedRestoreAccepted = nestedRestoreRes.has_value();

          if (!nestedRestoreRes)
          {
            nestedRestoreError = nestedRestoreRes.error().code;
          }

          auto const nestedLaunchRes = runtime.playback().commands().startFromView(viewId, secondTrackId);
          nestedLaunchAccepted = nestedLaunchRes.has_value();
        }
      });

    auto const restoredRes = runtime.restorePlaybackSession();

    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    CHECK(snapshotCount == 1);
    CHECK(observedSuccessionTrackId == firstTrackId);
    CHECK(observedTransportTrackId == firstTrackId);
    CHECK(observedElapsed == std::chrono::milliseconds{400});
    CHECK(nestedCommandRequested);
    CHECK_FALSE(nestedRestoreAccepted);
    CHECK(nestedRestoreError == Error::Code::InvalidState);
    CHECK(nestedLaunchAccepted);
    CHECK(runtime.playback().snapshot().succession.currentTrackId == firstTrackId);
    CHECK(runtime.playback().snapshot().transport.nowPlaying.trackId == firstTrackId);
    CHECK(runtime.playback().snapshot().succession.hasNext);
    CHECK_FALSE(runtime.playback().snapshot().succession.hasPrevious);
    CHECK(runtime.playback().snapshot().transport.elapsed == std::chrono::milliseconds{400});
    CHECK(runtime.playback().snapshot().transport.transport == audio::Transport::Idle);

    snapshotSubscription.reset();
    REQUIRE(executor->tryDrainUntil(
      [&]
      {
        return runtime.playback().snapshot().succession.currentTrackId == secondTrackId &&
               runtime.playback().snapshot().transport.nowPlaying.trackId == secondTrackId &&
               runtime.playback().snapshot().transport.transport == audio::Transport::Playing;
      }));
  }

  TEST_CASE("PlaybackSession - restore does not overtake a pending observer command")
  {
    auto const tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<QueuedExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr));
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    executor->drain();
    auto const trackId = addPlayableTrack(*ownerPtr, *executor, "Pending restore", 2020);
    auto const viewId = createView(runtime);
    executor->drain();
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, trackId));
    REQUIRE(runtime.savePlaybackSession());

    bool queuedRepeat = false;
    auto const snapshotSubscription = runtime.playback().events().onSnapshot(
      [&](PlaybackSnapshot const& snapshot) noexcept
      {
        if (!queuedRepeat && snapshot.succession.shuffle == ShuffleMode::On)
        {
          queuedRepeat = true;
          runtime.playback().commands().setRepeatMode(RepeatMode::All);
        }
      });

    runtime.playback().commands().setShuffleMode(ShuffleMode::On);
    REQUIRE(queuedRepeat);

    auto const restoredRes = runtime.restorePlaybackSession();

    REQUIRE_FALSE(restoredRes);
    CHECK(restoredRes.error().code == Error::Code::InvalidState);
    executor->drain();
    CHECK(runtime.playback().snapshot().succession.repeat == RepeatMode::All);
  }

  TEST_CASE("PlaybackSession - a natural finish report rejects synchronous restore", "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    auto const captureStatePtr = std::make_shared<RenderCaptureState>();
    runtime.addAudioProvider(std::make_unique<RenderCaptureProvider>(captureStatePtr));
    auto const trackId = addPlayableTrack(*ownerPtr, *executor, "Last track");
    REQUIRE(startFromViewAndWait(runtime, *executor, createView(runtime), trackId));
    storeSavedSession(runtime,
                      runtime.workspaceConfigStore(),
                      {.sourceListId = kAllTracksListId, .currentTrackId = trackId, .positionMs = 250});

    auto optRestoreRes = std::optional<Result<PlaybackSessionRestoreResult>>{};
    auto const subscription = runtime.notifications().onFeedUpdated(
      [&](NotificationFeedUpdate const& update)
      {
        for (auto const& entry : update.feedPtr->entries)
        {
          if (auto const* report = std::get_if<NotificationReport>(&entry.message);
              entry.id == update.id && update.mutationKind == NotificationFeedMutationKind::Posted &&
              report != nullptr && report->templateId == NotificationReportTemplate::PlaybackSequenceFinished)
          {
            optRestoreRes = runtime.restorePlaybackSession();
            return;
          }
        }
      });

    // Drive the natural end from audio, not from a public seek with its own command boundary.
    auto* const target = captureStatePtr->renderTarget;
    REQUIRE(target != nullptr);
    auto pcm = std::array<std::byte, 4096>{};
    REQUIRE(executor->tryDrainUntil([&] { return target->renderPcm(pcm).drained; }));
    target->handleDrainComplete();
    REQUIRE(executor->tryDrainUntil([&] { return optRestoreRes.has_value(); }));
    REQUIRE_FALSE(*optRestoreRes);
    CHECK(optRestoreRes->error().code == Error::Code::InvalidState);
    executor->drain();
    CHECK(runtime.playback().snapshot().succession.sourceState == PlaybackSourceState::Inactive);

    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    CHECK(restoredRes->trackId == trackId);
    CHECK(runtime.playback().snapshot().transport.elapsed == std::chrono::milliseconds{250});
  }

  TEST_CASE("PlaybackSession - same-subject restore publishes a changed offset")
  {
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const trackId = addPlayableTrack(*ownerPtr, "Restored offset");
    runtime.sources().reloadAllTracks();
    auto session = PlaybackSessionState{
      .sourceListId = kAllTracksListId,
      .currentTrackId = trackId,
      .positionMs = 250,
    };
    storeSavedSession(runtime, runtime.workspaceConfigStore(), session);
    REQUIRE(runtime.restorePlaybackSession());
    auto const before = runtime.playback().snapshot();
    REQUIRE(before.transport.elapsed == std::chrono::milliseconds{250});
    session.positionMs = 750;
    storeSavedSession(runtime, runtime.workspaceConfigStore(), session);

    auto const restoredRes = runtime.restorePlaybackSession();

    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    auto const after = runtime.playback().snapshot();
    CHECK(after.transport.positionRevision.value == before.transport.positionRevision.value + 1);
    CHECK(after.transport.finalSeekRevision == before.transport.finalSeekRevision);
    CHECK(after.transport.elapsed == std::chrono::milliseconds{750});
  }

  TEST_CASE("PlaybackSession - validates the complete serialized payload before lookup")
  {
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto& runtime = ownerPtr->runtime();
    auto const trackId = addPlayableTrack(*ownerPtr, "Current");
    runtime.sources().reloadAllTracks();
    auto payload = PlaybackSessionState{
      .sourceListId = kAllTracksListId,
      .currentTrackId = trackId,
    };
    auto expectedError = Error::Code::CorruptData;

    SECTION("a newer schema version is rejected")
    {
      payload.schemaVersion = 2;
      expectedError = Error::Code::NotSupported;
    }

    SECTION("invalid identities are rejected")
    {
      payload.sourceListId = kInvalidListId;
    }

    SECTION("out-of-range segment ordinal is rejected")
    {
      payload.currentTrackOrdinal = 100;
    }

    SECTION("anchor overflow is rejected")
    {
      payload.anchorIndex = std::numeric_limits<std::uint64_t>::max();
    }

    SECTION("position overflow is rejected")
    {
      payload.positionMs = std::numeric_limits<std::uint64_t>::max();
    }

    SECTION("duplicate sort fields are rejected")
    {
      payload.sortBy = {{.field = TrackSortField::Title}, {.field = TrackSortField::Title}};
    }

    SECTION("invalid sort fields are rejected")
    {
      payload.sortBy = {{.field = static_cast<TrackSortField>(255)}};
    }

    SECTION("excess sort fields are rejected")
    {
      payload.sortBy.assign(kPlaybackSessionMaxSortTerms + 1, TrackSortTerm{});
    }

    SECTION("malformed filter is rejected before missing-source fallback")
    {
      payload.sourceListId = ListId{999'999};
      payload.quickFilterExpression = "$year >";
      expectedError = Error::Code::FormatRejected;
    }

    SECTION("invalid shuffle mode is rejected")
    {
      payload.shuffleMode = static_cast<ShuffleMode>(99);
    }

    SECTION("invalid repeat mode is rejected")
    {
      payload.repeatMode = static_cast<RepeatMode>(99);
    }

    SECTION("non-finite volume is rejected")
    {
      payload.volume = std::numeric_limits<float>::infinity();
      expectedError = Error::Code::FormatRejected;
    }

    SECTION("out-of-range volume is rejected")
    {
      payload.volume = 5.0F;
    }

    storeSavedSession(runtime, runtime.workspaceConfigStore(), payload);
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE_FALSE(restoredRes);
    CHECK(restoredRes.error().code == expectedError);
  }

  TEST_CASE("PlaybackSession - exact schema rejects missing and malformed raw YAML fields")
  {
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto& runtime = ownerPtr->runtime();
    auto const trackId = addPlayableTrack(*ownerPtr, "Current");
    runtime.sources().reloadAllTracks();
    auto schemaLine = std::string_view{"  schemaVersion: 1\n"};
    auto sortBy = std::string_view{"[]"};
    auto libraryIdLine = std::string_view{"  libraryId: 123e4567-e89b-12d3-a456-426614174000\n"};

    SECTION("missing schemaVersion")
    {
      schemaLine = {};
    }

    SECTION("missing libraryId")
    {
      libraryIdLine = {};
    }

    SECTION("libraryId that is not a UUID")
    {
      libraryIdLine = "  libraryId: 123e4567\n";
    }

    SECTION("scalar sort element")
    {
      sortBy = "[broken]";
    }

    SECTION("empty map sort element")
    {
      sortBy = "[{}]";
    }

    SECTION("valid and malformed sort elements mixed")
    {
      sortBy = "\n    - field: 13\n      ascending: true\n    - broken";
    }

    writeWorkspaceYaml(tempDir, rawPlaybackSessionYaml(trackId, schemaLine, sortBy, libraryIdLine));
    auto const restoredRes = runtime.restorePlaybackSession();

    REQUIRE_FALSE(restoredRes);
    CHECK(restoredRes.error().code == Error::Code::FormatRejected);
    CHECK(runtime.playback().snapshot().succession.sourceState == PlaybackSourceState::Inactive);
    CHECK(runtime.playback().snapshot().transport.nowPlaying.trackId == kInvalidTrackId);
  }

  TEST_CASE("PlaybackSession - rejects a missing or non-canonical current track URI")
  {
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto& runtime = ownerPtr->runtime();
    auto const trackId = addPlayableTrack(*ownerPtr, "Current");
    runtime.sources().reloadAllTracks();

    SECTION("a missing currentTrackUri")
    {
      // The open library's id, so parsing alone can reject the document.
      auto const libraryIdLine =
        std::format("  libraryId: {}\n", utility::formatUuid(runtime.library().snapshot().libraryId()));
      auto yaml = rawPlaybackSessionYaml(trackId, "  schemaVersion: 1\n", "[]", libraryIdLine);
      auto const uriLine = std::string_view{"  currentTrackUri: current.flac\n"};
      auto const uriPosition = yaml.find(uriLine);
      REQUIRE(uriPosition != std::string::npos);
      yaml.erase(uriPosition, uriLine.size());
      writeWorkspaceYaml(tempDir, yaml);

      auto const restoredRes = runtime.restorePlaybackSession();
      REQUIRE_FALSE(restoredRes);
      CHECK(restoredRes.error().code == Error::Code::FormatRejected);
    }

    SECTION("a URI that no library track can carry")
    {
      auto uri = std::string{};
      auto currentTrackId = trackId;

      // An absent id would otherwise reach anchor replacement as an ordinary deletion.
      SECTION("for a present track")
      {
      }

      SECTION("for an absent track")
      {
        currentTrackId = TrackId{999'999};
      }

      SECTION("empty")
      {
      }

      SECTION("absolute")
      {
        uri = "/music/current.flac";
      }

      SECTION("with a backslash separator")
      {
        uri = "albums\\current.flac";
      }

      SECTION("longer than a library URI")
      {
        uri = std::string(library::LibraryUri::kMaxLength + 1, 'a');
      }

      storeSession(runtime.workspaceConfigStore(),
                   PlaybackSessionState{
                     .libraryId = runtime.library().snapshot().libraryId(),
                     .sourceListId = kAllTracksListId,
                     .currentTrackId = currentTrackId,
                     .currentTrackUri = uri,
                   });

      auto const restoredRes = runtime.restorePlaybackSession();
      REQUIRE_FALSE(restoredRes);
      CHECK(restoredRes.error().code == Error::Code::CorruptData);
    }

    CHECK(runtime.playback().snapshot().succession.sourceState == PlaybackSourceState::Inactive);
  }

  TEST_CASE("PlaybackSession - restore resolves bound, gap, and replacement rows")
  {
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const first = addPlayableTrack(*ownerPtr, "First", 1990);
    auto const second = addPlayableTrack(*ownerPtr, "Second", 2022);
    std::ignore = addPlayableTrack(*ownerPtr, "Third", 2023);
    runtime.sources().reloadAllTracks();

    auto payload = PlaybackSessionState{
      .sourceListId = kAllTracksListId,
      .currentTrackId = first,
      .positionMs = 400,
    };

    SECTION("projected current is bound and retains position")
    {
      payload.anchorIndex = 0;
      storeSavedSession(runtime, runtime.workspaceConfigStore(), payload);
      auto const restoredRes = runtime.restorePlaybackSession();
      REQUIRE(restoredRes);
      REQUIRE(restoredRes->restored);
      CHECK(restoredRes->trackId == first);
      CHECK(runtime.playback().snapshot().transport.elapsed == std::chrono::milliseconds{400});
    }

    SECTION("existing filtered current remains a gap and retains position")
    {
      payload.quickFilterExpression = "$year > 2000";
      payload.anchorIndex = 1;
      storeSavedSession(runtime, runtime.workspaceConfigStore(), payload);
      auto const restoredRes = runtime.restorePlaybackSession();
      REQUIRE(restoredRes);
      REQUIRE(restoredRes->restored);
      CHECK(restoredRes->trackId == first);
      CHECK(runtime.playback().snapshot().transport.elapsed == std::chrono::milliseconds{400});
      CHECK(runtime.playback().snapshot().succession.hasNext);
    }

    SECTION("missing current promotes the row at its saved anchor before shuffle")
    {
      payload.currentTrackId = TrackId{999'999};
      payload.anchorIndex = 1;
      payload.shuffleMode = ShuffleMode::On;
      storeSavedSession(runtime, runtime.workspaceConfigStore(), payload);
      auto const restoredRes = runtime.restorePlaybackSession();
      REQUIRE(restoredRes);
      REQUIRE(restoredRes->restored);
      CHECK(restoredRes->trackId == second);
      CHECK(runtime.playback().snapshot().transport.elapsed == std::chrono::milliseconds{0});
    }

    SECTION("promoting the saved row starts with an empty shuffle history")
    {
      auto sessionPtr = ao::test::requireValue(PlaybackCursorSession::createForRestore(
        PlaybackLaunchSpec{.sourceListId = kAllTracksListId},
        std::nullopt,
        1,
        runtime.sources(),
        runtime.views(),
        RepeatMode::Off,
        ShuffleMode::On,
        [](std::span<TrackId const> const candidates) { return candidates.front(); }));
      REQUIRE(sessionPtr);
      CHECK(sessionPtr->cursor().currentTrackId() == second);
      CHECK(sessionPtr->shuffleHistory().historySize() == 0);
    }

    SECTION("missing current at end wraps only for repeat all")
    {
      payload.currentTrackId = TrackId{999'999};
      payload.anchorIndex = 3;
      payload.repeatMode = RepeatMode::All;
      storeSavedSession(runtime, runtime.workspaceConfigStore(), payload);
      auto const restoredRes = runtime.restorePlaybackSession();
      REQUIRE(restoredRes);
      REQUIRE(restoredRes->restored);
      CHECK(restoredRes->trackId == first);
      CHECK(runtime.playback().snapshot().transport.elapsed == std::chrono::milliseconds{0});
    }

    SECTION("missing current without deterministic successor is discarded")
    {
      payload.currentTrackId = TrackId{999'999};
      payload.anchorIndex = 3;
      storeSavedSession(runtime, runtime.workspaceConfigStore(), payload);
      auto const restoredRes = runtime.restorePlaybackSession();
      REQUIRE(restoredRes);
      CHECK_FALSE(restoredRes->restored);
      CHECK(runtime.playback().snapshot().succession.sourceState == PlaybackSourceState::Inactive);
    }
  }

  TEST_CASE(
    "PlaybackSession - replacing a deleted track uses at most one chooser and samples only for the restored cursor")
  {
    auto domains = std::vector<std::vector<TrackId>>{};
    std::size_t factories = 0;
    auto const makeChooser = [&] -> ShuffleHistory::CandidateChooser
    {
      ++factories;
      return [&domains](std::span<TrackId const> const candidates)
      {
        domains.emplace_back(candidates.begin(), candidates.end());
        return domains.size() == 1 ? candidates.front() : candidates.back();
      };
    };
    auto fixture = playback_succession::PlaybackSuccessionTransportFixture{};
    auto const c = fixture.addPlayableTrack("C");
    auto const a = fixture.addPlayableTrack("A");
    auto const b = fixture.addPlayableTrack("B");
    fixture.sources.reloadAllTracks();
    auto& transport = fixture.transport;
    fixture.successionPtr = std::make_unique<PlaybackSuccession>(transport.executor,
                                                                 fixture.views,
                                                                 fixture.sources,
                                                                 transport.libraryFixture.library(),
                                                                 transport.playbackTransport,
                                                                 transport.notificationService,
                                                                 fixture.asyncRuntime,
                                                                 makeChooser);
    auto& succession = *fixture.successionPtr;
    auto playback = fixture.createPlayback();
    auto store = ConfigStore{transport.libraryFixture.root() / "session.yaml"};
    auto const& library = fixture.commandsFixture.library();
    auto persistence = PlaybackSessionPersistence{
      store, library, succession, transport.playbackTransport, playback, fixture.asyncRuntime};
    auto saved = PlaybackSessionState{
      .libraryId = library.snapshot().libraryId(),
      .sourceListId = kAllTracksListId,
      .sortBy = {{.field = TrackSortField::Title, .ascending = true}},
      .currentTrackId = TrackId{999'999},
      .currentTrackUri = "deleted.flac",
      .anchorIndex = 1,
      .positionMs = 400,
      .shuffleMode = ShuffleMode::On,
    };
    auto const restore = [&]
    {
      storeSession(store, saved);
      auto const result = ao::test::requireValue(persistence.restore());
      CHECK(factories <= 1);
      CHECK_FALSE(succession.state().hasPrevious);
      return result;
    };

    SECTION("the first draw chooses the actual Next from the ordered alternatives")
    {
      REQUIRE(restore().trackId == b);
      CHECK(domains == std::vector<std::vector<TrackId>>{{a, c}});
      CHECK(succession.state().optResolvedSuccessor == a);
      REQUIRE(succession.tryMoveNext());
      CHECK(transport.playbackTransport.state().nowPlaying.trackId == a);
    }

    SECTION("a drop at the end does not sample the projection")
    {
      REQUIRE(restore().trackId == b);
      auto const before = succession.state();
      auto const occurrence = transport.playbackTransport.state().occurrenceId;
      factories = 0;
      domains.clear();
      saved.anchorIndex = 3;
      CHECK_FALSE(restore().restored);
      CHECK(domains.empty());
      CHECK(succession.state() == before);
      CHECK(transport.playbackTransport.state().occurrenceId == occurrence);
    }

    SECTION("repeat one resolves the replacement itself without a draw")
    {
      saved.repeatMode = RepeatMode::One;
      REQUIRE(restore().trackId == b);
      CHECK(domains.empty());
      CHECK(succession.state().optResolvedSuccessor == b);
    }

    SECTION("the filter leaves only the replacement track")
    {
      saved.quickFilterExpression = R"($title = "B")";

      SECTION("no repeat")
      {
        saved.anchorIndex = 0;
        REQUIRE(restore().trackId == b);
        CHECK(domains.empty());
        CHECK_FALSE(succession.state().optResolvedSuccessor);
      }

      SECTION("repeat all wraps to the only track without requiring a draw")
      {
        saved.repeatMode = RepeatMode::All;
        REQUIRE(restore().trackId == b);
        CHECK((domains.empty() || domains == std::vector<std::vector<TrackId>>{{b}}));
        CHECK(succession.state().optResolvedSuccessor == b);
      }
    }
  }

  TEST_CASE("PlaybackSession - an identity failure drops the session instead of replacing its track")
  {
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const first = addPlayableTrack(*ownerPtr, "First", 1990);
    auto const second = addPlayableTrack(*ownerPtr, "Second", 2022);
    runtime.sources().reloadAllTracks();
    auto const reader = runtime.library().snapshot();
    auto const libraryId = reader.libraryId();
    auto const firstUri = reader.trackUri(first).value();
    auto const secondUri = reader.trackUri(second).value();

    // Every section names All Tracks, which survives any library change, at an
    // anchor that would otherwise select a replacement.
    auto payload = PlaybackSessionState{
      .libraryId = libraryId,
      .sourceListId = kAllTracksListId,
      .currentTrackId = first,
      .currentTrackUri = firstUri,
      .anchorIndex = 0,
      .positionMs = 400,
    };

    SECTION("a session saved for another library")
    {
      payload.libraryId = utility::parseUuid("123e4567-e89b-12d3-a456-426614174000").value();
    }

    SECTION("a present track whose file another track holds")
    {
      payload.currentTrackUri = secondUri;
    }

    SECTION("a present track whose saved file no track holds")
    {
      // A relink made while the app was closed and an id reissued by a rolled-back
      // database look the same here, so neither resumes.
      payload.currentTrackUri = "elsewhere/first.flac";
    }

    SECTION("an absent track whose file another id now holds")
    {
      payload.currentTrackId = TrackId{999'999};
    }

    storeSession(runtime.workspaceConfigStore(), payload);
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    CHECK_FALSE(restoredRes->restored);
    CHECK(runtime.playback().snapshot().succession.sourceState == PlaybackSourceState::Inactive);
  }

  TEST_CASE("PlaybackSession - an absent track whose file left the library keeps anchor replacement")
  {
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    std::ignore = addPlayableTrack(*ownerPtr, "First", 1990);
    auto const second = addPlayableTrack(*ownerPtr, "Second", 2022);
    runtime.sources().reloadAllTracks();
    storeSession(runtime.workspaceConfigStore(),
                 PlaybackSessionState{
                   .libraryId = runtime.library().snapshot().libraryId(),
                   .sourceListId = kAllTracksListId,
                   .currentTrackId = TrackId{999'999},
                   .currentTrackUri = "deleted.flac",
                   .anchorIndex = 1,
                   .positionMs = 400,
                 });

    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    CHECK(restoredRes->trackId == second);
    CHECK(runtime.playback().snapshot().transport.elapsed == std::chrono::milliseconds{0});
  }

  TEST_CASE("PlaybackSession - a session saved after a live library restore is not resumed")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const backupDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    std::ignore = addPlayableTrack(*ownerPtr, *executor, "Alpha");
    auto const beta = addPlayableTrack(*ownerPtr, *executor, "Beta");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, beta));
    auto const yamlPath = backupDir.path() / "backup.yaml";
    auto& jobs = ownerPtr->libraryJobs();
    REQUIRE(runRuntimeTask(runtime, jobs.exportLibraryAsync(yamlPath, ExportMode::Full)));
    auto planRes = runRuntimeTask(runtime, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Restore));
    REQUIRE(planRes);
    REQUIRE(runRuntimeTask(runtime, jobs.applyLibraryImportPlanAsync(std::move(*planRes))));
    executor->drain();

    // The restore leaves the subject playing under an id the library no longer has.
    REQUIRE(runtime.savePlaybackSession());
    auto const saved = storedSession(runtime.workspaceConfigStore());
    auto const reader = runtime.library().snapshot();
    CHECK(saved.currentTrackId == beta);
    CHECK_FALSE(reader.containsTrack(beta));
    CHECK(reader.containsTrackUri(saved.currentTrackUri));

    runtime.playback().commands().stop();
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    CHECK_FALSE(restoredRes->restored);
  }

  TEST_CASE("PlaybackSession - a session saved after a live relink restores the relinked track at its position")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const trackId = addTrackWithOwnedMedia(*ownerPtr, *executor, "before-move.flac", "Moved");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, trackId));
    runtime.playback().commands().seek(std::chrono::milliseconds{500});
    relinkByScan(*ownerPtr, *executor, "before-move.flac", "moved/after-move.flac", trackId);

    // The relink keeps the id and changes the file, so the save records the library's URI.
    REQUIRE(runtime.savePlaybackSession());
    auto const saved = storedSession(runtime.workspaceConfigStore());
    CHECK(saved.currentTrackId == trackId);
    CHECK(saved.currentTrackUri == "moved/after-move.flac");
    CHECK(saved.positionMs == 500);

    runtime.playback().commands().stop();
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    CHECK(restoredRes->restored);
    CHECK(restoredRes->trackId == trackId);
    // A replacement would start from zero; the relinked track keeps its position.
    CHECK(runtime.playback().snapshot().transport.elapsed == std::chrono::milliseconds{500});
  }

  TEST_CASE("PlaybackSession - a relink of the current track requests a debounced save")
  {
    auto const tempDir = ao::test::TempDir{};
    auto playbackSessionStore = ConfigStore{tempDir.path() / "application.yaml"};
    auto sleeper = ControlledSleeper{};
    auto executorPtr = std::make_unique<ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr), &playbackSessionStore, &sleeper);
    auto& runtime = ownerPtr->runtime();
    runtime.startPlaybackSessionPersistence();
    addReadyAudioProvider(runtime);
    executor->runUntilIdle();
    auto const trackId = addTrackWithOwnedMedia(*ownerPtr, *executor, "before-move.flac", "Moved");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, trackId));
    REQUIRE(runtime.savePlaybackSession());
    executor->runUntilIdle();
    REQUIRE(storedSession(playbackSessionStore).currentTrackUri == "before-move.flac");

    // No playback change follows the relink, so only the relink can schedule this save.
    relinkByScan(*ownerPtr, *executor, "before-move.flac", "moved/after-move.flac", trackId);
    REQUIRE(sleeper.tryFireNext(std::chrono::seconds{1}));
    executor->checkQueued();
    REQUIRE(executor->tryRunOne());
    CHECK(storedSession(playbackSessionStore).currentTrackUri == "moved/after-move.flac");
  }

  TEST_CASE("PlaybackSession - a session saved after a live relink and a live library restore is not resumed")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const backupDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    // Frontends start observation after restore; it sees the relink publish.
    runtime.startPlaybackSessionPersistence();
    addReadyAudioProvider(runtime);
    auto const trackId = addTrackWithOwnedMedia(*ownerPtr, *executor, "before-move.flac", "Moved");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, trackId));
    relinkByScan(*ownerPtr, *executor, "before-move.flac", "moved/after-move.flac", trackId);

    // The backup holds the relinked file, which the restore gives a new id.
    auto const yamlPath = backupDir.path() / "backup.yaml";
    auto& jobs = ownerPtr->libraryJobs();
    REQUIRE(runRuntimeTask(runtime, jobs.exportLibraryAsync(yamlPath, ExportMode::Full)));
    auto planRes = runRuntimeTask(runtime, jobs.prepareLibraryImportAsync(yamlPath, ImportMode::Restore));
    REQUIRE(planRes);
    REQUIRE(runRuntimeTask(runtime, jobs.applyLibraryImportPlanAsync(std::move(*planRes))));
    executor->drain();

    // The save keeps the file the track last played, not the one the transport opened.
    REQUIRE(runtime.savePlaybackSession());
    auto const saved = storedSession(runtime.workspaceConfigStore());
    auto const reader = runtime.library().snapshot();
    CHECK(saved.currentTrackId == trackId);
    CHECK_FALSE(reader.containsTrack(trackId));
    CHECK(saved.currentTrackUri == "moved/after-move.flac");
    CHECK(reader.containsTrackUri(saved.currentTrackUri));

    runtime.playback().commands().stop();
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    CHECK_FALSE(restoredRes->restored);
  }

  TEST_CASE("PlaybackSession - missing-source fallback preserves order and clears filter")
  {
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const current = addPlayableTrack(*ownerPtr, "Current", 1990);
    runtime.sources().reloadAllTracks();
    auto const sortBy = std::vector{TrackSortTerm{.field = TrackSortField::Title, .ascending = false}};
    storeSavedSession(runtime,
                      runtime.workspaceConfigStore(),
                      PlaybackSessionState{
                        .sourceListId = ListId{999'999},
                        .quickFilterExpression = "$year > 2000",
                        .sortBy = sortBy,
                        .currentTrackId = current,
                        .positionMs = 250,
                      });

    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    CHECK(restoredRes->sourceListId == kAllTracksListId);
    REQUIRE(runtime.savePlaybackSession());
    auto const corrected = storedSession(runtime.workspaceConfigStore());
    CHECK(corrected.sourceListId == kAllTracksListId);
    CHECK(corrected.quickFilterExpression.empty());
    CHECK(corrected.sortBy == sortBy);

    runtime.playback().commands().stop();
    storeSavedSession(runtime,
                      runtime.workspaceConfigStore(),
                      PlaybackSessionState{
                        .sourceListId = ListId{999'999},
                        .currentTrackId = TrackId{888'888},
                      });
    auto const discardedRes = runtime.restorePlaybackSession();
    REQUIRE(discardedRes);
    CHECK_FALSE(discardedRes->restored);
  }

  TEST_CASE("PlaybackSession - duration clamping restores zero")
  {
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const current = addPlayableTrack(*ownerPtr, "Current");
    runtime.sources().reloadAllTracks();
    storeSavedSession(runtime,
                      runtime.workspaceConfigStore(),
                      PlaybackSessionState{
                        .sourceListId = kAllTracksListId,
                        .currentTrackId = current,
                        .positionMs = 10'000,
                      });

    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    CHECK(runtime.playback().snapshot().transport.elapsed == std::chrono::milliseconds{0});
    REQUIRE(runtime.savePlaybackSession());
    CHECK(storedSession(runtime.workspaceConfigStore()).positionMs == 0);
  }

  TEST_CASE("PlaybackSession - restored endpoint seek is held until resume and saved as zero")
  {
    auto const tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr));
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    executor->runUntilIdle();
    auto const current = addPlayableTrack(*ownerPtr, *executor, "Restored endpoint");
    runtime.sources().reloadAllTracks();
    storeSavedSession(runtime,
                      runtime.workspaceConfigStore(),
                      PlaybackSessionState{
                        .sourceListId = kAllTracksListId,
                        .currentTrackId = current,
                        .positionMs = 250,
                      });
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    auto& playback = runtime.playback();
    auto const restored = playback.snapshot().transport;
    REQUIRE(restored.transport == audio::Transport::Idle);
    REQUIRE(restored.elapsed == std::chrono::milliseconds{250});
    REQUIRE(restored.duration > restored.elapsed);

    SECTION("unconditional final seek")
    {
      playback.commands().seek(restored.duration);
    }

    SECTION("synchronous guarded final seek")
    {
      REQUIRE(playback.commands().trySeek(restored.occurrenceId, restored.duration));
    }

    SECTION("guarded final seek queued during publication")
    {
      bool submitted = false;
      auto const subscription = playback.events().onSnapshot(
        [&](PlaybackSnapshot const&)
        {
          if (!submitted)
          {
            submitted = true;
            playback.commands().seek(restored.occurrenceId, restored.duration);
          }
        });
      playback.commands().setMuted(true);
      REQUIRE(submitted);
      CHECK(playback.snapshot().transport.elapsed == restored.elapsed);
      CHECK(playback.snapshot().transport.finalSeekRevision == restored.finalSeekRevision);
      executor->runUntilIdle();
    }

    auto const sought = playback.snapshot().transport;
    REQUIRE(sought.elapsed == restored.duration);
    CHECK(sought.transport == audio::Transport::Idle);
    CHECK(sought.occurrenceId == restored.occurrenceId);
    CHECK(sought.finalSeekRevision.value == restored.finalSeekRevision.value + 1);
    REQUIRE(runtime.savePlaybackSession());
    CHECK(storedSession(runtime.workspaceConfigStore()).positionMs == 0);

    // Resume consumes the live end request, rather than reopening at zero.
    playback.commands().resume();
    executor->runUntilIdle();
    CHECK(playback.snapshot().transport.transport == audio::Transport::Idle);
    CHECK(playback.snapshot().transport.occurrenceId.value == 0);

    // Persistence has a separate normalization rule: the saved subject restarts.
    auto const restartedRes = runtime.restorePlaybackSession();
    REQUIRE(restartedRes);
    REQUIRE(restartedRes->restored);
    CHECK(playback.snapshot().transport.nowPlaying.trackId == current);
    CHECK(playback.snapshot().transport.elapsed == std::chrono::milliseconds{0});
  }

  TEST_CASE("PlaybackSession - a failed deferred resume keeps the restored position retryable")
  {
    auto const tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr));
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    executor->runUntilIdle();
    auto const current = addTrackWithOwnedMedia(*ownerPtr, *executor, "session-resume.flac", "Deferred resume");
    runtime.sources().reloadAllTracks();
    storeSavedSession(runtime,
                      runtime.workspaceConfigStore(),
                      PlaybackSessionState{
                        .sourceListId = kAllTracksListId,
                        .currentTrackId = current,
                        .positionMs = 250,
                      });

    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    auto& playback = runtime.playback();
    auto const restored = playback.snapshot().transport;
    REQUIRE(restored.transport == audio::Transport::Idle);
    REQUIRE(restored.elapsed == std::chrono::milliseconds{250});

    // The media file behind the restored track is the exact file the deferred
    // start opens, so the test can withdraw and restore the failure cause.
    auto const mediaPath = runtime.musicRoot() / "session-resume.flac";
    REQUIRE(std::filesystem::is_regular_file(mediaPath));

    SECTION("a rejected start keeps the restorable position")
    {
      // The restored media disappears, so the deferred start cannot open the
      // track and must leave the idle-restorable state untouched.
      REQUIRE(std::filesystem::remove(mediaPath));
      playback.commands().resume();
      executor->runUntilIdle();

      auto const afterFailure = playback.snapshot().transport;
      CHECK(afterFailure.transport == audio::Transport::Idle);
      CHECK(afterFailure.nowPlaying.trackId == current);
      CHECK(afterFailure.elapsed == std::chrono::milliseconds{250});
      CHECK(afterFailure.occurrenceId == restored.occurrenceId);

      auto const feed = runtime.notifications().feed();
      REQUIRE(feed.entries.size() == 1);
      CHECK(feed.entries.front().severity == NotificationSeverity::Error);
      // A rejected stage reports a route-activation failure (see
      // PlaybackTransport::stagePlayback), so kind drift is caught here.
      REQUIRE(std::holds_alternative<NotificationReport>(feed.entries.front().message));
      CHECK(std::get<NotificationReport>(feed.entries.front().message).templateId ==
            NotificationReportTemplate::PlaybackRouteActivationFailed);

      REQUIRE(runtime.savePlaybackSession());
      CHECK(storedSession(runtime.workspaceConfigStore()).positionMs == 250);
    }

    SECTION("a later resume retries from the same offset")
    {
      REQUIRE(std::filesystem::remove(mediaPath));
      playback.commands().resume();
      executor->runUntilIdle();
      REQUIRE(playback.snapshot().transport.transport == audio::Transport::Idle);
      REQUIRE(playback.snapshot().transport.elapsed == std::chrono::milliseconds{250});

      // The cause is repaired; the same command retries from the retained
      // offset instead of resuming an idle pipeline as a no-op.
      REQUIRE(std::filesystem::copy_file(
        audio::test::requireAudioFixture("basic_metadata.flac"), mediaPath, std::filesystem::copy_options::none));
      playback.commands().resume();
      REQUIRE(
        executor->tryDrainUntil([&] { return playback.snapshot().transport.transport == audio::Transport::Playing; }));
      CHECK(playback.snapshot().transport.nowPlaying.trackId == current);
      CHECK(playback.snapshot().transport.occurrenceId != restored.occurrenceId);
      CHECK(playback.snapshot().transport.elapsed == std::chrono::milliseconds{250});
    }
  }

  TEST_CASE("PlaybackSession - stop while deferred freezes the restored position")
  {
    auto const tempDir = ao::test::TempDir{};
    auto executorPtr = std::make_unique<ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr));
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    executor->runUntilIdle();
    auto const current = addPlayableTrack(*ownerPtr, *executor, "Stopped while deferred");
    runtime.sources().reloadAllTracks();
    storeSavedSession(runtime,
                      runtime.workspaceConfigStore(),
                      PlaybackSessionState{
                        .sourceListId = kAllTracksListId,
                        .currentTrackId = current,
                        .positionMs = 250,
                      });

    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    auto& playback = runtime.playback();
    auto const restored = playback.snapshot().transport;
    REQUIRE(restored.transport == audio::Transport::Idle);
    REQUIRE(restored.elapsed == std::chrono::milliseconds{250});

    playback.commands().stop();
    executor->runUntilIdle();

    auto const stopped = playback.snapshot().transport;
    CHECK(stopped.transport == audio::Transport::Idle);
    CHECK(stopped.nowPlaying.trackId == kInvalidTrackId);

    // Stop discards the deferred token but freezes the restored subject and
    // position for the resulting idle checkpoint.
    REQUIRE(runtime.savePlaybackSession());
    auto const stored = storedSession(runtime.workspaceConfigStore());
    CHECK(stored.currentTrackId == current);
    CHECK(stored.positionMs == 250);
  }

  TEST_CASE("PlaybackSession - volume and mute restore reports the first failure and publishes actual state")
  {
    // The arm is declared before the runtime so the backends that borrow it stay
    // valid for the runtime's whole lifetime.
    auto arm = PropertyFailArm{};
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto& runtime = ownerPtr->runtime();
    runtime.addAudioProvider(std::make_unique<PropertyFailProvider>(arm));
    auto const current = addPlayableTrack(*ownerPtr, "Current");
    runtime.sources().reloadAllTracks();

    runtime.playback().commands().setVolume(0.25F);
    runtime.playback().commands().setMuted(false);
    auto const baseline = runtime.playback().snapshot().transport.volume;
    REQUIRE(baseline.level == 0.25F);
    REQUIRE(baseline.muted == false);
    auto const snapshotBefore = runtime.playback().snapshot();
    auto const sequenceBefore = snapshotBefore.succession;
    auto const playbackBefore = snapshotBefore.transport;

    auto const payload = savedFor(runtime,
                                  PlaybackSessionState{
                                    .sourceListId = kAllTracksListId,
                                    .currentTrackId = current,
                                    .volume = 0.75F,
                                    .muted = true,
                                  });
    storeSession(runtime.workspaceConfigStore(), payload);

    bool muteAttempted = false;

    SECTION("volume rejection publishes the requested volume and skips mute")
    {
      arm.arm(audio::PropertyId::Volume);
    }

    SECTION("mute rejection publishes both requested properties")
    {
      arm.arm(audio::PropertyId::Muted);
      muteAttempted = true;
    }

    auto const restoredRes = runtime.restorePlaybackSession();

    REQUIRE_FALSE(restoredRes);
    CHECK(restoredRes.error().code == Error::Code::IoError);
    CHECK(runtime.playback().snapshot().succession == sequenceBefore);
    auto const snapshotAfter = runtime.playback().snapshot();
    auto const& playbackAfter = snapshotAfter.transport;
    CHECK(playbackAfter.transport == playbackBefore.transport);
    CHECK(playbackAfter.elapsed == playbackBefore.elapsed);
    CHECK(playbackAfter.duration == playbackBefore.duration);
    CHECK(playbackAfter.ready == playbackBefore.ready);
    CHECK(playbackAfter.nowPlaying == playbackBefore.nowPlaying);
    CHECK(playbackAfter.volume.level == payload.volume);
    CHECK(playbackAfter.volume.muted == (muteAttempted ? payload.muted : playbackBefore.volume.muted));
    CHECK(playbackAfter.volume.available == playbackBefore.volume.available);
    CHECK(playbackAfter.volume.hardwareAssisted == playbackBefore.volume.hardwareAssisted);
    CHECK(playbackAfter.output == playbackBefore.output);
    CHECK(playbackAfter.quality == playbackBefore.quality);
    CHECK(storedSession(runtime.workspaceConfigStore()) == payload);
  }

  TEST_CASE("PlaybackSession - source invalidation and stop retain the frozen cursor")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const first = addPlayableTrack(*ownerPtr, *executor, "First");
    addPlayableTrack(*ownerPtr, *executor, "Second");
    runtime.sources().reloadAllTracks();
    auto const listId = ao::test::requireValue(
      runRuntimeTask(runtime, ownerPtr->libraryCommands().createListAsync(ListDraft{.name = "Temporary source"})));
    auto const viewRes = runtime.workspace().navigate({.target = listId});
    REQUIRE(viewRes);
    REQUIRE(startFromViewAndWait(runtime, *executor, *viewRes, first));
    REQUIRE(runtime.savePlaybackSession());

    auto const selected = runtime.playback().snapshot().transport.output.selectedDevice;
    runtime.playback().commands().setOutputDevice(selected.backendId, selected.deviceId, selected.profileId);
    REQUIRE(runRuntimeTask(runtime, ownerPtr->libraryCommands().deleteListAsync(listId)));
    executor->drain();
    CHECK(runtime.playback().snapshot().succession.sourceState == PlaybackSourceState::Invalidated);
    CHECK(runtime.playback().snapshot().transport.nowPlaying.trackId == first);
    runtime.playback().commands().pause();
    CHECK(runtime.playback().snapshot().transport.transport == audio::Transport::Paused);
    runtime.playback().commands().resume();
    REQUIRE(runtime.savePlaybackSession());
    CHECK(storedSession(runtime.workspaceConfigStore()).sourceListId == listId);

    runtime.playback().commands().stop();
    CHECK(runtime.playback().snapshot().succession.sourceState == PlaybackSourceState::Inactive);
    REQUIRE(runtime.savePlaybackSession());
    auto const frozen = storedSession(runtime.workspaceConfigStore());
    CHECK(frozen.sourceListId == listId);
    CHECK(frozen.currentTrackId == first);
  }

  TEST_CASE("PlaybackSession - terminal exhaustion preserves the final current")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const only = addPlayableTrack(*ownerPtr, *executor, "Only");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, only));
    runtime.playback().commands().seek(std::chrono::milliseconds{350});
    REQUIRE(runtime.savePlaybackSession());

    runtime.playback().commands().next();

    CHECK(runtime.playback().snapshot().succession.sourceState == PlaybackSourceState::Inactive);
    CHECK(runtime.playback().snapshot().transport.transport == audio::Transport::Idle);
    REQUIRE(runtime.savePlaybackSession());
    auto const frozen = storedSession(runtime.workspaceConfigStore());
    CHECK(frozen.currentTrackId == only);
    CHECK(frozen.positionMs == 350);
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    CHECK(restoredRes->trackId == only);
    CHECK(runtime.playback().snapshot().transport.elapsed == std::chrono::milliseconds{350});
  }

  TEST_CASE("PlaybackSession - paused seek and live anchor mutation each become saveable")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const first = addPlayableTrack(*ownerPtr, *executor, "First");
    auto const current = addPlayableTrack(*ownerPtr, *executor, "Second");
    std::ignore = addPlayableTrack(*ownerPtr, *executor, "Third");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, current));
    runtime.playback().commands().pause();
    REQUIRE(runtime.savePlaybackSession());

    runtime.playback().commands().seek(std::chrono::milliseconds{450});
    REQUIRE(runtime.savePlaybackSession());
    CHECK(storedSession(runtime.workspaceConfigStore()).positionMs == 450);

    REQUIRE(runRuntimeTask(runtime, ownerPtr->libraryCommands().deleteTrackAsync(first)));
    executor->drain();
    REQUIRE(runtime.savePlaybackSession());
    auto const moved = storedSession(runtime.workspaceConfigStore());
    CHECK(moved.currentTrackId == current);
    CHECK(moved.anchorIndex == 0);
    CHECK(runtime.playback().snapshot().transport.transport == audio::Transport::Paused);
  }

  TEST_CASE("PlaybackSession - List Order breaks column sort ties in browse and playback")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    auto const firstAlpha = addPlayableTrack(*ownerPtr, *executor, "Alpha");
    auto const secondAlpha = addPlayableTrack(*ownerPtr, *executor, "Alpha");
    auto const charlie = addPlayableTrack(*ownerPtr, *executor, "Charlie");
    auto const orderedList = createOrderedListView(*ownerPtr, *executor, {firstAlpha, secondAlpha, charlie});
    auto const movedIds = std::vector{firstAlpha};
    auto const moved = moveOrderedListViewOrder(*ownerPtr, orderedList, movedIds, {});
    REQUIRE(moved.status == AuthoringStatus::Applied);
    executor->drain();

    auto const viewProjectionPtr = ao::test::requireValue(runtime.views().findTrackListProjection(orderedList.viewId));
    auto const manualOrder = std::vector{secondAlpha, charlie, firstAlpha};
    CHECK(projectionTrackIds(*viewProjectionPtr) == manualOrder);
    CHECK(playbackProjectionTrackIds(runtime, orderedList.viewId) == manualOrder);

    REQUIRE(runtime.views().setColumnSort(orderedList.viewId, TrackColumnSort{.column = TrackField::Title}));
    CHECK(runtime.views().trackListState(orderedList.viewId).presentation.isPreset(BuiltinPreset::ListOrder));
    auto const titleOrder = std::vector{secondAlpha, firstAlpha, charlie};
    CHECK(projectionTrackIds(*viewProjectionPtr) == titleOrder);
    CHECK(playbackProjectionTrackIds(runtime, orderedList.viewId) == titleOrder);
  }

  TEST_CASE("PlaybackSession - view and playback reconstruction share locale order")
  {
    auto policyRes = i18n::createIcuTextOrderingPolicy("de-DE");
    REQUIRE(policyRes);
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor, nullptr, nullptr, policyRes->get());
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const zed = addPlayableTrack(*ownerPtr, *executor, "z");
    auto const umlaut = addPlayableTrack(*ownerPtr, *executor, "ä");
    auto const titleSort = std::vector{TrackSortTerm{.field = TrackSortField::Title, .ascending = true}};
    auto const viewId = createView(runtime, {}, titleSort);
    auto const viewProjectionPtr = ao::test::requireValue(runtime.views().findTrackListProjection(viewId));

    CHECK(projectionTrackIds(*viewProjectionPtr) == std::vector{umlaut, zed});
    CHECK(playbackProjectionTrackIds(runtime, viewId) == std::vector{umlaut, zed});
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, umlaut));
    REQUIRE(runtime.playback().snapshot().succession.hasNext);
    runtime.playback().commands().next();
    CHECK(runtime.playback().snapshot().succession.currentTrackId == zed);
  }

  TEST_CASE("PlaybackSession - sorted List Gap ignores stored order changes with identical projected order")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const current = addPlayableTrack(*ownerPtr, *executor, "Bravo");
    auto const alpha = addPlayableTrack(*ownerPtr, *executor, "Alpha");
    auto const charlie = addPlayableTrack(*ownerPtr, *executor, "Charlie");
    auto const titleSort = std::vector{TrackSortTerm{.field = TrackSortField::Title, .ascending = true}};
    auto const orderedList = createOrderedListView(*ownerPtr, *executor, {current, alpha, charlie}, titleSort);
    REQUIRE(startFromViewAndWait(runtime, *executor, orderedList.viewId, current));

    auto const currentIds = std::vector{current};
    setOrderedListViewMembership(*ownerPtr, currentIds, false);
    executor->drain();
    runtime.playback().commands().pause();
    REQUIRE(runtime.savePlaybackSession());

    auto const beforeState = runtime.playback().snapshot().succession;
    REQUIRE(beforeState.hasNext);
    CHECK(beforeState.hasPrevious);
    auto const beforePayload = storedSession(runtime.workspaceConfigStore());
    CHECK(beforePayload.currentTrackId == current);
    CHECK(beforePayload.anchorIndex == 1);
    CHECK(beforePayload.sortBy == titleSort);
    auto const projectionRes = runtime.views().findTrackListProjection(orderedList.viewId);
    REQUIRE(projectionRes);
    auto const& projectionPtr = *projectionRes;
    REQUIRE(projectionPtr->size() == 2);
    CHECK(projectionPtr->trackIdAt(0) == alpha);
    CHECK(projectionPtr->trackIdAt(1) == charlie);
    std::uint32_t projectionBatchCount = 0;
    auto const projectionSubscription =
      projectionPtr->subscribe([&](TrackListProjectionDeltaBatch const&) noexcept { ++projectionBatchCount; });
    // The subscription synchronously publishes its initial snapshot; measure only the reorder below.
    projectionBatchCount = 0;

    auto const movedIds = std::vector{charlie};
    auto const moved = moveOrderedListViewOrder(*ownerPtr, orderedList, movedIds, alpha);
    REQUIRE(moved.status == AuthoringStatus::Applied);
    executor->drain();

    CHECK(projectionBatchCount == 0);
    CHECK(runtime.playback().snapshot().succession == beforeState);
    CHECK(runtime.playback().snapshot().transport.nowPlaying.trackId == current);
    CHECK(runtime.playback().snapshot().transport.transport == audio::Transport::Paused);
    REQUIRE(runtime.savePlaybackSession());
    CHECK(storedSession(runtime.workspaceConfigStore()) == beforePayload);
  }

  TEST_CASE("PlaybackSession - prepared replacement remains outside public playback and session state")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const first = addPlayableTrack(*ownerPtr, *executor, "First");
    auto const insertedTrack = addPlayableTrack(*ownerPtr, *executor, "Inserted successor");
    auto const originalSuccessor = addPlayableTrack(*ownerPtr, *executor, "Original successor");
    auto const orderedList = createOrderedListView(*ownerPtr, *executor, {first, originalSuccessor});
    REQUIRE(startFromViewAndWait(runtime, *executor, orderedList.viewId, first));
    runtime.playback().commands().pause();
    REQUIRE(runtime.savePlaybackSession());

    auto const beforeSnapshot = runtime.playback().snapshot();
    REQUIRE(beforeSnapshot.succession.hasNext);
    auto const beforePayload = storedSession(runtime.workspaceConfigStore());

    auto const insertedIds = std::vector{insertedTrack};
    setOrderedListViewMembership(*ownerPtr, insertedIds, true);
    executor->drain();

    auto const afterSnapshot = runtime.playback().snapshot();
    CHECK(afterSnapshot.succession.currentTrackId == first);
    CHECK(afterSnapshot.succession.hasNext);
    CHECK(afterSnapshot == beforeSnapshot);
    CHECK(runtime.playback().snapshot().transport.transport == audio::Transport::Paused);
    REQUIRE(runtime.savePlaybackSession());
    CHECK(storedSession(runtime.workspaceConfigStore()) == beforePayload);
  }

  TEST_CASE("PlaybackSession - shuffle source mutation remains transient when public state is unchanged")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const current = addPlayableTrack(*ownerPtr, *executor, "Current");
    auto const second = addPlayableTrack(*ownerPtr, *executor, "Second");
    auto const third = addPlayableTrack(*ownerPtr, *executor, "Third");
    auto const fourth = addPlayableTrack(*ownerPtr, *executor, "Fourth");
    auto const orderedList = createOrderedListView(*ownerPtr, *executor, {current, second, third, fourth});
    REQUIRE(startFromViewAndWait(runtime, *executor, orderedList.viewId, current));
    runtime.playback().commands().setShuffleMode(ShuffleMode::On);
    runtime.playback().commands().pause();
    REQUIRE(runtime.savePlaybackSession());

    auto const beforeSnapshot = runtime.playback().snapshot();
    REQUIRE(beforeSnapshot.succession.hasNext);
    auto const beforePayload = storedSession(runtime.workspaceConfigStore());

    auto const removedIds = std::vector{second};
    setOrderedListViewMembership(*ownerPtr, removedIds, false);
    executor->drain();

    auto const afterSnapshot = runtime.playback().snapshot();
    CHECK(afterSnapshot.succession.currentTrackId == current);
    CHECK(afterSnapshot.succession.hasNext);
    CHECK(afterSnapshot == beforeSnapshot);
    CHECK(runtime.playback().snapshot().transport.transport == audio::Transport::Paused);
    REQUIRE(runtime.savePlaybackSession());
    CHECK(storedSession(runtime.workspaceConfigStore()) == beforePayload);
  }

  TEST_CASE("PlaybackSession - stale shuffle-history pop remains transient")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const historyTrack = addPlayableTrack(*ownerPtr, *executor, "History track");
    auto const second = addPlayableTrack(*ownerPtr, *executor, "Second");
    auto const third = addPlayableTrack(*ownerPtr, *executor, "Third");
    auto const orderedList = createOrderedListView(*ownerPtr, *executor, {historyTrack, second, third});
    REQUIRE(startFromViewAndWait(runtime, *executor, orderedList.viewId, historyTrack));
    runtime.playback().commands().setShuffleMode(ShuffleMode::On);
    runtime.playback().commands().next();
    auto const current = runtime.playback().snapshot().succession.currentTrackId;
    REQUIRE(current != historyTrack);
    REQUIRE(runtime.playback().snapshot().succession.hasPrevious);
    runtime.playback().commands().pause();

    auto const removedIds = std::vector{historyTrack};
    setOrderedListViewMembership(*ownerPtr, removedIds, false);
    executor->drain();
    REQUIRE_FALSE(runtime.playback().snapshot().succession.hasPrevious);
    REQUIRE(runtime.savePlaybackSession());

    auto const beforeState = runtime.playback().snapshot().succession;
    auto const beforePayload = storedSession(runtime.workspaceConfigStore());

    runtime.playback().commands().previous();

    CHECK(runtime.playback().snapshot().succession == beforeState);
    CHECK(runtime.playback().snapshot().transport.nowPlaying.trackId == current);
    CHECK(runtime.playback().snapshot().transport.transport == audio::Transport::Paused);
    REQUIRE(runtime.savePlaybackSession());
    CHECK(storedSession(runtime.workspaceConfigStore()) == beforePayload);

    auto const reinsertedIds = std::vector{historyTrack};
    setOrderedListViewMembership(*ownerPtr, reinsertedIds, true);
    executor->drain();
    CHECK_FALSE(runtime.playback().snapshot().succession.hasPrevious);
  }

  TEST_CASE("PlaybackSession - discard suppresses recreation until active state changes")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const track = addPlayableTrack(*ownerPtr, *executor, "Track");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, track));
    REQUIRE(runtime.savePlaybackSession());
    REQUIRE(runtime.discardRestorablePlaybackSession());
    CHECK_FALSE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));

    SECTION("explicit checkpoint stays suppressed until a mode changes")
    {
      REQUIRE(runtime.savePlaybackSession());
      CHECK_FALSE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));
      runtime.playback().commands().setRepeatMode(RepeatMode::All);
      REQUIRE(runtime.savePlaybackSession());
      CHECK(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));
    }

    SECTION("final seek admits and checkpoints the active session immediately")
    {
      runtime.playback().commands().seek(std::chrono::milliseconds{450});

      REQUIRE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));
      CHECK(storedSession(runtime.workspaceConfigStore()).positionMs == 450);
    }
  }

  TEST_CASE("PlaybackSession - observation starts natural saves without restoring a payload")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const track = addPlayableTrack(*ownerPtr, *executor, "Track");
    auto const viewId = createView(runtime);

    runtime.startPlaybackSessionPersistence();
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    CHECK_FALSE(restoredRes->restored);
    REQUIRE_FALSE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, track));
    runtime.playback().commands().pause();
    executor->drain();

    REQUIRE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));
    CHECK(storedSession(runtime.workspaceConfigStore()).currentTrackId == track);
  }

  TEST_CASE("PlaybackSession - shutdown checkpoints only an observing lifecycle")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const track = addPlayableTrack(*ownerPtr, *executor, "Track");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, track));
    REQUIRE_FALSE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));

    SECTION("dormant lifecycle stays inert")
    {
      ownerPtr->shutdown();
      CHECK_FALSE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));
    }

    SECTION("observing lifecycle performs the final checkpoint")
    {
      runtime.startPlaybackSessionPersistence();
      ownerPtr->shutdown();

      REQUIRE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));
      CHECK(storedSession(runtime.workspaceConfigStore()).currentTrackId == track);
    }

    SECTION("write-sealed lifecycle stays inert")
    {
      runtime.startPlaybackSessionPersistence();
      runtime.sealPlaybackSessionPersistenceWrites();
      ownerPtr->shutdown();
      CHECK_FALSE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));
    }
  }

  TEST_CASE("PlaybackSession - stop and shutdown rewrite the frozen restorable snapshot")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const track = addPlayableTrack(*ownerPtr, *executor, "Frozen checkpoint");
    auto const viewId = createView(runtime);
    runtime.startPlaybackSessionPersistence();
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, track));
    runtime.playback().commands().pause();
    runtime.playback().commands().seek(std::chrono::milliseconds{450});
    runtime.playback().commands().setShuffleMode(ShuffleMode::On);
    runtime.playback().commands().setRepeatMode(RepeatMode::All);
    executor->drain();
    REQUIRE(runtime.savePlaybackSession());
    auto const expected = storedSession(runtime.workspaceConfigStore());
    CHECK(expected.currentTrackId == track);
    CHECK(expected.positionMs == 450);
    CHECK(expected.shuffleMode == ShuffleMode::On);
    CHECK(expected.repeatMode == RepeatMode::All);

    auto stopSentinel = expected;
    stopSentinel.positionMs = 1;
    stopSentinel.shuffleMode = ShuffleMode::Off;
    REQUIRE(stopSentinel != expected);
    storeSavedSession(runtime, runtime.workspaceConfigStore(), stopSentinel);

    runtime.playback().commands().stop();

    CHECK(storedSession(runtime.workspaceConfigStore()) == expected);

    auto shutdownSentinel = expected;
    shutdownSentinel.positionMs = 2;
    shutdownSentinel.repeatMode = RepeatMode::Off;
    REQUIRE(shutdownSentinel != expected);
    storeSavedSession(runtime, runtime.workspaceConfigStore(), shutdownSentinel);

    ownerPtr->shutdown();

    CHECK(storedSession(runtime.workspaceConfigStore()) == expected);
  }

  TEST_CASE("PlaybackSession - library-switch retirement permanently seals persistence", "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
    auto playbackSessionStore = ConfigStore{tempDir.path() / "application.yaml"};
    auto sleeper = ControlledSleeper{};
    auto executorPtr = std::make_unique<ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr), &playbackSessionStore, &sleeper);
    auto& runtime = ownerPtr->runtime();

    addReadyAudioProvider(runtime);
    executor->runUntilIdle();
    auto const track = addPlayableTrack(*ownerPtr, *executor, "Track");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, track));
    runtime.playback().commands().pause();
    executor->runUntilIdle();
    REQUIRE(runtime.savePlaybackSession());
    executor->runUntilIdle();
    REQUIRE(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));

    auto const scheduledSaveIndex = sleeper.callCount();
    runtime.playback().commands().setVolume(0.4F);
    REQUIRE(sleeper.tryWaitForCallCount(scheduledSaveIndex + 1));
    auto const beforeFinalSeekRevision = runtime.playback().snapshot().transport.finalSeekRevision;
    executor->defer([&runtime] { runtime.playback().commands().seek(std::chrono::milliseconds{450}); });
    REQUIRE(executor->queuedCount() == 1);

    runtime.sealPlaybackSessionPersistenceWrites();
    REQUIRE(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));
    REQUIRE(sleeper.tryWaitForCancellation(scheduledSaveIndex));

    REQUIRE(runtime.retirePlaybackSessionForLibrarySwitch());
    REQUIRE(runtime.retirePlaybackSessionForLibrarySwitch());
    CHECK_FALSE(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));

    REQUIRE(executor->tryRunOne());
    CHECK(runtime.playback().snapshot().transport.finalSeekRevision != beforeFinalSeekRevision);
    executor->runUntilIdle();
    CHECK_FALSE(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));

    REQUIRE(runtime.savePlaybackSession());
    CHECK_FALSE(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));

    ownerPtr->shutdown();
    ownerPtr->shutdown();
    executor->runUntilIdle();
    CHECK_FALSE(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));
  }

  TEST_CASE("PlaybackSession - library-switch retirement wins an expired debounce callback collision", "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
    auto playbackSessionStore = ConfigStore{tempDir.path() / "application.yaml"};
    auto sleeper = ControlledSleeper{};
    auto executorPtr = std::make_unique<ManualExecutor>();
    auto* const executor = executorPtr.get();
    auto ownerPtr = makeRuntime(tempDir, std::move(executorPtr), &playbackSessionStore, &sleeper);
    auto& runtime = ownerPtr->runtime();

    addReadyAudioProvider(runtime);
    executor->runUntilIdle();
    auto const track = addPlayableTrack(*ownerPtr, *executor, "Track");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, track));
    runtime.playback().commands().pause();
    executor->runUntilIdle();
    REQUIRE(runtime.savePlaybackSession());
    executor->runUntilIdle();
    REQUIRE(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));

    auto const scheduledSaveIndex = sleeper.callCount();
    runtime.playback().commands().setVolume(0.4F);
    REQUIRE(sleeper.tryWaitForCallCount(scheduledSaveIndex + 1));
    REQUIRE(sleeper.tryFireNext(std::chrono::seconds{1}));
    REQUIRE(executor->tryWaitUntilQueued());

    REQUIRE(runtime.retirePlaybackSessionForLibrarySwitch());
    CHECK_FALSE(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));
    executor->runUntilIdle();
    CHECK_FALSE(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));

    ownerPtr->shutdown();
    executor->runUntilIdle();
    CHECK_FALSE(*playbackSessionStore.contains(kPlaybackSessionConfigGroup));
  }

  TEST_CASE("PlaybackSession - output capability changes do not revive a discarded session")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    runtime.addAudioProvider(std::make_unique<VolumeCapabilityProvider>());
    auto const track = addPlayableTrack(*ownerPtr, *executor, "Track");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, track));
    REQUIRE(runtime.savePlaybackSession());

    auto const volumeBefore = runtime.playback().snapshot().transport.volume;
    REQUIRE(runtime.discardRestorablePlaybackSession());
    runtime.playback().commands().setOutputDevice(
      audio::BackendId{"test_backend"}, audio::DeviceId{"hardware_volume_device"}, audio::kProfileShared);
    auto const volumeAfter = runtime.playback().snapshot().transport.volume;

    CHECK(volumeAfter.level == volumeBefore.level);
    CHECK(volumeAfter.muted == volumeBefore.muted);
    REQUIRE((volumeAfter.available != volumeBefore.available ||
             volumeAfter.hardwareAssisted != volumeBefore.hardwareAssisted));
    REQUIRE(runtime.savePlaybackSession());
    CHECK_FALSE(*runtime.workspaceConfigStore().contains(kPlaybackSessionConfigGroup));
  }

  TEST_CASE("PlaybackSession - only a committed restore retires an admitted start", "[concurrency]")
  {
    auto arm = PropertyFailArm{};
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    runtime.addAudioProvider(std::make_unique<PropertyFailProvider>(arm));
    auto const pending = addPlayableTrack(*ownerPtr, *executor, "Pending");
    auto const saved = addPlayableTrack(*ownerPtr, *executor, "Saved");
    auto const viewId = createView(runtime);
    storeSavedSession(runtime,
                      runtime.workspaceConfigStore(),
                      PlaybackSessionState{.sourceListId = kAllTracksListId, .currentTrackId = saved, .volume = 0.75F});
    auto policyPtr =
      std::shared_ptr<TextOrderingPolicy const>{ao::test::requireValue(i18n::createIcuTextOrderingPolicy("de"))};
    auto const capturedPolicyPtr = std::weak_ptr<TextOrderingPolicy const>{policyPtr};
    runtime.views().setTextOrderingPolicy(std::move(policyPtr));
    REQUIRE(executor->tryDrainUntil([&] { return runtime.playback().snapshot().transport.ready; }));

    executor->drain();
    REQUIRE(runtime.playback().commands().startFromView(viewId, pending));
    REQUIRE(executor->tryWaitUntilQueued());
    // Leave the start task queued. Only its detached projection keeps the old policy.
    runtime.views().setTextOrderingPolicy(nullptr);
    REQUIRE_FALSE(capturedPolicyPtr.expired());
    REQUIRE(runtime.playback().snapshot().succession.currentTrackId == kInvalidTrackId);

    SECTION("installed restore releases the unadopted projection")
    {
      auto const res = runtime.restorePlaybackSession();
      REQUIRE(res);
      REQUIRE(res->restored);
      CHECK(capturedPolicyPtr.expired());
      executor->drain();
      auto const snapshot = runtime.playback().snapshot();
      CHECK(snapshot.succession.currentTrackId == saved);
      CHECK(snapshot.transport.nowPlaying.trackId == saved);
      CHECK(snapshot.transport.transport == audio::Transport::Idle);
    }

    SECTION("an empty replacement projection leaves the pending start eligible even with repeat all")
    {
      storeSavedSession(runtime,
                        runtime.workspaceConfigStore(),
                        PlaybackSessionState{
                          .sourceListId = kAllTracksListId,
                          .quickFilterExpression = R"($title = "Absent")",
                          .currentTrackId = TrackId{999'999},
                          .repeatMode = RepeatMode::All,
                        });
      auto const res = runtime.restorePlaybackSession();
      REQUIRE(res);
      CHECK_FALSE(res->restored);
      CHECK_FALSE(capturedPolicyPtr.expired());
      REQUIRE(
        executor->tryDrainUntil([&] { return runtime.playback().snapshot().succession.currentTrackId == pending; }));
      CHECK(runtime.playback().snapshot().transport.nowPlaying.trackId == pending);
    }

    SECTION("failed transport restore leaves the pending start eligible")
    {
      arm.arm(audio::PropertyId::Volume);
      auto const res = runtime.restorePlaybackSession();
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::IoError);
      CHECK_FALSE(capturedPolicyPtr.expired());
      arm = {};
      REQUIRE(
        executor->tryDrainUntil([&] { return runtime.playback().snapshot().succession.currentTrackId == pending; }));
      CHECK(runtime.playback().snapshot().transport.nowPlaying.trackId == pending);
    }
  }

  TEST_CASE("PlaybackSession - restore preparation failure preserves live state")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const live = addPlayableTrack(*ownerPtr, *executor, "Live");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, live));
    runtime.playback().commands().setRepeatMode(RepeatMode::All);
    runtime.playback().commands().setVolume(0.25F);
    REQUIRE(runtime.savePlaybackSession());
    auto const sequenceBefore = runtime.playback().snapshot().succession;
    auto const playbackBefore = runtime.playback().snapshot().transport;
    storeSavedSession(runtime,
                      runtime.workspaceConfigStore(),
                      PlaybackSessionState{
                        .sourceListId = ListId{999'999},
                        .quickFilterExpression = "$year >",
                        .currentTrackId = live,
                        .volume = 0.75F,
                      });

    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE_FALSE(restoredRes);
    CHECK(runtime.playback().snapshot().succession == sequenceBefore);
    CHECK(runtime.playback().snapshot().transport.nowPlaying == playbackBefore.nowPlaying);
    CHECK(runtime.playback().snapshot().transport.transport == playbackBefore.transport);
    CHECK(runtime.playback().snapshot().transport.volume.level == playbackBefore.volume.level);
  }

  TEST_CASE("PlaybackSession - public commands keep cursor and transport matched for save")
  {
    auto const tempDir = ao::test::TempDir{};
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const cursorTrack = addPlayableTrack(*ownerPtr, *executor, "Cursor");
    auto const otherTrack = addPlayableTrack(*ownerPtr, *executor, "Other");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, cursorTrack));
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, otherTrack));
    auto const snapshot = runtime.playback().snapshot();
    REQUIRE(snapshot.succession.currentTrackId == otherTrack);
    REQUIRE(snapshot.transport.nowPlaying.trackId == otherTrack);
    auto const savedRes = runtime.savePlaybackSession();
    REQUIRE(savedRes);
    CHECK(storedSession(runtime.workspaceConfigStore()).currentTrackId == otherTrack);
  }

  TEST_CASE("PlaybackSession - flush failure returns an I/O diagnostic")
  {
    auto const tempDir = ao::test::TempDir{};
    REQUIRE(std::filesystem::create_directory(tempDir.path() / "workspace.yaml"));
    auto* executor = static_cast<QueuedExecutor*>(nullptr);
    auto ownerPtr = makePlaybackSessionRuntime(tempDir, executor);
    auto& runtime = ownerPtr->runtime();
    addReadyAudioProvider(runtime);
    auto const track = addPlayableTrack(*ownerPtr, *executor, "Track");
    auto const viewId = createView(runtime);
    REQUIRE(startFromViewAndWait(runtime, *executor, viewId, track));
    auto const savedRes = runtime.savePlaybackSession();
    REQUIRE_FALSE(savedRes);
    CHECK(savedRes.error().code == Error::Code::IoError);
  }

  TEST_CASE("PlaybackSession - malformed config load retains diagnostics")
  {
    auto const tempDir = ao::test::TempDir{};
    std::ofstream{tempDir.path() / "workspace.yaml"} << "playback-session: [not, a, map]\n";
    auto ownerPtr = makeStateOnlyRuntime(tempDir);
    auto const restoredRes = ownerPtr->runtime().restorePlaybackSession();
    REQUIRE_FALSE(restoredRes);
    CHECK(restoredRes.error().code == Error::Code::FormatRejected);
  }
} // namespace ao::rt::test
