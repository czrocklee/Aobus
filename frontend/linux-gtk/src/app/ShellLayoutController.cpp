// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/ShellLayoutController.h"

#include "linux-gtk/app/AppConfigStore.h"
#include "linux-gtk/app/ShellLayoutCollaborators.h"
#include "linux-gtk/app/ShellLayoutComponentStateStore.h"
#include "linux-gtk/app/ShellLayoutStore.h"
#include "linux-gtk/app/ThemeCoordinator.h"
#include "linux-gtk/i18n/GtkText.h"
#include "linux-gtk/layout/document/LayoutDialect.h"
#include "linux-gtk/layout/document/LayoutPresets.h"
#include "linux-gtk/layout/editor/LayoutEditorDialog.h"
#include "linux-gtk/layout/editor/LayoutEditorText.h"
#include "linux-gtk/layout/runtime/ActionRegistry.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/GioActionBridge.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutHost.h"
#include "linux-gtk/layout/runtime/LayoutRuntime.h"
#include "linux-gtk/playback/AobusSoulWindow.h"
#include "linux-gtk/playback/OutputDevicePopover.h"
#include "linux-gtk/tag/TagEditController.h"
#include "linux-gtk/track/TrackOrderActions.h"
#include "linux-gtk/track/TrackPageHost.h"
#include "linux-gtk/track/TrackViewPage.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/i18n/GtkMessageId.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/AppState.h>
#include <ao/rt/Log.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/projection/TrackDetailProjection.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/layout/component/LayoutComponentState.h>
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/component/LayoutStatePromoter.h>
#include <ao/uimodel/layout/document/LayoutNodeId.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/uimodel/layout/document/LayoutValidation.h>
#include <ao/uimodel/layout/shell/LayoutSession.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>
#include <ao/uimodel/playback/command/PlaybackCommandText.h>
#include <ao/uimodel/preference/NewerConfigNotice.h>
#include <ao/uimodel/preference/ThemePreset.h>

