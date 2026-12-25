// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/LibraryTransferCoordinator.h"

#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/async/LifetimeScope.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/LibraryImportPlan.h>
#include <ao/rt/library/LibraryJobs.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/uimodel/library/presentation/LibraryTransferPresentation.h>
#include <ao/winui/CallbackAdmissionGate.h>
#include <ao/winui/WinUiErrorBoundary.h>
#include <ao/winui/library/LibraryTransferAdapter.h>

// Asio can introduce the Win32 macro before the XAML projections are parsed.
#pragma push_macro("GetCurrentTime")
#undef GetCurrentTime
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.h>
#pragma pop_macro("GetCurrentTime")
#include <winrt/Microsoft.UI.h>
#include <winrt/Microsoft.Windows.Storage.Pickers.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/base.h>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

namespace ao::winui
{
  namespace
  {
    using namespace winrt::Microsoft::UI::Xaml;
    using namespace winrt::Microsoft::UI::Xaml::Controls;
    using namespace winrt::Microsoft::Windows::Storage::Pickers;

    constexpr double kDialogMinWidth = 520.0;
    constexpr double kDialogSpacing = 12.0;

    TextBlock wrappedText(std::string_view const value)
    {
      auto text = TextBlock{};
      text.Text(winrt::to_hstring(value));
      text.TextWrapping(TextWrapping::Wrap);
      return text;
    }

    std::string hresultMessage(winrt::hresult_error const& error)
    {
      auto const message = winrt::to_string(error.message());
      return message.empty() ? "Windows reported an unknown error" : message;
    }

    void completeFireAndForgetException(std::exception_ptr const& exceptionPtr, std::string_view const context) noexcept
    {
      if (!exceptionPtr || async::isOperationCancelled(exceptionPtr))
      {
        return;
      }

      AO_FATAL_EXCEPTION(exceptionPtr, context);
    }

    template<typename ResultType, typename Finish>
    async::Task<void> finishOnCallbackExecutorAsync(async::Runtime* const runtime,
                                                    CallbackAdmissionGate::Token token,
                                                    async::Task<ResultType> submission,
                                                    Finish finish,
                                                    std::stop_token const stopToken)
    {
      auto res = co_await std::move(submission);
      co_await runtime->resumeOnCallbackExecutorAsync(stopToken);

      if (token.accepts())
      {
        std::invoke(std::move(finish), std::move(res));
      }
    }
  } // namespace

  struct LibraryTransferCoordinator::Impl final
  {
    explicit Impl(LibraryTransferCoordinatorConfig config)
      : xamlRoot{std::move(config.xamlRoot)}
      , windowId{config.windowId}
      , asyncRuntime{config.asyncRuntime}
      , jobs{config.jobs}
      , notifications{config.notifications}
      , textCatalog{std::move(config.textCatalog)}
      , reportStatus{std::move(config.reportStatus)}
    {
    }

