// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>

#include "uimodel/status/activity/ActivityStatusFeedProjection.h"
#include <ao/async/Subscription.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/NotificationIds.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/LibraryJobs.h>
#include <ao/rt/library/LibraryTaskEvents.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace ao::uimodel
{
  namespace
  {
    std::chrono::steady_clock::time_point defaultActivityStatusNow()
    {
      return std::chrono::steady_clock::now();
    }

    bool isSameCompactPresentation(ActivityCompactState const& lhs, ActivityCompactState const& rhs)
    {
      return lhs.kind == rhs.kind && lhs.text == rhs.text && lhs.optProgressFraction == rhs.optProgressFraction &&
             lhs.dismissible == rhs.dismissible && lhs.hasDetails == rhs.hasDetails &&
             lhs.optAutoDismissTimeout == rhs.optAutoDismissTimeout;
    }
  } // namespace

  struct ActivityStatusViewModel::Impl final
  {
    rt::NotificationService& notifications;
    std::function<void(ActivityStatusViewState const&)> onRender;
    ActivityStatusClock clock;
    ActivityStatusFeedProjection feedProjection;
    std::optional<std::chrono::steady_clock::time_point> optAutoDismissDeadline{};
    std::optional<ActivityCompactState> optScheduledCompact{};

    async::Subscription feedUpdatedSub;
    async::Subscription libraryProgressSub;
    async::Subscription libraryProgressFinishedSub;

    Impl(rt::NotificationService& notificationService,
         i18n::MessageCatalog const& textCatalog,
         std::function<void(ActivityStatusViewState const&)> renderCallback,
         ActivityStatusViewModelOptions options)
      : notifications{notificationService}
      , onRender{std::move(renderCallback)}
      , clock{std::move(options.clock)}
      , feedProjection{textCatalog, notifications.feed()}
    {
      if (!clock)
      {
        clock = defaultActivityStatusNow;
      }

      feedUpdatedSub = notifications.onFeedUpdated(
        [this](rt::NotificationFeedUpdate const& update)
        {
          if (!update.feedPtr)
          {
            return;
          }

          feedProjection.handleFeedUpdated(update);
          publish();
        });

      if (options.libraryJobs != nullptr)
      {
        libraryProgressSub = options.libraryJobs->onProgress([this](rt::LibraryTaskProgressUpdated const& event)
                                                             { handleLibraryTaskProgress(event); });
        libraryProgressFinishedSub = options.libraryJobs->onProgressFinished(
          [this](rt::LibraryTaskProgressFinished const& event) { handleLibraryProgressFinished(event); });
      }

      syncAutoDismissDeadline();

      if (options.emitInitialState && onRender)
      {
        onRender(feedProjection.viewState());
      }
    }

    void publish()
    {
      syncAutoDismissDeadline();

      if (onRender)
      {
        onRender(feedProjection.viewState());
      }
    }

    void syncAutoDismissDeadline()
    {
      auto const& compact = feedProjection.viewState().compact;

      if (!compact.optAutoDismissTimeout)
      {
        optAutoDismissDeadline.reset();
        optScheduledCompact.reset();
        return;
      }

      if (optAutoDismissDeadline && optScheduledCompact && isSameCompactPresentation(*optScheduledCompact, compact))
      {
        return;
      }

      optScheduledCompact = compact;
      optAutoDismissDeadline = now() + *compact.optAutoDismissTimeout;
    }

    std::chrono::steady_clock::time_point now() const { return clock(); }

    void autoDismissCompact()
    {
      optAutoDismissDeadline.reset();
      feedProjection.autoDismissCompact(notifications.feed());
      publish();
    }

    void dismissCompact()
    {
      feedProjection.dismissCompact(notifications.feed());
      publish();
    }

    void hideDetailNotification(rt::NotificationId const id)
    {
      feedProjection.hideDetailNotification(id, notifications.feed());
      publish();
    }

    void handleLibraryTaskProgress(rt::LibraryTaskProgressUpdated const& event)
    {
      feedProjection.handleLibraryTaskProgress(event);
      publish();
    }

    void handleLibraryProgressFinished(rt::LibraryTaskProgressFinished const& event)
    {
      feedProjection.handleLibraryProgressFinished(event, notifications.feed());
      publish();
    }
  };

  ActivityStatusViewModel::ActivityStatusViewModel(rt::NotificationService& notifications,
                                                   i18n::MessageCatalog const& textCatalog,
                                                   std::function<void(ActivityStatusViewState const&)> onRender,
                                                   ActivityStatusViewModelOptions options)
    : _implPtr{std::make_unique<Impl>(notifications, textCatalog, std::move(onRender), std::move(options))}
  {
  }

  ActivityStatusViewModel::~ActivityStatusViewModel() = default;

  ActivityStatusViewState const& ActivityStatusViewModel::viewState() const noexcept
  {
    return _implPtr->feedProjection.viewState();
  }

  std::optional<std::chrono::steady_clock::duration> ActivityStatusViewModel::compactAutoDismissRemaining() const
  {
    if (!_implPtr->optAutoDismissDeadline)
    {
      return std::nullopt;
    }

    return std::max(std::chrono::steady_clock::duration::zero(), *_implPtr->optAutoDismissDeadline - _implPtr->now());
  }

  bool ActivityStatusViewModel::tryAutoDismissCompactIfDue()
  {
    if (!_implPtr->optAutoDismissDeadline || _implPtr->now() < *_implPtr->optAutoDismissDeadline)
    {
      return false;
    }

    autoDismissCompact();
    return true;
  }

  void ActivityStatusViewModel::autoDismissCompact()
  {
    _implPtr->autoDismissCompact();
  }

  void ActivityStatusViewModel::dismissCompact()
  {
    _implPtr->dismissCompact();
  }

  void ActivityStatusViewModel::hideDetailNotification(rt::NotificationId const id)
  {
    _implPtr->hideDetailNotification(id);
  }

  void ActivityStatusViewModel::setTextCatalog(i18n::MessageCatalog const& textCatalog)
  {
    _implPtr->feedProjection.setTextCatalog(textCatalog, _implPtr->notifications.feed());

    if (_implPtr->optScheduledCompact)
    {
      // Rewording the same notification preserves its existing dismissal deadline.
      _implPtr->optScheduledCompact->text = _implPtr->feedProjection.viewState().compact.text;
    }

    _implPtr->publish();
  }
} // namespace ao::uimodel
