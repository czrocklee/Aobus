// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "track/TrackCreditsEditorControl.h"
#include "track/TrackPropertiesCoordinator.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/library/Credits.h>
#include <ao/uimodel/library/detail/TrackCredits.h>
#include <ao/uimodel/library/property/TrackPropertiesFormModel.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/base.h>

#include <bitset>
#include <cstddef>
#include <memory>
#include <string_view>
#include <tuple>

namespace ao::winui
{
  namespace
  {
    using namespace winrt::Microsoft::UI::Xaml;
    using namespace winrt::Microsoft::UI::Xaml::Controls;
    using i18n::SharedMessageId;
    using winrt::Windows::Foundation::IInspectable;

    Button textButton(std::string_view text)
    {
      auto button = Button{};
      auto const label = TextBlock{};
      label.Text(winrt::to_hstring(text));
      label.TextWrapping(TextWrapping::Wrap);
      button.Content(label);
      button.HorizontalAlignment(HorizontalAlignment::Stretch);
      return button;
    }
  } // namespace

  void TrackPropertiesCoordinator::buildCreditsSection(StackPanel const& content)
  {
    constexpr double kCreditsSectionSpacing = 8.0;
    _creditsPreview = StackPanel{};
    _creditsPreview.Spacing(kCreditsSectionSpacing);
    _creditsHost = StackPanel{};
    content.Children().Append(_creditsPreview);
    content.Children().Append(_creditsHost);
    refreshCreditsPreview();

    _discardClickRevokers.clear();
    _reloadButton = textButton(i18n::requiredText(_textCatalog, SharedMessageId::TrackPropertiesReload));
    _reloadButton.Visibility(Visibility::Collapsed);
    _discardClickRevokers.push_back(_reloadButton.Click(
      winrt::auto_revoke, [this](IInspectable const&, RoutedEventArgs const&) { requestDiscard(true); }));
    _discardPrompt = StackPanel{};
    _discardPrompt.Spacing(kCreditsSectionSpacing);
    _discardPrompt.Visibility(Visibility::Collapsed);
    auto const question = TextBlock{};
    question.Text(winrt::to_hstring(i18n::requiredText(_textCatalog, SharedMessageId::TrackPropertiesDiscardQuestion)));
    question.TextWrapping(TextWrapping::Wrap);
    _discardPrompt.Children().Append(question);
    auto const discard = textButton(i18n::requiredText(_textCatalog, SharedMessageId::CommonDiscardChanges));
    _discardClickRevokers.push_back(
      discard.Click(winrt::auto_revoke, [this](IInspectable const&, RoutedEventArgs const&) { confirmDiscard(); }));
    _discardPrompt.Children().Append(discard);
    auto const cancel = textButton(i18n::requiredText(_textCatalog, SharedMessageId::CommonKeepEditing));
    _discardClickRevokers.push_back(
      cancel.Click(winrt::auto_revoke, [this](IInspectable const&, RoutedEventArgs const&) { cancelDiscard(); }));
    _discardPrompt.Children().Append(cancel);
    content.Children().Append(_discardPrompt);
  }

  void TrackPropertiesCoordinator::refreshCreditsPreview()
  {
    _creditClickRevokers.clear();
    _creditsPreview.Children().Clear();
    auto const appendScope = [this](std::string_view label, std::bitset<library::kCreditKindCount> scope)
    {
      auto const button =
        textButton(i18n::requiredFormat(_textCatalog, SharedMessageId::TrackCreditsScope, {{"scope", label}}));
      _creditClickRevokers.push_back(button.Click(
        winrt::auto_revoke, [this, scope](IInspectable const&, RoutedEventArgs const&) { beginCreditsEdit(scope); }));
      _creditsPreview.Children().Append(button);
    };
    appendScope(
      i18n::requiredText(_textCatalog, SharedMessageId::TrackCreditsAllKinds), uimodel::allTrackCreditKinds());
    auto const sections = _formModel.creditSections();
    auto const rows = uimodel::formatTrackCreditDisplayRows(_textCatalog, sections);

    for (std::size_t kindIndex = 0; kindIndex < library::kCreditKindCount; ++kindIndex)
    {
      auto const kind = static_cast<library::CreditKind>(kindIndex);

      // The dialog has no show-empty mode, so an empty optional kind stays in the all-kind editor.
      if (!uimodel::shouldShowTrackCreditKind(kind, sections[kindIndex], /*showEmpty=*/false))
      {
        continue;
      }

      appendScope(uimodel::trackCreditKindLabel(_textCatalog, kind), uimodel::trackCreditScope(kind));

      for (auto const& row : rows)
      {
        if (row.kind != kind)
        {
          continue;
        }

        auto const name = TextBlock{};
        name.Text(winrt::to_hstring(row.name));
        name.TextWrapping(TextWrapping::Wrap);
        _creditsPreview.Children().Append(name);

        if (!row.role.empty())
        {
          auto const role = TextBlock{};
          role.Text(winrt::to_hstring(row.role));
          role.TextWrapping(TextWrapping::Wrap);
          _creditsPreview.Children().Append(role);
        }
      }
    }
  }