    void importLibrary()
    {
      if (!tryBeginWorkflow())
      {
        return;
      }

      auto const root = xamlRoot ? xamlRoot() : XamlRoot{nullptr};

      if (!root)
      {
        finishWorkflow();
        return;
      }

      dialog = ContentDialog{};
      dialog.XamlRoot(root);
      dialog.MinWidth(kDialogMinWidth);
      dialog.Title(winrt::box_value(
        winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibrarySelectImportMode))));
      dialog.PrimaryButtonText(winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryNext)));
      dialog.CloseButtonText(winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::CommonCancel)));
      dialog.DefaultButton(ContentDialogButton::Primary);

      auto const content = StackPanel{};
      content.Spacing(kDialogSpacing);
      content.Children().Append(
        wrappedText(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryChooseImportMode)));
      modeInput = ComboBox{};
      modeInput.HorizontalAlignment(HorizontalAlignment::Stretch);
      modeInput.Items().Append(winrt::box_value(
        winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryImportModeMerge))));
      modeInput.Items().Append(winrt::box_value(
        winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryImportModeRestore))));
      modeInput.SelectedIndex(0);
      content.Children().Append(modeInput);
      dialog.Content(content);
      showImportModeDialog();
    }

    void exportLibrary()
    {
      if (!tryBeginWorkflow())
      {
        return;
      }

      auto const root = xamlRoot ? xamlRoot() : XamlRoot{nullptr};

      if (!root)
      {
        finishWorkflow();
        return;
      }

      dialog = ContentDialog{};
      dialog.XamlRoot(root);
      dialog.MinWidth(kDialogMinWidth);
      dialog.Title(winrt::box_value(
        winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibrarySelectExportMode))));
      dialog.PrimaryButtonText(winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryNext)));
      dialog.CloseButtonText(winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::CommonCancel)));
      dialog.DefaultButton(ContentDialogButton::Primary);

      auto const content = StackPanel{};
      content.Spacing(kDialogSpacing);
      content.Children().Append(
        wrappedText(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryChooseBackupContents)));
      modeInput = ComboBox{};
      modeInput.Header(
        winrt::box_value(winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryInclude))));
      modeInput.HorizontalAlignment(HorizontalAlignment::Stretch);

      for (auto const& option : uimodel::kLibraryExportOptions)
      {
        modeInput.Items().Append(
          winrt::box_value(winrt::to_hstring(i18n::requiredText(textCatalog, option.messageId))));
      }

      modeInput.SelectedIndex(static_cast<std::int32_t>(uimodel::kLibraryExportDefaultIndex));
      content.Children().Append(modeInput);
      dialog.Content(content);
      showExportModeDialog();
    }

    bool tryBeginWorkflow() noexcept
    {
      if (retired || workflowActive)
      {
        return false;
      }

      workflowActive = true;
      return true;
    }

    winrt::fire_and_forget showImportModeDialog()
    {
      auto const token = ownerCallbackGate.token();
      auto exceptionPtr = std::exception_ptr{};

      try
      {
        auto const operation = dialog.ShowAsync();
        dialogOperation = operation;
        auto const result = co_await operation;

        if (!token.accepts())
        {
          co_return;
        }

        auto const selection = modeInput ? modeInput.SelectedIndex() : -1;
        clearDialog();

        if (result != ContentDialogResult::Primary)
        {
          finishWorkflow();
          co_return;
        }

        auto const optMode = libraryImportModeForSelection(selection);

        if (!optMode)
        {
          finishWorkflow();
          co_return;
        }

        pickImportFile(*optMode);
      }
      catch (winrt::hresult_error const& error)
      {
        if (token.accepts())
        {
          reportNativeFailure(
            i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryImportYaml), hresultMessage(error));
        }
      }
      catch (...)
      {
        exceptionPtr = std::current_exception();
      }

      completeFireAndForgetException(exceptionPtr, "WinUI library import-mode dialog");
    }

    winrt::fire_and_forget showExportModeDialog()
    {
      auto const token = ownerCallbackGate.token();
      auto exceptionPtr = std::exception_ptr{};

      try
      {
        auto const operation = dialog.ShowAsync();
        dialogOperation = operation;
        auto const result = co_await operation;

        if (!token.accepts())
        {
          co_return;
        }

        auto const selection = modeInput ? modeInput.SelectedIndex() : -1;
        clearDialog();

        if (result != ContentDialogResult::Primary)
        {
          finishWorkflow();
          co_return;
        }

        auto const optMode = libraryExportModeForSelection(selection);

        if (!optMode)
        {
          finishWorkflow();
          co_return;
        }

        pickExportFile(*optMode);
      }
      catch (winrt::hresult_error const& error)
      {
        if (token.accepts())
        {
          reportNativeFailure(
            i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryExportYaml), hresultMessage(error));
        }
      }
      catch (...)
      {
        exceptionPtr = std::current_exception();
      }

      completeFireAndForgetException(exceptionPtr, "WinUI library export-mode dialog");
    }

    winrt::fire_and_forget pickImportFile(rt::ImportMode const mode)
    {
      auto const token = ownerCallbackGate.token();
      auto exceptionPtr = std::exception_ptr{};

      try
      {
        auto const picker = FileOpenPicker{windowId};
        picker.SuggestedStartLocation(PickerLocationId::DocumentsLibrary);
        picker.CommitButtonText(
          winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryImportYaml)));
        picker.FileTypeFilter().Append(L".yaml");
        picker.FileTypeFilter().Append(L".yml");
        auto const operation = picker.PickSingleFileAsync();
        pickerOperation = operation;
        auto const result = co_await operation;

        if (!token.accepts())
        {
          co_return;
        }

        pickerOperation = nullptr;

        if (!result)
        {
          finishWorkflow();
          co_return;
        }

        startImportPreview(std::filesystem::path{result.Path().c_str()}, mode);
      }
      catch (winrt::hresult_error const& error)
      {
        if (token.accepts())
        {
          reportNativeFailure(
            i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryCouldNotSelectBackup), hresultMessage(error));
        }
      }
      catch (...)
      {
        exceptionPtr = std::current_exception();
      }

      completeFireAndForgetException(exceptionPtr, "WinUI library import file picker");
    }

    winrt::fire_and_forget pickExportFile(rt::ExportMode const mode)
    {
      auto const token = ownerCallbackGate.token();
      auto exceptionPtr = std::exception_ptr{};

      try
      {
        auto const picker = FileSavePicker{windowId};
        picker.SuggestedStartLocation(PickerLocationId::DocumentsLibrary);
        picker.CommitButtonText(
          winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryExportYaml)));
        auto const extensions = winrt::single_threaded_vector<winrt::hstring>();
        extensions.Append(L".yaml");
        extensions.Append(L".yml");
        picker.FileTypeChoices().Insert(
          winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryYamlFiles)), extensions);
        picker.DefaultFileExtension(L".yaml");
        picker.SuggestedFileName(L"aobus-library-backup");
        auto const operation = picker.PickSaveFileAsync();
        pickerOperation = operation;
        auto const result = co_await operation;

        if (!token.accepts())
        {
          co_return;
        }

        pickerOperation = nullptr;

        if (!result)
        {
          finishWorkflow();
          co_return;
        }

        startExport(std::filesystem::path{result.Path().c_str()}, mode);
      }
      catch (winrt::hresult_error const& error)
      {
        if (token.accepts())
        {
          reportNativeFailure(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryCouldNotSelectExportFile),
                              hresultMessage(error));
        }
      }
      catch (...)
      {
        exceptionPtr = std::current_exception();
      }

      completeFireAndForgetException(exceptionPtr, "WinUI library export file picker");
    }

    void startExport(std::filesystem::path path, rt::ExportMode const mode)
    {
      auto const token = ownerCallbackGate.token();
      asyncRuntime.spawnWithLifetime(
        tasks,
        [runtime = &asyncRuntime,
         service = &jobs,
         token,
         path = std::move(path),
         mode,
         finish = [this](Result<> res) { finishExport(std::move(res)); }](std::stop_token const stopToken) mutable
        {
          return finishOnCallbackExecutorAsync(runtime,
                                               token,
                                               service->exportLibraryAsync(std::move(path), mode, stopToken),
                                               std::move(finish),
                                               stopToken);
        },
        "Windows library export");
    }

    void startImportPreview(std::filesystem::path path, rt::ImportMode const mode)
    {
      auto const token = ownerCallbackGate.token();
      asyncRuntime.spawnWithLifetime(
        tasks,
        [runtime = &asyncRuntime,
         service = &jobs,
         token,
         path = std::move(path),
         mode,
         finish = [this, mode](Result<rt::LibraryImportPlan> res)
         { finishImportPreview(mode, std::move(res)); }](std::stop_token const stopToken) mutable
        {
          return finishOnCallbackExecutorAsync(runtime,
                                               token,
                                               service->prepareLibraryImportAsync(std::move(path), mode, stopToken),
                                               std::move(finish),
                                               stopToken);
        },
        "Windows library import preview");
    }

    void finishImportPreview(rt::ImportMode const mode, Result<rt::LibraryImportPlan> res)
    {
      if (!res)
      {
        reportTransferFailure(true, res.error());
        return;
      }

      if (!needsLibraryImportDestructiveConfirmation(mode))
      {
        startImportApply(std::move(*res));
        return;
      }

      auto const presentation = uimodel::libraryRestorePresentation(textCatalog, res->report());
      optPendingImportPlan.emplace(std::move(*res));
      auto const root = xamlRoot ? xamlRoot() : XamlRoot{nullptr};

      if (!root)
      {
        finishWorkflow();
        return;
      }

      dialog = ContentDialog{};
      dialog.XamlRoot(root);
      dialog.MinWidth(kDialogMinWidth);
      dialog.Title(winrt::box_value(winrt::to_hstring(presentation.title)));
      dialog.PrimaryButtonText(winrt::to_hstring(presentation.action));
      dialog.CloseButtonText(winrt::to_hstring(i18n::requiredText(textCatalog, i18n::SharedMessageId::CommonCancel)));
      dialog.DefaultButton(ContentDialogButton::Close);
      dialog.Content(wrappedText(presentation.message));
      showRestoreConfirmation();
    }

    winrt::fire_and_forget showRestoreConfirmation()
    {
      auto const token = ownerCallbackGate.token();
      auto exceptionPtr = std::exception_ptr{};

      try
      {
        auto const operation = dialog.ShowAsync();
        dialogOperation = operation;
        auto const result = co_await operation;

        if (!token.accepts())
        {
          co_return;
        }

        clearDialog();

        if (result != ContentDialogResult::Primary || !optPendingImportPlan)
        {
          finishWorkflow();
          co_return;
        }

        auto plan = std::move(*optPendingImportPlan);
        optPendingImportPlan.reset();
        startImportApply(std::move(plan));
      }
      catch (winrt::hresult_error const& error)
      {
        if (token.accepts())
        {
          reportNativeFailure(
            i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryConfirmRestore), hresultMessage(error));
        }
      }
      catch (...)
      {
        exceptionPtr = std::current_exception();
      }

      completeFireAndForgetException(exceptionPtr, "WinUI library restore-confirmation dialog");
    }

    void startImportApply(rt::LibraryImportPlan plan)
    {
      auto const token = ownerCallbackGate.token();
      asyncRuntime.spawnWithLifetime(
        tasks,
        [runtime = &asyncRuntime,
         service = &jobs,
         token,
         plan = std::move(plan),
         finish = [this](Result<rt::ImportReport> res)
         { finishImportApply(std::move(res)); }](std::stop_token const stopToken) mutable
        {
          return finishOnCallbackExecutorAsync(runtime,
                                               token,
                                               service->applyLibraryImportPlanAsync(std::move(plan), stopToken),
                                               std::move(finish),
                                               stopToken);
        },
        "Windows library import");
    }

    void finishExport(Result<> res)
    {
      if (!res)
      {
        reportTransferFailure(false, res.error());
        return;
      }

      reportSuccess(i18n::SharedMessageId::LibraryExported);
      finishWorkflow();
    }

    void finishImportApply(Result<rt::ImportReport> res)
    {
      if (!res)
      {
        reportTransferFailure(true, res.error());
        return;
      }

      reportSuccess(i18n::SharedMessageId::LibraryImported);
      finishWorkflow();
    }

    void reportSuccess(i18n::SharedMessageId const id)
    {
      auto message = std::string{i18n::requiredText(textCatalog, id)};
      notifications.post(rt::NotificationSeverity::Info, message, rt::NotificationLifetime::transient());

      if (reportStatus)
      {
        reportStatus(std::move(message));
      }
    }

    void reportTransferFailure(bool const importing, Error const& error)
    {
      APP_LOG_ERROR("Library {} failed: code={}, message={}, location={}:{}",
                    importing ? "import" : "export",
                    static_cast<int>(error.code),
                    error.message,
                    error.location.file_name(),
                    error.location.line());
      auto const message = i18n::requiredFormat(
        textCatalog,
        importing ? i18n::SharedMessageId::LibraryImportFailed : i18n::SharedMessageId::LibraryExportFailed,
        {{"error", error.message}});
      notifications.post(rt::NotificationSeverity::Error, message, rt::NotificationLifetime::history());

      if (reportStatus)
      {
        reportStatus(message);
      }

      finishWorkflow();
    }

    void reportNativeFailure(std::string_view const operation, std::string detail)
    {
      APP_LOG_ERROR("Windows library file selection failed: {}: {}", operation, detail);
      auto const message = i18n::requiredFormat(
        textCatalog, i18n::SharedMessageId::LibraryFileSelectionError, {{"operation", operation}, {"message", detail}});
      notifications.post(rt::NotificationSeverity::Error, message, rt::NotificationLifetime::history());

      if (reportStatus)
      {
        reportStatus(message);
      }

      finishWorkflow();
    }

    void clearDialog() noexcept
    {
      dialogOperation = nullptr;
      modeInput = nullptr;
      dialog = nullptr;
    }

    void finishWorkflow() noexcept
    {
      optPendingImportPlan.reset();
      pickerOperation = nullptr;
      clearDialog();
      workflowActive = false;
    }

    void retire() noexcept
    {
      if (retired)
      {
        return;
      }

      retired = true;
      ownerCallbackGate.retire();
      tasks.cancelAll();

      if (pickerOperation)
      {
        // Callback admission is already closed, so native cancellation is
        // presentation-only cleanup rather than an operation invariant.
        runOptionalWinRt("cancelling the WinUI library file picker", [this] { pickerOperation.Cancel(); });
      }

      if (dialog)
      {
        runOptionalWinRt("hiding the WinUI library transfer dialog", [this] { dialog.Hide(); });
      }

      finishWorkflow();
    }

    std::function<XamlRoot()> xamlRoot;
    winrt::Microsoft::UI::WindowId windowId{};
    async::Runtime& asyncRuntime;
    rt::LibraryJobs& jobs;
    rt::NotificationService& notifications;
    i18n::MessageCatalog textCatalog;
    std::function<void(std::string)> reportStatus;
    async::LifetimeScope tasks;
    CallbackAdmissionGate ownerCallbackGate;
    ContentDialog dialog{nullptr};
    ComboBox modeInput{nullptr};
    winrt::Windows::Foundation::IAsyncOperation<ContentDialogResult> dialogOperation{nullptr};
    winrt::Windows::Foundation::IAsyncOperation<PickFileResult> pickerOperation{nullptr};
    std::optional<rt::LibraryImportPlan> optPendingImportPlan{};
    bool workflowActive = false;
    bool retired = false;
  };

  LibraryTransferCoordinator::LibraryTransferCoordinator(LibraryTransferCoordinatorConfig config)
    : _implPtr{std::make_unique<Impl>(std::move(config))}
  {
  }

  LibraryTransferCoordinator::~LibraryTransferCoordinator()
  {
    retire();
  }

  void LibraryTransferCoordinator::importLibrary()
  {
    _implPtr->importLibrary();
  }

  void LibraryTransferCoordinator::exportLibrary()
  {
    _implPtr->exportLibrary();
  }

  bool LibraryTransferCoordinator::isActive() const noexcept
  {
    return _implPtr->workflowActive;
  }

  void LibraryTransferCoordinator::retire() noexcept
  {
    if (_implPtr)
    {
      _implPtr->retire();
    }
  }
} // namespace ao::winui
