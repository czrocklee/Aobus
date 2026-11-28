// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "CueBinding.h"
#include "MediaTrack.h"
#include <ao/Error.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/library/AudioIdentity.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackStore.h>
#include <ao/media/file/File.h>
#include <ao/rt/library/ScanPlan.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace ao::library
{
  class MusicLibrary;
  class LibraryWrite;
  class TrackWriter;
  class WritableMusicLibrary;
  struct AudioIdentity;
}

namespace ao::rt
{
  /**
   * ScanApplyOperation - runs one ScanPlan application against the MusicLibrary database.
   *
   * This class focuses exclusively on reconciling the filesystem scan results
   * with the database state.
   */
  class ScanApplyOperation final
  {
  public:
    ScanApplyOperation(library::MusicLibrary& ml,
                       ScanPlan plan,
                       compat::MoveOnlyFunction<void(ScanApplyProgress const& progress)> progressCallback,
                       compat::MoveOnlyFunction<void(ScanFailure const& failure)> itemFailureCallback,
                       ScanApplyOptions options = {});

    ~ScanApplyOperation();

    ScanApplyOperation(ScanApplyOperation const&) = delete;
    ScanApplyOperation& operator=(ScanApplyOperation const&) = delete;
    ScanApplyOperation(ScanApplyOperation&&) = delete;
    ScanApplyOperation& operator=(ScanApplyOperation&&) = delete;

    // Offline composition: takes a new or prepared operation, acquires the
    // writable session, revalidates files, then opens the isolated transaction.
    // A writer conflict returns before revalidation and leaves the operation
    // prepared so it can be retried.
    Result<ScanApplyResult> run(std::stop_token stopToken = {});
    // Runtime composition prepares before submitting its background command,
    // then performs final filesystem revalidation during that command's active
    // pre-transaction turn. apply requires a write transaction with no staged
    // mutations and performs no filesystem reads or audio hashing.
    Result<ScanApplyResult> prepare(std::stop_token stopToken = {});
    Result<ScanApplyResult> revalidatePreparedFiles(std::stop_token stopToken = {});
    Result<ScanApplyResult> apply(library::LibraryWrite& write, std::stop_token stopToken = {});
    bool isCancelled() const noexcept;
    bool isReadyForMutation() const noexcept;
    bool shouldCommitTransaction() const noexcept;

  private:
    struct PreparedScanItem;
    struct InspectionPhase;
    struct SpellingAdmissions;

    enum class State : std::uint8_t
    {
      Created,
      Prepared,
      Revalidated,
      Applied,
      Terminal,
    };

    Result<> prepareItem(std::size_t itemIndex, InspectionPhase& phase);
    bool tryValidatePreparedBinding(std::size_t itemIndex, MediaTrack const& media, CueBinding const& binding);
    Result<> prepareCarrierMembers(std::size_t itemIndex,
                                   MediaTrack const& media,
                                   CueBinding const& binding,
                                   PreparedScanItem& prepared);
    Result<> validatePlan() const;
    void admitItemsAgainstDatabase(library::TrackWriter const& trackWriter, std::stop_token stopToken);
    SpellingAdmissions collectSpellingAdmissions(std::stop_token stopToken);
    void admitSpellingGroups(library::LibraryWrite const& write, std::stop_token stopToken);
    std::string_view directoryPeerEndpoint(ScanItem const& item, std::string_view peerUri) const;
    void rejectLateDirectoryPeer(std::string_view uri,
                                 std::span<std::size_t const> candidates,
                                 std::stop_token stopToken);
    void rejectLateSpellingPeer(std::span<std::size_t const> destinations, std::stop_token stopToken);
    Result<std::filesystem::path> resolveItemPath(ScanItem const& item) const;
    bool tryValidatePathProvenance(std::size_t itemIndex,
                                   std::filesystem::path const& fullPath,
                                   InspectionPhase& phase);
    void revalidatePreparedItem(std::size_t itemIndex, InspectionPhase& phase);
    void revalidateKnownDirectoryPeers(InspectionPhase& phase);
    void revalidatePreparedCueSheets(std::size_t itemIndex,
                                     std::filesystem::path const& fullPath,
                                     InspectionPhase& phase);
    bool needsSpellingProof(ScanItem const& item) const;
    bool tryValidateSpelling(ScanItem const& item, InspectionPhase& phase);
    void revalidatePreparedRegularFile(std::size_t itemIndex, std::filesystem::path const& fullPath);
    void revalidateMissingPath(std::size_t itemIndex, std::stop_token stopToken);
    void revalidateMovedFile(std::size_t itemIndex, std::filesystem::path const& fullPath, std::stop_token stopToken);