  void TrackPropertiesCoordinator::beginCreditsEdit(std::bitset<library::kCreditKindCount> const scope)
  {
    if (_sessionInvalid || !_optSession || !_optSession->isCurrent() ||
        _interactionState != InteractionState::Editing || _formModel.creditsEditor().isEditing())
    {
      return;
    }

    // Retire any hidden previous child's native callbacks before reusing the model.
    _creditsControlPtr.reset();
    _creditsHost.Children().Clear();

    if (auto beginRes = _formModel.beginCreditsEdit(scope); !beginRes)
    {
      updateDialogFeedback(beginRes.error().message);
      return;
    }

    _creditsControlPtr = std::make_unique<TrackCreditsEditorControl>(
      _formModel.creditsEditor(),
      _completion,
      _textCatalog,
      [this] { finishCreditsEdit(true); },
      [this] { finishCreditsEdit(false); });
    _creditsHost.Children().Append(_creditsControlPtr->element());
    _creditsHost.Visibility(Visibility::Visible);
    updateEditorEnabled();
    updateDialogFeedback();
  }

  void TrackPropertiesCoordinator::finishCreditsEdit(bool const accept)
  {
    if (accept)
    {
      if (_sessionInvalid || _interactionState != InteractionState::Editing)
      {
        return;
      }

      if (auto acceptedRes = _formModel.acceptCreditsEdit(); !acceptedRes)
      {
        updateDialogFeedback(acceptedRes.error().message);
        return;
      }
    }
    else
    {
      _formModel.cancelCreditsEdit();
    }

    // Keep the control alive until its native event callback has returned.
    _creditsHost.Visibility(Visibility::Collapsed);
    refreshCreditsPreview();
    updateEditorEnabled();
    updateDialogFeedback();
    std::ignore = _creditsPreview.Children().GetAt(0).as<Button>().Focus(FocusState::Programmatic);
  }

  void TrackPropertiesCoordinator::requestDiscard(bool const reload)
  {
    if (_interactionState != InteractionState::Editing)
    {
      return;
    }

    _reloadAfterDiscard = reload;
    _discardPrompt.Visibility(Visibility::Visible);
    updateEditorEnabled();
    updateDialogFeedback();
    std::ignore = _discardPrompt.Children().GetAt(1).as<Button>().Focus(FocusState::Programmatic);
  }

  void TrackPropertiesCoordinator::cancelDiscard()
  {
    _discardPrompt.Visibility(Visibility::Collapsed);
    updateEditorEnabled();
    updateDialogFeedback();
  }

  void TrackPropertiesCoordinator::confirmDiscard()
  {
    if (_interactionState != InteractionState::Editing)
    {
      return;
    }

    if (!_reloadAfterDiscard)
    {
      setInteractionState(InteractionState::Closing);
      _dialog.Hide();
      return;
    }

    // Only confirmed reload replaces the old binding and the complete parent draft.
    _creditsControlPtr.reset();
    _formModel.cancelCreditsEdit();

    auto const preparedRes = prepareSession();
    _sessionInvalid = !preparedRes;

    // Replace the discarded controls even if the requested tracks cannot be rebound.
    // Reuse the already-presented ContentDialog rather than nesting ShowAsync.
    buildDialogContent();

    if (!preparedRes)
    {
      _optFrozenError = preparedRes.error().message;
    }

    updateEditorEnabled();
    updateDialogFeedback();
  }
} // namespace ao::winui
