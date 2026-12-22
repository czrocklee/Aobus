// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "linux-gtk/common/MainContextCallbackScope.h"
#include "linux-gtk/preference/ShortcutEditorWidget.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/AppState.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/preference/PreferencesEditorModel.h>

#include <gtkmm/box.h>
#include <gtkmm/comboboxtext.h>
#include <gtkmm/enums.h>
#include <gtkmm/label.h>
#include <gtkmm/menubutton.h>
#include <gtkmm/popover.h>
#include <gtkmm/stack.h>
#include <gtkmm/stacksidebar.h>
#include <gtkmm/window.h>
#include <sigc++/connection.h>
#include <sigc++/scoped_connection.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ao::uimodel
{
  class LayoutSchema;
  class OutputDeviceViewModel;
}
namespace ao::rt
{
  class PlaybackService;
}

namespace ao::gtk
{
  class AppDialog;
  class OutputDevicePopover;

  class PreferencesWindow final : public Gtk::Window
  {
  public:
    struct Callbacks final
    {
      std::function<void()> onEditLayout{};
      std::function<void()> onResetRuntimeLayoutState{};
      std::function<void()> onSaveCurrentPanelSizesAsLayoutDefaults{};
      /// Persists synchronously for every preference change. Must return before this window
      /// is dismissed, rebound or destroyed, including through nested main-context iteration.
      uimodel::PreferencesEditorModel::PersistCallback onPersistPreferences{};
      uimodel::PreferencesEditorModel::ThemeApplyCallback onApplyTheme{};
      /// Persists a Keyboard-page shortcut candidate and publishes it as live accelerators on success.
      /// Used for every accepted edit and Retry for this window's lifetime, including a Retry after
      /// reopening for another target, so it must resolve its target when it runs rather than
      /// capture the window that was active when Preferences was created.
      ShortcutEditorWidget::ChangedCallback onCommitShortcuts{};
    };

    PreferencesWindow(i18n::MessageCatalog textCatalog, Callbacks callbacks);
    ~PreferencesWindow() override;

    PreferencesWindow(PreferencesWindow const&) = delete;
    PreferencesWindow& operator=(PreferencesWindow const&) = delete;
    PreferencesWindow(PreferencesWindow&&) = delete;
    PreferencesWindow& operator=(PreferencesWindow&&) = delete;

    /// Rebuilds the Keyboard page from @p schema and @p keymap; edits commit through
    /// Callbacks::onCommitShortcuts. While the existing editor holds a failed save candidate, this
    /// intentionally postpones the whole data refresh and keeps that editor, so reopening
    /// Preferences never discards the candidate. The next refresh after Retry or Discard applies.
    void refreshKeyboardPage(uimodel::LayoutSchema const& schema, uimodel::KeymapModel keymap);
    void refreshPreferences(rt::AppPrefsState prefs,
                            rt::PlaybackService* playback,
                            Gtk::Window* targetWindow = nullptr);

    bool hasPage(std::string_view name) const;
    std::string selectedThemeId() const { return _themeCombo.get_active_id(); }
    void setSelectedThemeId(std::string_view themeId);
    std::string selectedLayoutPresetId() const { return _layoutPresetCombo.get_active_id(); }
    void setSelectedLayoutPresetId(std::string_view presetId);
    std::string outputDeviceLabelText() const { return _outputDeviceLabel.get_text(); }
    bool hasOutputSelector() const;
    Gtk::Popover* outputSelector() { return _outputDeviceButton.get_popover(); }
    Gtk::Popover const* outputSelector() const { return _outputDeviceButton.get_popover(); }

  private:
    Gtk::Box& addPage(std::string_view name, std::string_view title);
    void buildAppearancePage();
    void buildPlaybackPage();
    void buildLayoutPage();
    void dismiss();
    void promptPendingShortcutClose();
    void retirePendingClosePrompt();
    void clearWindowScopedState();
    void clearKeyboardPage();
    void handleLayoutPresetChanged();
    void handleThemeChanged();
    void rebuildOutputSelector(rt::PlaybackService* playback, Gtk::Window* targetWindow);

    Callbacks _callbacks;
    i18n::MessageCatalog _textCatalog;
    std::unique_ptr<uimodel::PreferencesEditorModel> _modelPtr;
    sigc::scoped_connection _targetHideConn;
    sigc::connection _themeComboConn;
    sigc::connection _layoutPresetComboConn;

    static constexpr int kPageSpacing = 12;

    Gtk::Box _root{Gtk::Orientation::HORIZONTAL, 0};
    Gtk::StackSidebar _sidebar;
    Gtk::Stack _stack;

    Gtk::Box _generalPage{Gtk::Orientation::VERTICAL, kPageSpacing};
    Gtk::Box _appearancePage{Gtk::Orientation::VERTICAL, kPageSpacing};
    Gtk::Box _playbackPage{Gtk::Orientation::VERTICAL, kPageSpacing};
    Gtk::Box _layoutPage{Gtk::Orientation::VERTICAL, kPageSpacing};
    Gtk::Box _keyboardPage{Gtk::Orientation::VERTICAL, kPageSpacing};
    Gtk::ComboBoxText _themeCombo;
    Gtk::ComboBoxText _layoutPresetCombo;
    Gtk::MenuButton _outputDeviceButton;
    Gtk::Label _outputDeviceLabel;
    std::unique_ptr<ShortcutEditorWidget> _shortcutEditorPtr;
    std::unique_ptr<uimodel::OutputDeviceViewModel> _outputDeviceViewModelPtr;
    std::unique_ptr<OutputDevicePopover> _outputSelectorPtr;
    std::uint64_t _outputBindingGeneration = 0;
    std::vector<std::unique_ptr<OutputDevicePopover>> _retiredOutputSelectorPtrs;
    sigc::scoped_connection _outputSelectorRetirementConn;
    /// The live pending-shortcut close prompt, so a second close reuses it and dismiss() retires it.
    AppDialog* _pendingClosePrompt = nullptr;
    /// Invalidates responses retained by a prompt that has been retired or replaced.
    std::uint64_t _pendingClosePromptGeneration = 0;
    MainContextCallbackScope _callbackScope;
  };
} // namespace ao::gtk
