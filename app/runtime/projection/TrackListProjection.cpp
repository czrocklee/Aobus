// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/projection/TrackListProjection.h>

#include "runtime/RuntimeOperationProbe.h"
#include "runtime/projection/StringArena.h"
#include "runtime/projection/TrackProjectionEditScript.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/async/ChunkRunner.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/RecordingDate.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/rt/ScopedTimer.h>
#include <ao/rt/TrackEditScript.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ordering/TextOrderingPolicy.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceDelta.h>
#include <ao/rt/source/TrackSourceLease.h>
#include <ao/utility/CacheLineIsolated.h>
#include <ao/utility/String.h>
#include <ao/utility/TransparentStringHash.h>
#include <ao/utility/UnicodeText.h>

#include <boost/unordered/unordered_flat_map.hpp>
#include <boost/unordered/unordered_flat_set.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt
{
  namespace
  {
    constexpr std::size_t kYearStrLen = 5;
    constexpr std::size_t kMinimumArenaRebaseBytes = std::size_t{64} * 1024U;
    constexpr std::size_t kMinimumRowsBetweenRebases = 256;
    constexpr std::size_t kRebaseChurnDivisor = 4;

    struct SortKeys final
    {
      std::uint16_t year = 0;
      library::RecordingDate recordingDate{};
      std::uint16_t discNumber = 0;
      std::uint16_t trackNumber = 0;
      std::uint16_t movementNumber = 0;
      std::chrono::milliseconds duration{0};
      detail::ArenaString titleKey{};
      detail::ArenaString artistKey{};
      detail::ArenaString albumKey{};
      detail::ArenaString albumArtistKey{};
      detail::ArenaString genreKey{};
      detail::ArenaString composerKey{};
      detail::ArenaString conductorKey{};
      detail::ArenaString ensembleKey{};
      detail::ArenaString workKey{};
      detail::ArenaString soloistKey{};
    };

    struct GroupIdentityKey final
    {
      detail::ArenaString first{};
      detail::ArenaString second{};

      bool operator==(GroupIdentityKey const&) const = default;
    };

    struct GroupSection final
    {
      TrackRowRange rows{};
      GroupIdentityKey identity{};
      using HeadingValue =
        std::variant<std::monostate, std::string_view, std::uint16_t, MissingTrackValueKind, VariousArtists>;
      HeadingValue primary{};
      HeadingValue secondary{};
      HeadingValue tertiary{};
      ResourceId imageId{kInvalidResourceId};
    };

    TrackGroupHeadingValue ownHeadingValue(GroupSection::HeadingValue const& value)
    {
      return std::visit(
        []<typename Value>(Value const& item) -> TrackGroupHeadingValue
        {
          if constexpr (std::same_as<Value, std::string_view>)
          {
            return std::string{item};
          }
          else
          {
            return item;
          }
        },
        value);
    }

    // The heading values of a grouped entry. Only the first entry of a section
    // and the album-artist vote read them, so they stay out of OrderEntry,
    // which sorts and merges move.
    struct EntryHeading final
    {
      GroupSection::HeadingValue primary{};
      GroupSection::HeadingValue secondary{};
      GroupSection::HeadingValue tertiary{};
      // Group identity of the track artist that an Album entry without an album
      // artist names in its secondary slot; empty otherwise.
      detail::ArenaString trackArtistIdentity{};
      ResourceId imageId{kInvalidResourceId};
    };

    struct OrderEntry final
    {
      TrackId trackId{};
      // Strictly monotonic rank of the track's source position, used only as
      // the comparator's final tie-break. Serial rebuilds assign dense ranks
      // (the running index); parallel rebuilds assign chunk-relative ranks
      // (chunk begin + local size), so the value is not an array index --
      // only its relative order is contractual.
      std::uint32_t sourceRank = 0;
      // Set when the presentation groups entries; storage that never
      // reallocates owns the heading.
      EntryHeading const* heading = nullptr;
      SortKeys keys{};
      GroupIdentityKey groupIdentity{};
    };

    // A source holds each 32-bit track id at most once, so its positions fit
    // in a source rank.
    std::uint32_t sourceRankAt(std::size_t const position)
    {
      AO_INVARIANT(position <= std::numeric_limits<std::uint32_t>::max());
      return static_cast<std::uint32_t>(position);
    }

    constexpr std::size_t kArticleAnLength = 3;

    bool startsWithCaseInsensitive(std::string_view str, std::string_view prefix)
    {
      if (str.size() < prefix.size())
      {
        return false;
      }

      for (std::size_t i = 0; i < prefix.size(); ++i)
      {
        if (utility::toAsciiLower(str[i]) != utility::toAsciiLower(prefix[i]))
        {
          return false;
        }
      }

      return true;
    }

    std::string_view stripLeadingArticle(std::string_view text)
    {
      if (startsWithCaseInsensitive(text, "the "))
      {
        text.remove_prefix(4);
      }
      else if (startsWithCaseInsensitive(text, "a "))
      {
        text.remove_prefix(2);
      }
      else if (startsWithCaseInsensitive(text, "an "))
      {
        text.remove_prefix(kArticleAnLength);
      }

      return text;
    }

    void foldAsciiInto(std::string& out, std::string_view text)
    {
      // resize + direct stores let the loop vectorize; push_back's capacity
      // check per byte does not.
      out.resize(text.size());

      for (std::size_t i = 0; i < text.size(); ++i)
      {
        out[i] = utility::toAsciiLower(text[i]);
      }
    }

    void makeGroupIdentityKeyInto(std::string& out, std::string_view const text)
    {
      if (utility::isAsciiText(text))
      {
        foldAsciiInto(out, text);
        return;
      }

      auto keyRes = utility::makeUtf8CaselessKey(text);
      AO_INVARIANT(
        keyRes.has_value(), "Admitted projection text failed Unicode identity folding: {}", keyRes.error().message);
      out = std::move(*keyRes);
    }

    // Article removal is ordering policy only. Group identity is built from the
    // unstripped text so values such as "The Doors" and "Doors" remain distinct.
    void makeOrderingKeyInto(std::string& out,
                             std::string_view const text,
                             TextOrderingPolicy const* const textOrderingPolicy)
    {
      auto const orderingText = stripLeadingArticle(text);

      if (textOrderingPolicy == nullptr)
      {
        makeGroupIdentityKeyInto(out, orderingText);
        return;
      }

      auto const keyRes = textOrderingPolicy->makeSortKeyInto(out, orderingText);
      AO_INVARIANT(
        keyRes.has_value(), "Admitted projection text failed locale sort-key derivation: {}", keyRes.error().message);
    }

    bool isColdDataRequiredForSortField(TrackSortField field)
    {
      switch (field)
      {
        case TrackSortField::Duration:
        case TrackSortField::DiscNumber:
        case TrackSortField::TrackNumber:
        case TrackSortField::Conductor:
        case TrackSortField::Ensemble:
        case TrackSortField::Work:
        case TrackSortField::Movement:
        case TrackSortField::Soloist:
        case TrackSortField::RecordingYear:
        case TrackSortField::RecordingDate: return true;
        default: return false;
      }
    }

    bool isColdDataRequiredForGroupBy(TrackGroupKey groupBy)
    {
      return groupBy == TrackGroupKey::Work || groupBy == TrackGroupKey::Album || groupBy == TrackGroupKey::Conductor ||
             groupBy == TrackGroupKey::Ensemble;
    }

    library::TrackStore::Reader::LoadMode computeLoadMode(std::vector<TrackSortTerm> const& sortBy,
                                                          TrackGroupKey groupBy)
    {
      bool needsHot = groupBy != TrackGroupKey::None;
      bool needsCold = isColdDataRequiredForGroupBy(groupBy);

      for (auto const& term : sortBy)
      {
        if (isColdDataRequiredForSortField(term.field))
        {
          needsCold = true;
        }
        else
        {
          needsHot = true;
        }
      }

      if (needsHot && needsCold)
      {
        return library::TrackStore::Reader::LoadMode::Both;
      }

      if (needsCold)
      {
        return library::TrackStore::Reader::LoadMode::Cold;
      }

      return library::TrackStore::Reader::LoadMode::Hot;
    }

    bool hasRequiredTrackData(library::TrackView const& view, library::TrackStore::Reader::LoadMode loadMode)
    {
      switch (loadMode)
      {
        case library::TrackStore::Reader::LoadMode::Hot: return view.isHotValid();
        case library::TrackStore::Reader::LoadMode::Cold: return view.isColdValid();
        case library::TrackStore::Reader::LoadMode::Both: return view.isHotValid() && view.isColdValid();
      }

      return false;
    }

    std::int32_t compareNumeric(auto lhsVal, auto rhsVal)
    {
      if (lhsVal < rhsVal)
      {
        return -1;
      }

      if (rhsVal < lhsVal)
      {
        return 1;
      }

      return 0;
    }

    std::int32_t compareSingleField(TrackSortTerm const& term, SortKeys const& lhs, SortKeys const& rhs)
    {
      switch (term.field)
      {
        case TrackSortField::RecordingYear: return compareNumeric(lhs.recordingDate.year, rhs.recordingDate.year);
        case TrackSortField::RecordingDate:
          return compareNumeric(std::tie(lhs.recordingDate.year, lhs.recordingDate.month, lhs.recordingDate.day),
                                std::tie(rhs.recordingDate.year, rhs.recordingDate.month, rhs.recordingDate.day));
        case TrackSortField::Year: return compareNumeric(lhs.year, rhs.year);
        case TrackSortField::DiscNumber: return compareNumeric(lhs.discNumber, rhs.discNumber);
        case TrackSortField::TrackNumber: return compareNumeric(lhs.trackNumber, rhs.trackNumber);
        case TrackSortField::Movement: return compareNumeric(lhs.movementNumber, rhs.movementNumber);
        case TrackSortField::Duration: return compareNumeric(lhs.duration, rhs.duration);
        case TrackSortField::Title: return lhs.titleKey.compare(rhs.titleKey);
        case TrackSortField::Artist: return lhs.artistKey.compare(rhs.artistKey);
        case TrackSortField::Album: return lhs.albumKey.compare(rhs.albumKey);
        case TrackSortField::AlbumArtist: return lhs.albumArtistKey.compare(rhs.albumArtistKey);
        case TrackSortField::Genre: return lhs.genreKey.compare(rhs.genreKey);
        case TrackSortField::Composer: return lhs.composerKey.compare(rhs.composerKey);
        case TrackSortField::Conductor: return lhs.conductorKey.compare(rhs.conductorKey);
        case TrackSortField::Ensemble: return lhs.ensembleKey.compare(rhs.ensembleKey);
        case TrackSortField::Work: return lhs.workKey.compare(rhs.workKey);
        case TrackSortField::Soloist: return lhs.soloistKey.compare(rhs.soloistKey);
      }

      return 0;
    }

    std::int32_t compareDirectedField(TrackSortTerm const& term, SortKeys const& lhs, SortKeys const& rhs)
    {
      if (term.field == TrackSortField::RecordingYear || term.field == TrackSortField::RecordingDate)
      {
        bool const lhsPresent = lhs.recordingDate.isPresent();

        // Absence stays last in either direction; only present values are inverted.
        if (bool const rhsPresent = rhs.recordingDate.isPresent(); lhsPresent != rhsPresent)
        {
          return lhsPresent ? -1 : 1;
        }
      }

      auto const comparison = compareSingleField(term, lhs, rhs);
      std::int32_t const normalized =
        static_cast<std::int32_t>(comparison > 0) - static_cast<std::int32_t>(comparison < 0);
      return term.ascending ? normalized : -normalized;
    }

    detail::ArenaString groupIdentityComponent(TrackGroupKey const groupBy,
                                               TrackSortField const field,
                                               GroupIdentityKey const& identity)
    {
      if (groupBy == TrackGroupKey::Album && field == TrackSortField::Album)
      {
        return identity.second;
      }

      if (groupBy == TrackGroupKey::Work && field == TrackSortField::Work)
      {
        return identity.second;
      }

      return identity.first;
    }

    std::int32_t compareGroupIdentity(TrackGroupKey const groupBy,
                                      std::span<TrackSortTerm const> const groupOrder,
                                      GroupIdentityKey const& lhs,
                                      GroupIdentityKey const& rhs)
    {
      for (auto const& term : groupOrder)
      {
        auto const lhsComponent = groupIdentityComponent(groupBy, term.field, lhs);
        auto const rhsComponent = groupIdentityComponent(groupBy, term.field, rhs);

        if (auto const cmp = lhsComponent.compare(rhsComponent); cmp != 0)
        {
          auto const normalized = cmp < 0 ? -1 : 1;
          return term.ascending ? normalized : -normalized;
        }
      }

      return 0;
    }

    struct Comparator final
    {
      TrackGroupKey groupBy;
      std::vector<TrackSortTerm> groupOrder;
      std::vector<TrackSortTerm> rowOrder;

      bool operator==(Comparator const&) const = default;

      explicit operator bool() const noexcept { return !groupOrder.empty() || !rowOrder.empty(); }

      bool operator()(OrderEntry const& lhs, OrderEntry const& rhs) const
      {
        for (auto const& term : groupOrder)
        {
          if (auto const cmp = compareDirectedField(term, lhs.keys, rhs.keys); cmp != 0)
          {
            return cmp < 0;
          }
        }

        if (auto const cmp = compareGroupIdentity(groupBy, groupOrder, lhs.groupIdentity, rhs.groupIdentity); cmp != 0)
        {
          return cmp < 0;
        }

        for (auto const& term : rowOrder)
        {
          if (auto const cmp = compareDirectedField(term, lhs.keys, rhs.keys); cmp != 0)
          {
            return cmp < 0;
          }
        }

        return lhs.sourceRank < rhs.sourceRank;
      }
    };

    Comparator buildComparator(std::vector<TrackSortTerm> sortBy, TrackPresentationSpec const& presentation)
    {
      auto const groupBy = presentation.groupBy;
      auto groupOrder = trackGroupSortBy(groupBy, presentation.sortBy);
      std::erase_if(sortBy,
                    [&groupOrder](TrackSortTerm const& term)
                    { return std::ranges::contains(groupOrder, term.field, &TrackSortTerm::field); });
      return {.groupBy = groupBy, .groupOrder = std::move(groupOrder), .rowOrder = std::move(sortBy)};
    }

    struct CachedDictionaryText final
    {
      std::string_view raw;
      detail::ArenaString identityKey;
      detail::ArenaString sortKey;
    };

    // Resolve a dictionary id once for display, group identity, and ordering.
    // Raw text borrows DictionaryStore's stable storage; derived keys are interned in the
    // projection arena. Empty nonzero slots are not cached because they can later be recycled.
    using DictionaryTextCache = boost::unordered_flat_map<DictionaryId, CachedDictionaryText, std::hash<DictionaryId>>;

    // Policy-derived sort keys are pure functions of text plus policy, so they persist
    // across rebuilds (the arena is cleared per rebuild, this cache is not). Entries
    // whose stored policy no longer matches are re-derived. The mutex is held only for
    // map access; ICU derivation runs outside the lock, so parallel rebuild workers
    // may compute a miss redundantly but insert it once.
    struct SortKeyCache final
    {
      struct Entry final
      {
        TextOrderingPolicy const* policy = nullptr;
        std::string key{};
      };

      std::optional<std::string> findDictionary(DictionaryId const id, TextOrderingPolicy const* const policy) const
      {
        auto const lock = std::scoped_lock{mutex};
        auto const it = dictionaryEntries.find(id);

        if (it == dictionaryEntries.end() || it->second.policy != policy)
        {
          return std::nullopt;
        }

        return it->second.key;
      }

      void storeDictionary(DictionaryId const id, TextOrderingPolicy const* const policy, std::string_view const key)
      {
        auto const lock = std::scoped_lock{mutex};
        dictionaryEntries.insert_or_assign(id, Entry{.policy = policy, .key = std::string{key}});
      }

      std::optional<std::string> findTitle(std::string_view const text, TextOrderingPolicy const* const policy) const
      {
        auto const lock = std::scoped_lock{mutex};
        auto const it = titleEntries.find(text);

        if (it == titleEntries.end() || it->second.policy != policy)
        {
          return std::nullopt;
        }

        return it->second.key;
      }

      void storeTitle(std::string_view const text, TextOrderingPolicy const* const policy, std::string_view const key)
      {
        auto const lock = std::scoped_lock{mutex};
        titleEntries.insert_or_assign(std::string{text}, Entry{.policy = policy, .key = std::string{key}});
      }

      boost::unordered_flat_map<DictionaryId, Entry, std::hash<DictionaryId>> dictionaryEntries;
      boost::unordered_flat_map<std::string, Entry, utility::TransparentStringHash, std::equal_to<>> titleEntries;
      mutable std::mutex mutex;
    };

    CachedDictionaryText dictionaryTextCached(DictionaryTextCache& textCache,
                                              detail::StringArena& arena,
                                              std::string& scratch,
                                              library::DictionaryStore const& dictionary,
                                              DictionaryId id,
                                              TextOrderingPolicy const* textOrderingPolicy,
                                              SortKeyCache& sortKeyCache)
    {
      if (auto const it = textCache.find(id); it != textCache.end())
      {
        return it->second;
      }

      auto const raw = dictionary.getOrDefault(id);
      makeGroupIdentityKeyInto(scratch, raw);
      auto const identityKey = arena.intern(scratch);
      auto const sortText = stripLeadingArticle(raw);
      auto sortKey = identityKey;

      if (textOrderingPolicy != nullptr)
      {
        if (auto const optCached = sortKeyCache.findDictionary(id, textOrderingPolicy); optCached)
        {
          sortKey = arena.intern(*optCached);
        }
        else
        {
          makeOrderingKeyInto(scratch, raw, textOrderingPolicy);
          sortKey = arena.intern(scratch);
          sortKeyCache.storeDictionary(id, textOrderingPolicy, scratch);
        }
      }
      else if (sortText.size() != raw.size())
      {
        makeOrderingKeyInto(scratch, raw, textOrderingPolicy);
        sortKey = arena.intern(scratch);
      }

      auto const text = CachedDictionaryText{.raw = raw, .identityKey = identityKey, .sortKey = sortKey};

      if (id == kInvalidDictionaryId || !raw.empty())
      {
        textCache.emplace(id, text);
      }

      return text;
    }

    DictionaryId firstCreditNameId(library::TrackView const& view, library::CreditKind kind)
    {
      auto const entries = view.performance().credits(kind);
      return entries.empty() ? kInvalidDictionaryId : entries.front().nameId;
    }

    void fillSortKey(SortKeys& keys,
                     library::TrackView const& view,
                     library::DictionaryStore const& dictionary,
                     TrackSortField const field,
                     DictionaryTextCache& textCache,
                     detail::StringArena& arena,
                     std::string& scratch,
                     TextOrderingPolicy const* textOrderingPolicy,
                     SortKeyCache& sortKeyCache)
    {
      auto const sortText = [&](DictionaryId id) -> detail::ArenaString
      {
        return dictionaryTextCached(textCache, arena, scratch, dictionary, id, textOrderingPolicy, sortKeyCache)
          .sortKey;
      };

      switch (field)
      {
        case TrackSortField::RecordingYear:
        case TrackSortField::RecordingDate: keys.recordingDate = view.performance().recordingDate(); break;
        case TrackSortField::Year: keys.year = view.metadata().year(); break;
        case TrackSortField::DiscNumber: keys.discNumber = view.metadata().discNumber(); break;
        case TrackSortField::TrackNumber: keys.trackNumber = view.metadata().trackNumber(); break;
        case TrackSortField::Movement: keys.movementNumber = view.work().movementNumber(); break;
        case TrackSortField::Duration: keys.duration = view.property().duration(); break;
        case TrackSortField::Title:
          if (textOrderingPolicy == nullptr)
          {
            makeOrderingKeyInto(scratch, view.metadata().title(), textOrderingPolicy);
            keys.titleKey = arena.intern(scratch);
            break;
          }

          {
            auto const title = view.metadata().title();

            if (auto const optCached = sortKeyCache.findTitle(title, textOrderingPolicy); optCached)
            {
              keys.titleKey = arena.intern(*optCached);
              break;
            }

            makeOrderingKeyInto(scratch, title, textOrderingPolicy);
            keys.titleKey = arena.intern(scratch);
            sortKeyCache.storeTitle(title, textOrderingPolicy, scratch);
          }
          break;

        case TrackSortField::Artist: keys.artistKey = sortText(view.metadata().artistId()); break;
        case TrackSortField::Album: keys.albumKey = sortText(view.metadata().albumId()); break;
        case TrackSortField::AlbumArtist: keys.albumArtistKey = sortText(view.metadata().albumArtistId()); break;
        case TrackSortField::Genre: keys.genreKey = sortText(view.metadata().genreId()); break;
        case TrackSortField::Composer: keys.composerKey = sortText(view.metadata().composerId()); break;
        case TrackSortField::Conductor:
          keys.conductorKey = sortText(firstCreditNameId(view, library::CreditKind::Conductor));
          break;
        case TrackSortField::Ensemble:
          keys.ensembleKey = sortText(firstCreditNameId(view, library::CreditKind::Ensemble));
          break;
        case TrackSortField::Work: keys.workKey = sortText(view.work().workId()); break;
        case TrackSortField::Soloist:
          keys.soloistKey = sortText(firstCreditNameId(view, library::CreditKind::Soloist));
          break;
      }
    }

    void fillSortKeys(SortKeys& keys,
                      library::TrackView const& view,
                      library::DictionaryStore const& dictionary,
                      std::span<TrackSortTerm const> const sortBy,
                      TrackGroupKey const groupBy,
                      DictionaryTextCache& textCache,
                      detail::StringArena& arena,
                      std::string& scratch,
                      TextOrderingPolicy const* textOrderingPolicy,
                      SortKeyCache& sortKeyCache)
    {
      for (auto const& term : sortBy)
      {
        fillSortKey(keys, view, dictionary, term.field, textCache, arena, scratch, textOrderingPolicy, sortKeyCache);
      }

      for (auto const field : trackGroupSortFields(groupBy))
      {
        if (!std::ranges::contains(sortBy, field, &TrackSortTerm::field))
        {
          fillSortKey(keys, view, dictionary, field, textCache, arena, scratch, textOrderingPolicy, sortKeyCache);
        }
      }
    }

    detail::ArenaString internPaddedYearKey(detail::StringArena& arena, std::uint16_t year)
    {
      auto buf = std::array<char, kYearStrLen>{};
      auto const res = std::format_to_n(buf.data(), buf.size(), "{:05}", year);
      return arena.intern(std::string_view{buf.data(), static_cast<std::size_t>(res.out - buf.data())});
    }

    void fillGroupMetadata(OrderEntry& entry,
                           EntryHeading& heading,
                           library::TrackView const& view,
                           library::DictionaryStore const& dictionary,
                           TrackGroupKey groupBy,
                           DictionaryTextCache& textCache,
                           detail::StringArena& arena,
                           std::string& scratch,
                           TextOrderingPolicy const* textOrderingPolicy,
                           SortKeyCache& sortKeyCache)
    {
      auto const dictionaryText = [&](DictionaryId id)
      { return dictionaryTextCached(textCache, arena, scratch, dictionary, id, textOrderingPolicy, sortKeyCache); };

      switch (groupBy)
      {
        case TrackGroupKey::None: return;
        case TrackGroupKey::Artist:
        {
          auto const text = dictionaryText(view.metadata().artistId());
          entry.groupIdentity.first = text.identityKey;
          heading.primary = text.raw.empty() ? GroupSection::HeadingValue{MissingTrackValueKind::Artist}
                                             : GroupSection::HeadingValue{text.raw};
        }
        break;
        case TrackGroupKey::Album:
          if (auto const optPrimary = view.coverArt().primary(); optPrimary)
          {
            heading.imageId = optPrimary->resourceId;
          }

          {
            auto const album = dictionaryText(view.metadata().albumId());
            auto const albumArtist = dictionaryText(view.metadata().albumArtistId());
            entry.groupIdentity = {.first = albumArtist.identityKey, .second = album.identityKey};

            heading.primary = album.raw.empty() ? GroupSection::HeadingValue{MissingTrackValueKind::Album}
                                                : GroupSection::HeadingValue{album.raw};

            if (!albumArtist.raw.empty())
            {
              heading.secondary = albumArtist.raw;
            }
            else if (auto const artist = dictionaryText(view.metadata().artistId()); !artist.raw.empty())
            {
              // Without an album artist the slot names the track artist;
              // resolveTrackArtist() settles the artist of the whole group.
              heading.secondary = artist.raw;
              heading.trackArtistIdentity = artist.identityKey;
            }
            else
            {
              heading.secondary = MissingTrackValueKind::Artist;
            }

            auto const year = view.metadata().year();
            heading.tertiary =
              year != 0 ? GroupSection::HeadingValue{year} : GroupSection::HeadingValue{MissingTrackValueKind::Year};
          }

          break;
        case TrackGroupKey::AlbumArtist:
        {
          auto const text = dictionaryText(view.metadata().albumArtistId());
          entry.groupIdentity.first = text.identityKey;
          heading.primary = text.raw.empty() ? GroupSection::HeadingValue{MissingTrackValueKind::Artist}
                                             : GroupSection::HeadingValue{text.raw};
        }
        break;
        case TrackGroupKey::Genre:
        {
          auto const text = dictionaryText(view.metadata().genreId());
          entry.groupIdentity.first = text.identityKey;
          heading.primary = text.raw.empty() ? GroupSection::HeadingValue{MissingTrackValueKind::Genre}
                                             : GroupSection::HeadingValue{text.raw};
        }
        break;
        case TrackGroupKey::Composer:
        {
          auto const text = dictionaryText(view.metadata().composerId());
          entry.groupIdentity.first = text.identityKey;
          heading.primary = text.raw.empty() ? GroupSection::HeadingValue{MissingTrackValueKind::Composer}
                                             : GroupSection::HeadingValue{text.raw};
        }
        break;
        case TrackGroupKey::Conductor:
        {
          auto const text = dictionaryText(firstCreditNameId(view, library::CreditKind::Conductor));
          entry.groupIdentity.first = text.identityKey;
          heading.primary = text.raw.empty() ? GroupSection::HeadingValue{MissingTrackValueKind::Conductor}
                                             : GroupSection::HeadingValue{text.raw};
        }
        break;
        case TrackGroupKey::Ensemble:
        {
          auto const text = dictionaryText(firstCreditNameId(view, library::CreditKind::Ensemble));
          entry.groupIdentity.first = text.identityKey;
          heading.primary = text.raw.empty() ? GroupSection::HeadingValue{MissingTrackValueKind::Ensemble}
                                             : GroupSection::HeadingValue{text.raw};
        }
        break;
        case TrackGroupKey::Work:
        {
          auto const work = dictionaryText(view.work().workId());
          auto const composer = dictionaryText(view.metadata().composerId());
          entry.groupIdentity = {.first = composer.identityKey, .second = work.identityKey};
          heading.primary = work.raw.empty() ? GroupSection::HeadingValue{MissingTrackValueKind::Work}
                                             : GroupSection::HeadingValue{work.raw};
          heading.secondary = composer.raw.empty() ? GroupSection::HeadingValue{MissingTrackValueKind::Composer}
                                                   : GroupSection::HeadingValue{composer.raw};
        }
        break;
        case TrackGroupKey::Year:
        {
          std::uint16_t const year = entry.keys.year;
          entry.groupIdentity.first = internPaddedYearKey(arena, year);
          heading.primary =
            (year == 0) ? GroupSection::HeadingValue{MissingTrackValueKind::Year} : GroupSection::HeadingValue{year};
        }

        break;
        default: break;
      }
    }

    bool hasSameSortFields(std::vector<TrackSortTerm> const& old, std::vector<TrackSortTerm> const& updated)
    {
      auto const containsFields = [](auto const& available, auto const& required)
      {
        return std::ranges::all_of(required,
                                   [&](TrackSortTerm const& term)
                                   { return std::ranges::contains(available, term.field, &TrackSortTerm::field); });
      };
      return containsFields(old, updated) && containsFields(updated, old);
    }

    ProjectionReset makeSectionReset(delta::RegularTrackEditScript const& script)
    {
      auto affectedIds = std::vector<TrackId>{};

      for (auto const& edit : script.edits)
      {
        if (auto const* insert = std::get_if<delta::InsertRange>(&edit); insert != nullptr)
        {
          affectedIds.append_range(insert->trackIds);
        }
        else if (auto const* update = std::get_if<delta::UpdateRange>(&edit); update != nullptr)
        {
          affectedIds.append_range(update->trackIds);
        }
      }

      return {.optAffectedTrackIds = std::move(affectedIds)};
    }
  } // namespace

  struct TrackListProjection::Impl final
  {
    ViewId viewId;
    TrackSourceLease sourceLease;
    library::MusicLibrary const& library;
    TextOrderingPolicy const* textOrderingPolicy = nullptr;
    std::shared_ptr<TextOrderingPolicy const> updatedTextOrderingPolicyPtr;
    TrackPresentationSpec presentation;
    std::vector<TrackSortTerm> sortBy;
    Comparator comparator;
    library::TrackStore::Reader::LoadMode loadMode = library::TrackStore::Reader::LoadMode::Hot;
    // Derived sort/group keys in orderIndex/sections/headingStorage/dictionaryTextCache point
    // into the arena (bump-allocated and content-deduplicated), so it is declared first to outlive
    // them. Raw cache views borrow the library dictionary, which outlives this projection.
    // normScratch is a reused buffer that keeps the per-track normalization path allocation-free.
    detail::StringArena stringArena;
    std::string normScratch;
    DictionaryTextCache dictionaryTextCache;
    SortKeyCache sortKeyCache;
    // Parallel full rebuilds shard their derived strings across worker chunks;
    // each chunk owns one shard, so no locking is needed and the keys stay
    // valid until the next full rebuild clears them. std::deque keeps shard
    // references stable while shards are appended. Chunks intern into their
    // shards at once, so each shard gets cache lines of its own.
    std::deque<utility::CacheLineIsolated<detail::StringArena>> parallelArenas;
    // Headings of grouped entries, in blocks that never reallocate, so entries
    // can point at them. Incremental updates leave the headings of replaced
    // and removed entries in place; the full rebuild that shouldRebase()
    // forces once enough rows have changed clears them with the arenas.
    std::deque<std::vector<EntryHeading>> headingStorage;
    async::ChunkRunner rebuildChunks{};

    std::vector<TrackId> sourceOrder;
    std::vector<OrderEntry> orderIndex;
    // Flat (open-addressing) map: contiguous bucket array, so rebuilding the index costs
    // no per-entry node allocation. Values are plain indices that nobody aliases, so the
    // rehash-on-grow relocation is safe here (unlike the arena-backed keys, which stay
    // valid only because the arena bytes never move).
    boost::unordered_flat_map<TrackId, std::size_t, std::hash<TrackId>> rowIndexByTrackId;
    std::vector<GroupSection> sections;
    detail::TrackListProjectionOperationCounts operationCounts;
    std::size_t rowsTouchedSinceRebuild = 0;
    std::size_t arenaRebaseThresholdBytes = kMinimumArenaRebaseBytes;
    async::Signal<TrackListProjectionDeltaBatch const&> changedSignal;
    bool sourceInvalidated = false;
    async::Subscription sourceSubscription;

    // A grouped entry's heading is appended to headings, which must have room
    // for it, so that the headings already there do not move.
    OrderEntry buildOrderEntry(TrackId id,
                               library::TrackView const& view,
                               library::DictionaryStore const& dictionary,
                               DictionaryTextCache& textCache,
                               detail::StringArena& arena,
                               std::string& scratch,
                               std::vector<EntryHeading>& headings)
    {
      auto entry = OrderEntry{.trackId = id};
      fillSortKeys(entry.keys,
                   view,
                   dictionary,
                   sortBy,
                   presentation.groupBy,
                   textCache,
                   arena,
                   scratch,
                   textOrderingPolicy,
                   sortKeyCache);

      if (presentation.groupBy != TrackGroupKey::None)
      {
        AO_EXPECTS(headings.size() < headings.capacity());
        auto& heading = headings.emplace_back();
        fillGroupMetadata(entry,
                          heading,
                          view,
                          dictionary,
                          presentation.groupBy,
                          textCache,
                          arena,
                          scratch,
                          textOrderingPolicy,
                          sortKeyCache);
        entry.heading = &heading;
      }

      return entry;
    }

    OrderEntry buildOrderEntry(TrackId id,
                               library::TrackView const& view,
                               library::DictionaryStore const& dictionary,
                               std::vector<EntryHeading>& headings)
    {
      return buildOrderEntry(id, view, dictionary, dictionaryTextCache, stringArena, normScratch, headings);
    }

    // Moving a vector leaves its elements where they are, so entries keep valid pointers into headingStorage.
    void keepHeadings(std::vector<EntryHeading> headings)
    {
      if (!headings.empty())
      {
        headingStorage.push_back(std::move(headings));
      }
    }

    std::vector<EntryHeading> reserveHeadings(std::size_t const entryCount) const
    {
      auto headings = std::vector<EntryHeading>{};

      if (presentation.groupBy != TrackGroupKey::None)
      {
        headings.reserve(entryCount);
      }

      return headings;
    }

    std::size_t totalArenaBytes() const noexcept
    {
      auto total = stringArena.allocatedBytes();

      for (auto const& arena : parallelArenas)
      {
        total += arena.value.allocatedBytes();
      }

      return total;
    }

    void clearDerivedTextStorage()
    {
      headingStorage.clear();
      dictionaryTextCache.clear();
      stringArena.clear();
      parallelArenas.clear();
      normScratch.clear();
    }

    // A full rebuild's load/sort-key phase and sort take one chunk per thread
    // of the runner, but no more than kParallelRebuildMaxChunks chunks or one
    // per kParallelRebuildMinChunkRows rows. Measured on 100,000 rows, two
    // chunks already rebuilt about 40% faster than serial. Eight chunks rebuilt
    // 9-18% faster than four and re-sorted interleaved keys 8-9% faster, but a
    // re-sort over them merges a third level, which keeps three copies of the
    // rows, and slowed reversed re-sorts by 8-10%.
    static constexpr std::size_t kParallelRebuildMinChunkRows = 2048;
    static constexpr std::size_t kParallelRebuildMaxChunks = 4;
    // A row that needs neither sort keys nor a heading costs only its store
    // lookup, about a fifth of a sorted row, so a chunk needs more of them to
    // pay for its setup. On two CPUs, two chunks of 2,048 such rows rebuilt 7%
    // slower than serial at the median, and two of 4,096 rows 31% faster.
    static constexpr std::size_t kParallelIdOnlyMinChunkRows = 4096;

    async::ChunkPlan rebuildChunkPlan(std::size_t const rowCount, std::size_t const minChunkRows) const noexcept
    {
      return rebuildChunks.planChunks(rowCount, minChunkRows, kParallelRebuildMaxChunks);
    }

    Impl(ViewId vid,
         TrackSourceLease trackSourceLease,
         library::MusicLibrary const& lib,
         TrackPresentationSpec initialPresentation,
         TextOrderingPolicy const* orderingPolicy,
         async::ChunkRunner rebuildChunksArg)
      : viewId{vid}
      , sourceLease{std::move(trackSourceLease)}
      , library{lib}
      , textOrderingPolicy{orderingPolicy}
      , presentation{std::move(initialPresentation)}
      // effectiveSortBy() folds a column-header sort (optColumnSort) into the
      // preset keys; the raw sortBy would silently drop it on the construct path.
      , sortBy{presentation.effectiveSortBy()}
      , comparator{buildComparator(sortBy, presentation)}
      , loadMode{computeLoadMode(sortBy, presentation.groupBy)}
      , rebuildChunks{rebuildChunksArg}
    {
      if (sourceLease->state() == TrackSourceState::Live)
      {
        rebuildOrderIndex();
      }

      sourceSubscription = sourceLease->subscribe([this](TrackSourceDelta const& batch) { handleSourceBatch(batch); });
    }

    void buildGroupSections()
    {
      sections.clear();

      if (orderIndex.empty() || presentation.groupBy == TrackGroupKey::None)
      {
        return;
      }

      for (std::size_t index = 0; index < orderIndex.size(); ++index)
      {
        if (auto const& entry = orderIndex[index]; sections.empty() || sections.back().identity != entry.groupIdentity)
        {
          auto const& heading = *entry.heading;
          sections.push_back(GroupSection{
            .rows = {.start = index, .count = 1},
            .identity = entry.groupIdentity,
            .primary = heading.primary,
            .secondary = heading.secondary,
            .tertiary = heading.tertiary,
            .imageId = heading.imageId,
          });
        }
        else
        {
          sections.back().rows.count++;
        }
      }

      if (presentation.groupBy == TrackGroupKey::Album)
      {
        for (auto& section : sections)
        {
          resolveTrackArtist(section, std::span{orderIndex}.subspan(section.rows.start, section.rows.count));
        }
      }
    }

    // An Album group without an album artist names the artist that more than
    // half of its tracks with an artist name, by group identity and with that
    // artist's first row's text, or Various Artists when no artist has such a
    // majority. A track without an artist does not count.
    static void resolveTrackArtist(GroupSection& section, std::span<OrderEntry const> rows) noexcept
    {
      // Boyer-Moore majority vote: only this candidate can hold a majority.
      auto candidate = detail::ArenaString{};
      std::size_t lead = 0;
      std::size_t artistRows = 0;

      for (auto const& row : rows)
      {
        auto const identity = row.heading->trackArtistIdentity;

        if (identity.empty())
        {
          continue;
        }

        ++artistRows;

        if (lead == 0)
        {
          candidate = identity;
          lead = 1;
        }
        else if (identity == candidate)
        {
          ++lead;
        }
        else
        {
          --lead;
        }
      }

      if (artistRows == 0)
      {
        return;
      }

      EntryHeading const* firstVote = nullptr;
      std::size_t votes = 0;

      for (auto const& row : rows)
      {
        if (row.heading->trackArtistIdentity == candidate)
        {
          if (votes == 0)
          {
            firstVote = row.heading;
          }

          ++votes;
        }
      }

      section.secondary = votes * 2 > artistRows ? firstVote->secondary : GroupSection::HeadingValue{VariousArtists{}};
    }

    void rebuildOrderIndex()
    {
      auto const timer = rt::ScopedTimer{"TrackListProjection::rebuildOrderIndex"};
      ++operationCounts.fullProjectionRebuilds;
      sourceOrder.clear();
      orderIndex.clear();
      rowIndexByTrackId.clear();
      sections.clear();

      // A full rebuild discards every container holding an arena-backed key, so this is the one safe point to
      // reclaim the arena: clear the key holders, then the text cache, then the arena. Incremental
      // insert/update/remove must not clear: existing entries keep keys pointing into the arena.
      clearDerivedTextStorage();

      auto const& source = sourceLease.source();
      sourceOrder.reserve(source.size());

      for (std::size_t index = 0; index < source.size(); ++index)
      {
        sourceOrder.push_back(source.trackIdAt(index));
      }

      auto const entriesDependOnTrackData = comparator || presentation.groupBy != TrackGroupKey::None;

      auto const minChunkRows = entriesDependOnTrackData ? kParallelRebuildMinChunkRows : kParallelIdOnlyMinChunkRows;

      if (auto const plan = rebuildChunkPlan(sourceOrder.size(), minChunkRows); plan.count > 1)
      {
        ++operationCounts.parallelProjectionRebuilds;
        buildOrderEntriesParallel(plan, library.dictionary(), entriesDependOnTrackData);
      }
      else
      {
        orderIndex.reserve(sourceOrder.size());
        auto headings = reserveHeadings(sourceOrder.size());

        // Entries hold arena and dictionary text, not store pages, so the read
        // snapshot ends before the sort.
        {
          auto const transaction = library.readTransaction();
          auto const reader = library.tracks().reader(transaction);
          auto const& dictionary = library.dictionary();

          reader.visitTracks(sourceOrder,
                             loadMode,
                             [&](TrackId trackId, library::TrackView const& view)
                             {
                               if (!entriesDependOnTrackData || hasRequiredTrackData(view, loadMode))
                               {
                                 auto entry = buildOrderEntry(trackId, view, dictionary, headings);
                                 entry.sourceRank = sourceRankAt(orderIndex.size());
                                 orderIndex.push_back(std::move(entry));
                               }
                             });
        }

        keepHeadings(std::move(headings));

        if (comparator)
        {
          std::ranges::sort(orderIndex, std::ref(comparator));
        }
      }

      rebuildRowIndex();
      buildGroupSections();
      rowsTouchedSinceRebuild = 0;
      auto const allocatedBytes = totalArenaBytes();
      arenaRebaseThresholdBytes = allocatedBytes > std::numeric_limits<std::size_t>::max() / 2U
                                    ? std::numeric_limits<std::size_t>::max()
                                    : std::max(kMinimumArenaRebaseBytes, allocatedBytes * 2U);
    }

    // Each chunk reads through its own read transaction/reader and interns into its own arena shard and
    // dictionary-key cache, so chunks share no mutable state. With a comparator, each chunk sorts its rows while
    // they are still in its worker's cache and the sorted runs merge; without one, chunks concatenate in chunk
    // order to keep upstream source order intact.
    void buildOrderEntriesParallel(async::ChunkPlan const plan,
                                   library::DictionaryStore const& dictionary,
                                   bool const entriesDependOnTrackData)
    {
      auto const [chunkCount, chunkSize] = plan;

      for (std::size_t chunk = 0; chunk < chunkCount; ++chunk)
      {
        parallelArenas.emplace_back();
      }

      if (comparator && chunkCount > 2)
      {
        // Holding the previous order's storage through a merge level would
        // keep a third copy of the rows; two chunks merge straight into it.
        orderIndex = std::vector<OrderEntry>{};
      }

      struct ChunkEntries final
      {
        std::vector<OrderEntry> entries;
        std::vector<EntryHeading> headings;
      };

      auto results = rebuildChunks.mapChunks(
        chunkCount,
        [this, &dictionary, entriesDependOnTrackData, chunkSize](std::size_t const chunk)
        {
          auto const begin = chunk * chunkSize;
          auto const end = std::min(begin + chunkSize, sourceOrder.size());
          auto local = ChunkEntries{.entries = {}, .headings = reserveHeadings(end - begin)};
          local.entries.reserve(end - begin);

          // Entries hold arena and dictionary text, not store pages, so the read
          // snapshot ends before the sort.
          {
            auto const transaction = library.readTransaction();
            auto const reader = library.tracks().reader(transaction);
            auto scratch = std::string{};
            auto textCache = DictionaryTextCache{};
            auto& arena = parallelArenas[chunk].value;
            auto const ids = std::span{sourceOrder}.subspan(begin, end - begin);

            reader.visitTracks(ids,
                               loadMode,
                               [&](TrackId trackId, library::TrackView const& view)
                               {
                                 if (!entriesDependOnTrackData || hasRequiredTrackData(view, loadMode))
                                 {
                                   auto entry = buildOrderEntry(
                                     trackId, view, dictionary, textCache, arena, scratch, local.headings);
                                   entry.sourceRank = sourceRankAt(begin + local.entries.size());
                                   local.entries.push_back(std::move(entry));
                                 }
                               });
          }

          if (comparator)
          {
            std::ranges::sort(local.entries, std::ref(comparator));
          }

          return local;
        });

      auto runs = std::vector<std::vector<OrderEntry>>{};
      runs.reserve(results.size());

      for (auto& result : results)
      {
        keepHeadings(std::move(result.headings));
        runs.push_back(std::move(result.entries));
      }

      if (comparator)
      {
        operationCounts.mergedSortRuns += runs.size();
        mergeRunsInto(std::move(runs), orderIndex);
        return;
      }

      orderIndex.reserve(sourceOrder.size());

      for (auto& run : runs)
      {
        orderIndex.insert(orderIndex.end(), std::make_move_iterator(run.begin()), std::make_move_iterator(run.end()));
      }
    }

    void sortOrderIndex()
    {
      auto const rowCount = orderIndex.size();
      auto const [chunkCount, chunkSize] = rebuildChunkPlan(rowCount, kParallelRebuildMinChunkRows);

      if (chunkCount <= 1)
      {
        std::ranges::sort(orderIndex, std::ref(comparator));
        return;
      }

      // Each chunk sorts its slice in place. The first merge level copies the
      // sorted slices out, so the last can merge back into the order index and
      // reuse its storage. The comparator only reads arena-backed keys, which
      // stay valid.
      static_assert(kParallelRebuildMaxChunks <= 4,
                    "More slices would merge another level while the order index still holds the rows, "
                    "keeping three copies of them.");
      auto slices = std::vector<std::span<OrderEntry const>>{};
      auto sorts = std::vector<compat::MoveOnlyFunction<void()>>{};
      slices.reserve(chunkCount);
      sorts.reserve(chunkCount);

      for (std::size_t chunk = 0; chunk < chunkCount; ++chunk)
      {
        auto const begin = chunk * chunkSize;
        auto const rows = std::span{orderIndex}.subspan(begin, std::min(chunkSize, rowCount - begin));
        slices.emplace_back(rows);
        sorts.emplace_back([this, rows] { std::ranges::sort(rows, std::ref(comparator)); });
      }

      rebuildChunks.runChunks(std::move(sorts));
      operationCounts.mergedSortRuns += chunkCount;

      // Two halves merge in place through a buffer of the shorter one, which
      // costs less than merging them into new storage.
      if (chunkCount == 2)
      {
        std::ranges::inplace_merge(
          orderIndex, orderIndex.begin() + static_cast<std::ptrdiff_t>(chunkSize), std::ref(comparator));
        return;
      }

      mergeRunsInto(mergeRunPairs(slices), orderIndex);
    }

    // An odd last run is copied into a new buffer rather than moved: a slice of orderIndex cannot move out
    // because the final merge level writes over it.
    template<typename Run>
    std::vector<std::vector<OrderEntry>> mergeRunPairs(std::vector<Run> const& runs) const
    {
      return rebuildChunks.mapChunks((runs.size() + 1) / 2,
                                     [this, &runs](std::size_t const pair)
                                     {
                                       auto const& lhs = runs[2 * pair];
                                       auto merged = std::vector<OrderEntry>{};

                                       if ((2 * pair) + 1 == runs.size())
                                       {
                                         merged.assign(lhs.begin(), lhs.end());
                                         return merged;
                                       }

                                       auto const& rhs = runs[(2 * pair) + 1];
                                       merged.reserve(lhs.size() + rhs.size());
                                       std::ranges::merge(lhs, rhs, std::back_inserter(merged), std::ref(comparator));
                                       return merged;
                                     });
    }

    void mergeRunsInto(std::vector<std::vector<OrderEntry>> runs, std::vector<OrderEntry>& out) const
    {
      AO_EXPECTS(runs.size() >= 2);

      while (runs.size() > 2)
      {
        // Keep an odd owned run out of mergeRunPairs so it moves up a level instead of being copied.
        auto optUnpaired = std::optional<std::vector<OrderEntry>>{};

        if (runs.size() % 2 != 0)
        {
          optUnpaired = std::move(runs.back());
          runs.pop_back();
        }

        auto merged = mergeRunPairs(runs);

        if (optUnpaired)
        {
          merged.push_back(std::move(*optUnpaired));
        }

        runs = std::move(merged);
      }

      out.clear();
      out.reserve(runs[0].size() + runs[1].size());
      std::ranges::merge(runs[0], runs[1], std::back_inserter(out), std::ref(comparator));
    }

    void rebuildRowIndex()
    {
      ++operationCounts.rowIndexRebuilds;
      rowIndexByTrackId.clear();
      rowIndexByTrackId.reserve(orderIndex.size());

      for (auto const& [index, entry] : std::views::enumerate(orderIndex))
      {
        rowIndexByTrackId[entry.trackId] = static_cast<std::size_t>(index);
      }
    }

    std::optional<std::size_t> findSectionIndexAt(std::size_t row) const
    {
      auto it =
        std::ranges::upper_bound(sections, row, {}, [](GroupSection const& section) { return section.rows.start; });

      if (it == sections.begin())
      {
        return std::nullopt;
      }

      --it;
      auto const index = static_cast<std::size_t>(it - sections.begin());

      if (auto const& section = sections[index];
          row >= section.rows.start && row < section.rows.start + section.rows.count)
      {
        return index;
      }

      return std::nullopt;
    }

    using TrackIdSet = boost::unordered_flat_set<TrackId, std::hash<TrackId>>;

    struct SourceOrderResolution final
    {
      bool hasStructuralChanges = false;
      std::vector<TrackId> finalTrackIds{};

      std::span<TrackId const> trackIds(std::span<TrackId const> currentTrackIds) const
      {
        return hasStructuralChanges ? std::span<TrackId const>{finalTrackIds} : currentTrackIds;
      }
    };

    bool matchesSource(std::span<TrackId const> expected) const
    {
      auto const& source = sourceLease.source();

      if (source.size() != expected.size())
      {
        return false;
      }

      for (std::size_t index = 0; index < expected.size(); ++index)
      {
        if (source.trackIdAt(index) != expected[index])
        {
          return false;
        }
      }

      return true;
    }

    bool shouldRebase() const
    {
      auto const churnThreshold =
        std::max(kMinimumRowsBetweenRebases, (orderIndex.size() + kRebaseChurnDivisor - 1U) / kRebaseChurnDivisor);
      return rowsTouchedSinceRebuild >= churnThreshold || totalArenaBytes() >= arenaRebaseThresholdBytes;
    }

    std::optional<SourceOrderResolution> resolveFinalSourceOrder(delta::RegularTrackEditScript const& script) const
    {
      auto resolution = SourceOrderResolution{
        .hasStructuralChanges = std::ranges::any_of(script.edits,
                                                    [](delta::RegularTrackEdit const& edit)
                                                    { return !std::holds_alternative<delta::UpdateRange>(edit); }),
      };
      auto finalSourceOrder = std::span<TrackId const>{sourceOrder};

      if (resolution.hasStructuralChanges)
      {
        auto res = delta::apply(sourceOrder, script);

        if (!res)
        {
          return std::nullopt;
        }

        resolution.finalTrackIds = std::move(*res);
        finalSourceOrder = resolution.finalTrackIds;
      }
      else
      {
        for (auto const& edit : script.edits)
        {
          if (auto const& update = std::get<delta::UpdateRange>(edit);
              update.start > sourceOrder.size() || update.trackIds.size() > sourceOrder.size() - update.start ||
              !std::ranges::equal(update.trackIds, finalSourceOrder.subspan(update.start, update.trackIds.size())))
          {
            return std::nullopt;
          }
        }
      }

      if (!matchesSource(finalSourceOrder))
      {
        return std::nullopt;
      }

      return resolution;
    }

    static void collectChangedTrackIds(delta::RegularTrackEditScript const& script,
                                       bool const entriesDependOnTrackData,
                                       TrackIdSet& replacementIds,
                                       TrackIdSet& excludedIds,
                                       TrackIdSet& changedIds)
    {
      for (auto const& edit : script.edits)
      {
        std::visit(
          [&](auto const& range)
          {
            using Range = std::remove_cvref_t<decltype(range)>;

            if constexpr (std::same_as<Range, delta::InsertRange>)
            {
              replacementIds.insert(range.trackIds.begin(), range.trackIds.end());
              excludedIds.insert(range.trackIds.begin(), range.trackIds.end());
              changedIds.insert(range.trackIds.begin(), range.trackIds.end());
            }
            else if constexpr (std::same_as<Range, delta::RemoveRange>)
            {
              excludedIds.insert(range.trackIds.begin(), range.trackIds.end());
              changedIds.insert(range.trackIds.begin(), range.trackIds.end());
            }
            else if constexpr (std::same_as<Range, delta::UpdateRange>)
            {
              changedIds.insert(range.trackIds.begin(), range.trackIds.end());

              if (entriesDependOnTrackData)
              {
                replacementIds.insert(range.trackIds.begin(), range.trackIds.end());
                excludedIds.insert(range.trackIds.begin(), range.trackIds.end());
              }
            }
          },
          edit);
      }
    }

    std::vector<OrderEntry> retainOrderEntries(TrackIdSet const& excludedIds) const
    {
      auto retainedEntries = std::vector<OrderEntry>{};
      retainedEntries.reserve(orderIndex.size());

      for (auto const& entry : orderIndex)
      {
        if (!excludedIds.contains(entry.trackId))
        {
          retainedEntries.push_back(entry);
        }
      }

      return retainedEntries;
    }

    std::optional<std::vector<OrderEntry>> buildReplacementEntries(TrackIdSet const& replacementIds,
                                                                   std::span<TrackId const> finalSourceOrder,
                                                                   bool const entriesDependOnTrackData)
    {
      auto replacementEntries = std::vector<OrderEntry>{};
      replacementEntries.reserve(replacementIds.size());

      if (replacementIds.empty())
      {
        return replacementEntries;
      }

      auto headings = reserveHeadings(replacementIds.size());
      auto const transaction = library.readTransaction();
      auto const reader = library.tracks().reader(transaction);
      auto const& dictionary = library.dictionary();

      for (auto const trackId : finalSourceOrder)
      {
        if (!replacementIds.contains(trackId))
        {
          continue;
        }

        auto const optView = reader.get(trackId, loadMode);

        if (!optView || (entriesDependOnTrackData && !hasRequiredTrackData(*optView, loadMode)))
        {
          return std::nullopt;
        }

        replacementEntries.push_back(entriesDependOnTrackData ? buildOrderEntry(trackId, *optView, dictionary, headings)
                                                              : OrderEntry{.trackId = trackId});
      }

      keepHeadings(std::move(headings));
      return replacementEntries;
    }

    std::optional<std::vector<OrderEntry>> mergeIncrementalOrder(std::span<TrackId const> finalSourceOrder,
                                                                 std::vector<OrderEntry> retainedEntries,
                                                                 std::vector<OrderEntry> replacementEntries)
    {
      auto updatedOrder = std::vector<OrderEntry>{};
      updatedOrder.reserve(finalSourceOrder.size());

      if (comparator)
      {
        auto sourceRanks = boost::unordered_flat_map<TrackId, std::size_t, std::hash<TrackId>>{};
        sourceRanks.reserve(finalSourceOrder.size());

        for (std::size_t index = 0; index < finalSourceOrder.size(); ++index)
        {
          sourceRanks.emplace(finalSourceOrder[index], index);
        }

        // Both ranges must belong to the final source membership. A missing
        // rank is an invariant violation, not a fallback ordering case.
        for (auto& entry : retainedEntries)
        {
          auto const rank = sourceRanks.find(entry.trackId);
          AO_INVARIANT(rank != sourceRanks.end(), "Retained projection entry is absent from the final source");
          entry.sourceRank = sourceRankAt(rank->second);
        }

        for (auto& entry : replacementEntries)
        {
          auto const rank = sourceRanks.find(entry.trackId);
          AO_INVARIANT(rank != sourceRanks.end(), "Replacement projection entry is absent from the final source");
          entry.sourceRank = sourceRankAt(rank->second);
        }

        // Moves are remove/insert pairs, so moved and updated entries are
        // replacements. Retained entries keep their keys and relative source
        // order, and remain sorted after their ranks are refreshed.
        std::ranges::sort(replacementEntries, std::ref(comparator));
        std::ranges::merge(retainedEntries, replacementEntries, std::back_inserter(updatedOrder), std::ref(comparator));
        return updatedOrder;
      }

      auto retainedIndex = boost::unordered_flat_map<TrackId, std::size_t, std::hash<TrackId>>{};
      auto replacementIndex = boost::unordered_flat_map<TrackId, std::size_t, std::hash<TrackId>>{};
      retainedIndex.reserve(retainedEntries.size());
      replacementIndex.reserve(replacementEntries.size());

      for (std::size_t index = 0; index < retainedEntries.size(); ++index)
      {
        retainedIndex.emplace(retainedEntries[index].trackId, index);
      }

      for (std::size_t index = 0; index < replacementEntries.size(); ++index)
      {
        replacementIndex.emplace(replacementEntries[index].trackId, index);
      }

      for (auto const trackId : finalSourceOrder)
      {
        if (auto const replacementIt = replacementIndex.find(trackId); replacementIt != replacementIndex.end())
        {
          updatedOrder.push_back(replacementEntries[replacementIt->second]);
        }
        else if (auto const retainedIt = retainedIndex.find(trackId); retainedIt != retainedIndex.end())
        {
          updatedOrder.push_back(retainedEntries[retainedIt->second]);
        }
        else
        {
          return std::nullopt;
        }
      }

      return updatedOrder;
    }

    void finishIncrementalBatch(bool const hasStructuralChanges,
                                std::vector<TrackId> finalSourceOrderStorage,
                                std::vector<OrderEntry> updatedOrder,
                                std::size_t const changedCount)
    {
      if (hasStructuralChanges)
      {
        sourceOrder = std::move(finalSourceOrderStorage);
      }

      orderIndex = std::move(updatedOrder);
      ++operationCounts.incrementalProjectionUpdates;

      if (changedCount > std::numeric_limits<std::size_t>::max() - rowsTouchedSinceRebuild)
      {
        rowsTouchedSinceRebuild = std::numeric_limits<std::size_t>::max();
      }
      else
      {
        rowsTouchedSinceRebuild += changedCount;
      }

      if (shouldRebase())
      {
        ++operationCounts.arenaRebases;
        rebuildOrderIndex();
      }
      else
      {
        rebuildRowIndex();
        buildGroupSections();
      }
    }

    enum class IncrementalBatchStatus : std::uint8_t
    {
      Applied,
      SnapshotMismatch,
      InvalidSourceScript,
    };

    IncrementalBatchStatus tryApplyIncrementalBatch(delta::RegularTrackEditScript const& script)
    {
      auto optSourceOrderResolution = resolveFinalSourceOrder(script);

      if (!optSourceOrderResolution)
      {
        return IncrementalBatchStatus::InvalidSourceScript;
      }

      auto sourceOrderResolution = std::move(*optSourceOrderResolution);
      auto const finalSourceOrder = sourceOrderResolution.trackIds(sourceOrder);
      auto replacementIds = TrackIdSet{};
      auto excludedIds = TrackIdSet{};
      auto changedIds = TrackIdSet{};
      bool const entriesDependOnTrackData = comparator || presentation.groupBy != TrackGroupKey::None;
      collectChangedTrackIds(script, entriesDependOnTrackData, replacementIds, excludedIds, changedIds);
      auto retainedEntries = retainOrderEntries(excludedIds);
      auto optReplacementEntries = buildReplacementEntries(replacementIds, finalSourceOrder, entriesDependOnTrackData);

      if (!optReplacementEntries || retainedEntries.size() + optReplacementEntries->size() != finalSourceOrder.size())
      {
        return IncrementalBatchStatus::SnapshotMismatch;
      }

      auto optUpdatedOrder =
        mergeIncrementalOrder(finalSourceOrder, std::move(retainedEntries), std::move(*optReplacementEntries));

      if (!optUpdatedOrder)
      {
        // With a source-validated script and the retained/replacement entry count
        // already matching the final source order, a failed merge is internal
        // divergence, not a snapshot condition; keep it fatal.
        return IncrementalBatchStatus::InvalidSourceScript;
      }

      finishIncrementalBatch(sourceOrderResolution.hasStructuralChanges,
                             std::move(sourceOrderResolution.finalTrackIds),
                             std::move(*optUpdatedOrder),
                             changedIds.size());
      return IncrementalBatchStatus::Applied;
    }

    struct SectionFingerprint final
    {
      std::size_t sectionCount = 0;
      std::size_t hash = 0;

      bool operator==(SectionFingerprint const&) const = default;
    };

    using TrackIndexMap = boost::unordered_flat_map<TrackId, std::size_t, std::hash<TrackId>>;

    std::vector<TrackId> projectionTrackIds() const
    {
      auto trackIds = std::vector<TrackId>{};
      trackIds.reserve(orderIndex.size());

      for (auto const& entry : orderIndex)
      {
        trackIds.push_back(entry.trackId);
      }

      return trackIds;
    }

    static void combineHash(std::size_t& seed, std::size_t const value) noexcept
    {
      constexpr std::size_t kGoldenRatio = 0x9e3779b9U;
      constexpr std::size_t kLeftShift = 6;
      constexpr std::size_t kRightShift = 2;
      seed ^= value + kGoldenRatio + (seed << kLeftShift) + (seed >> kRightShift);
    }

    static void combineHeadingHash(std::size_t& seed, GroupSection::HeadingValue const& heading) noexcept
    {
      combineHash(seed, heading.index());
      std::visit(
        [&seed]<typename Value>(Value const& value)
        {
          // std::monostate and VariousArtists carry no value; the index above tells them apart.
          if constexpr (std::same_as<Value, MissingTrackValueKind>)
          {
            combineHash(seed, static_cast<std::size_t>(value));
          }
          else if constexpr (!std::same_as<Value, std::monostate> && !std::same_as<Value, VariousArtists>)
          {
            combineHash(seed, std::hash<Value>{}(value));
          }
        },
        heading);
    }

    SectionFingerprint sectionFingerprint() const noexcept
    {
      auto fingerprint = SectionFingerprint{.sectionCount = sections.size()};

      for (auto const& section : sections)
      {
        combineHash(fingerprint.hash, std::hash<std::string_view>{}(section.identity.first.view()));
        combineHash(fingerprint.hash, std::hash<std::string_view>{}(section.identity.second.view()));
        combineHeadingHash(fingerprint.hash, section.primary);
        combineHeadingHash(fingerprint.hash, section.secondary);
        combineHeadingHash(fingerprint.hash, section.tertiary);
        combineHash(fingerprint.hash, std::hash<ResourceId>{}(section.imageId));
      }

      return fingerprint;
    }

    static TrackIndexMap makeTrackIndex(std::span<TrackId const> trackIds)
    {
      auto indexByTrackId = TrackIndexMap{};
      indexByTrackId.reserve(trackIds.size());

      for (std::size_t index = 0; index < trackIds.size(); ++index)
      {
        indexByTrackId.emplace(trackIds[index], index);
      }

      return indexByTrackId;
    }

    static std::size_t finalSizeOf(TrackListProjectionDeltaBatch const& batch, std::size_t initialSize)
    {
      auto size = initialSize;

      for (auto const& delta : batch.deltas)
      {
        if (auto const* insertion = std::get_if<ProjectionInsertRange>(&delta); insertion != nullptr)
        {
          size += insertion->range.count;
        }
        else if (auto const* removal = std::get_if<ProjectionRemoveRange>(&delta); removal != nullptr)
        {
          size -= removal->range.count;
        }
      }

      return size;
    }

    void publishBatch(TrackListProjectionDeltaBatch batch, std::size_t previousSize)
    {
      if (sourceInvalidated)
      {
        return;
      }

      AO_INVARIANT(!batch.deltas.empty() && isValidTrackListProjectionDeltaBatch(batch, previousSize) &&
                   !std::holds_alternative<ProjectionSourceInvalidated>(batch.deltas.front()));

      changedSignal.emit(batch);
    }

    void publishReset(std::size_t previousSize, ProjectionReset reset = {})
    {
      auto batch = TrackListProjectionDeltaBatch{};
      batch.deltas.emplace_back(std::move(reset));
      publishBatch(std::move(batch), previousSize);
    }

    void publishSourceInvalidated()
    {
      if (sourceInvalidated)
      {
        return;
      }

      sourceInvalidated = true;
      sourceSubscription.reset();
      sourceOrder.clear();
      orderIndex.clear();
      rowIndexByTrackId.clear();
      sections.clear();
      clearDerivedTextStorage();
      rowsTouchedSinceRebuild = 0;
      auto const batch = TrackListProjectionDeltaBatch{.deltas = {ProjectionSourceInvalidated{}}};
      changedSignal.emitAndDisconnect(batch);
    }

    static bool matchesSourceOrderBatch(std::vector<TrackId> const& previousTrackIds,
                                        delta::RegularTrackEditScript const& script,
                                        std::vector<TrackId> const& finalTrackIds)
    {
      auto const res = delta::apply(previousTrackIds, script);
      return res && *res == finalTrackIds;
    }

    void publishReconciledSourceBatch(std::vector<TrackId> const& previousTrackIds,
                                      delta::RegularTrackEditScript const& sourceScript,
                                      std::size_t previousSize)
    {
      auto const finalTrackIds = projectionTrackIds();
      auto updatedTrackIds = std::vector<TrackId>{};

      for (auto const& edit : sourceScript.edits)
      {
        if (auto const* update = std::get_if<delta::UpdateRange>(&edit); update != nullptr)
        {
          updatedTrackIds.append_range(update->trackIds);
        }
      }

      auto preferredMovedIds = std::vector<TrackId>{};

      if (!updatedTrackIds.empty())
      {
        auto const previousIndex = makeTrackIndex(previousTrackIds);

        for (auto const trackId : updatedTrackIds)
        {
          auto const previous = previousIndex.find(trackId);

          if (auto const final = rowIndexByTrackId.find(trackId);
              previous != previousIndex.end() && final != rowIndexByTrackId.end() && previous->second != final->second)
          {
            preferredMovedIds.push_back(trackId);
          }
        }
      }

      auto const script = delta::diff(previousTrackIds, finalTrackIds, updatedTrackIds, preferredMovedIds);

      auto const appliedRes = delta::apply(previousTrackIds, script);
      AO_INVARIANT(
        appliedRes && *appliedRes == finalTrackIds, "Projection sort diff does not reproduce its final order");

      auto batch = eraseTrackIds(script);

      if (batch.deltas.empty())
      {
        return;
      }

      auto const validBatch = isValidTrackListProjectionDeltaBatch(batch, previousSize) &&
                              finalSizeOf(batch, previousSize) == orderIndex.size();
      AO_INVARIANT(validBatch, "Projection sort ranges do not match its final size");

      publishBatch(std::move(batch), previousSize);
    }

    void handleSourceBatch(TrackSourceDelta const& sourceBatch)
    {
      if (sourceInvalidated)
      {
        return;
      }

      if (std::holds_alternative<SourceInvalidated>(sourceBatch))
      {
        publishSourceInvalidated();
        return;
      }

      auto const previousSize = orderIndex.size();

      if (std::holds_alternative<SourceReset>(sourceBatch))
      {
        rebuildOrderIndex();
        publishReset(previousSize);
        return;
      }

      auto const previousTrackIds = projectionTrackIds();
      auto const previousHadMissingTracks = orderIndex.size() != sourceOrder.size();
      auto const previousSections = sectionFingerprint();
      auto const& script = std::get<delta::RegularTrackEditScript>(sourceBatch);
      auto const incrementalStatus = tryApplyIncrementalBatch(script);

      if (incrementalStatus == IncrementalBatchStatus::SnapshotMismatch)
      {
        // The store no longer holds a row the script names, or the projection
        // already misses source tracks: a rebuild read a newer LMDB snapshot
        // where a track was deleted ahead of the LibraryChanges removal, or
        // the replacement row is structurally invalid. Reconcile against the
        // updated source and current snapshot until the removal arrives. A
        // mismatch with every row present can only be internal divergence;
        // the counter keeps that silently healed class observable.
        ++operationCounts.snapshotMismatchResets;
        rebuildOrderIndex();
        publishReset(previousSize);
        return;
      }

      auto const incrementalApplied = incrementalStatus == IncrementalBatchStatus::Applied;
      AO_INVARIANT(incrementalApplied, "Projection incremental batch is inconsistent with its source or stored tracks");

      if (previousSections != sectionFingerprint())
      {
        publishReset(previousSize, makeSectionReset(script));
        return;
      }

      // The rebase inside tryApplyIncrementalBatch can shrink orderIndex below
      // sourceOrder when it rereads a track deleted ahead of its removal
      // delivery. rebuildOrderIndex refreshes both containers from one source
      // snapshot, so comparing sizes detects that divergence completely.
      if (comparator || previousHadMissingTracks || orderIndex.size() != sourceOrder.size())
      {
        publishReconciledSourceBatch(previousTrackIds, script, previousSize);
        return;
      }

      auto const finalTrackIds = projectionTrackIds();
      auto const sourceOrderMatches = matchesSourceOrderBatch(previousTrackIds, script, finalTrackIds);
      AO_INVARIANT(sourceOrderMatches, "Projection source-order script does not reproduce its final order");

      auto batch = eraseTrackIds(script);
      auto const validBatch = isValidTrackListProjectionDeltaBatch(batch, previousSize) &&
                              finalSizeOf(batch, previousSize) == orderIndex.size();
      AO_INVARIANT(validBatch, "Projection source-order ranges do not match its final size");

      publishBatch(std::move(batch), previousSize);
    }
  };

  TrackListProjection::TrackListProjection(ViewId viewId,
                                           TrackSourceLease sourceLease,
                                           library::MusicLibrary const& library,
                                           TextOrderingPolicy const* textOrderingPolicy)
    : _implPtr{
        std::make_unique<Impl>(viewId,
                               std::move(sourceLease),
                               library,
                               TrackPresentationSpec{.sortBy = {}},
                               textOrderingPolicy,
                               async::ChunkRunner{}),
      }
  {
  }

  TrackListProjection::TrackListProjection(ViewId viewId,
                                           TrackSourceLease sourceLease,
                                           library::MusicLibrary const& library,
                                           TrackPresentationSpec const& presentation,
                                           TextOrderingPolicy const* textOrderingPolicy,
                                           async::ChunkRunner rebuildChunks)
    : _implPtr{
        std::make_unique<Impl>(viewId,
                               std::move(sourceLease),
                               library,
                               normalizeTrackPresentationSpec(presentation),
                               textOrderingPolicy,
                               rebuildChunks),
      }
  {
  }

  TrackListProjection::~TrackListProjection() = default;

  ViewId TrackListProjection::viewId() const noexcept
  {
    return _implPtr->viewId;
  }

  void TrackListProjection::setPresentation(TrackPresentationSpec const& presentation)
  {
    if (_implPtr->sourceInvalidated)
    {
      return;
    }

    auto const previousSize = _implPtr->orderIndex.size();
    auto spec = normalizeTrackPresentationSpec(presentation);
    auto sortBy = spec.effectiveSortBy();
    auto comparator = buildComparator(sortBy, spec);
    auto const loadMode = computeLoadMode(sortBy, spec.groupBy);
    auto const sameLoadMode = _implPtr->loadMode == loadMode;
    auto const sameOrder = sameLoadMode && _implPtr->comparator == comparator;
    auto const headerOnly = sameOrder && _implPtr->presentation.hasOnlyColumnSortChange(spec);

    // An unchanged grouping supplies the same implicit group keys. The remaining
    // keys can be reused regardless of their precedence or direction.
    auto const reuseKeys = !sameOrder && sameLoadMode && _implPtr->presentation.groupBy == spec.groupBy &&
                           _implPtr->comparator && comparator &&
                           hasSameSortFields(_implPtr->comparator.rowOrder, comparator.rowOrder);
    _implPtr->presentation = std::move(spec);
    _implPtr->sortBy = std::move(sortBy);
    _implPtr->comparator = std::move(comparator);
    _implPtr->loadMode = loadMode;

    if (reuseKeys)
    {
      _implPtr->sortOrderIndex();
      _implPtr->rebuildRowIndex();
      _implPtr->buildGroupSections();
    }
    else if (!sameOrder)
    {
      _implPtr->rebuildOrderIndex();
    }

    // ViewService publishes the new column marker independently of row deltas.
    if (!headerOnly)
    {
      _implPtr->publishReset(previousSize);
    }
  }

  std::size_t TrackListProjection::size() const noexcept
  {
    return _implPtr->orderIndex.size();
  }

  TrackId TrackListProjection::trackIdAt(std::size_t index) const
  {
    if (index >= _implPtr->orderIndex.size())
    {
      return kInvalidTrackId;
    }

    return _implPtr->orderIndex[index].trackId;
  }

  std::optional<std::size_t> TrackListProjection::indexOf(TrackId trackId) const noexcept
  {
    if (auto const it = _implPtr->rowIndexByTrackId.find(trackId); it != _implPtr->rowIndexByTrackId.end())
    {
      return it->second;
    }

    return std::nullopt;
  }

  TrackPresentationSpec TrackListProjection::presentation() const
  {
    auto spec = _implPtr->presentation;

    // Keep the fallback in the snapshot so change detection can distinguish
    // inferred redundant fields from the same fields supplied explicitly.
    if (spec.redundantFields.empty() && spec.groupBy != TrackGroupKey::None)
    {
      for (auto const& preset : builtinTrackPresentationPresets())
      {
        if (preset.spec.groupBy == spec.groupBy)
        {
          spec.redundantFields = preset.spec.redundantFields;
          break;
        }
      }
    }

    return spec;
  }

  std::size_t TrackListProjection::groupCount() const noexcept
  {
    return _implPtr->sections.size();
  }

  TrackGroupSectionSnapshot TrackListProjection::groupAt(std::size_t groupIndex) const
  {
    if (groupIndex >= _implPtr->sections.size())
    {
      return {};
    }

    auto const& section = _implPtr->sections[groupIndex];
    return TrackGroupSectionSnapshot{
      .rows = section.rows,
      .heading =
        TrackGroupHeading{
          .primary = ownHeadingValue(section.primary),
          .secondary = ownHeadingValue(section.secondary),
          .tertiary = ownHeadingValue(section.tertiary),
        },
      .imageId = section.imageId,
    };
  }

  std::optional<std::size_t> TrackListProjection::groupIndexAt(std::size_t rowIndex) const
  {
    return _implPtr->findSectionIndexAt(rowIndex);
  }

  std::optional<TrackRowRange> TrackListProjection::groupRangeAt(std::size_t rowIndex) const noexcept
  {
    auto const optSectionIndex = _implPtr->findSectionIndexAt(rowIndex);

    if (!optSectionIndex)
    {
      return std::nullopt;
    }

    return _implPtr->sections[*optSectionIndex].rows;
  }

  async::Subscription TrackListProjection::subscribe(
    compat::MoveOnlyFunction<void(TrackListProjectionDeltaBatch const&)> handler) const
  {
    AO_EXPECTS(static_cast<bool>(handler), "Track-list projection subscription handler must not be empty");

    if (_implPtr->sourceInvalidated)
    {
      handler(TrackListProjectionDeltaBatch{.deltas = {ProjectionSourceInvalidated{}}});
      return {};
    }

    auto const handlerPtr =
      std::make_shared<compat::MoveOnlyFunction<void(TrackListProjectionDeltaBatch const&)>>(std::move(handler));
    auto subscription = _implPtr->changedSignal.connect([handlerPtr](TrackListProjectionDeltaBatch const& batch)
                                                        { (*handlerPtr)(batch); });

    (*handlerPtr)(TrackListProjectionDeltaBatch{.deltas = {ProjectionReset{}}});

    return subscription;
  }

  namespace detail
  {
    TrackListProjectionOperationCounts RuntimeOperationProbe::counts(TrackListProjection const& projection) noexcept
    {
      return projection._implPtr->operationCounts;
    }

    TrackListProjectionStorageSizes RuntimeOperationProbe::projectionStorageSizes() noexcept
    {
      return {
        .sortKeys = sizeof(SortKeys),
        .orderEntry = sizeof(OrderEntry),
        .entryHeading = sizeof(EntryHeading),
        .dictionaryCacheEntry = sizeof(DictionaryTextCache::value_type),
      };
    }
  } // namespace detail
  void TrackListProjection::setTextOrderingPolicy(std::shared_ptr<TextOrderingPolicy const> policyPtr)
  {
    auto const changed = _implPtr->textOrderingPolicy != policyPtr.get();
    _implPtr->updatedTextOrderingPolicyPtr = std::move(policyPtr);
    _implPtr->textOrderingPolicy = _implPtr->updatedTextOrderingPolicyPtr.get();

    if (!changed || _implPtr->sourceInvalidated)
    {
      return;
    }

    auto const previousSize = size();
    _implPtr->rebuildOrderIndex();
    _implPtr->publishReset(previousSize);
  }
} // namespace ao::rt
