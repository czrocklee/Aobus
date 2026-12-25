// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/status/activity/ActivityPresentationText.h>

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/LibraryTaskEvents.h>
#include <ao/rt/library/ScanPlan.h>
#include <ao/uimodel/library/task/LibraryScanOutcome.h>
#include <ao/utility/UnicodeText.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace ao::uimodel
{
  using i18n::MessageCatalog;
  using i18n::requiredFormat;
  using i18n::requiredText;
  using i18n::SharedMessageId;

  namespace
  {
    constexpr std::size_t kMaxScanCueIssues = 5;
    constexpr auto kScanMessageBytes = rt::NotificationFeedLimits::kDefaultMaxTextBytes;

    SharedMessageId completedScanMessageId(LibraryScanOutcome const& outcome)
    {
      if (auto const& summary = outcome.summary;
          summary.newCount != 0 || summary.changedCount != 0 || summary.movedCount != 0 || summary.missingCount != 0)
      {
        return SharedMessageId::LibraryScanComplete;
      }

      return SharedMessageId::LibraryScanUpToDate;
    }

    std::string scanChangeSummary(MessageCatalog const& catalog, LibraryScanOutcome const& outcome)
    {
      auto relinked = std::string{};

      if (outcome.relinkedCount > 0)
      {
        relinked = requiredFormat(catalog, SharedMessageId::LibraryScanRelinked, {{"count", outcome.relinkedCount}});
      }

      if (outcome.missingCount == 0)
      {
        return relinked;
      }

      auto missing = requiredFormat(catalog, SharedMessageId::LibraryScanMissing, {{"count", outcome.missingCount}});

      if (relinked.empty())
      {
        return missing;
      }

      return requiredFormat(
        catalog, SharedMessageId::LibraryScanChangesCombined, {{"relinked", relinked}, {"missing", missing}});
    }

    void appendScanCueIssue(std::string& message, MessageCatalog const& catalog, LibraryScanIssue const& issue)
    {
      auto const optMessageId = [&] -> std::optional<SharedMessageId>
      {
        switch (issue.cueDiagnostic)
        {
          case rt::ScanCueDiagnostic::None: return std::nullopt;
          case rt::ScanCueDiagnostic::InvalidEncoding: return SharedMessageId::LibraryScanCueInvalidEncoding;
          case rt::ScanCueDiagnostic::SheetUnreadableOrMalformed: return SharedMessageId::LibraryScanCueUnreadable;
          case rt::ScanCueDiagnostic::AmbiguousSheets: return SharedMessageId::LibraryScanCueAmbiguous;
          case rt::ScanCueDiagnostic::UnsupportedCarrier: return SharedMessageId::LibraryScanCueUnsupported;
          case rt::ScanCueDiagnostic::NoMatchingAudio: return SharedMessageId::LibraryScanCueNoMatchingAudio;
          case rt::ScanCueDiagnostic::WholeFileAlreadyImported: return SharedMessageId::LibraryScanCueWholeFile;
          case rt::ScanCueDiagnostic::SheetMissingForCarrier: return SharedMessageId::LibraryScanCueMissing;
          case rt::ScanCueDiagnostic::LayoutMismatch: return SharedMessageId::LibraryScanCueLayoutMismatch;
          case rt::ScanCueDiagnostic::CarrierFactsMismatch: return SharedMessageId::LibraryScanCueCarrierMismatch;
        }

        return std::nullopt;
      }();

      if (!optMessageId)
      {
        return;
      }

      message += '\n';
      message += requiredFormat(catalog, *optMessageId, {{"uri", issue.uri}});

      if ((issue.cueDiagnostic == rt::ScanCueDiagnostic::SheetUnreadableOrMalformed ||
           issue.cueDiagnostic == rt::ScanCueDiagnostic::LayoutMismatch) &&
          !issue.message.empty())
      {
        message += requiredFormat(catalog, SharedMessageId::LibraryScanCueDetail, {{"detail", issue.message}});
      }
      else if (issue.cueDiagnostic == rt::ScanCueDiagnostic::AmbiguousSheets && !issue.detail.empty())
      {
        message += requiredFormat(catalog, SharedMessageId::LibraryScanCueDetail, {{"detail", issue.detail}});
      }
    }

    std::string scanCueOmission(MessageCatalog const& catalog, std::size_t count)
    {
      return count == 0
               ? std::string{}
               : '\n' + requiredFormat(catalog, SharedMessageId::LibraryScanCueAdditionalIssues, {{"count", count}});
    }

    void boundScanVerdict(std::string& message, MessageCatalog const& catalog, std::size_t maxBytes)
    {
      if (message.size() <= maxBytes)
      {
        return;
      }

      auto prefixEndRes = utility::previousUtf8GraphemeBoundary(message, maxBytes);

      if (prefixEndRes && *prefixEndRes > 0)
      {
        message.resize(*prefixEndRes);
      }
      else
      {
        message = requiredFormat(catalog, SharedMessageId::LibraryScanFailed, {{"hasError", "no"}, {"error", ""}});
      }
    }

    void appendScanIssueSummary(std::string& message,
                                MessageCatalog const& catalog,
                                LibraryScanOutcome const& outcome,
                                std::string_view logNotice)
    {
      auto remaining = static_cast<std::size_t>(std::ranges::count_if(
        outcome.issues,
        [](LibraryScanIssue const& issue) { return issue.cueDiagnostic != rt::ScanCueDiagnostic::None; }));
      auto const reservedBytes =
        scanCueOmission(catalog, remaining).size() + (logNotice.empty() ? 0 : 1 + logNotice.size());
      AO_INVARIANT(reservedBytes < kScanMessageBytes, "The scan issue summary must leave room for its verdict");
      boundScanVerdict(message, catalog, kScanMessageBytes - reservedBytes);

      if (!logNotice.empty())
      {
        message += '\n';
        message += logNotice;
      }

      std::size_t included = 0;

      for (auto const& issue : outcome.issues)
      {
        if (issue.cueDiagnostic == rt::ScanCueDiagnostic::None)
        {
          continue;
        }

        if (included == kMaxScanCueIssues)
        {
          break;
        }

        auto line = std::string{};
        appendScanCueIssue(line, catalog, issue);

        if (auto const tail = scanCueOmission(catalog, remaining - 1);
            message.size() + line.size() + tail.size() > kScanMessageBytes)
        {
          break;
        }

        message += line;
        ++included;
        --remaining;
      }

      message += scanCueOmission(catalog, remaining);
    }
  } // namespace

  std::string notificationMessage(MessageCatalog const& catalog, rt::NotificationMessage const& message)
  {
    auto const* report = std::get_if<rt::NotificationReport>(&message);

    if (report == nullptr)
    {
      return std::get<std::string>(message);
    }

    auto const failureReason = report->detail.empty()
                                 ? std::string{requiredText(catalog, SharedMessageId::NotificationUnknownError)}
                                 : report->detail;
    auto const trackLabel = [&]
    {
      if (!report->subject.empty())
      {
        return report->subject;
      }

      if (report->trackId != kInvalidTrackId)
      {
        return requiredFormat(catalog, SharedMessageId::NotificationTrackLabel, {{"id", report->trackId.raw()}});
      }

      return std::string{requiredText(catalog, SharedMessageId::NotificationPlaybackSubject)};
    };

    switch (report->templateId)
    {
      case rt::NotificationReportTemplate::PlaybackTrackOpenFailed:
      {
        auto const track = trackLabel();
        return requiredFormat(
          catalog, SharedMessageId::NotificationTrackOpenFailed, {{"track", track}, {"reason", failureReason}});
      }
      case rt::NotificationReportTemplate::PlaybackDecodeFailed:
      {
        auto const track = trackLabel();
        return requiredFormat(
          catalog, SharedMessageId::NotificationDecodeFailed, {{"track", track}, {"reason", failureReason}});
      }
      case rt::NotificationReportTemplate::PlaybackRouteActivationFailed:
        return requiredFormat(catalog, SharedMessageId::NotificationRouteActivationFailed, {{"reason", failureReason}});
      case rt::NotificationReportTemplate::PlaybackDeviceLost:
        return requiredFormat(catalog, SharedMessageId::NotificationDeviceLost, {{"reason", failureReason}});
      case rt::NotificationReportTemplate::PlaybackSequenceFinished:
        return std::string{requiredText(catalog, SharedMessageId::NotificationSequenceFinished)};
      case rt::NotificationReportTemplate::PlaybackTracksSkipped:
        return requiredFormat(catalog, SharedMessageId::NotificationTracksSkipped, {{"count", report->count}});
      case rt::NotificationReportTemplate::PlaybackStoppedAfterFailures:
        return requiredFormat(catalog, SharedMessageId::NotificationStoppedAfterFailures, {{"count", report->count}});
      case rt::NotificationReportTemplate::PlaybackStoppedForTrack:
        return requiredFormat(catalog,
                              SharedMessageId::NotificationStoppedForTrack,
                              {
                                {"hasSubject", report->subject.empty() ? "no" : "yes"},
                                {"hasDetail", report->detail.empty() ? "no" : "yes"},
                                {"subject", report->subject},
                                {"detail", report->detail},
                              });
    }

    return std::string{requiredText(catalog, SharedMessageId::NotificationFallback)};
  }

  std::string notificationGroupMessage(MessageCatalog const& catalog,
                                       rt::NotificationSeverity const severity,
                                       std::size_t const count)
  {
    auto messageId = SharedMessageId::NotificationGroupedInfo;

    switch (severity)
    {
      case rt::NotificationSeverity::Info: messageId = SharedMessageId::NotificationGroupedInfo; break;
      case rt::NotificationSeverity::Warning: messageId = SharedMessageId::NotificationGroupedWarning; break;
      case rt::NotificationSeverity::Error: messageId = SharedMessageId::NotificationGroupedError; break;
    }

    return requiredFormat(catalog, messageId, {{"count", count}});
  }

  std::string libraryTaskProgressDetail(MessageCatalog const& catalog,
                                        rt::LibraryTaskProgressKind const kind,
                                        std::string_view const subject)
  {
    auto activityId = SharedMessageId::LibraryTaskScanning;

    switch (kind)
    {
      case rt::LibraryTaskProgressKind::Scanning: activityId = SharedMessageId::LibraryTaskScanning; break;
      case rt::LibraryTaskProgressKind::Updating: activityId = SharedMessageId::LibraryTaskUpdating; break;
      case rt::LibraryTaskProgressKind::Fingerprinting: activityId = SharedMessageId::LibraryTaskFingerprinting; break;
      case rt::LibraryTaskProgressKind::IndexingAudioIdentity:
        activityId = SharedMessageId::LibraryTaskIndexingAudioIdentity;
        break;
      case rt::LibraryTaskProgressKind::PreparingImport:
        activityId = SharedMessageId::LibraryTaskPreparingImport;
        break;
      case rt::LibraryTaskProgressKind::Importing: activityId = SharedMessageId::LibraryTaskImporting; break;
      case rt::LibraryTaskProgressKind::Exporting: activityId = SharedMessageId::LibraryTaskExporting; break;
    }

    auto const activity = requiredText(catalog, activityId);
    return requiredFormat(
      catalog,
      SharedMessageId::LibraryTaskProgressDetail,
      {{"hasSubject", subject.empty() ? "no" : "yes"}, {"activity", activity}, {"subject", subject}});
  }

  std::string libraryTaskProgressCompact(MessageCatalog const& catalog,
                                         rt::LibraryTaskProgressKind const kind,
                                         std::string_view const subject)
  {
    switch (kind)
    {
      case rt::LibraryTaskProgressKind::Scanning:
        return std::string{requiredText(catalog, SharedMessageId::LibraryTaskScanningCompact)};
      case rt::LibraryTaskProgressKind::Updating:
        return std::string{requiredText(catalog, SharedMessageId::LibraryTaskUpdatingCompact)};
      case rt::LibraryTaskProgressKind::Fingerprinting:
      case rt::LibraryTaskProgressKind::IndexingAudioIdentity:
      case rt::LibraryTaskProgressKind::PreparingImport:
      case rt::LibraryTaskProgressKind::Importing:
      case rt::LibraryTaskProgressKind::Exporting: return libraryTaskProgressDetail(catalog, kind, subject);
    }

    return {};
  }

  std::string formatLibraryScanMessage(MessageCatalog const& catalog, LibraryScanOutcome const& outcome)
  {
    auto const hasLogOnlyNotice =
      std::ranges::any_of(outcome.issues,
                          [](LibraryScanIssue const& issue)
                          { return issue.isNotice && issue.cueDiagnostic == rt::ScanCueDiagnostic::None; });
    auto logNotice =
      hasLogOnlyNotice ? requiredText(catalog, SharedMessageId::LibraryScanNoticesNeedReview) : std::string_view{};

    auto message = [&] -> std::string
    {
      switch (outcome.verdict)
      {
        case LibraryScanVerdict::UpToDate:
          return std::string{requiredText(catalog, SharedMessageId::LibraryScanUpToDate)};
        case LibraryScanVerdict::Complete:
        case LibraryScanVerdict::NeedsReview:
        {
          if (auto changes = scanChangeSummary(catalog, outcome); !changes.empty())
          {
            return changes;
          }

          auto const messageId = completedScanMessageId(outcome);

          if (messageId == SharedMessageId::LibraryScanUpToDate && !logNotice.empty())
          {
            return std::string{std::exchange(logNotice, {})};
          }

          return std::string{requiredText(catalog, messageId)};
        }
        case LibraryScanVerdict::CompletedWithErrors:
        {
          auto const changes = scanChangeSummary(catalog, outcome);
          return requiredFormat(catalog,
                                SharedMessageId::LibraryScanCompletedWithErrors,
                                {{"hasChanges", changes.empty() ? "no" : "yes"}, {"changes", changes}});
        }
        case LibraryScanVerdict::Unreadable:
        {
          return requiredFormat(catalog, SharedMessageId::LibraryScanUnreadable, {{"count", outcome.failureCount}});
        }
        case LibraryScanVerdict::Failed:
        {
          auto const error = outcome.optError ? std::string_view{outcome.optError->message} : std::string_view{};
          return requiredFormat(catalog,
                                SharedMessageId::LibraryScanFailed,
                                {{"hasError", error.empty() ? "no" : "yes"}, {"error", error}});
        }
      }

      return requiredFormat(catalog, SharedMessageId::LibraryScanFailed, {{"hasError", "no"}, {"error", ""}});
    }();

    appendScanIssueSummary(message, catalog, outcome, logNotice);
    return message;
  }

  rt::NotificationRequest librarySwitchNotSavedNotification(MessageCatalog const& catalog, Error const& error)
  {
    return rt::NotificationRequest{
      .severity = rt::NotificationSeverity::Warning,
      .message = requiredFormat(catalog, SharedMessageId::LibrarySwitchNotSaved, {{"detail", error.message}}),
      .lifetime = rt::NotificationLifetime::history(),
    };
  }
} // namespace ao::uimodel
