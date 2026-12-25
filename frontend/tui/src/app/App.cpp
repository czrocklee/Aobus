// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/app/App.h"

#include "tui/app/AppConfiguration.h"
#include "tui/app/AppFrameRenderer.h"
#include "tui/app/Executor.h"
#include "tui/app/ExitController.h"
#include "tui/app/FrameTimer.h"
#include "tui/app/LibraryStartup.h"
#include "tui/app/PeriodicRefresh.h"
#include "tui/app/TerminalTitle.h"
#include "tui/command/CommandCompletion.h"
#include "tui/image/CoverArt.h"
#include "tui/image/CoverArtLoader.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/library/LibraryScanController.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/list/ListOrderController.h"
#include "tui/platform/MainLoopWait.h"
#include "tui/platform/SignalExitWatcher.h"
#include "tui/platform/SystemMedia.h"
#include "tui/playback/OutputDeviceController.h"
#include "tui/playback/PlaybackStatusFormatter.h"
#include "tui/playback/SoulButton.h"
#include "tui/preference/Preferences.h"
#include "tui/preference/SettingsEditor.h"
#include "tui/shell/LayoutStateStore.h"
#include "tui/shell/PanelWidths.h"
#include "tui/shell/Render.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/shell/ShellText.h"
#include "tui/track/edit/TrackEditController.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Subscription.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/Transport.h>
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/library/LibrarySchemaPolicy.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/input/KeymapStore.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/uimodel/playback/seek/PlaybackPosition.h>
#include <ao/uimodel/playback/seek/PlaybackPositionInteraction.h>
#include <ao/uimodel/playback/soul/AobusSoulViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>
#include <ao/utility/ScopedRegistration.h>

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/loop.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/component/task.hpp>
#include <ftxui/screen/box.hpp>
#include <gsl-lite/gsl-lite.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    constexpr auto kPlaybackTickInterval = std::chrono::milliseconds{250};

    // Bounds a wait that nothing ends, so work the wait cannot see keeps the
    // cadence of FTXUI's own blocking loop: its private timers, such as Escape
    // disambiguation and animation frames, and signals it only records, such as
    // a resize delivered to another thread.
    constexpr auto kFallbackTurnInterval = std::chrono::microseconds{16'666};
    // Input bursts redraw at most 120 times a second; a wake that follows a
    // turn without a redraw runs at once.
    constexpr auto kMinRedrawInterval = std::chrono::microseconds{8'333};

    struct TurnPacing final
    {
      MainLoopWait::Clock::time_point lastTurnStart{};
      bool redrew = false;
    };

    // FTXUI picks up a task posted from outside a turn only on its next turn,
    // so every such post must also wake the main-loop wait.
    class LoopPoster final
    {
    public:
      LoopPoster(ftxui::ScreenInteractive& screen, MainLoopWait& mainLoopWait)
        : _screen{screen}, _mainLoopWait{mainLoopWait}
      {
      }

      void post(ftxui::Task task) const
      {
        _screen.Post(std::move(task));
        _mainLoopWait.wake();
      }

      void requestRedraw() const { post(ftxui::Event::Custom); }

    private:
      ftxui::ScreenInteractive& _screen;
      MainLoopWait& _mainLoopWait;
    };

    void runTerminalTurn(ftxui::Loop& loop,
                         MainLoopWait& mainLoopWait,
                         ExitController& exitController,
                         TurnPacing& pacing)
    {
      auto const earliestTime = std::exchange(pacing.redrew, false) ? pacing.lastTurnStart + kMinRedrawInterval
                                                                    : MainLoopWait::Clock::time_point{};

      if (mainLoopWait.waitUntil(earliestTime, pacing.lastTurnStart + kFallbackTurnInterval) ==
          MainLoopWait::Outcome::Quit)
      {
        exitController.requestExit();
      }

      pacing.lastTurnStart = MainLoopWait::Clock::now();
      loop.RunOnce();
    }

    std::unique_ptr<MainLoopWait> createAppMainLoopWait(AppOptions const& options)
    {
      auto waitPtr = createTerminalMainLoopWait();

      if (options.systemMediaEnabled)
      {
        return createSystemMediaMainLoopWait(std::move(waitPtr));
      }

      return waitPtr;
    }

    std::string terminalSoulFrame(Preferences const& preferences,
                                  audio::Transport const transport,
                                  uimodel::AobusSoulMotionFrame const& motion,
                                  std::chrono::milliseconds const transientElapsed)
    {
      return preferences.terminalTitleSoul ? soulTitleText(transport, motion, transientElapsed) : std::string{};
    }

    bool tryWriteTerminalTitle(std::string_view const escape)
    {
      std::print("{}", escape);
      return std::fflush(stdout) == 0;
    }

    Result<std::optional<std::string>> previewTerminalTitle(TerminalTitleFormatter& formatter,
                                                            std::string_view const expression,
                                                            rt::PlaybackService const& playback,
                                                            Preferences const& preferences)
    {
      if (auto const formatRes = formatter.setFormat(expression); !formatRes)
      {
        return std::unexpected{formatRes.error()};
      }

      auto const& transport = playback.snapshot().transport;
      auto const soul = terminalSoulFrame(preferences,
                                          transport.transport,
                                          uimodel::aobusSoulMotionAt(std::chrono::milliseconds{0}),
                                          std::chrono::milliseconds{0});
      return formatter.format(transport.nowPlaying.trackId, soul);
    }

    void refreshSettingsPreview(SettingsEditor& settings, LoopPoster const& poster)
    {
      if (settings.tryRefreshTitlePreview())
      {
        poster.requestRedraw();
      }
    }

    void refreshWorkspaceInteraction(EventController& events, LoopPoster const& poster)
    {
      events.syncWorkspaceGeometry();

      if (events.tryRetireHover())
      {
        poster.requestRedraw();
      }
    }

    std::pair<async::Subscription, async::Subscription> subscribeQuickCompletion(
      rt::CompletionService& completion,
      EventController& events,
      std::function<void()> const& requestRefresh)
    {
      auto readySub = completion.onQuickReady(
        [&events, requestRefresh]
        {
          if (events.tryMarkCompletionReady())
          {
            requestRefresh();
          }
        });
      auto invalidatedSub = completion.onQuickInvalidated(
        [&events, requestRefresh]
        {
          if (events.tryInvalidateCompletion())
          {
            requestRefresh();
          }
        });
      return {std::move(readySub), std::move(invalidatedSub)};
    }

    void applyPlaybackPositionView(uimodel::PlaybackPositionViewState const& view,
                                   uimodel::PlaybackPositionInterpolator& clock,
                                   std::optional<std::chrono::milliseconds>& optPreviewElapsed)
    {
      if (view.isPreviewing)
      {
        optPreviewElapsed = view.elapsed;
        return;
      }

      optPreviewElapsed.reset();

      if (!view.hasTrack)
      {
        clock.reset();
        return;
      }

      clock.updateState(view.elapsed, view.duration, view.isPlaying);
    }

    void applyMousePreference(ftxui::ScreenInteractive& screen,
                              bool enabled,
                              bool previous,
                              std::unique_ptr<SignalExitWatcher>& signalExitPtr,
                              std::function<void()> const& onSignalExit)
    {
      if (enabled == previous)
      {
        return;
      }

      // TrackMouse is read when terminal hooks are installed. Reinstall those
      // hooks through FTXUI while preserving the component graph and runtime.
      // SignalExitWatcher is installed after FTXUI and must be retired first,
      // then reinstalled last, so each owner restores the handlers it captured.
      signalExitPtr.reset();
      screen.WithRestoredIO([&screen, enabled] { screen.TrackMouse(enabled); })();
      signalExitPtr = std::make_unique<SignalExitWatcher>(onSignalExit);
    }

    void scheduleLayoutCheckpoint(LoopPoster const& poster, bool& dirty, bool& requested)
    {
      dirty = true;

      if (!std::exchange(requested, true))
      {
        poster.requestRedraw();
      }
    }

    std::function<bool()> makeSubmittedWriteGate(TrackEditController& trackEdit, ListAuthoringController& listAuthoring)
    {
      return [&trackEdit, &listAuthoring]
      { return trackEdit.hasPendingSubmission() || listAuthoring.hasPendingSubmission(); };
    }

    ListAuthoringController makeListAuthoringController(rt::AppRuntime& appRuntime,
                                                        uimodel::LibraryEditing editing,
                                                        i18n::MessageCatalog const& textCatalog,
                                                        std::function<void()> requestRefresh,
                                                        std::function<void()> notifySubmittedWriteSettled,
                                                        LibraryController& library)
    {
      return ListAuthoringController{appRuntime.async(),
                                     editing,
                                     appRuntime.views(),
                                     appRuntime.sources(),
                                     appRuntime.completion(),
                                     appRuntime.notifications(),
                                     textCatalog,
                                     ListAuthoringController::Outputs{
                                       .requestRefresh = std::move(requestRefresh),
                                       .notifySubmittedWriteSettled = std::move(notifySubmittedWriteSettled),
                                       .openCreatedList =
                                         [&library](ListId const listId)
                                       {
                                         if (auto const openRes = library.openList(listId); !openRes)
                                         {
                                           APP_LOG_WARN(
                                             "TUI: failed to open the created List: {}", openRes.error().message);
                                         }
                                       },
                                     }};
    }

    bool isCoverObstructed(HitRegions const& regions, ShellInteractionModel const& shell)
    {
      return hasCoverIntersection(regions.coverBox, regions.inputPanel.box) ||
             hasCoverIntersection(regions.coverBox, regions.qualityHoverBox) ||
             (isModalOverlay(shell.overlay()) && hasCoverIntersection(regions.coverBox, regions.overlayPanel.box));
    }

    void invalidateKittyCoverOnResume(KittyPaintState& paintState, ftxui::ScreenInteractive const& screen)
    {
      // FTXUI 7 resets both dimensions on suspend and restores them after the renderer returns.
      // The previous image belonged to the discarded alternate screen.
      if (screen.dimx() == 0 && screen.dimy() == 0)
      {
        paintState = {};
      }
    }

    void syncKittyCoverArt(KittyPaintState& paintState,
                           CoverArtLoader const& coverArt,
                           ftxui::Box const& coverBox,
                           bool const surfaceTaken)
    {
      if (surfaceTaken)
      {
        updateKittyCoverArt(paintState, kInvalidResourceId, ftxui::Box{}, std::nullopt);
        return;
      }

      updateKittyCoverArt(paintState, coverArt.resourceId(), coverBox, coverArt.kittyPng());
    }

    Result<std::optional<library::LibrarySchemaPolicy>> prepareWorkspace(
      AppOptions const& options,
      Result<std::filesystem::path> const& configPathRes)
    {
      auto const optAppConfigPath = configPathRes ? std::optional{*configPathRes} : std::nullopt;

      if (auto const pathsRes = validateConfigStorePaths(options.libraryRoot, options.configPath, optAppConfigPath);
          !pathsRes)
      {
        return std::unexpected{pathsRes.error()};
      }

      auto policyRes = chooseLibrarySchemaPolicy(options.libraryRoot, options.databasePath, optAppConfigPath);

      if (!policyRes || !*policyRes)
      {
        return policyRes;
      }

      auto error = std::error_code{};
      std::filesystem::create_directories(options.configPath.parent_path(), error);

      if (error)
      {
        return makeError(
          Error::Code::IoError,
          std::format("Failed to prepare the TUI workspace configuration directory: {}", error.message()));
      }

      return policyRes;
    }

    struct OpenedLibrary final
    {
      rt::AppRuntimeOwner owner;
      InitialScan initialScan;
    };

    Result<OpenedLibrary> openLibrary(AppOptions const& options,
                                      i18n::MessageCatalog const& catalog,
                                      rt::AppRuntimeDependencies dependencies)
    {
      auto const policy = dependencies.schemaPolicy;
      auto initialCatalog = library::InitialLibraryCatalog::Unchecked;
      auto runtimeRes = rt::AppRuntimeOwner::open(std::move(dependencies), &initialCatalog);

      if (!runtimeRes)
      {
        auto& error = runtimeRes.error();
        error.message =
          libraryOpenDiagnostic(catalog, options.libraryRoot, options.databasePath, policy, initialCatalog, error);
        return std::unexpected{std::move(error)};
      }

      auto const scanRes = offerInitialScan(catalog, initialCatalog);

      if (!scanRes)
      {
        return std::unexpected{scanRes.error()};
      }

      return OpenedLibrary{.owner = std::move(*runtimeRes), .initialScan = *scanRes};
    }
  } // namespace

  std::int32_t run(AppOptions const& options)
  {
    auto const configPathRes = detail::resolveAppConfigPath();
    auto const policyRes = prepareWorkspace(options, configPathRes);

    if (!policyRes)
    {
      std::println(stderr, "{}", policyRes.error().message);
      return 1;
    }

    auto const& optPolicy = *policyRes;

    if (!optPolicy)
    {
      return 0;
    }

    rt::Log::initialize(
      options.logLevel, rt::LibraryPaths{options.libraryRoot}.logsPath(), rt::LogConsoleMode::Disabled);
    auto const logShutdown = gsl_lite::finally([] { rt::Log::shutdown(); });

    auto const appConfigStorePtr = detail::openAppConfigStore(configPathRes);
    auto const preferencesRes = loadPreferences(*appConfigStorePtr);

    auto preferences = preferencesRes.value_or(Preferences{});
    auto localeRes = detail::createWorkspaceLocale(preferences.language);

    if (!localeRes)
    {
      std::println(stderr, "Failed to load TUI language: {}", localeRes.error().message);
      return 1;
    }

    auto textCatalog = std::move(localeRes->catalog);
    auto textOrderingPolicyPtr = std::move(localeRes->orderingPtr);
    auto const completionAliasPolicyPtr = i18n::createIcuCompletionAliasPolicy();
    auto coverDeliveryMode = detail::coverDeliveryModeFor(options, preferences);
    auto keymap = uimodel::loadKeymap(*appConfigStorePtr, defaultKeymap());
    auto keymapPlan = KeymapPlan{keymap};
    // Declared before the runtime owner so the executor's borrowed screen and
    // main-loop wait remain valid through runtime shutdown and destruction.
    // The wait also outlives every later thread that posts to the loop.
    auto const mainLoopWaitPtr = createAppMainLoopWait(options);
    auto& mainLoopWait = *mainLoopWaitPtr;
    auto screen = ftxui::ScreenInteractive::FullscreenAlternateScreen();
    auto const loopPoster = LoopPoster{screen, mainLoopWait};
    screen.TrackMouse(preferences.mouseEnabled);
    // Keyboard Ctrl-C is Event::CtrlC while ISIG is off. Keep FTXUI from
    // exiting after the shell consumes that event so the App exit gate can
    // retire scan presentation and leave the loop.
    screen.ForceHandleCtrlC(false);
    auto executorPtr = std::make_unique<Executor>(screen, mainLoopWait);
    auto* const executor = executorPtr.get();
    auto openedRes = openLibrary(options,
                                 textCatalog,
                                 rt::AppRuntimeDependencies{
                                   .executorPtr = std::move(executorPtr),
                                   .musicRoot = options.libraryRoot,
                                   .databasePath = options.databasePath,
                                   .cacheDirectory = detail::resolveCacheDirectory(),
                                   .workspaceConfigStorePtr = std::make_unique<rt::ConfigStore>(options.configPath),
                                   .textOrderingPolicy = textOrderingPolicyPtr.get(),
                                   .completionAliasPolicy = completionAliasPolicyPtr.get(),
                                   .schemaPolicy = *optPolicy,
                                 });

    if (!openedRes)
    {
      std::println(stderr, "{}", openedRes.error().message);
      return 1;
    }

    auto& runtimeOwner = openedRes->owner;
    auto& runtime = runtimeOwner.runtime();
    auto& completion = runtime.completion();
    completion.enableQuickPreparation(i18n::createIcuCompletionAliasPolicy());
    auto const editing = uimodel::LibraryEditing{runtimeOwner.libraryCommands()};
    runtime.setTextOrderingPolicy(textOrderingPolicyPtr);

    for (auto& providerPtr : audio::createPlatformBackendProviders())
    {
      runtime.addAudioProvider(std::move(providerPtr));
    }

    detail::restoreOutputDeviceSelection(*appConfigStorePtr, runtime.playback());
    reportConfigLoadFailures(runtime.notifications(), textCatalog, *appConfigStorePtr, preferencesRes);

    if (auto const restoredRes = runtime.workspace().restoreSession(runtime.workspaceConfigStore()); !restoredRes)
    {
      APP_LOG_WARN("TUI: failed to restore the workspace session: {}", restoredRes.error().message);
    }

    // Declared before every frontend observer so reverse destruction retires
    // all callback targets before Runtime stops producers and its executor.
    auto const runtimeShutdown = gsl_lite::finally([&runtimeOwner] { runtimeOwner.shutdown(); });
    auto requestRefresh = [&loopPoster] { loopPoster.requestRedraw(); };
    auto shell = ShellInteractionModel{};
    auto layoutStateStore = LayoutStateStore{options.libraryRoot, runtime.library().snapshot().libraryId()};
    auto restoredColumnLayouts = uimodel::TrackColumnLayouts::Snapshot{};
    auto restoredListPresentations = uimodel::ListPresentations::Snapshot{};
    bool restoredNavigationEnabled = true;
    auto restoredPanelWidths = PanelWidths{};
    layoutStateStore.load(
      restoredColumnLayouts, restoredListPresentations, restoredNavigationEnabled, restoredPanelWidths);
    shell.setPanelWidths(restoredPanelWidths);
    shell.setNavigationPinned(restoredNavigationEnabled);

    auto const knownListIds =
      runtime.library().snapshot().lists() | std::views::transform(&rt::ListNode::id) | std::ranges::to<std::vector>();
    auto presentationCatalog = uimodel::TrackPresentationCatalog{runtime.workspace(), textCatalog};
    auto listPresentations = uimodel::ListPresentations{presentationCatalog, runtime.library().changes()};
    listPresentations.restore(std::move(restoredListPresentations), knownListIds);
    auto trackColumnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    trackColumnLayouts.restore(std::move(restoredColumnLayouts), knownListIds);
    // Input dispatch and Runtime library callbacks share the screen executor,
    // keeping this one unsynchronized ConfigStore writer serial. A loop-turn
    // checkpoint folds every per-list signal in one LibraryChangeSet into the
    // final combined document instead of writing intermediate model states.
    bool layoutStateDirty = false;
    bool layoutFailureReported = false;
    bool layoutCheckpointRequested = false;
    auto const saveLayoutState = [&]
    {
      detail::checkpointLayout(layoutStateStore,
                               trackColumnLayouts,
                               listPresentations,
                               shell.isNavigationPinned(),
                               shell.panelWidths(),
                               runtime.notifications(),
                               textCatalog,
                               layoutFailureReported,
                               layoutStateDirty);
    };
    auto requestLayoutCheckpoint = [&]
    { scheduleLayoutCheckpoint(loopPoster, layoutStateDirty, layoutCheckpointRequested); };
    // Interactive layout edits only resize columns; they do not change row path demand.
    auto const columnLayoutsSub =
      trackColumnLayouts.signalChanged().connect([&](ListId const) { requestLayoutCheckpoint(); });
    auto const listPresentationsSub =
      listPresentations.signalChanged().connect([&](ListId const) { requestLayoutCheckpoint(); });
    auto library = LibraryController{
      runtime.library(), runtime.views(), runtime.workspace(), textCatalog, listPresentations, trackColumnLayouts};
    runtime.startPlaybackSessionPersistence();

    if (auto const restoredRes = runtime.restorePlaybackSession(); !restoredRes)
    {
      APP_LOG_WARN("TUI: failed to restore the playback session: {}", restoredRes.error().message);
    }

    auto hitRegions = HitRegions{};
    auto trackColumnResizePreview = TrackColumnResizePreview{};
    auto kittyPaintState = KittyPaintState{};
    auto const cellAspectRatio = queryTerminalCellAspectRatio();
    auto const coverColumns = coverArtColumns(kCoverArtRows, cellAspectRatio);

    auto& playback = runtime.playback();
    auto coverArt =
      CoverArtLoader{runtime.resourceBytes(), runtime.async(), coverDeliveryMode, requestRefresh, coverColumns};
    auto clockTickActive = std::atomic_bool{shouldTickTransportClock(playback.snapshot().transport.transport)};
    auto activityAutoDismissActive = std::atomic_bool{false};
    auto soulSettling = std::atomic_bool{false};
    auto playbackClock = uimodel::PlaybackPositionInterpolator{};
    auto optPreviewElapsed = std::optional<std::chrono::milliseconds>{};
    auto const playbackTime =
      uimodel::PlaybackPositionViewModel{playback,
                                         [&](uimodel::PlaybackPositionViewState const& view)
                                         {
                                           auto const& state = playback.snapshot().transport;
                                           clockTickActive.store(shouldTickTransportClock(state.transport));
                                           applyPlaybackPositionView(view, playbackClock, optPreviewElapsed);
                                           requestRefresh();
                                         }};
    auto activityStatusViewModel = uimodel::ActivityStatusViewModel{
      runtime.notifications(),
      textCatalog,
      [&](uimodel::ActivityStatusViewState const& view)
      {
        activityAutoDismissActive.store(view.compact.optAutoDismissTimeout.has_value());
        requestRefresh();
      },
      uimodel::ActivityStatusViewModelOptions{.libraryJobs = &runtime.jobProgress()}};
    runtime.notifications().post(rt::NotificationSeverity::Info,
                                 chromeText(textCatalog, i18n::SharedMessageId::CommonReady),
                                 rt::NotificationLifetime::transient());

    auto const playbackSub =
      playback.events().onSnapshot([requestRefresh](rt::PlaybackSnapshot const&) { requestRefresh(); });
    auto outputDevices =
      OutputDeviceController{playback, textCatalog, detail::makeOutputDeviceIntent(*appConfigStorePtr), requestRefresh};
    auto filterCompleter = uimodel::TrackFilterCompleter{completion};
    auto const queryFilter = FilterQuery{std::bind_front(&uimodel::TrackFilterCompleter::query, &filterCompleter)};
    auto const completeCommand = [&presentationCatalog, &queryFilter, &library](
                                   std::string_view const draft, std::size_t const cursor, bool const deferQuick)
    {
      auto const sortableColumns = library.sortableTrackColumns();
      return completeCommandDraft(library.textCatalog(),
                                  draft,
                                  cursor,
                                  CommandCompletionContext{
                                    .customPresentations = presentationCatalog.customPresentations(),
                                    .sortableColumns = sortableColumns,
                                    .filterCompleter = queryFilter,
                                    .deferQuick = deferQuick,
                                  });
    };
    auto libraryScan =
      LibraryScanController{runtime.async(), runtimeOwner.libraryJobs(), runtime.notifications(), textCatalog};
    auto listOrder =
      ListOrderController{runtime.async(), editing, runtime.views(), runtime.notifications(), textCatalog};
    EventController* activeEvents = nullptr;
    ExitController* activeExit = nullptr;
    // The exit gate is constructed after both editors and observes their pending writes.
    auto const notifySubmittedWriteSettled = [&activeExit]
    {
      if (activeExit != nullptr)
      {
        activeExit->notifySubmittedWriteSettled();
      }
    };
    auto trackEdit = TrackEditController{runtime.async(),
                                         editing,
                                         runtime.notifications(),
                                         textCatalog,
                                         TrackEditController::Outputs{
                                           .requestRefresh = requestRefresh,
                                           .notifySubmittedWriteSettled = notifySubmittedWriteSettled,
                                         },
                                         completion,
                                         runtime.textOrderingPolicy()};
    auto listAuthoring =
      makeListAuthoringController(runtime, editing, textCatalog, requestRefresh, notifySubmittedWriteSettled, library);
    auto signalExitPtr = std::unique_ptr<SignalExitWatcher>{};
    auto onSignalExit = std::function<void()>{};
    auto titlePreview = TerminalTitleFormatter{runtime.library()};
    auto terminalTitle = TerminalTitle{runtime.library(), tryWriteTerminalTitle};
    auto settings = SettingsEditor{
      textCatalog,
      preferences,
      keymap,
      SettingsEditor::Outputs{
        .applyPreferences = [&](Preferences const& candidate) -> Result<>
        {
          auto localeRes = detail::savePreferencesWithLocale(*appConfigStorePtr, candidate, preferences);

          if (!localeRes)
          {
            return std::unexpected{localeRes.error()};
          }

          applyMousePreference(screen, candidate.mouseEnabled, preferences.mouseEnabled, signalExitPtr, onSignalExit);
          preferences = candidate;

          if (auto& optLocale = *localeRes; optLocale)
          {
            textCatalog = std::move(optLocale->catalog);
            runtime.setTextOrderingPolicy(optLocale->orderingPtr);
            textOrderingPolicyPtr = std::move(optLocale->orderingPtr);
            trackEdit.setTextOrderingPolicy(textOrderingPolicyPtr.get());
            presentationCatalog.setTextCatalog(textCatalog);
            library.setTextCatalog(textCatalog);
            outputDevices.setTextCatalog(textCatalog);
            activityStatusViewModel.setTextCatalog(textCatalog);
          }

          coverDeliveryMode = detail::coverDeliveryModeFor(options, preferences);
          coverArt.setMode(coverDeliveryMode);
          requestRefresh();
          return {};
        },
        .applyKeymap = [&](uimodel::KeymapModel const& candidate) -> Result<>
        {
          auto planRes = detail::saveKeymapPlan(*appConfigStorePtr, candidate);

          if (!planRes)
          {
            return std::unexpected{planRes.error()};
          }

          keymap = candidate;
          keymapPlan = std::move(*planRes);
          requestRefresh();
          return {};
        },
        .coverMode =
          [&]
        {
          auto const mode = coverDeliveryMode;
          return detail::coverModeDescription(mode, !options.coverArtMode.empty());
        },
        .previewTerminalTitle = [&](std::string_view const expression) -> Result<std::optional<std::string>>
        { return previewTerminalTitle(titlePreview, expression, playback, preferences); },
      }};
    // Late-bound after EventController constructs its selection-aware actions.
    // The media scope clears this borrow before either owner is destroyed.
    auto retireSystemMedia = utility::ScopedRegistration{};
    auto exitController = ExitController{{
      .retire =
        [&]
      {
        retireSystemMedia.reset();
        coverArt.clear();
        libraryScan.retire();
        trackEdit.retire();
        listAuthoring.retire();
        settings.retire();
        activeEvents->cancelTransientInteractions();
        shell.closeInput();
      },
      .postExit = [&screen, &loopPoster] { loopPoster.post(screen.ExitLoopClosure()); },
      .hasPendingSubmittedWrite = makeSubmittedWriteGate(trackEdit, listAuthoring),
    }};
    activeExit = &exitController;
    auto const requestGracefulExit = [&exitController] { exitController.requestExit(); };
    auto events =
      EventController{shell,
                      library,
                      runtime.async(),
                      runtime.playback(),
                      keymapPlan,
                      EventControllerBindings{
                        .outputDevices = outputDevices,
                        .hitRegions = hitRegions,
                        .trackColumnLayouts = trackColumnLayouts,
                        .trackColumnResizePreview = trackColumnResizePreview,
                        .activityStatusViewModel = activityStatusViewModel,
                        .notifications = runtime.notifications(),
                        .libraryScan = libraryScan,
                        .listOrder = listOrder,
                        .trackEdit = trackEdit,
                        .listAuthoring = listAuthoring,
                        .settings = settings,
                        .preferences = preferences,
                        .requestRefresh = requestRefresh,
                        .requestExit = requestGracefulExit,
                        .isExitWaiting = [&exitController] { return exitController.isWaitingForSubmittedWrite(); },
                        .commandCompletionCallback = completeCommand,
                        .filterCompletionCallback = queryFilter,
                        .requestLayoutCheckpoint = requestLayoutCheckpoint,
                      }};
    activeEvents = &events;
    auto [quickReadySub, quickInvalidatedSub] = subscribeQuickCompletion(completion, events, requestRefresh);

    auto mediaPtr = std::unique_ptr<SystemMedia>{};

    if (options.systemMediaEnabled)
    {
      mediaPtr = startSystemMedia(SystemMedia::Services{
        .executor = *executor,
        .runtime = runtime.async(),
        .playback = playback,
        .actions = events.playbackActions(),
        .resourceBytes = runtime.resourceBytes(),
        .requestGracefulExit = requestGracefulExit,
      });
    }

    if (mediaPtr)
    {
      retireSystemMedia = utility::ScopedRegistration{[&mediaPtr] { mediaPtr->retire(); }};
    }

    auto const mediaRetirement = gsl_lite::finally([&retireSystemMedia] { retireSystemMedia.reset(); });
    auto frameTimer = FrameTimer{};
    auto frameRenderer = detail::AppFrameRenderer{
      .frameTimer = frameTimer,
      .textCatalog = textCatalog,
      .library = library,
      .shell = shell,
      .keymapPlan = keymapPlan,
      .playback = playback,
      .outputDevices = outputDevices,
      .activityStatusViewModel = activityStatusViewModel,
      .events = events,
      .trackEdit = trackEdit,
      .listAuthoring = listAuthoring,
      .settings = settings,
      .preferences = preferences,
      .exitController = exitController,
      .hitRegions = hitRegions,
      .trackColumnLayouts = trackColumnLayouts,
      .trackColumnResizePreview = trackColumnResizePreview,
      .playbackClock = playbackClock,
      .optPreviewElapsed = optPreviewElapsed,
      .coverArt = coverArt,
      .coverArtMode = coverDeliveryMode,
      .coverColumns = coverColumns,
      .soulSettling = soulSettling,
      .soulClock = {},
    };
    auto turnPacing = TurnPacing{};
    auto const rendererPtr = ftxui::Renderer(
      [&frameRenderer, &turnPacing, &screen, &kittyPaintState]
      {
        invalidateKittyCoverOnResume(kittyPaintState, screen);
        turnPacing.redrew = true;
        return frameRenderer();
      });

    auto const componentPtr =
      ftxui::CatchEvent(rendererPtr, [&](ftxui::Event const& event) { return events.tryHandleEvent(event); });

    // FTXUI Loop::Loop calls ScreenInteractive::Install, which disables ISIG
    // (terminal Ctrl-C is Event::CtrlC, not SIGINT) and installs std::signal
    // handlers that exit the loop. Declare the Loop and periodic refresh
    // before the watcher so the watcher installs last: SIGINT/SIGTERM/SIGHUP
    // and Windows CTRL_C_EVENT then post through the App exit gate instead of
    // FTXUI's bypass. Watcher destruction restores those handlers before
    // Loop::~Loop uninstalls terminal mode.
    auto loop = ftxui::Loop{&screen, componentPtr};
    auto const refreshTick =
      PeriodicRefresh{kPlaybackTickInterval,
                      [&loopPoster, &clockTickActive, &activityAutoDismissActive, &soulSettling]
                      {
                        if (clockTickActive.load() || activityAutoDismissActive.load() || soulSettling.load())
                        {
                          loopPoster.requestRedraw();
                        }
                      }};
    onSignalExit = [&loopPoster, requestGracefulExit] { loopPoster.post(requestGracefulExit); };
    signalExitPtr = std::make_unique<SignalExitWatcher>(onSignalExit);
    auto const signalExitRetirement = gsl_lite::finally([&signalExitPtr] { signalExitPtr.reset(); });

    executor->drainPendingTasks();
    dispatchInitialScan(openedRes->initialScan, libraryScan);

    while (!loop.HasQuitted())
    {
      runTerminalTurn(loop, mainLoopWait, exitController, turnPacing);

      refreshSettingsPreview(settings, loopPoster);
      std::ignore = terminalTitle.setFormat(preferences.terminalTitleFormat);
      auto const& titleTransport = playback.snapshot().transport;
      auto const titleSoul = terminalSoulFrame(preferences,
                                               titleTransport.transport,
                                               frameRenderer.soulClock.animation().motionFrame(),
                                               frameRenderer.soulTransientElapsed);
      terminalTitle.update(titleTransport.nowPlaying.trackId,
                           titleSoul,
                           std::chrono::steady_clock::now(),
                           {.transport = titleTransport.transport, .reducedMotion = preferences.reducedMotion});
      refreshWorkspaceInteraction(events, loopPoster);
      frameTimer.recordPresentIfDrawn();

      if (std::exchange(layoutCheckpointRequested, false))
      {
        saveLayoutState();
      }

      activityStatusViewModel.tryAutoDismissCompactIfDue();

      if (coverDeliveryMode == CoverArtDeliveryMode::Kitty || kittyPaintState.visible)
      {
        syncKittyCoverArt(kittyPaintState,
                          coverArt,
                          hitRegions.coverBox,
                          frameRenderer.isDetailArtworkSuppressed() || isCoverObstructed(hitRegions, shell));
      }
    }

    quickInvalidatedSub.reset();
    quickReadySub.reset();

    if (kittyPaintState.visible)
    {
      std::print("{}", kittyDeleteImageEscape(kKittyCoverArtImageId));
      std::fflush(stdout);
    }

    retireSystemMedia.reset();
    // Release the native session, joining any producer thread, before saving
    // and retiring the remaining host state.
    mediaPtr.reset();
    terminalTitle.restore();
    coverArt.cancel();
    libraryScan.retire();
    trackEdit.retire();
    listAuthoring.retire();
    settings.retire();
    events.cancelTransientInteractions();
    shell.closeInput();

    saveLayoutState();

    runtime.workspace().saveSession(runtime.workspaceConfigStore());

    if (auto const savedRes = runtime.savePlaybackSession(); !savedRes)
    {
      APP_LOG_WARN("TUI: failed to checkpoint the playback session: {}", savedRes.error().message);
    }

    playback.commands().stop();
    frameTimer.flush();
    return 0;
  }
} // namespace ao::tui
