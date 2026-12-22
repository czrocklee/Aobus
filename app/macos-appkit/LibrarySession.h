// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "macos-appkit/DesktopViewState.h"
#include "macos-appkit/LibraryEditorModel.h"
#include "macos-appkit/PlaybackSeekIntent.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationIds.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/uimodel/library/track/TrackDisplayIndex.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ao::rt
{
  struct LibraryChangeSet;
}

namespace ao::systemmedia
{
  class MediaPlayerAdapter;
}

namespace ao::appkit
{
  class LibraryBrowserModel;

  enum class DesktopInvalidation : std::uint8_t
  {
    Library,
    Playback,
    Activity,
    Editor,
  };

  class [[nodiscard]] LibrarySession final
  {
  public:
    using AudioProviderFactory = decltype(&audio::createPlatformBackendProviders);

    /// The optional command-binding hook runs once after successful initialization and is not retained.
    /// The command borrow expires when the session closes.
    static Result<std::unique_ptr<LibrarySession>> create(
      std::filesystem::path const& root,
      std::filesystem::path const& stateRoot,
      bool restorePlayback,
      i18n::MessageCatalog catalog,
      std::function<void(DesktopInvalidation)> onInvalidated,
      AudioProviderFactory createProviders = audio::createPlatformBackendProviders,
      rt::AppRuntimeOwner::BindLibraryCommands bindLibraryCommands = {});
    ~LibrarySession();
    LibrarySession(LibrarySession const&) = delete;
    LibrarySession& operator=(LibrarySession const&) = delete;
    LibrarySession(LibrarySession&&) = delete;
    LibrarySession& operator=(LibrarySession&&) = delete;

    DesktopViewState const& state() const noexcept;
    std::chrono::milliseconds playbackElapsed() const;
    rt::AppRuntime& runtime() const noexcept;
    LibraryEditorModel& editor() const noexcept;
    i18n::MessageCatalog const& catalog() const noexcept;
    systemmedia::MediaPlayerAdapter& mediaPlayer() const noexcept;
    LibraryBrowserModel& browser() noexcept;
    uimodel::TrackDisplayIndex const& displayIndex() const noexcept;
    rt::TrackRow const* rowAt(std::size_t displayIndex);
    std::vector<TrackId> selection() const;
    std::optional<std::size_t> displayIndexOf(TrackId trackId) const;
    void select(std::vector<TrackId> ids);
    void navigate(ListId listId) const;
    Result<> setPresentation(std::optional<rt::TrackPresetId> const& optPresetId) const;
    void filter(std::string const& text);
    void play(TrackId trackId);
    void execute(uimodel::PlaybackCommand command);
    void seek(PlaybackSeekIntent const& intent);
    void setVolume(float volume);
    void selectOutput(audio::OutputDeviceSelection const& selection);
    std::optional<std::chrono::steady_clock::duration> refreshActivity();
    void dismissActivity();
    void hideActivityNotification(rt::NotificationId id);
    void rescan();
    void checkpoint() const;
    void sealMediaPlayerAdmission() noexcept;
    bool canClose() const noexcept;
    void close() noexcept;

  private:
    friend class LibraryBrowserModel;

    LibrarySession(i18n::MessageCatalog catalog, std::function<void(DesktopInvalidation)> onInvalidated);
    Result<> initialize(std::filesystem::path const& root,
                        std::filesystem::path const& stateRoot,
                        bool restorePlayback,
                        AudioProviderFactory createProviders);
    void onLibraryChanged(rt::LibraryChangeSet const& changeSet);
    void bindProjection();
    void rebuildRows();
    void refreshSelection();
    void updateSelection(std::vector<TrackId> ids);
    void refreshSelectedCover();
    void reportPlaybackFailure(Error const& error) const;
    struct Storage;
    std::unique_ptr<Storage> _storagePtr;
  };
} // namespace ao::appkit
