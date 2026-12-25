// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "macos-appkit/LibrarySession.h"

#include "macos-appkit/DesktopViewState.h"
#include "macos-appkit/LibraryBrowserModel.h"
#include "macos-appkit/LibraryEditorModel.h"
#include "macos-appkit/MainRunLoopExecutor.h"
#include "macos-appkit/PlaybackSeekIntent.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/async/Subscription.h>
#include <ao/async/Task.h>
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/i18n/IcuTextOrdering.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationIds.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/rt/resource/ResourceByteMemoryCache.h>
#include <ao/systemmedia/macos/MediaPlayerAdapter.h>
#include <ao/uimodel/FrameClock.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/list/ListTreeProjection.h>
#include <ao/uimodel/library/presentation/ListPresentationPreferenceYamlSchema.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackGroupHeadingPresentation.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>
#include <ao/uimodel/library/presentation/TrackPresentationPickerViewModel.h>
#include <ao/uimodel/library/task/LibraryScanOutcome.h>
#include <ao/uimodel/library/track/IndexedTrackRowCache.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>
#include <ao/uimodel/library/track/TrackDisplayIndex.h>
#include <ao/uimodel/library/track/TrackFilterView.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>
#include <ao/uimodel/playback/now-playing/NowPlayingViewModel.h>
#include <ao/uimodel/playback/output/OutputDeviceIntent.h>
#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>
#include <ao/uimodel/playback/output/VolumeViewModel.h>
#include <ao/uimodel/playback/seek/PlaybackPosition.h>
#include <ao/uimodel/playback/seek/PlaybackPositionInteraction.h>
#include <ao/uimodel/playback/soul/AobusSoulViewModel.h>
#include <ao/uimodel/playback/transport/TransportViewModel.h>
#include <ao/uimodel/status/activity/ActivityPresentationText.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace ao::appkit
{
  namespace
  {
    uimodel::FrameClock::TimePoint playbackFrameTime()
    {
      auto const elapsed = std::chrono::steady_clock::now().time_since_epoch();
      return uimodel::FrameClock::fromMicros(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
    }
  } // namespace

  struct LibrarySession::Storage final
  {
    Storage(LibrarySession& session,
            i18n::MessageCatalog catalogValue,
            std::function<void(DesktopInvalidation)> onInvalidatedValue)
      : browser{session}, catalog{std::move(catalogValue)}, onInvalidated{std::move(onInvalidatedValue)}
    {
    }
    LibraryBrowserModel browser;
    DesktopViewState state{};
    i18n::MessageCatalog catalog;
    std::function<void(DesktopInvalidation)> onInvalidated;
    std::unique_ptr<rt::TextOrderingPolicy> textOrderingPolicyPtr;
    std::unique_ptr<rt::CompletionAliasPolicy> completionAliasPolicyPtr;
    std::optional<rt::AppRuntimeOwner> optRuntimeOwner;
    MainRunLoopExecutor* executor = nullptr;
    rt::ViewId viewId = rt::kInvalidViewId;
    std::shared_ptr<rt::TrackListProjection const> projectionPtr;
    uimodel::TrackDisplayIndex displayIndex;
    uimodel::IndexedTrackRowCache rows;
    async::Subscription librarySub;
    async::Subscription workspaceSub;
    async::Subscription projectionSub;
    async::Subscription deltaSub;
    async::Subscription selectionSub;
    std::vector<TrackId> selectedTrackIds;
    std::unique_ptr<LibraryEditorModel> editorPtr;
    std::unique_ptr<uimodel::TrackPresentationCatalog> presentationCatalogPtr;
    std::unique_ptr<uimodel::ListPresentations> listPresentationsPtr;
    std::unique_ptr<uimodel::TrackPresentationPickerViewModel> presentationPickerPtr;
    async::Subscription presentationPreferencesSub;
    // A group that failed to load is never overwritten by this session's preferences.
    bool presentationPreferencesWritable = false;
    std::unique_ptr<uimodel::PlaybackActions> actionsPtr;
    std::unique_ptr<systemmedia::MediaPlayerAdapter> mediaPlayerPtr;
    std::array<std::unique_ptr<uimodel::TransportViewModel>, kPlaybackCommandCapacity> transportPtrs;
    std::unique_ptr<uimodel::NowPlayingViewModel> nowPlayingPtr;
    std::unique_ptr<uimodel::AobusSoulViewModel> soulPtr;
    std::unique_ptr<uimodel::OutputDeviceViewModel> outputPtr;
    std::unique_ptr<uimodel::VolumeViewModel> volumePtr;
    std::unique_ptr<uimodel::PlaybackPositionViewModel> positionPtr;
    uimodel::PlaybackPositionInterpolator positionInterpolator;
    std::unique_ptr<uimodel::TrackFilterViewModel> filterPtr;
    std::unique_ptr<uimodel::ActivityStatusViewModel> activityPtr;
    rt::ResourceByteMemoryCache::Request playingCoverRequest;
    rt::ResourceByteMemoryCache::Request selectedCoverRequest;
    ResourceId playingCoverId = kInvalidResourceId;
    ResourceId selectedCoverId = kInvalidResourceId;
    std::stop_source scanStop;
    bool closing = false;

    void invalidate(DesktopInvalidation invalidation) const
    {
      if (!closing)
      {
        onInvalidated(invalidation);
      }
    }

    void renderPresentation(uimodel::TrackPresentationPickerState const& pickerState)
    {
      AO_INVARIANT(optRuntimeOwner);
      state.presentation = pickerState;
      state.optListPresentationId.reset();

      if (auto const viewRes = optRuntimeOwner->runtime().views().findTrackListState(pickerState.activeViewId); viewRes)
      {
        state.optListPresentationId = listPresentationsPtr->presentationIdForList(viewRes->listId);
      }

      invalidate(DesktopInvalidation::Library);
    }

    void restorePresentationPreferences()
    {
      AO_INVARIANT(optRuntimeOwner);
      auto& runtime = optRuntimeOwner->runtime();
      presentationCatalogPtr = std::make_unique<uimodel::TrackPresentationCatalog>(runtime.workspace(), catalog);
      listPresentationsPtr =
        std::make_unique<uimodel::ListPresentations>(*presentationCatalogPtr, runtime.library().changes());
      auto preferences = uimodel::ListPresentations::Snapshot{};

      if (auto res = runtime.workspaceConfigStore().load(
            uimodel::kListPresentationsConfigGroup,
            preferences,
            uimodel::ListPresentationPreferenceYamlSchema{runtime.library().snapshot().libraryId()});
          !res)
      {
        runtime.notifications().post(
          rt::NotificationSeverity::Error, res.error().message, rt::NotificationLifetime::history());
      }
      else
      {
        presentationPreferencesWritable = true;
      }

      auto knownListIds = std::vector<ListId>{};

      for (auto const& list : runtime.library().snapshot().lists())
      {
        knownListIds.push_back(list.id);
      }

      // Install before observing saves: restoring a sibling group must not rewrite it.
      listPresentationsPtr->restore(std::move(preferences), knownListIds);
    }

    rt::TrackPresentationSpec presentationForList(ListId const listId)
    {
      AO_INVARIANT(optRuntimeOwner);
      return listPresentationsPtr->presentationForList(listId, optRuntimeOwner->runtime().library());
    }

    // Storage stays alive through runtime shutdown and the final executor drain.
    static async::Task<void> scanAsync(Storage* storage, std::stop_token stopToken)
    {
      AO_INVARIANT(storage->optRuntimeOwner);
      auto& owner = *storage->optRuntimeOwner;
      auto& runtime = owner.runtime();
      auto const outcome =
        co_await uimodel::runLibraryScanAsync(&owner.libraryJobs(), uimodel::LibraryScanMode::Eager, stopToken);

      co_await runtime.async().resumeOnCallbackExecutorAsync();

      if (!storage->closing)
      {
        storage->state.scanning = false;
        storage->invalidate(DesktopInvalidation::Library);

        runtime.notifications().post(uimodel::libraryScanSeverity(outcome.verdict),
                                     uimodel::formatLibraryScanMessage(storage->catalog, outcome),
                                     uimodel::libraryScanLifetime(outcome.verdict));
      }
    }
  };

  i18n::MessageCatalog const& LibraryBrowserModel::catalog() const noexcept
  {
    return _session.catalog();
  }

  ListId LibraryBrowserModel::activeListId() const
  {
    auto& runtime = _session.runtime();
    auto const viewId = runtime.workspace().snapshot().activeViewId;
    auto const viewRes = runtime.views().findTrackListState(viewId);
    return viewRes ? viewRes->listId : kInvalidListId;
  }

  LibraryBrowserModel::Table LibraryBrowserModel::boundTable() const noexcept
  {
    auto const& storage = *_session._storagePtr;
    return {.viewId = storage.viewId, .revision = storage.state.tableRevision, .index = storage.displayIndex};
  }

  std::uint64_t LibraryBrowserModel::listRevision() const noexcept
  {
    return _session.state().listRevision;
  }

  LibraryBrowserModel::Sidebar LibraryBrowserModel::projectSidebar() const
  {
    auto const& runtime = _session.runtime();
    auto const lists = runtime.library().snapshot().lists();
    auto sidebar = Sidebar{.tree = uimodel::buildListTreeProjection(catalog(), lists)};

    for (auto const& target : uimodel::writableTagListTargets(lists, runtime.textOrderingPolicy()))
    {
      sidebar.writableListIds.insert(target.listId);
    }

    return sidebar;
  }

  std::optional<rt::TrackColumnSort> LibraryBrowserModel::renderedSort(rt::ViewId renderedViewId) const noexcept
  {
    auto const* presentation = _session.runtime().views().findTrackListPresentation(renderedViewId);
    return presentation != nullptr ? presentation->optColumnSort : std::nullopt;
  }

  rt::TrackRow const* LibraryBrowserModel::rowAt(std::size_t displayIndex)
  {
    return _session.rowAt(displayIndex);
  }

  uimodel::TrackGroupHeadingPresentation LibraryBrowserModel::groupHeading(std::size_t groupIndex) const
  {
    auto const group = _session._storagePtr->projectionPtr->groupAt(groupIndex);
    return uimodel::formatTrackGroupHeading(catalog(), group.heading);
  }

  std::optional<std::size_t> LibraryBrowserModel::displayIndexOf(TrackId trackId) const
  {
    return _session.displayIndexOf(trackId);
  }

  std::vector<TrackId> LibraryBrowserModel::boundSelection() const
  {
    return _session.selection();
  }

  void LibraryBrowserModel::navigateToList(ListId listId) const
  {
    _session.navigate(listId);
  }

  void LibraryBrowserModel::selectTracks(std::vector<TrackId> trackIds)
  {
    _session.select(std::move(trackIds));
  }

  Result<> LibraryBrowserModel::toggleColumnSort(rt::ViewId renderedViewId, rt::TrackField column) const
  {
    auto& runtime = _session.runtime();

    // Focus changes commit before the session observes them and refreshes the native table.
    if (renderedViewId == rt::kInvalidViewId || renderedViewId != runtime.workspace().snapshot().activeViewId)
    {
      return {};
    }

    auto& views = runtime.views();
    auto const stateRes = views.findTrackListState(renderedViewId);

    if (!stateRes)
    {
      return std::unexpected{stateRes.error()};
    }

    return views.setColumnSort(renderedViewId, stateRes->presentation.nextColumnSort(column));
  }

  void LibraryBrowserModel::playTrack(TrackId trackId)
  {
    _session.play(trackId);
  }

  void LibraryBrowserModel::playSelection()
  {
    auto const& selectedTrackIds = _session._storagePtr->selectedTrackIds;

    if (!selectedTrackIds.empty())
    {
      playTrack(selectedTrackIds.front());
    }
  }

  void LibraryBrowserModel::togglePlayback()
  {
    _session.execute(uimodel::PlaybackCommand::PlayPause);
  }

  Result<std::unique_ptr<LibrarySession>> LibrarySession::create(
    std::filesystem::path const& root,
    std::filesystem::path const& stateRoot,
    bool restorePlayback,
    i18n::MessageCatalog catalog,
    std::function<void(DesktopInvalidation)> onInvalidated,
    AudioProviderFactory createProviders,
    rt::AppRuntimeOwner::BindLibraryCommands bindLibraryCommands)
  {
    auto sessionPtr = std::unique_ptr<LibrarySession>{new LibrarySession{std::move(catalog), std::move(onInvalidated)}};

    if (auto res = sessionPtr->initialize(root, stateRoot, restorePlayback, createProviders); !res)
    {
      return std::unexpected{res.error()};
    }

    if (bindLibraryCommands)
    {
      auto& optRuntimeOwner = sessionPtr->_storagePtr->optRuntimeOwner;
      AO_INVARIANT(optRuntimeOwner, "Successful initialization installs the runtime owner");
      bindLibraryCommands(optRuntimeOwner->libraryCommands());
    }

    return sessionPtr;
  }

  LibrarySession::LibrarySession(i18n::MessageCatalog catalog, std::function<void(DesktopInvalidation)> onInvalidated)
    : _storagePtr{std::make_unique<Storage>(*this, std::move(catalog), std::move(onInvalidated))}
  {
  }

  Result<> LibrarySession::initialize(std::filesystem::path const& root,
                                      std::filesystem::path const& stateRoot,
                                      bool restorePlayback,
                                      AudioProviderFactory createProviders)
  {
    auto& storage = *_storagePtr;
    auto executorPtr = std::make_unique<MainRunLoopExecutor>();
    storage.executor = executorPtr.get();
    auto const paths = rt::LibraryPaths{root};
    auto textOrderingPolicyRes = i18n::createIcuTextOrderingPolicy(storage.catalog.requestedLocale());

    if (!textOrderingPolicyRes)
    {
      storage.executor = nullptr;
      return std::unexpected{textOrderingPolicyRes.error()};
    }

    storage.textOrderingPolicyPtr = std::move(*textOrderingPolicyRes);
    storage.completionAliasPolicyPtr = i18n::createIcuCompletionAliasPolicy();
    auto runtimeRes = rt::AppRuntimeOwner::open({
      .executorPtr = std::move(executorPtr),
      .musicRoot = root,
      .databasePath = paths.databasePath(),
      .cacheDirectory = stateRoot / "cache",
      .workspaceConfigStorePtr = std::make_unique<rt::ConfigStore>(paths.databasePath() / "appkit-workspace.yaml"),
      .textOrderingPolicy = storage.textOrderingPolicyPtr.get(),
      .completionAliasPolicy = storage.completionAliasPolicyPtr.get(),
    });

    if (!runtimeRes)
    {
      storage.executor = nullptr;
      return std::unexpected{runtimeRes.error()};
    }

    auto& owner = storage.optRuntimeOwner.emplace(std::move(*runtimeRes));
    auto& runtime = owner.runtime();
    storage.librarySub =
      runtime.library().changes().onChanged([this](auto const& changeSet) { onLibraryChanged(changeSet); });

    for (auto& providerPtr : createProviders())
    {
      runtime.addAudioProvider(std::move(providerPtr));
    }

    if (auto res = runtime.workspace().restoreSession(runtime.workspaceConfigStore()); !res)
    {
      APP_LOG_WARN("AppKit workspace restore: {}", res.error().message);
    }

    storage.restorePresentationPreferences();

    if (runtime.workspace().snapshot().activeViewId == rt::kInvalidViewId)
    {
      if (auto res = runtime.workspace().navigate({
            .target = rt::kAllTracksListId,
            .optPresentation =
              rt::NavigationPresentation{
                .mode = rt::NavigationPresentationMode::NewViewDefault,
                .spec = storage.presentationForList(rt::kAllTracksListId),
              },
          });
          !res)
      {
        return std::unexpected{res.error()};
      }
    }

    storage.editorPtr =
      std::make_unique<LibraryEditorModel>(uimodel::LibraryEditing{owner.libraryCommands()},
                                           runtime.async(),
                                           runtime.notifications(),
                                           storage.catalog,
                                           [&storage] { storage.invalidate(DesktopInvalidation::Editor); });

    auto const playSelection = [this]
    {
      if (auto const res = this->runtime().playSelectionInFocusedView(); !res)
      {
        reportPlaybackFailure(res.error());
        return false;
      }

      return true;
    };
    storage.actionsPtr = std::make_unique<uimodel::PlaybackActions>(runtime.playback(), playSelection);
    storage.actionsPtr->bindFocusedSelection(runtime.workspace(), runtime.views());
    storage.mediaPlayerPtr = std::make_unique<systemmedia::MediaPlayerAdapter>(
      runtime.playback(), *storage.actionsPtr, runtime.resourceBytes());

    auto const commands = uimodel::playbackCommands();
    AO_INVARIANT(commands.size() == kPlaybackCommandCapacity);

    for (auto const command : commands)
    {
      AO_INVARIANT(static_cast<std::size_t>(command) < kPlaybackCommandCapacity);
    }

    for (auto const command : commands)
    {
      auto const index = static_cast<std::size_t>(command);
      storage.transportPtrs[index] =
        std::make_unique<uimodel::TransportViewModel>(runtime.playback(),
                                                      *storage.actionsPtr,
                                                      storage.catalog,
                                                      command,
                                                      false,
                                                      [&storage, index](auto const& state)
                                                      {
                                                        storage.state.transport[index] = state;
                                                        storage.invalidate(DesktopInvalidation::Playback);
                                                      });
    }

    storage.nowPlayingPtr = std::make_unique<uimodel::NowPlayingViewModel>(
      runtime.playback(),
      storage.catalog,
      [&storage](auto const& state)
      {
        storage.state.nowPlaying = state;
        storage.invalidate(DesktopInvalidation::Playback);

        if (storage.playingCoverId != state.coverArtId)
        {
          storage.playingCoverRequest.reset();
          storage.playingCoverId = state.coverArtId;
          storage.state.playingCover = {};

          if (state.coverArtId != kInvalidResourceId)
          {
            storage.playingCoverRequest = storage.optRuntimeOwner->runtime().resourceBytes().request(
              state.coverArtId,
              [&storage](rt::ResourceBytes bytes)
              {
                storage.state.playingCover = std::move(bytes);
                storage.invalidate(DesktopInvalidation::Playback);
              });
          }
        }
      });
    storage.soulPtr = std::make_unique<uimodel::AobusSoulViewModel>(runtime.playback(),
                                                                    [&storage](auto const& state)
                                                                    {
                                                                      storage.state.soul = state;
                                                                      storage.invalidate(DesktopInvalidation::Playback);
                                                                    });
    storage.outputPtr = std::make_unique<uimodel::OutputDeviceViewModel>(
      runtime.playback(),
      storage.catalog,
      [&storage](auto const& state)
      {
        storage.state.output = state;
        storage.invalidate(DesktopInvalidation::Playback);
      },
      uimodel::OutputDeviceIntent::discarded());
    storage.volumePtr = std::make_unique<uimodel::VolumeViewModel>(runtime.playback(),
                                                                   storage.catalog,
                                                                   [&storage](auto const& state)
                                                                   {
                                                                     storage.state.volume = state;
                                                                     storage.invalidate(DesktopInvalidation::Playback);
                                                                   });
    storage.positionPtr = std::make_unique<uimodel::PlaybackPositionViewModel>(
      runtime.playback(),
      [&storage, &runtime](auto const& state)
      {
        storage.state.position = state;
        storage.state.positionRevision = runtime.playback().snapshot().transport.positionRevision;
        storage.positionInterpolator.updateState(state.elapsed, state.duration, state.isPlaying && !state.isPreviewing);
        // Anchor at publication, including while the window is hidden.
        std::ignore = storage.positionInterpolator.interpolateElapsed(playbackFrameTime());
        storage.invalidate(DesktopInvalidation::Playback);
      });
    storage.filterPtr =
      std::make_unique<uimodel::TrackFilterViewModel>(runtime.views(),
                                                      runtime.workspace(),
                                                      storage.catalog,
                                                      [&storage](auto const& state)
                                                      {
                                                        storage.state.filter = state;
                                                        storage.invalidate(DesktopInvalidation::Library);
                                                      });
    storage.activityPtr = std::make_unique<uimodel::ActivityStatusViewModel>(
      runtime.notifications(),
      storage.catalog,
      [&storage](auto const& state)
      {
        storage.state.activity = state;
        storage.invalidate(DesktopInvalidation::Activity);
      },
      uimodel::ActivityStatusViewModelOptions{.libraryJobs = &runtime.jobProgress()});
    storage.presentationPickerPtr = std::make_unique<uimodel::TrackPresentationPickerViewModel>(
      runtime.views(),
      runtime.workspace(),
      *storage.presentationCatalogPtr,
      *storage.listPresentationsPtr,
      storage.catalog,
      [&storage](auto const& state) { storage.renderPresentation(state); });
    storage.presentationPreferencesSub = storage.listPresentationsPtr->signalChanged().connect(
      [&storage, &runtime, libraryId = runtime.library().snapshot().libraryId()](ListId)
      {
        if (!storage.presentationPreferencesWritable)
        {
          storage.presentationPickerPtr->refresh();
          return;
        }

        if (auto res = runtime.workspaceConfigStore().save(uimodel::kListPresentationsConfigGroup,
                                                           storage.listPresentationsPtr->snapshot(),
                                                           uimodel::ListPresentationPreferenceYamlSchema{libraryId});
            !res)
        {
          runtime.notifications().post(
            rt::NotificationSeverity::Error, res.error().message, rt::NotificationLifetime::history());
        }

        storage.presentationPickerPtr->refresh();
      });
    storage.presentationPickerPtr->refresh();
    storage.workspaceSub = runtime.workspace().onChanged([this](auto const&) { bindProjection(); });
    storage.projectionSub = runtime.views().onProjectionChanged([this](auto const&) { bindProjection(); });
    storage.selectionSub = runtime.views().onSelectionChanged(
      [this](auto const& change)
      {
        if (change.viewId == _storagePtr->viewId)
        {
          updateSelection(change.selection);
        }
      });
    bindProjection();

    if (restorePlayback)
    {
      runtime.startPlaybackSessionPersistence();

      if (auto res = runtime.restorePlaybackSession(); !res)
      {
        APP_LOG_WARN("AppKit playback restore: {}", res.error().message);
      }
    }

    return {};
  }

  LibrarySession::~LibrarySession()
  {
    close();
  }
  DesktopViewState const& LibrarySession::state() const noexcept
  {
    return _storagePtr->state;
  }

  std::chrono::milliseconds LibrarySession::playbackElapsed() const
  {
    return _storagePtr->positionInterpolator.interpolateElapsed(playbackFrameTime());
  }

  rt::AppRuntime& LibrarySession::runtime() const noexcept
  {
    AO_INVARIANT(_storagePtr->optRuntimeOwner);
    return _storagePtr->optRuntimeOwner->runtime();
  }
  LibraryEditorModel& LibrarySession::editor() const noexcept
  {
    return *_storagePtr->editorPtr;
  }

  i18n::MessageCatalog const& LibrarySession::catalog() const noexcept
  {
    return _storagePtr->catalog;
  }
  systemmedia::MediaPlayerAdapter& LibrarySession::mediaPlayer() const noexcept
  {
    AO_INVARIANT(_storagePtr->mediaPlayerPtr);
    return *_storagePtr->mediaPlayerPtr;
  }

  LibraryBrowserModel& LibrarySession::browser() noexcept
  {
    return _storagePtr->browser;
  }

  uimodel::TrackDisplayIndex const& LibrarySession::displayIndex() const noexcept
  {
    return _storagePtr->displayIndex;
  }

  void LibrarySession::onLibraryChanged(rt::LibraryChangeSet const& changeSet)
  {
    auto& storage = *_storagePtr;

    if (changeSet.libraryReset || !changeSet.listsUpserted.empty() || !changeSet.listsDeleted.empty())
    {
      ++storage.state.listRevision;
      storage.invalidate(DesktopInvalidation::Library);
    }

    auto const selectedId = storage.selectedTrackIds.size() == 1 ? storage.selectedTrackIds.front() : kInvalidTrackId;

    if (changeSet.libraryReset || std::ranges::contains(changeSet.tracksMutated, selectedId) ||
        std::ranges::contains(changeSet.tracksInserted, selectedId) ||
        std::ranges::contains(changeSet.tracksDeleted, selectedId))
    {
      refreshSelectedCover();
    }
  }

  void LibrarySession::bindProjection()
  {
    auto& storage = *_storagePtr;
    auto const viewId = runtime().workspace().snapshot().activeViewId;
    auto projectionRes = runtime().views().findTrackListProjection(viewId);

    if (!projectionRes || (*projectionRes == storage.projectionPtr && viewId == storage.viewId))
    {
      return;
    }

    storage.deltaSub.reset();
    storage.viewId = viewId;
    storage.projectionPtr = std::move(*projectionRes);
    // subscribe() synchronously publishes its reset before returning the handle.
    storage.deltaSub = storage.projectionPtr->subscribe([this](auto const&) { rebuildRows(); });
    refreshSelection();
  }

  void LibrarySession::rebuildRows()
  {
    auto& storage = *_storagePtr;
    auto const& projectionPtr = storage.projectionPtr;
    auto const displayReset = storage.displayIndex.tryReset(*projectionPtr);
    AO_INVARIANT(displayReset);
    storage.rows.reset(projectionPtr->size(),
                       [this](std::size_t index)
                       {
                         auto const id = _storagePtr->projectionPtr->trackIdAt(index);
                         return runtime().library().snapshot().trackRow(id, rt::TrackRowPathMode::Omit);
                       });
    ++storage.state.tableRevision;
    storage.invalidate(DesktopInvalidation::Library);
  }

  rt::TrackRow const* LibrarySession::rowAt(std::size_t index)
  {
    auto const optItem = _storagePtr->displayIndex.itemAt(index);
    return optItem && optItem->kind == uimodel::TrackDisplayItemKind::TrackRow
             ? _storagePtr->rows.rowAt(optItem->sourceIndex)
             : nullptr;
  }

  std::vector<TrackId> LibrarySession::selection() const
  {
    return _storagePtr->selectedTrackIds;
  }

  std::optional<std::size_t> LibrarySession::displayIndexOf(TrackId trackId) const
  {
    auto const optIndex = _storagePtr->projectionPtr->indexOf(trackId);
    return optIndex ? displayIndex().displayIndexOfSourceRow(*optIndex) : std::nullopt;
  }

  void LibrarySession::select(std::vector<TrackId> ids)
  {
    auto const res = runtime().views().setSelection(_storagePtr->viewId, std::move(ids));
    AO_INVARIANT(res);
  }

  void LibrarySession::refreshSelection()
  {
    auto stateRes = runtime().views().findTrackListState(_storagePtr->viewId);
    updateSelection(stateRes ? std::move(stateRes->selection) : std::vector<TrackId>{});
  }

  void LibrarySession::updateSelection(std::vector<TrackId> ids)
  {
    auto& storage = *_storagePtr;
    storage.selectedTrackIds = std::move(ids);
    refreshSelectedCover();
    storage.invalidate(DesktopInvalidation::Library);
  }

  void LibrarySession::refreshSelectedCover()
  {
    auto& storage = *_storagePtr;
    auto const& selectedTrackIds = storage.selectedTrackIds;
    auto const coverId = selectedTrackIds.size() == 1
                           ? runtime().library().snapshot().trackCoverArtId(selectedTrackIds.front())
                           : kInvalidResourceId;

    if (coverId != storage.selectedCoverId)
    {
      storage.selectedCoverRequest.reset();
      storage.selectedCoverId = coverId;
      storage.state.selectedCover = {};

      if (coverId != kInvalidResourceId)
      {
        storage.selectedCoverRequest =
          runtime().resourceBytes().request(coverId,
                                            [&storage](rt::ResourceBytes bytes)
                                            {
                                              storage.state.selectedCover = std::move(bytes);
                                              storage.invalidate(DesktopInvalidation::Library);
                                            });
      }

      storage.invalidate(DesktopInvalidation::Library);
    }
  }

  void LibrarySession::navigate(ListId listId) const
  {
    auto res = runtime().workspace().navigate({
      .target = listId,
      .optPresentation =
        rt::NavigationPresentation{
          .mode = rt::NavigationPresentationMode::NewViewDefault,
          .spec = _storagePtr->presentationForList(listId),
        },
    });

    if (!res)
    {
      runtime().notifications().post(
        rt::NotificationSeverity::Error, res.error().message, rt::NotificationLifetime::history());
    }
  }

  Result<> LibrarySession::setPresentation(std::optional<rt::TrackPresetId> const& optPresetId) const
  {
    auto& storage = *_storagePtr;

    if (optPresetId)
    {
      if (auto const optSelection = storage.presentationPickerPtr->selectPresentation(*optPresetId); optSelection)
      {
        if (auto res = runtime().workspace().setActivePresentation(optSelection->spec); !res)
        {
          return res;
        }

        storage.presentationPickerPtr->completeSelection(*optSelection);
        return {};
      }

      auto const viewRes = runtime().views().findTrackListState(runtime().workspace().snapshot().activeViewId);

      if (!viewRes)
      {
        return std::unexpected{viewRes.error()};
      }

      auto const eligibility = uimodel::trackPresentationEligibility(storage.catalog, viewRes->listId, *optPresetId);

      if (!eligibility.enabled)
      {
        return makeError(Error::Code::NotSupported, eligibility.disabledReason);
      }

      // Let the runtime supply its ordinary unknown-id error; never pin a rejected choice.
      auto const res = runtime().workspace().setActivePresentation(*optPresetId);
      return res ? Result<>{} : std::unexpected{res.error()};
    }

    auto const viewRes = runtime().views().findTrackListState(runtime().workspace().snapshot().activeViewId);

    if (!viewRes)
    {
      return std::unexpected{viewRes.error()};
    }

    // Auto drops the pin first so the shared resolver supplies the recommendation.
    auto const listId = viewRes->listId;
    storage.listPresentationsPtr->clearPresentationForList(listId);
    return runtime().workspace().setActivePresentation(storage.presentationForList(listId));
  }

  void LibrarySession::filter(std::string const& text)
  {
    _storagePtr->filterPtr->updateFilter(text);
  }

  void LibrarySession::play(TrackId trackId)
  {
    if (auto const res = runtime().playback().commands().startFromView(_storagePtr->viewId, trackId); !res)
    {
      reportPlaybackFailure(res.error());
    }
  }

  void LibrarySession::reportPlaybackFailure(Error const& error) const
  {
    runtime().notifications().post(
      rt::NotificationSeverity::Error,
      i18n::requiredFormat(catalog(), i18n::SharedMessageId::PlaybackFailed, {{"detail", error.message}}),
      rt::NotificationLifetime::history());
  }

  void LibrarySession::execute(uimodel::PlaybackCommand command)
  {
    auto& transportPtrs = _storagePtr->transportPtrs;
    auto const index = static_cast<std::size_t>(command);
    AO_INVARIANT(index < transportPtrs.size());
    AO_INVARIANT(transportPtrs[index]);
    transportPtrs[index]->handleClick();
  }

  void LibrarySession::seek(PlaybackSeekIntent const& intent)
  {
    if (auto const* step = std::get_if<RelativeSeek>(&intent); step != nullptr)
    {
      // Unlike an absolute thumb target, a key step uses the live position at execution.
      runtime().playback().commands().seekBy(
        step->occurrenceId, step->delta, rt::PlaybackRelativeSeekEndBehavior::ClampIfChanged);
      return;
    }

    auto const* absolute = std::get_if<AbsoluteSeek>(&intent);

    if (absolute == nullptr)
    {
      return;
    }

    auto const& [target, update] = *absolute;
    auto const& current = runtime().playback().snapshot().transport;

    if (target.occurrenceId.value == 0 || target.duration <= std::chrono::milliseconds{0} ||
        target.occurrenceId != current.occurrenceId || update.occurrenceId != target.occurrenceId ||
        target.revision != current.positionRevision || current.duration <= std::chrono::milliseconds{0})
    {
      return;
    }

    switch (update.action)
    {
      case uimodel::SeekSliderAction::Preview:
        _storagePtr->positionPtr->seekPreview(update.occurrenceId, update.elapsed);
        break;
      case uimodel::SeekSliderAction::Commit:
        _storagePtr->positionPtr->seekFinal(update.occurrenceId, update.elapsed);
        break;
      case uimodel::SeekSliderAction::None: break;
    }
  }

  void LibrarySession::setVolume(float volume)
  {
    _storagePtr->volumePtr->handleVolumeChanged(volume);
  }

  void LibrarySession::selectOutput(audio::OutputDeviceSelection const& selection)
  {
    _storagePtr->outputPtr->selectOutputDevice(selection.backendId, selection.deviceId, selection.profileId);
  }

  void LibrarySession::rescan()
  {
    if (auto& storage = *_storagePtr; !storage.state.scanning && !storage.closing)
    {
      storage.state.scanning = true;
      storage.invalidate(DesktopInvalidation::Library);
      storage.scanStop = std::stop_source{};
      runtime().async().spawnLogged(Storage::scanAsync(&storage, storage.scanStop.get_token()), "AppKit library scan");
    }
  }

  std::optional<std::chrono::steady_clock::duration> LibrarySession::refreshActivity()
  {
    _storagePtr->activityPtr->tryAutoDismissCompactIfDue();
    return _storagePtr->activityPtr->compactAutoDismissRemaining();
  }

  void LibrarySession::dismissActivity()
  {
    _storagePtr->activityPtr->dismissCompact();
  }

  void LibrarySession::hideActivityNotification(rt::NotificationId id)
  {
    _storagePtr->activityPtr->hideDetailNotification(id);
  }

  void LibrarySession::checkpoint() const
  {
    runtime().workspace().saveSession(runtime().workspaceConfigStore());
  }

  void LibrarySession::sealMediaPlayerAdmission() noexcept
  {
    if (_storagePtr->mediaPlayerPtr)
    {
      _storagePtr->mediaPlayerPtr->retire();
    }
  }

  bool LibrarySession::canClose() const noexcept
  {
    return (_storagePtr->executor == nullptr || !_storagePtr->executor->isPerforming()) &&
           (!_storagePtr->mediaPlayerPtr || !_storagePtr->mediaPlayerPtr->isPerforming());
  }

  void LibrarySession::close() noexcept
  {
    auto& storage = *_storagePtr;

    if (!storage.optRuntimeOwner)
    {
      return;
    }

    AO_EXPECTS(canClose());
    storage.closing = true;
    storage.scanStop.request_stop();
    storage.mediaPlayerPtr.reset();

    if (storage.editorPtr)
    {
      storage.editorPtr->shutdown();
    }

    storage.librarySub.reset();
    storage.workspaceSub.reset();
    storage.projectionSub.reset();
    storage.deltaSub.reset();
    storage.selectionSub.reset();
    storage.playingCoverRequest.reset();
    storage.selectedCoverRequest.reset();
    storage.presentationPreferencesSub.reset();
    storage.presentationPickerPtr.reset();
    storage.listPresentationsPtr.reset();
    storage.presentationCatalogPtr.reset();
    storage.filterPtr.reset();
    storage.activityPtr.reset();
    storage.positionPtr.reset();
    storage.volumePtr.reset();
    storage.outputPtr.reset();
    storage.soulPtr.reset();
    storage.nowPlayingPtr.reset();

    for (auto& transportPtr : storage.transportPtrs)
    {
      transportPtr.reset();
    }

    storage.actionsPtr.reset();
    storage.rows.reset(0, {});
    storage.projectionPtr.reset();
    // Authoring tasks can still hold the retired editor while the runtime stops and drains.
    storage.optRuntimeOwner->shutdown();
    storage.executor->finishClosing();
    storage.editorPtr.reset();
    storage.optRuntimeOwner.reset();
    storage.textOrderingPolicyPtr.reset();
    storage.completionAliasPolicyPtr.reset();
    storage.executor = nullptr;
    APP_LOG_INFO("AppKit session closed after producer join and final callback drain");
  }
} // namespace ao::appkit