    Result<> applyScanItem(std::size_t itemIndex,
                           PreparedScanItem const* preparedItem,
                           library::TrackWriter& trackWriter);

    // An audio match does not imply a cover match. Replace the covers during the move:
    // once its manifest is current, an Unchanged scan will not revisit them. Curated metadata stays intact.
    static void applyFileCoverArt(library::TrackBuilder& merged, library::TrackBuilder const& parsed);
    static void refreshWholeFileProperties(library::TrackBuilder& merged, library::TrackBuilder const& parsed);

    void reportProgress(ScanItem const& item, std::size_t itemIndex, ScanApplyProgressStage stage, double itemFraction);

    void reportFailure(std::string_view uri, std::string_view stage, std::string_view message);
    void skipStaleItem(std::size_t itemIndex) noexcept;
    void finishCancelled() noexcept;

    void applyMissingItem(ScanItem const& item, library::TrackWriter& trackWriter);

    Result<> applyChangedItem(ScanItem const& item,
                              library::TrackWriter& trackWriter,
                              library::TrackBuilder& builder,
                              library::AudioIdentity const& identity);

    void applyPlainSpelling(ScanItem const& item, library::TrackWriter& writer);

    bool tryApplyRefreshedRelink(ScanItem const& item,
                                 library::TrackWriter& trackWriter,
                                 library::TrackBuilder& builder,
                                 library::AudioIdentity const& identity);

    Result<> applyCarrierItem(ScanItem const& item, PreparedScanItem const& prepared, library::TrackWriter& writer);

    Result<> insertCarrierSegments(ScanItem const& item,
                                   PreparedScanItem const& prepared,
                                   library::TrackWriter& writer);

    Result<> applyNewItem(ScanItem const& item,
                          library::TrackWriter& trackWriter,
                          library::TrackBuilder& builder,
                          std::optional<library::AudioIdentity> const& optIdentity);

    std::optional<MediaTrack> loadTrackBuilder(ScanItem const& item, std::filesystem::path const& fullPath);

    std::optional<library::AudioIdentity> cachedAudioIdentity(ScanItem const& item) const noexcept;

    bool needsFingerprint(ScanItem const& item) const noexcept;

    std::optional<library::AudioIdentity> fingerprintAudioPayload(ScanItem const& item,
                                                                  media::file::File const& file,
                                                                  std::size_t itemIndex,
                                                                  bool publishProgress,
                                                                  std::stop_token stopToken);

    bool tryValidateTrack(library::TrackBuilder const& builder,
                          library::TrackWriter const& trackWriter,
                          std::string const& uri);

    static library::FileManifestBuilder makeAvailableManifest(ScanItem const& item,
                                                              std::optional<library::AudioIdentity> const& optIdentity);

    library::MusicLibrary& _ml;
    ScanPlan _plan;
    ScanApplyOptions _options{};
    compat::MoveOnlyFunction<void(ScanApplyProgress const& progress)> _progressCallback;
    compat::MoveOnlyFunction<void(ScanFailure const& failure)> _itemFailureCallback;

    ScanApplyResult _result;
    std::vector<std::unique_ptr<PreparedScanItem>> _preparedItems;
    std::vector<bool> _skippedItems;
    State _state = State::Created;
    bool _cancelled = false;
    bool _abortTransaction = false;
    bool _hasUnconfirmedDirectoryPeers = false;
    bool _manifestMutated = false;
  };
} // namespace ao::rt
