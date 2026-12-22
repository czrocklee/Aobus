// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/common/UiWorkflow.h"
#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/component/track/TrackDetailScope.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include "linux-gtk/tag/TagEditController.h"
#include "linux-gtk/tag/TagEditor.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/LifetimeScope.h>
#include <ao/async/Runtime.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/projection/TrackDetailSnapshot.h>
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/property/TagEdit.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <gtkmm/widget.h>
#include <sigc++/scoped_connection.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ao::gtk::layout
{
  using namespace uimodel;
  namespace
  {
    class TrackTagEditorComponent final : public LayoutComponent
    {
    public:
      TrackTagEditorComponent(async::Runtime& asyncRuntime,
                              uimodel::LibraryEditing editing,
                              rt::NotificationService& notifications,
                              rt::TextOrderingPolicy const* textOrderingPolicy,
                              TagEditController* tagEditController,
                              i18n::MessageCatalog const& textCatalog,
                              LayoutBuildContext const& ctx,
                              LayoutNode const& /*node*/)
        : _tagEditor{textCatalog, textOrderingPolicy}
        , _textCatalog{textCatalog}
        , _async{asyncRuntime}
        , _editing{editing}
        , _notifications{notifications}
        , _tagEditController{tagEditController}
      {
        if (ctx.detailScope != nullptr)
        {
          _scopeConn =
            ctx.detailScope->signalSnapshotChanged().connect([this](auto const& snap) { handleSnapshot(snap); });
          handleSnapshot(ctx.detailScope->snapshot());
        }

        _tagEditor.signalTagsChanged().connect(
          [this](auto const& toAdd, auto const& toRemove)
          {
            auto tagsToAdd = std::vector<std::string>{toAdd.begin(), toAdd.end()};
            auto tagsToRemove = std::vector<std::string>{toRemove.begin(), toRemove.end()};

            if (_tagEditController != nullptr)
            {
              auto const selection = TrackSelection{.listId = kInvalidListId, .selectedIds = _currentTrackIds};
              _tagEditController->submitTagChanges(selection, std::move(tagsToAdd), std::move(tagsToRemove));
            }
            else
            {
              submitTagsWithoutController(std::move(tagsToAdd), std::move(tagsToRemove));
            }
          });
      }

      ~TrackTagEditorComponent() override = default;
      TrackTagEditorComponent(TrackTagEditorComponent const&) = delete;
      TrackTagEditorComponent& operator=(TrackTagEditorComponent const&) = delete;
      TrackTagEditorComponent(TrackTagEditorComponent&&) = delete;
      TrackTagEditorComponent& operator=(TrackTagEditorComponent&&) = delete;

      Gtk::Widget& widget() override { return _tagEditor; }

    private:
      void submitTagsWithoutController(std::vector<std::string> tagsToAdd, std::vector<std::string> tagsToRemove)
      {
        if (!_optTagEditSession || !std::ranges::equal(_optTagEditSession->targetIds(), _currentTrackIds))
        {
          auto sessionRes = uimodel::TrackAuthoringSession::begin(_editing, _currentTrackIds);

          if (!sessionRes)
          {
            APP_LOG_ERROR("Tag edit could not start: {}", sessionRes.error().message);
            _notifications.post(
              rt::NotificationSeverity::Error, sessionRes.error().message, rt::NotificationLifetime::history());
            return;
          }

          _optTagEditSession.reset();
          _optTagEditSession.emplace(std::move(*sessionRes));
          ++_tagEditSessionGeneration;
        }

        auto const sessionGeneration = _tagEditSessionGeneration;
        auto submission =
          uimodel::applyTagEditAsync(*_optTagEditSession, _textCatalog, std::move(tagsToAdd), std::move(tagsToRemove));
        spawnUiTask(_async,
                    _tasks,
                    *this,
                    "tag edit",
                    std::move(submission),
                    [sessionGeneration](TrackTagEditorComponent* owner, Result<uimodel::TagEditResult> res)
                    { owner->handleTagEditResult(std::move(res), sessionGeneration); });
      }

      void handleTagEditResult(Result<uimodel::TagEditResult> res, std::uint64_t const sessionGeneration)
      {
        if (!res)
        {
          APP_LOG_ERROR("Tag edit failed: {}", res.error().message);
          _notifications.post(
            rt::NotificationSeverity::Error, res.error().message, rt::NotificationLifetime::history());
          return;
        }

        if (res->status == rt::AuthoringStatus::Busy)
        {
          _notifications.post(
            rt::NotificationSeverity::Warning, res->notificationText, rt::NotificationLifetime::transient());
          return;
        }

        if (res->status == rt::AuthoringStatus::Stale || res->status == rt::AuthoringStatus::Unavailable)
        {
          APP_LOG_ERROR("Tag edit failed: {}", res->notificationText);
          _notifications.post(
            rt::NotificationSeverity::Error, res->notificationText, rt::NotificationLifetime::history());

          if (_tagEditSessionGeneration == sessionGeneration)
          {
            _optTagEditSession.reset();
          }

          return;
        }

        if (res->status == rt::AuthoringStatus::Applied)
        {
          _notifications.post(
            rt::NotificationSeverity::Info, res->notificationText, rt::NotificationLifetime::transient());
        }
      }

      void handleSnapshot(rt::TrackDetailSnapshot const& snap)
      {
        if (!std::ranges::equal(_currentTrackIds, snap.trackIds))
        {
          _optTagEditSession.reset();
          ++_tagEditSessionGeneration;
        }

        _currentTrackIds = snap.trackIds;
        _tagEditor.setup(_editing.library(), _currentTrackIds);
        _tagEditor.set_visible(true);
      }

      TagEditor _tagEditor;
      i18n::MessageCatalog _textCatalog;
      async::Runtime& _async;
      uimodel::LibraryEditing _editing;
      rt::NotificationService& _notifications;
      TagEditController* _tagEditController;
      std::optional<uimodel::TrackAuthoringSession> _optTagEditSession;
      std::uint64_t _tagEditSessionGeneration = 0;
      std::vector<TrackId> _currentTrackIds;
      sigc::scoped_connection _scopeConn;
      async::LifetimeScope _tasks;
    };
  } // namespace

  void registerTrackTagEditorComponent(ComponentRegistry& registry,
                                       async::Runtime& asyncRuntime,
                                       uimodel::LibraryEditing editing,
                                       rt::NotificationService& notifications,
                                       rt::TextOrderingPolicy const* textOrderingPolicy,
                                       TagEditController* tagEditController,
                                       i18n::MessageCatalog const& textCatalog)
  {
    registry.registerComponent(
      {
        .id = "track.tagEditor",
        .displayName = "Tag Editor",
        .category = ComponentCategory::Track,
        .minChildren = 0,
        .optMaxChildren = 0,
      },
      [&asyncRuntime, editing, &notifications, textOrderingPolicy, tagEditController, textCatalog](
        LayoutBuildContext const& ctx, LayoutNode const& node)
      {
        return std::make_unique<TrackTagEditorComponent>(
          asyncRuntime, editing, notifications, textOrderingPolicy, tagEditController, textCatalog, ctx, node);
      });
  }
} // namespace ao::gtk::layout