#include <glibmm/main.h>
#include <gtkmm/dialog.h>
#include <gtkmm/enums.h>
#include <gtkmm/popovermenu.h>
#include <gtkmm/window.h>

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace ao::gtk
{
  namespace
  {
    using i18n::GtkMessageId;
    using i18n::SharedMessageId;
    using layout::editor::diagnosticText;

    struct LayoutLoadResult final
    {
      std::string presetId;
      uimodel::LayoutDocument document;
      uimodel::PreparedLayout preparedLayout;
      uimodel::LayoutComponentStateDocument componentState;
      bool newerCustomLayout = false;
      bool usingCustomLayout = false;
    };

    Result<uimodel::PreparedLayout> prepareValidatedLayout(uimodel::LayoutDocument const& document,
                                                           uimodel::LayoutDocumentLimits const& limits,
                                                           uimodel::LayoutSchema const& schema)
    {
      auto preparedRes = uimodel::prepareLayout(document, limits);

      if (!preparedRes)
      {
        return std::unexpected{preparedRes.error()};
      }

      if (auto validatedRes = uimodel::requireValidLayout(*preparedRes, schema, layout::layoutDialect()); !validatedRes)
      {
        return std::unexpected{validatedRes.error()};
      }

      return preparedRes;
    }

    uimodel::LayoutComponentStateDocument loadComponentState(ShellLayoutComponentStateStore const* store,
                                                             std::string_view presetId)
    {
      return store == nullptr ? uimodel::LayoutSession::emptyComponentState(presetId)
                              : store->load(presetId).value_or(uimodel::LayoutSession::emptyComponentState(presetId));
    }

    ShellLayoutStore::PresetEdits presetEdits(layout::editor::LayoutSaveResult const& result)
    {
      auto edits = ShellLayoutStore::PresetEdits{};

      for (auto const& [id, doc] : result.modified)
      {
        edits.emplace(id, id == result.activePresetId ? &result.activeDocument : &doc);
      }

      for (auto const& id : result.stateResets)
      {
        edits.try_emplace(id, nullptr);
      }

      return edits;
    }

    LayoutLoadResult loadLayoutOnWorker(ShellLayoutStore const& store,
                                        ShellLayoutComponentStateStore const* componentStateStore,
                                        std::string_view const lastLayoutPreset,
                                        uimodel::LayoutSchema const& schema)
    {
      static constexpr auto kSupportedPresets = std::array<std::string_view, 2>{"classic", "modern"};

      auto const selection = uimodel::LayoutSession::selectPreset(lastLayoutPreset, kSupportedPresets);

      if (selection.usedFallback)
      {
        APP_LOG_DEBUG("ShellLayoutController: Unknown layout preset '{}', falling back to classic", lastLayoutPreset);
      }

      auto const presetId = layout::presetIdFromString(selection.presetId);
      auto loadedRes = store.load(selection.presetId);
      bool usingCustomLayout = false;
      bool newerCustomLayout = false;
      auto doc = uimodel::LayoutDocument{};

      if (!loadedRes)
      {
        APP_LOG_WARN("ShellLayoutController: Rejected custom layout for preset '{}': {}",
                     selection.presetId,
                     loadedRes.error().message);
        newerCustomLayout = store.isNewer(selection.presetId);
        doc = layout::makeBuiltInLayout(presetId);
      }
      else if (*loadedRes)
      {
        usingCustomLayout = true;
        doc = std::move(**loadedRes);
      }
      else
      {
        doc = layout::makeBuiltInLayout(presetId);
      }

      auto preparedRes = prepareValidatedLayout(doc, store.limits(), schema);

      if (!preparedRes && usingCustomLayout)
      {
        APP_LOG_WARN("ShellLayoutController: Rejected custom layout for preset '{}': {}",
                     selection.presetId,
                     preparedRes.error().message);
        doc = layout::makeBuiltInLayout(presetId);
        preparedRes = prepareValidatedLayout(doc, store.limits(), schema);
        usingCustomLayout = false;
      }

      AO_INVARIANT(preparedRes, "Built-in shell layout is invalid");

      auto stateDoc = loadComponentState(componentStateStore, selection.presetId);

      return {
        .presetId = selection.presetId,
        .document = std::move(doc),
        .preparedLayout = std::move(*preparedRes),
        .componentState = std::move(stateDoc),
        .newerCustomLayout = newerCustomLayout,
        .usingCustomLayout = usingCustomLayout,
      };
    }

    uimodel::PlaybackActions& requirePlaybackActions(ShellLayoutCollaborators const& collaborators)
    {
      AO_EXPECTS(collaborators.playbackActions != nullptr, "ShellLayoutController: playback actions are not bound");

      return *collaborators.playbackActions;
    }

    ThemeCoordinator& requireThemeCoordinator(ShellLayoutCollaborators const& collaborators)
    {
      AO_EXPECTS(collaborators.themeCoordinator != nullptr, "ShellLayoutController: theme coordinator is not bound");

      return *collaborators.themeCoordinator;
    }
  } // namespace
  ShellLayoutController::ShellLayoutController(rt::AppRuntime& runtime,
                                               uimodel::LibraryEditing editing,
                                               Gtk::Window& window,
                                               std::shared_ptr<AppConfigStore> configStorePtr,
                                               std::shared_ptr<ShellLayoutStore> layoutStorePtr,
                                               std::shared_ptr<ShellLayoutComponentStateStore> componentStateStorePtr,
                                               ShellLayoutCollaborators collaborators)
    : _runtime{runtime}
    , _parentWindow{window}
    , _registry{}
    , _actionRegistry{_registry.schema()}
    , _textCatalog{collaborators.textCatalog}
    , _playbackActions{requirePlaybackActions(collaborators)}
    , _themeCoordinator{requireThemeCoordinator(collaborators)}
    , _tagEditController{collaborators.tagEditController}
    , _trackPageHost{collaborators.trackPageHost}
    , _outputDeviceIntent{collaborators.outputDeviceIntent}
    , _menuModelPtr{collaborators.menuModelPtr}
    , _session{componentStateStorePtr.get()}
    , _configStorePtr{std::move(configStorePtr)}
    , _layoutStorePtr{std::move(layoutStorePtr)}
    , _componentStateStorePtr{std::move(componentStateStorePtr)}
    , _callbackScope{[this]
                     {
                       _queuedEditorDialogRetirementConnection.disconnect();
                       _queuedSoulWindowRetirementConnection.disconnect();
                       _queuedOpenEditorConnection.disconnect();
                     }}
  {
    layout::registerStandardComponents(_registry, _runtime, editing, collaborators);

    auto const registerAction = [this](std::string_view id,
                                       std::string_view label,
                                       std::string_view category,
                                       uimodel::ActionCapabilityMask caps,
                                       layout::ActionHandler handler,
                                       layout::ActionStateProvider stateProvider = {})
    {
      _actionRegistry.tryRegisterAction(
        uimodel::ActionSchema{
          .id = std::string{id},
          .label = std::string{label},
          .category = std::string{category},
          .capabilities = caps,
        },
        std::move(handler),
        std::move(stateProvider));
    };

    auto const hasActiveSequence = [this](layout::ActionActivationContext const&) -> layout::ActionAvailability
    {
      return layout::ActionAvailability{
        .enabled = _runtime.playback().snapshot().succession.currentTrackId != kInvalidTrackId,
        .disabledReason = "",
      };
    };

    registerPlaybackActions(registerAction);
    registerShellActions(registerAction);
    registerWorkspaceActions(registerAction, hasActiveSequence);
    registerTrackActions(registerAction);

    _actionStateSubscriptions.push_back(_playbackActions.onAvailabilityChanged([this] { refreshExportedActions(); }));
    _actionStateSubscriptions.push_back(_runtime.views().onSelectionChanged(
      [this](rt::ViewService::SelectionChanged const&) { refreshExportedActions(); }));
    _actionStateSubscriptions.push_back(_runtime.views().onPresentationChanged(
      [this](rt::ViewService::PresentationChanged const&) { refreshExportedActions(); }));
    _actionStateSubscriptions.push_back(_runtime.views().onProjectionChanged(
      [this](rt::TrackListProjectionChanged const&) { refreshExportedActions(); }));
    _actionStateSubscriptions.push_back(_runtime.views().onFilterErrorChanged(
      [this](rt::ViewService::FilterErrorChanged const&) { refreshExportedActions(); }));
    _actionStateSubscriptions.push_back(
      _runtime.views().onViewDestroyed([this](rt::ViewService::ViewDestroyed const&) { refreshExportedActions(); }));
    _actionStateSubscriptions.push_back(
      _runtime.workspace().onChanged([this](rt::WorkspaceChanged const&) { refreshExportedActions(); }));
    _actionStateSubscriptions.push_back(_runtime.library().onAuthoringAvailabilityChanged(
      [this](rt::LibraryAuthoringAvailability const&) { refreshExportedActions(); }));
  }

  ShellLayoutController::~ShellLayoutController()
  {
    _callbackScope.close();
    _actionStateSubscriptions.clear();
    _optGioBridgeSession.reset();
    _queuedEditorDialogRetirementConnection.disconnect();
    _queuedSoulWindowRetirementConnection.disconnect();
    _soulWindowHideConnection.disconnect();
    _soulWindowRetirementQueued = false;
    _soulWindowPtr.reset();
    _tasks.cancelAll();
    _optEditorThemeToken.reset();
    _editorDialogPtr.reset();
    _outputDevicePopover.detach();
    _menuPopover.detach();
    // Component bindings may flush pending state while destructing, so release
    // them before the session and its store owner.
    _host.clearLayout();
  }

  Gtk::Window* ShellLayoutController::soulWindow() const noexcept
  {
    return _soulWindowPtr.get();
  }

  void ShellLayoutController::registerPlaybackActions(RegisterActionFn const& registerAction)
  {
    auto const execute = [this](uimodel::PlaybackCommand command)
    { return [this, command](layout::ActionActivationContext&) { _playbackActions.tryExecute(command); }; };

    auto const isEnabled = [this](uimodel::PlaybackCommand command)
    {
      return [this, command](layout::ActionActivationContext const&) -> layout::ActionAvailability
      { return layout::ActionAvailability{.enabled = _playbackActions.isEnabled(command), .disabledReason = ""}; };
    };

    for (auto const command : uimodel::playbackCommands())
    {
      registerAction(uimodel::playbackCommandActionId(command),
                     uimodel::playbackActionLabel(_textCatalog, command),
                     gtkText(_textCatalog, SharedMessageId::ActionCategoryPlayback),
                     0,
                     execute(command),
                     isEnabled(command));
    }

    registerAction("playback.showOutputDeviceSelector",
                   gtkText(_textCatalog, SharedMessageId::PlaybackOutputDevices),
                   gtkText(_textCatalog, SharedMessageId::ActionCategoryPlayback),
                   uimodel::ActionCapability::RequiresAnchor | uimodel::ActionCapability::PresentsMenu,
                   [this](layout::ActionActivationContext& ctx)
                   {
                     if (_outputDevicePopover.hasPopover())
                     {
                       return;
                     }

                     auto popoverPtr = std::make_unique<OutputDevicePopover>(
                       _runtime.playback(), _textCatalog, _outputDeviceIntent, Gtk::PositionType::BOTTOM);
                     _outputDevicePopover.attach(std::move(popoverPtr), ctx.anchorWidget);
                     _outputDevicePopover.popup();
                   },
                   {});
  }

  void ShellLayoutController::registerShellActions(RegisterActionFn const& registerAction)
  {
    registerAction("shell.showSystemMenu",
                   gtkText(_textCatalog, GtkMessageId::ActionSystemMenu),
                   gtkText(_textCatalog, SharedMessageId::ActionCategoryShell),
                   uimodel::ActionCapability::RequiresAnchor | uimodel::ActionCapability::PresentsMenu,
                   [this](layout::ActionActivationContext& ctx)
                   {
                     if (_menuModelPtr)
                     {
                       if (_menuPopover.hasPopover())
                       {
                         return;
                       }

                       auto popoverPtr = std::make_unique<Gtk::PopoverMenu>(_menuModelPtr);
                       popoverPtr->set_has_arrow(true);
                       _menuPopover.attach(std::move(popoverPtr), ctx.anchorWidget);
                       _menuPopover.popup();
                     }
                     else
                     {
                       APP_LOG_WARN("shell.showSystemMenu invoked but menuModel is missing");
                     }
                   },
                   {});

    registerAction("shell.showSoul",
                   "Aobus Soul",
                   gtkText(_textCatalog, SharedMessageId::ActionCategoryShell),
                   0,
                   [this](layout::ActionActivationContext& ctx) { presentSoul(ctx); },
                   {});

    registerAction("shell.editLayout",
                   gtkText(_textCatalog, GtkMessageId::ShellEditLayout),
                   gtkText(_textCatalog, SharedMessageId::ActionCategoryShell),
                   0,
                   [this](layout::ActionActivationContext&)
                   {
                     _queuedOpenEditorConnection.disconnect();
                     auto openEditorAfterDispatch = _callbackScope.guard(
                       [this]
                       {
                         if (_configStorePtr)
                         {
                           openEditor(*_configStorePtr);
                         }
                       });
                     _queuedOpenEditorConnection = Glib::signal_idle().connect(
                       [openEditorAfterDispatch = std::move(openEditorAfterDispatch)] mutable
                       {
                         openEditorAfterDispatch();
                         return false;
                       });
                   },
                   {});
  }

  void ShellLayoutController::presentSoul(layout::ActionActivationContext& context)
  {
    if (_soulWindowPtr)
    {
      _queuedSoulWindowRetirementConnection.disconnect();
      _soulWindowRetirementQueued = false;
      _soulWindowPtr->present();
      return;
    }

    _soulWindowPtr = std::make_unique<AobusSoulWindow>();
    auto* const window = _soulWindowPtr.get();
    window->set_transient_for(context.parentWindow);
    window->bind(_runtime.playback());
    _soulWindowHideConnection = window->signal_hide().connect(
      [this, window]
      {
        if (_soulWindowRetirementQueued)
        {
          return;
        }

        _soulWindowRetirementQueued = true;
        auto retireWindow = _callbackScope.guard(
          [this, window]
          {
            _soulWindowRetirementQueued = false;

            if (_soulWindowPtr.get() != window)
            {
              return;
            }

            _soulWindowHideConnection.disconnect();
            _soulWindowPtr.reset();
          });
        _queuedSoulWindowRetirementConnection = Glib::signal_idle().connect(
          [retireWindow = std::move(retireWindow)] mutable
          {
            retireWindow();
            return false;
          });
      });
    window->present();
  }

  void ShellLayoutController::registerWorkspaceActions(RegisterActionFn const& registerAction,
                                                       layout::ActionStateProvider const& hasActiveSequence)
  {
    registerAction(
      uimodel::kRevealCurrentTrackActionId,
      gtkText(_textCatalog, SharedMessageId::ActionRevealTrack),
      gtkText(_textCatalog, SharedMessageId::ActionCategoryWorkspace),
      0,
      [this](layout::ActionActivationContext&) { _runtime.playback().commands().revealPlayingTrack(); },
      hasActiveSequence);
  }

  void ShellLayoutController::registerTrackActions(RegisterActionFn const& registerAction)
  {
    registerAction(
      "track.presentProperties",
      gtkText(_textCatalog, SharedMessageId::TrackPropertiesTitle),
      gtkText(_textCatalog, SharedMessageId::ActionCategoryTracks),
      0,
      [this](layout::ActionActivationContext&)
      {
        if (_tagEditController != nullptr)
        {
          auto const target = rt::FocusedViewTarget{};
          auto projPtr = _runtime.workspace().detailProjection(target);

          if (auto const snap = projPtr->snapshot(); !snap.trackIds.empty())
          {
            _tagEditController->presentProperties(
              TrackSelection{.listId = kInvalidListId, .selectedIds = snap.trackIds});
          }
        }
      },
      [this](layout::ActionActivationContext const&) -> layout::ActionAvailability
      {
        auto const target = rt::FocusedViewTarget{};
        auto projPtr = _runtime.workspace().detailProjection(target);
        return layout::ActionAvailability{.enabled = !projPtr->snapshot().trackIds.empty(), .disabledReason = ""};
      });

    registerAction(
      "track.editTags",
      gtkText(_textCatalog, SharedMessageId::ActionEditTags),
      gtkText(_textCatalog, SharedMessageId::ActionCategoryTracks),
      uimodel::ActionCapability::RequiresAnchor | uimodel::ActionCapability::PresentsMenu,
      [this](layout::ActionActivationContext& ctx)
      {
        if (_tagEditController != nullptr)
        {
          auto const target = rt::FocusedViewTarget{};
          auto projPtr = _runtime.workspace().detailProjection(target);

          if (auto const snap = projPtr->snapshot(); !snap.trackIds.empty())
          {
            _tagEditController->openTagEditor(
              TrackSelection{.listId = kInvalidListId, .selectedIds = snap.trackIds}, ctx.anchorWidget);
          }
        }
      },
      [this](layout::ActionActivationContext const&) -> layout::ActionAvailability
      {
        auto const target = rt::FocusedViewTarget{};
        auto projPtr = _runtime.workspace().detailProjection(target);
        return layout::ActionAvailability{.enabled = !projPtr->snapshot().trackIds.empty(), .disabledReason = ""};
      });

    registerTrackOrderActions(registerAction);
  }

  void ShellLayoutController::registerTrackOrderActions(RegisterActionFn const& registerAction)
  {
    auto const registerOrderAction =
      [this, &registerAction](std::string_view const id, std::string_view const label, TrackOrderCommand const command)
    {
      registerAction(
        id,
        label,
        gtkText(_textCatalog, SharedMessageId::ActionCategoryTracks),
        0,
        [this, command](layout::ActionActivationContext&)
        {
          if (_trackPageHost == nullptr)
          {
            return;
          }

          if (auto* const entry = _trackPageHost->currentVisible(); entry != nullptr && entry->pagePtr != nullptr)
          {
            entry->pagePtr->applyListOrderCommand(command);
          }
        },
        [this, command](layout::ActionActivationContext const&) -> layout::ActionAvailability
        {
          if (_trackPageHost == nullptr)
          {
            return {
              .enabled = false,
              .disabledReason = gtkText(_textCatalog, SharedMessageId::NoTrackViewAvailable),
            };
          }

          auto const* const entry = _trackPageHost->currentVisible();

          if (entry == nullptr || entry->pagePtr == nullptr)
          {
            return {
              .enabled = false,
              .disabledReason = gtkText(_textCatalog, SharedMessageId::NoTrackViewAvailable),
            };
          }

          auto const capabilities = entry->pagePtr->orderCapabilities();
          bool enabled = false;

          switch (command)
          {
            case TrackOrderCommand::MoveUp:
            case TrackOrderCommand::MoveDown: enabled = capabilities.canRelativeMove; break;
            case TrackOrderCommand::MoveToTop:
            case TrackOrderCommand::MoveToBottom: enabled = capabilities.canAbsoluteMove; break;
            case TrackOrderCommand::Reset: enabled = capabilities.canResetOrder; break;
            case TrackOrderCommand::ForgetHidden: enabled = capabilities.canForgetHiddenPositions; break;
          }

          if (enabled && command != TrackOrderCommand::Reset && command != TrackOrderCommand::ForgetHidden)
          {
            enabled = entry->pagePtr->selectionController().selectedTrackCount() > 0;
          }

          auto disabledReason = std::string{};

          if (!enabled)
          {
            disabledReason = capabilities.disabledReason.empty()
                               ? gtkText(_textCatalog, SharedMessageId::ListSelectTracksForOrder)
                               : capabilities.disabledReason;
          }

          return {.enabled = enabled, .disabledReason = std::move(disabledReason)};
        });
    };

    registerOrderAction(
      kTrackOrderMoveUpActionId, gtkText(_textCatalog, SharedMessageId::ListMoveUpAction), TrackOrderCommand::MoveUp);
    registerOrderAction(kTrackOrderMoveDownActionId,
                        gtkText(_textCatalog, SharedMessageId::ListMoveDownAction),
                        TrackOrderCommand::MoveDown);
    registerOrderAction(kTrackOrderMoveToTopActionId,
                        gtkText(_textCatalog, SharedMessageId::ListMoveToTopAction),
                        TrackOrderCommand::MoveToTop);
    registerOrderAction(kTrackOrderMoveToBottomActionId,
                        gtkText(_textCatalog, SharedMessageId::ListMoveToBottomAction),
                        TrackOrderCommand::MoveToBottom);
    registerOrderAction(
      kTrackOrderResetActionId, gtkText(_textCatalog, SharedMessageId::ListResetOrderAction), TrackOrderCommand::Reset);
    registerOrderAction(kTrackOrderForgetHiddenActionId,
                        gtkText(_textCatalog, SharedMessageId::ListForgetHiddenPositions),
                        TrackOrderCommand::ForgetHidden);
  }

  void ShellLayoutController::attachToWindow()
  {
    _optGioBridgeSession.reset();
    _parentWindow.set_child(_host);

    if (auto* actionMap = dynamic_cast<Gio::ActionMap*>(&_parentWindow); actionMap != nullptr)
    {
      _optGioBridgeSession.emplace(layout::GioActionBridge::exportActions(_actionRegistry, *actionMap, *this));
    }
    else
    {
      APP_LOG_WARN("ShellLayoutController parentWindow is not a Gio::ActionMap. Skipping action export.");
    }
  }

  void ShellLayoutController::refreshExportedActions()
  {
    if (_optGioBridgeSession)
    {
      _optGioBridgeSession->refreshStates();
    }
  }

  Result<layout::LayoutHost::PreparedTree> ShellLayoutController::prepareHost(
    uimodel::PreparedLayout const& preparedLayout,
    uimodel::LayoutBuildSnapshot buildSnapshot)
  {
    auto const ctx = layout::LayoutBuildContext{
      .registry = _registry,
      .actionRegistry = _actionRegistry,
      .parentWindow = _parentWindow,
      .session = _session,
      .buildSnapshot = std::move(buildSnapshot),
    };
    return _host.prepare(ctx, preparedLayout);
  }

  uimodel::LayoutDocumentLimits const& ShellLayoutController::layoutLimits() const noexcept
  {
    static auto const kDefaultLimits = uimodel::LayoutDocumentLimits{};
    return _layoutStorePtr ? _layoutStorePtr->limits() : kDefaultLimits;
  }

  Result<> ShellLayoutController::rebuildHost(uimodel::LayoutDocument const& doc,
                                              std::optional<uimodel::LayoutBuildSnapshot> optBuildSnapshot)
  {
    if (!optBuildSnapshot)
    {
      APP_LOG_ERROR("ShellLayoutController: Layout component-state generation is exhausted");
      return makeError(Error::Code::ResourceExhausted, "Layout component-state generation is exhausted");
    }

    auto preparedRes = prepareValidatedLayout(doc, layoutLimits(), _registry.schema());

    if (!preparedRes)
    {
      APP_LOG_WARN("ShellLayoutController: Rejected layout rebuild: {}", preparedRes.error().message);
      return std::unexpected{std::move(preparedRes.error())};
    }

    auto pendingRes = prepareHost(*preparedRes, std::move(*optBuildSnapshot));

    if (!pendingRes)
    {
      APP_LOG_ERROR("ShellLayoutController: Failed to prepare layout rebuild: {}", pendingRes.error().message);
      return std::unexpected{std::move(pendingRes.error())};
    }

    _session.advanceGeneration(pendingRes->generation());
    _host.commit(std::move(*pendingRes));
    return {};
  }

  void ShellLayoutController::loadLayout()
  {
    if (!_layoutStorePtr || !_configStorePtr || _editorDialogPtr)
    {
      return;
    }

    _session.flushComponentState();

    if (_loadState == LoadState::Idle)
    {
      _loadState = LoadState::Loading;
    }

    auto* const asyncRuntime = &_runtime.async();
    // startCancellable invokes the task factory on a worker. Snapshot all
    // controller-owned inputs and guard the sole presentation closure before
    // publishing the lazy coroutine. The configuration store is confined to
    // this thread, so the worker receives the preferred preset, not the store.
    auto prefs = rt::AppPrefsState{};
    _configStorePtr->loadAppPrefs(prefs);
    auto schema = _registry.schema();
    auto const requestId = ++_loadRequestId;
    auto present = _callbackScope.guard(
      [this, requestId, generation = _session.generation(), revision = _session.interactionRevision()](
        std::string presetId,
        uimodel::LayoutDocument document,
        uimodel::PreparedLayout preparedLayout,
        uimodel::LayoutComponentStateDocument componentState,
        bool const newerCustomLayout,
        bool const usingCustomLayout)
      {
        if (requestId != _loadRequestId)
        {
          return;
        }

        if (generation != _session.generation())
        {
          if (std::exchange(_loadState, LoadState::Idle) == LoadState::EditorRequested)
          {
            openEditor(*_configStorePtr);
          }

          return;
        }

        if (revision != _session.interactionRevision())
        {
          _session.flushComponentState();

          if (presetId == _session.presetId())
          {
            componentState = _session.componentState();
          }
        }

        auto const applied = tryApplyLoadedLayout(std::move(presetId),
                                                  std::move(document),
                                                  std::move(preparedLayout),
                                                  std::move(componentState),
                                                  usingCustomLayout);

        // Publishing GTK children can synchronously start another load.
        if (requestId != _loadRequestId)
        {
          return;
        }

        auto const requestedEditor = std::exchange(_loadState, LoadState::Idle) == LoadState::EditorRequested;

        if (newerCustomLayout)
        {
          reportNewerLayout();
        }

        if (applied && requestedEditor)
        {
          openEditor(*_configStorePtr);
        }
      });

    asyncRuntime->spawnWithLifetime(
      _tasks,
      [asyncRuntime,
       storePtr = _layoutStorePtr,
       componentStateStorePtr = _componentStateStorePtr,
       lastLayoutPreset = std::move(prefs.lastLayoutPreset),
       schema = std::move(schema),
       present = std::move(present)](std::stop_token const stopToken) mutable
      {
        return loadLayoutWorkflowAsync(asyncRuntime,
                                       std::move(storePtr),
                                       std::move(componentStateStorePtr),
                                       std::move(lastLayoutPreset),
                                       std::move(schema),
                                       std::move(present),
                                       stopToken);
      },
      "shell layout load workflow");
  }

  async::Task<void> ShellLayoutController::loadLayoutWorkflowAsync(
    async::Runtime* const asyncRuntime,
    std::shared_ptr<ShellLayoutStore> layoutStorePtr,
    std::shared_ptr<ShellLayoutComponentStateStore> componentStateStorePtr,
    std::string lastLayoutPreset,
    uimodel::LayoutSchema schema,
    std::function<void(std::string,
                       uimodel::LayoutDocument,
                       uimodel::PreparedLayout,
                       uimodel::LayoutComponentStateDocument,
                       bool,
                       bool)> present,
    std::stop_token const stopToken)
  {
    APP_LOG_DEBUG("ShellLayoutController: loadLayout coroutine started");

    auto optRes = std::optional<LayoutLoadResult>{};
    co_await asyncRuntime->resumeOnWorkerAsync(stopToken);
    APP_LOG_DEBUG("ShellLayoutController: loading layout config on background worker thread");

    if (layoutStorePtr)
    {
      optRes = loadLayoutOnWorker(*layoutStorePtr, componentStateStorePtr.get(), lastLayoutPreset, schema);
    }

    co_await asyncRuntime->resumeOnCallbackExecutorAsync(stopToken);

    if (!optRes)
    {
      co_return;
    }

    APP_LOG_DEBUG("ShellLayoutController: resumed on UI thread, applying layout");
    present(std::move(optRes->presetId),
            std::move(optRes->document),
            std::move(optRes->preparedLayout),
            std::move(optRes->componentState),
            optRes->newerCustomLayout,
            optRes->usingCustomLayout);
  }

  void ShellLayoutController::reportNewerLayout()
  {
    uimodel::reportNewerConfig(
      _runtime.notifications(), _textCatalog, kShellLayoutConfigGroup, i18n::GtkMessageId::ConfigNewerLayout);
  }

  bool ShellLayoutController::tryApplyLoadedLayout(std::string presetId,
                                                   uimodel::LayoutDocument document,
                                                   uimodel::PreparedLayout preparedLayout,
                                                   uimodel::LayoutComponentStateDocument componentState,
                                                   bool const usingCustomLayout)
  {
    auto optBuildSnapshot = _session.buildSnapshot(componentState, false);

    if (!optBuildSnapshot)
    {
      APP_LOG_ERROR("ShellLayoutController: Layout component-state generation is exhausted");
      return false;
    }

    // A rejected native candidate has already rolled back its widget handoff.
    // Retry only a custom layout, using the same preset state and generation.
    auto pendingRes = prepareHost(preparedLayout, usingCustomLayout ? *optBuildSnapshot : std::move(*optBuildSnapshot));

    if (!pendingRes && usingCustomLayout)
    {
      APP_LOG_WARN(
        "ShellLayoutController: Rejected custom GTK layout for preset '{}': {}", presetId, pendingRes.error().message);
      document = layout::makeBuiltInLayout(layout::presetIdFromString(presetId));
      auto fallbackRes = prepareValidatedLayout(document, layoutLimits(), _registry.schema());
      AO_INVARIANT(fallbackRes, "Built-in shell layout is invalid");
      preparedLayout = std::move(*fallbackRes);
      pendingRes = prepareHost(preparedLayout, std::move(*optBuildSnapshot));
    }

    if (!pendingRes)
    {
      APP_LOG_ERROR("ShellLayoutController: Failed to prepare built-in GTK layout for preset '{}': {}",
                    presetId,
                    pendingRes.error().message);
      return false;
    }

    for (auto const& diagnostic : uimodel::validateStatefulLayoutNodeIds(preparedLayout, _registry.schema()))
    {
      if (diagnostic.severity == uimodel::LayoutNodeIdDiagnosticSeverity::Error)
      {
        APP_LOG_ERROR("ShellLayoutController: Layout id error in preset '{}' component '{}' ({}): {}",
                      presetId,
                      diagnostic.componentId,
                      diagnostic.componentType,
                      diagnostic.message);
      }
      else
      {
        APP_LOG_WARN("ShellLayoutController: Layout id warning in preset '{}' component '{}' ({}): {}",
                     presetId,
                     diagnostic.componentId,
                     diagnostic.componentType,
                     diagnostic.message);
      }
    }

    _session.apply(std::move(document), std::move(componentState), pendingRes->generation());
    _host.commit(std::move(*pendingRes));
    return true;
  }

  void ShellLayoutController::openEditor(AppConfigStore& configStore)
  {
    if (_loadState != LoadState::Idle)
    {
      _loadState = LoadState::EditorRequested;
      return;
    }

    if (_session.presetId().empty())
    {
      return;
    }

    if (_editorDialogPtr)
    {
      _editorDialogPtr->present();
      return;
    }

    _session.flushComponentState();
    auto prefs = rt::AppPrefsState{};
    configStore.loadAppPrefs(prefs);

    auto const initialPresetId = uimodel::LayoutSession::activeOrDefaultPresetId(_session.presetId());
    auto const initialThemeId = std::string{uimodel::themePresetId(_themeCoordinator.activeTheme())};

    auto loader = [storePtr = _layoutStorePtr,
                   reportNewerLayout = _callbackScope.guard([this] { reportNewerLayout(); })](
                    std::string_view id) mutable -> uimodel::LayoutDocument
    {
      if (storePtr)
      {
        auto loadedRes = storePtr->load(id);

        if (loadedRes && *loadedRes)
        {
          return std::move(**loadedRes);
        }

        if (!loadedRes)
        {
          APP_LOG_WARN(
            "ShellLayoutController: Editor rejected custom layout for preset '{}': {}", id, loadedRes.error().message);

          if (storePtr->isNewer(id))
          {
            reportNewerLayout();
          }
        }
      }

      return layout::makeBuiltInLayout(layout::presetIdFromString(id));
    };

    _editorDialogPtr = std::make_shared<layout::editor::LayoutEditorDialog>(dynamic_cast<Gtk::Window&>(_parentWindow),
                                                                            _registry,
                                                                            _actionRegistry,
                                                                            _textCatalog,
                                                                            _session.layout(),
                                                                            initialPresetId,
                                                                            initialThemeId,
                                                                            std::move(loader),
                                                                            layout::editor::PreviewSchedulerFn{},
                                                                            layoutLimits());
    auto* const dialogRaw = _editorDialogPtr.get();

    _optEditorThemeToken = _themeCoordinator.registerToplevel(*dialogRaw);

    _session.setEditMode(true);
    dialogRaw->showPreviewResult(rebuildHost(_session.layout(), _session.buildSnapshot()));

    dialogRaw->signalApplyPreview().connect(
      [this, dialogRaw, otherPresetState = uimodel::LayoutComponentStateDocument{}](
        uimodel::LayoutDocument const& doc) mutable
      {
        if (_editorDialogPtr.get() != dialogRaw)
        {
          return;
        }

        auto const presetId = dialogRaw->selectedPresetId();

        if (dialogRaw->isResetPending())
        {
          dialogRaw->showPreviewResult(
            rebuildHost(doc, _session.buildSnapshot(uimodel::LayoutSession::emptyComponentState(presetId), true)));
          return;
        }

        if (presetId == _session.presetId())
        {
          dialogRaw->showPreviewResult(rebuildHost(doc, _session.buildSnapshot()));
          return;
        }

        if (otherPresetState.preset != presetId)
        {
          otherPresetState = loadComponentState(_componentStateStorePtr.get(), presetId);
        }

        dialogRaw->showPreviewResult(rebuildHost(doc, _session.buildSnapshot(otherPresetState, true)));
      });

    dialogRaw->signalThemePreview().connect([this](std::string_view themeId)
                                            { _themeCoordinator.setTheme(uimodel::themePresetFromId(themeId)); });

    dialogRaw->signalSaveRequest().connect(
      [this](layout::editor::LayoutSaveResult const& result)
      {
        auto savedRes = handleEditorSaveRequested(result);

        if (!savedRes)
        {
          APP_LOG_ERROR("ShellLayoutController: Failed to save editor layouts: {}", savedRes.error().message);
        }

        return savedRes;
      });

    dialogRaw->signal_hide().connect(
      [this, dialogRaw]
      {
        if (_editorDialogPtr.get() != dialogRaw)
        {
          return;
        }

        _session.setEditMode(false);
        _optEditorThemeToken.reset();
        auto hiddenDialogPtr = std::exchange(_editorDialogPtr, {});
        auto retireDialog =
          _callbackScope.guard([hiddenDialogPtr = std::move(hiddenDialogPtr)] mutable { hiddenDialogPtr.reset(); });
        _queuedEditorDialogRetirementConnection.disconnect();
        _queuedEditorDialogRetirementConnection = Glib::signal_idle().connect(
          [retireDialog = std::move(retireDialog)] mutable
          {
            retireDialog();
            return false;
          });
      });

    dialogRaw->signal_response().connect(
      [this, oldTheme = _themeCoordinator.activeTheme()](std::int32_t responseId)
      {
        if (responseId == Gtk::ResponseType::CANCEL)
        {
          std::ignore = rebuildHost(_session.layout(), _session.buildSnapshot(_session.componentState(), false));
          _themeCoordinator.setTheme(oldTheme);
        }
      });

    dialogRaw->present();
  }

  Result<layout::LayoutHost::PreparedTree> ShellLayoutController::prepareEditorTree(
    uimodel::PreparedLayout const& prepared,
    uimodel::LayoutComponentStateDocument const& state)
  {
    auto optBuildSnapshot = _session.buildSnapshot(state, false);

    if (!optBuildSnapshot)
    {
      return makeError(Error::Code::ResourceExhausted, "Layout component-state generation is exhausted");
    }

    return prepareHost(prepared, std::move(*optBuildSnapshot));
  }

  Result<rt::AppPrefsState> ShellLayoutController::persistEditorLayouts(ShellLayoutStore::PresetEdits const& edits,
                                                                        std::string_view activePresetId)
  {
    auto prefs = rt::AppPrefsState{};
    auto saveSelection = std::function<Result<>()>{};

    if (_configStorePtr)
    {
      auto loadedRes = _configStorePtr->loadAppPrefsChecked(prefs);

      if (!loadedRes)
      {
        auto& error = loadedRes.error();
        error.message =
          _configStorePtr->hasNewerGroup(rt::kAppPrefsConfigGroup)
            ? gtkText(_textCatalog, GtkMessageId::LayoutPreferencesNewer)
            : i18n::requiredFormat(
                _textCatalog, GtkMessageId::LayoutPreferencesUnreadable, {{"detail", diagnosticText(error.message)}});
        return std::unexpected{std::move(error)};
      }

      if (!*loadedRes || prefs.lastLayoutPreset != activePresetId)
      {
        prefs.lastLayoutPreset = activePresetId;
        saveSelection = [this, &prefs]
        {
          auto savedRes = _configStorePtr->saveAppPrefsChecked(prefs);

          if (!savedRes)
          {
            auto& error = savedRes.error();
            error.message = i18n::requiredFormat(
              _textCatalog, GtkMessageId::LayoutPreferencesSaveFailed, {{"detail", diagnosticText(error.message)}});
          }

          return savedRes;
        };
      }
    }

    auto savedRes = Result<>{};

    if (_layoutStorePtr)
    {
      savedRes = _layoutStorePtr->saveEdits(edits, saveSelection);
    }
    else if (saveSelection)
    {
      savedRes = saveSelection();
    }

    if (!savedRes)
    {
      return std::unexpected{std::move(savedRes.error())};
    }

    return prefs;
  }

  Result<> ShellLayoutController::handleEditorSaveRequested(layout::editor::LayoutSaveResult const& result)
  {
    auto const presetFailure = [this](std::string_view id, Error error)
    {
      error.message = i18n::requiredFormat(_textCatalog,
                                           SharedMessageId::LayoutValidationPreset,
                                           {{"preset", diagnosticText(id)}, {"detail", diagnosticText(error.message)}});
      return std::unexpected{std::move(error)};
    };
    auto const edits = presetEdits(result);
    auto preparedModified = std::map<std::string, uimodel::PreparedLayout, std::less<>>{};
    auto const stateFor = [&](std::string const& id, uimodel::PreparedLayout const& prepared)
    {
      if (result.stateResets.contains(id))
      {
        return uimodel::LayoutSession::emptyComponentState(id);
      }

      auto state =
        id == _session.presetId() ? _session.componentState() : loadComponentState(_componentStateStorePtr.get(), id);
      uimodel::pruneComponentState(state, prepared, _registry.schema());
      return state;
    };

    for (auto const& [id, doc] : edits)
    {
      if (doc == nullptr || id == result.activePresetId)
      {
        continue;
      }

      auto preparedRes = prepareValidatedLayout(*doc, layoutLimits(), _registry.schema());

      if (!preparedRes)
      {
        return presetFailure(id, std::move(preparedRes.error()));
      }

      auto const& [presetId, prepared] = *preparedModified.emplace(id, std::move(*preparedRes)).first;

      if (auto treeRes = prepareEditorTree(prepared, stateFor(presetId, prepared)); !treeRes)
      {
        return presetFailure(id, std::move(treeRes.error()));
      }
    }

    auto activeRes = prepareValidatedLayout(result.activeDocument, layoutLimits(), _registry.schema());

    if (!activeRes)
    {
      return presetFailure(result.activePresetId, std::move(activeRes.error()));
    }

    auto nextComponentState = stateFor(result.activePresetId, *activeRes);
    auto pendingRes = prepareEditorTree(*activeRes, nextComponentState);

    if (!pendingRes)
    {
      return presetFailure(result.activePresetId, std::move(pendingRes.error()));
    }

    if (result.modified.contains(result.activePresetId))
    {
      preparedModified.emplace(result.activePresetId, std::move(*activeRes));
    }

    auto prefsRes = persistEditorLayouts(edits, result.activePresetId);

    if (!prefsRes)
    {
      return std::unexpected{std::move(prefsRes.error())};
    }

    if (_componentStateStorePtr)
    {
      for (auto const& [id, prepared] : preparedModified)
      {
        if (!result.stateResets.contains(id))
        {
          std::ignore = _componentStateStorePtr->tryPrune(id, prepared, _registry.schema());
        }
      }

      for (auto const& id : result.stateResets)
      {
        std::ignore = _componentStateStorePtr->tryRemovePreset(id);
      }
    }

    if (_configStorePtr)
    {
      _themeCoordinator.setTheme(uimodel::themePresetFromId(prefsRes->lastThemePreset));
    }

    _session.apply(result.activeDocument, std::move(nextComponentState), pendingRes->generation());
    _host.commit(std::move(*pendingRes));
    return {};
  }

  void ShellLayoutController::resetRuntimeLayoutState()
  {
    auto const presetId = uimodel::LayoutSession::activeOrDefaultPresetId(_session.presetId());
    auto nextComponentState = uimodel::LayoutSession::emptyComponentState(presetId);
    auto preparedRes = prepareValidatedLayout(_session.layout(), layoutLimits(), _registry.schema());

    if (!preparedRes)
    {
      APP_LOG_WARN(
        "ShellLayoutController: Rejected runtime-state reset layout '{}': {}", presetId, preparedRes.error().message);
      return;
    }

    auto optBuildSnapshot = _session.buildSnapshot(nextComponentState, false);

    if (!optBuildSnapshot)
    {
      APP_LOG_ERROR("ShellLayoutController: Layout component-state generation is exhausted");
      return;
    }

    auto pendingRes = prepareHost(*preparedRes, std::move(*optBuildSnapshot));

    if (!pendingRes)
    {
      APP_LOG_ERROR(
        "ShellLayoutController: Failed to prepare runtime-state reset '{}': {}", presetId, pendingRes.error().message);
      return;
    }

    if (_componentStateStorePtr)
    {
      if (!_componentStateStorePtr->tryRemovePreset(presetId))
      {
        APP_LOG_WARN("ShellLayoutController: Failed to remove runtime state for preset '{}'", presetId);
      }
    }

    _session.apply(_session.layout(), std::move(nextComponentState), pendingRes->generation());
    _host.commit(std::move(*pendingRes));
    refreshExportedActions();
  }

  void ShellLayoutController::saveCurrentPanelSizesAsLayoutDefaults()
  {
    auto optPromotion = _session.preparePanelSizePromotion();

    if (!optPromotion)
    {
      auto const presetId = uimodel::LayoutSession::activeOrDefaultPresetId(_session.presetId());
      APP_LOG_INFO("ShellLayoutController: No panel sizes to promote for preset '{}'", presetId);
      return;
    }

    auto presetId = optPromotion->componentState.preset;
    auto apply = [this, presetId, promotion = std::move(*optPromotion)](bool confirmed) mutable
    {
      if (!confirmed)
      {
        APP_LOG_INFO("ShellLayoutController: User cancelled promoting panel sizes for preset '{}'", presetId);
        return;
      }

      applyPromotedPanelSizes(std::move(promotion.layout), std::move(promotion.componentState));
    };

    if (_confirmPromotionFn)
    {
      _confirmPromotionFn(presetId, std::move(apply));
    }
    else
    {
      apply(true);
    }
  }

  void ShellLayoutController::applyPromotedPanelSizes(uimodel::LayoutDocument promotedLayout,
                                                      uimodel::LayoutComponentStateDocument promotedState)
  {
    auto const presetId = promotedState.preset;
    auto preparedRes = prepareValidatedLayout(promotedLayout, layoutLimits(), _registry.schema());

    if (!preparedRes)
    {
      APP_LOG_WARN("ShellLayoutController: Rejected promoted layout '{}': {}", presetId, preparedRes.error().message);
      return;
    }

    auto optBuildSnapshot = _session.buildSnapshot(promotedState, false);

    if (!optBuildSnapshot)
    {
      APP_LOG_ERROR("ShellLayoutController: Layout component-state generation is exhausted");
      return;
    }

    auto pendingRes = prepareHost(*preparedRes, std::move(*optBuildSnapshot));

    if (!pendingRes)
    {
      APP_LOG_ERROR(
        "ShellLayoutController: Failed to prepare promoted layout '{}': {}", presetId, pendingRes.error().message);
      return;
    }

    if (_layoutStorePtr)
    {
      if (auto savedRes = _layoutStorePtr->save(promotedLayout, presetId); !savedRes)
      {
        APP_LOG_ERROR(
          "ShellLayoutController: Failed to save promoted layout '{}': {}", presetId, savedRes.error().message);
        return;
      }

      APP_LOG_INFO("ShellLayoutController: Promoted panel sizes to layout defaults for preset '{}'", presetId);
    }

    if (_componentStateStorePtr)
    {
      if (promotedState.components.empty())
      {
        if (!_componentStateStorePtr->tryRemovePreset(presetId))
        {
          APP_LOG_WARN("ShellLayoutController: Failed to remove runtime state for preset '{}'", presetId);
        }
      }
      else
      {
        _componentStateStorePtr->save(presetId, promotedState);
      }
    }

    _session.apply(std::move(promotedLayout), std::move(promotedState), pendingRes->generation());
    _host.commit(std::move(*pendingRes));
    refreshExportedActions();
  }

  void ShellLayoutController::setConfirmPromotionCallback(ConfirmPromotionFn fn)
  {
    _confirmPromotionFn = std::move(fn);
  }

  void ShellLayoutController::activateAction(std::string_view id)
  {
    auto ctx = actionContext(id);

    if (auto const availability = _actionRegistry.state(id, ctx); !availability.enabled)
    {
      if (isTrackOrderAction(id) && _trackPageHost != nullptr)
      {
        if (auto* const entry = _trackPageHost->currentVisible(); entry != nullptr && entry->pagePtr != nullptr)
        {
          entry->pagePtr->setStatusMessage(availability.disabledReason);
        }
      }

      return;
    }

    _actionRegistry.tryActivate(id, ctx);
  }

  layout::ActionActivationContext ShellLayoutController::actionContext(std::string_view componentId)
  {
    return layout::ActionActivationContext{
      .parentWindow = _parentWindow,
      .anchorWidget = _parentWindow,
      .componentId = std::string{componentId},
    };
  }

  bool ShellLayoutController::canProvideSafeAnchor(uimodel::ActionSchema const& actionSchema) const
  {
    // Only shell.showSystemMenu may fall back to anchoring on the parent window.
    return actionSchema.id == "shell.showSystemMenu";
  }
} // namespace ao::gtk
