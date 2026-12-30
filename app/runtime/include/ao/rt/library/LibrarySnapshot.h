// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/library/Credits.h>
#include <ao/library/TrackLayout.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackFieldValue.h>
#include <ao/rt/TrackRow.h>
#include <ao/utility/Uuid.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::query
{
  struct FormatPlan;
}

namespace ao::rt
{
  class Library;

  struct ListSelectionCount final
  {
    std::size_t inParent = 0;
    std::size_t members = 0;
  };

  enum class TrackRowPathMode : std::uint8_t
  {
    Omit,
    IfUntitled, // Resolve only when the stored title is empty.
    Resolve,
  };

  // A scoped read cursor over the music library. Owns one read transaction for
  // its lifetime; all read accessors execute under that single transaction, so
  // a batch of reads (e.g. many fields across many tracks) stays consistent and
  // pays for only one transaction. Obtain one via Library::snapshot().
  class [[nodiscard]] LibrarySnapshot final
  {
  public:
    LibrarySnapshot(LibrarySnapshot&&) noexcept;
    LibrarySnapshot& operator=(LibrarySnapshot&&) noexcept;
    LibrarySnapshot(LibrarySnapshot const&) = delete;
    LibrarySnapshot& operator=(LibrarySnapshot const&) = delete;
    ~LibrarySnapshot();

    /// Committed library revision observed when this snapshot's transaction began.
    std::uint64_t revision() const noexcept;
    /// Identity of the database this snapshot reads, fixed when that database was created.
    utility::UuidBytes libraryId() const;

    /// Reads a row with the same path resolution as TrackRowPathMode::Resolve.
    std::optional<TrackRow> trackRow(TrackId id) const;
    /// A missing or unreadable track returns nullopt. The mode controls only optUriPath:
    /// omission and failed resolution both leave it empty. A resolved path does not
    /// imply that the file exists; filesystem resolution is not pinned by the snapshot.
    std::optional<TrackRow> trackRow(TrackId id, TrackRowPathMode pathMode) const;
    /// Evaluates one compiled scalar format; missing or unreadable tracks return nullopt.
    std::optional<std::string> formatTrack(TrackId id, query::FormatPlan const& plan) const;
    bool containsTrack(TrackId id) const;
    /// Root-relative URI of one track; nullopt when the track is absent or its record is unreadable.
    std::optional<std::string> trackUri(TrackId id) const;
    /// True when some track's file has @p uri.
    bool containsTrackUri(std::string_view uri) const;
    /// One member's immutable range; nullopt for a whole-file or absent Track.
    std::optional<library::TrackSegment> trackSegment(TrackId id) const;
    /// Matches the whole file when ordinal is zero, otherwise one carrier member.
    bool containsTrackUri(std::string_view uri, std::uint16_t ordinal) const;
    ResourceId trackCoverArtId(TrackId id) const;
    TrackFieldRawValue trackField(TrackId id, TrackField field) const;
    /// Owns canonical credits at this revision; a present empty list remains
    /// distinct from a missing or unreadable cold record (nullopt).
    std::optional<std::vector<library::Credit>> trackCredits(TrackId id) const;
    /// Current owning value of one custom-metadata key on one track, read under
    /// this snapshot's transaction. Returns nullopt when the track or key is
    /// absent; a present value stays engaged even when its text is empty.
    std::optional<std::string> trackCustomMetadataValue(TrackId id, std::string_view key) const;

    std::string resolve(DictionaryId id) const;

    std::vector<ListNode> lists() const;
    std::optional<ListNode> listNode(ListId id) const;
    std::vector<TrackId> listOrderTrackIds(ListId id) const;

    /// Counts selected tracks in each saved List and its parent without loading a browsing source.
    /// Results follow listIds; a missing List or invalid filter in its ancestry yields nullopt.
    std::vector<std::optional<ListSelectionCount>> selectionListCounts(std::span<TrackId const> trackIds,
                                                                       std::span<ListId const> listIds) const;

    // Tags: these accessors return exact dictionary text, including empty names.

    // Tags shared by every track in the selection (their intersection). Tracks
    // that do not exist contribute no tags, so a stale id in the selection
    // narrows the result to empty. Order is unspecified.
    std::vector<std::string> selectionTags(std::span<TrackId const> trackIds) const;

    // Tags carried by any track in the selection paired with how many selected
    // tracks carry it, ordered by ascending name (byte order, not locale order).
    // Tracks that do not exist contribute no tags.
    std::vector<std::pair<std::string, std::size_t>> selectionTagCounts(std::span<TrackId const> trackIds) const;

    // Every distinct tag in the library paired with how many tracks carry it,
    // ordered by descending frequency then ascending name.
    std::vector<std::pair<std::string, std::size_t>> allTagsByFrequency() const;

  private:
    friend class Library;
    friend class LibraryWriteLane;

    bool isFor(library::MusicLibrary const& library) const noexcept;

    struct Impl;
    std::unique_ptr<Impl> _implPtr;

    explicit LibrarySnapshot(library::MusicLibrary const& library);
  };
} // namespace ao::rt
