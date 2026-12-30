// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/library/LibrarySnapshot.h>

#include "runtime/TrackFieldReaderInternal.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/library/CoverArt.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/LibraryUri.h>
#include <ao/library/ListStore.h>
#include <ao/library/ListView.h>
#include <ao/library/MetadataLayout.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/query/ExecutionPlan.h>
#include <ao/query/Field.h>
#include <ao/query/FieldIds.h>
#include <ao/query/FormatExpression.h>
#include <ao/query/FormatPlan.h>
#include <ao/query/Parser.h>
#include <ao/query/PlanEvaluator.h>
#include <ao/query/QueryCompilation.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackFieldValue.h>
#include <ao/rt/TrackRow.h>
#include <ao/utility/Uuid.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt
{
  namespace
  {
    std::string resolveDictionaryId(library::DictionaryStore const& dictionary, DictionaryId id)
    {
      if (id == kInvalidDictionaryId)
      {
        return {};
      }

      return std::string{dictionary.getOrDefault(id)};
    }

    std::vector<std::string> resolveTagNames(library::TrackView::TagProxy tags,
                                             library::DictionaryStore const& dictionary)
    {
      auto result = std::vector<std::string>{};
      result.reserve(tags.count());

      for (auto const tagId : tags)
      {
        if (auto const optTag = dictionary.findText(tagId); optTag)
        {
          result.emplace_back(*optTag);
        }
      }

      return result;
    }

    using TagCountsById = std::unordered_map<DictionaryId, std::size_t>;

    void countTags(library::TrackView::TagProxy tags, TagCountsById& counts)
    {
      // Admission and Track preparation guarantee unique tag IDs within each Track.
      for (auto const tagId : tags)
      {
        ++counts[tagId];
      }
    }

    std::vector<std::pair<std::string, std::size_t>> resolveTagCounts(TagCountsById const& counts,
                                                                      library::DictionaryStore const& dictionary)
    {
      auto result = std::vector<std::pair<std::string, std::size_t>>{};
      result.reserve(counts.size());

      for (auto const& [tagId, count] : counts)
      {
        if (auto const optTag = dictionary.findText(tagId); optTag)
        {
          result.emplace_back(*optTag, count);
        }
      }

      return result;
    }

    std::optional<std::filesystem::path> resolveLibraryPath(std::filesystem::path const& libraryRoot,
                                                            std::string_view uri)
    {
      if (uri.empty())
      {
        return std::nullopt;
      }

      auto parsedRes = library::LibraryUri::parse(uri);

      if (!parsedRes)
      {
        return std::nullopt;
      }

      auto resolvedRes = parsedRes->resolveUnder(libraryRoot);
      return resolvedRes ? std::optional<std::filesystem::path>{std::move(*resolvedRes)} : std::nullopt;
    }

    ResourceId primaryCoverArtId(library::TrackView const& view)
    {
      return view.coverArt()
        .primary()
        .transform([](library::CoverArt cover) { return cover.resourceId; })
        .value_or(kInvalidResourceId);
    }

    TrackRow rowDataFromView(TrackId id,
                             library::MusicLibrary const& library,
                             library::TrackView const& view,
                             library::ReadTransaction const& transaction,
                             TrackRowPathMode const pathMode)
    {
      auto const& dictionary = library.dictionary();
      auto const metadata = view.metadata();
      auto const title = metadata.title();
      auto const property = view.property();
      auto const uri = property.uri();
      auto const work = view.work();
      auto const performance = view.performance();
      auto const conductors = performance.credits(library::CreditKind::Conductor);
      auto const ensembles = performance.credits(library::CreditKind::Ensemble);
      auto const soloists = performance.credits(library::CreditKind::Soloist);

      auto const optManifest = library.manifest().reader(transaction).get(uri);
      AO_INVARIANT(optManifest, "Track {} has no manifest binding for '{}' after library validation", id.raw(), uri);

      auto const resolvePath =
        pathMode == TrackRowPathMode::Resolve || (pathMode == TrackRowPathMode::IfUntitled && title.empty());

      return TrackRow{
        .id = id,
        .coverArtId = primaryCoverArtId(view),
        .optUriPath = resolvePath ? resolveLibraryPath(library.rootPath(), uri) : std::nullopt,
        .title = std::string{title},
        .artist = resolveDictionaryId(dictionary, metadata.artistId()),
        .album = resolveDictionaryId(dictionary, metadata.albumId()),
        .albumArtist = resolveDictionaryId(dictionary, metadata.albumArtistId()),
        .genre = resolveDictionaryId(dictionary, metadata.genreId()),
        .composer = resolveDictionaryId(dictionary, metadata.composerId()),
        .conductor = conductors.empty() ? std::string{} : resolveDictionaryId(dictionary, conductors.front().nameId),
        .ensemble = ensembles.empty() ? std::string{} : resolveDictionaryId(dictionary, ensembles.front().nameId),
        .work = resolveDictionaryId(dictionary, work.workId()),
        .movement = resolveDictionaryId(dictionary, work.movementId()),
        .soloist = soloists.empty() ? std::string{} : resolveDictionaryId(dictionary, soloists.front().nameId),
        .tags = resolveTagNames(view.tags(), dictionary),
        .duration = property.duration(),
        .conductorCount = static_cast<std::uint16_t>(conductors.size()),
        .ensembleCount = static_cast<std::uint16_t>(ensembles.size()),
        .soloistCount = static_cast<std::uint16_t>(soloists.size()),
        .year = metadata.year(),
        .recordingDate = performance.recordingDate(),
        .discNumber = metadata.discNumber(),
        .discTotal = metadata.discTotal(),
        .trackNumber = metadata.trackNumber(),
        .trackTotal = metadata.trackTotal(),
        .movementNumber = work.movementNumber(),
        .movementTotal = work.movementTotal(),
        .sampleRate = property.sampleRate().raw(),
        .channels = property.channels().raw(),
        .bitDepth = property.bitDepth().raw(),
        .codec = property.codec(),
        .bitrate = property.bitrate().raw(),
        .fileSize = optManifest->fileSize(),
        .optModifiedTime = optManifest->mtime(),
        .status = optManifest->status(),
      };
    }

    struct SelectionScope final
    {
      std::size_t parent = 0;
      query::ExecutionPlan plan{};
      std::size_t count = 0;
      bool matches = true;
    };

    struct SelectionScopes final
    {
      std::vector<SelectionScope> ordered{SelectionScope{}};
      std::unordered_map<ListId, std::optional<std::size_t>> indices{{kInvalidListId, 0}};
      std::map<std::pair<std::size_t, std::string_view>, std::size_t> byPredicate{};

      void include(library::ListStore::Reader const& reader, ListId id)
      {
        // Mark the path unavailable until its parent has resolved. A broken chain or cycle
        // then blocks only its own descendants, without recursing or opening another reader.
        auto pending = std::vector<std::pair<ListId, std::string_view>>{};

        while (indices.try_emplace(id, std::nullopt).second)
        {
          auto const optView = reader.get(id);

          if (!optView)
          {
            return;
          }

          pending.emplace_back(id, optView->filter());
          id = optView->parentId();
        }

        auto optParent = indices.at(id);

        while (optParent && !pending.empty())
        {
          auto const [listId, filter] = pending.back();
          pending.pop_back();
          auto const key = std::pair<std::size_t, std::string_view>{*optParent, filter};

          if (auto const it = byPredicate.find(key); it != byPredicate.end())
          {
            optParent = it->second;
            indices.at(listId) = optParent;
            continue;
          }

          auto expressionRes = query::parse(filter.empty() ? "true" : filter);

          if (!expressionRes)
          {
            return;
          }

          auto planRes = query::compileQuery(*expressionRes);

          if (!planRes)
          {
            return;
          }

          ordered.push_back(SelectionScope{.parent = *optParent, .plan = std::move(*planRes)});
          optParent = ordered.size() - 1;
          byPredicate.emplace(key, *optParent);
          indices.at(listId) = optParent;
        }
      }

      void count(library::TrackStore::Reader const& reader,
                 library::DictionaryReadContext const& dictionary,
                 std::span<TrackId const> trackIds)
      {
        using LoadMode = library::TrackStore::Reader::LoadMode;
        auto bindings = std::vector<query::PlanBinding>{};
        bindings.reserve(ordered.size() - 1);
        auto profile = query::AccessProfile::HotOnly;

        for (std::size_t i = 1; i < ordered.size(); ++i)
        {
          auto const& plan = ordered[i].plan;
          profile = query::combineAccessProfiles(profile, query::accessProfile(plan));
          bindings.emplace_back(plan, dictionary);
        }

        auto const mode = profile == query::AccessProfile::HotOnly ? LoadMode::Hot : LoadMode::Both;
        auto const evaluator = query::PlanEvaluator{};

        reader.visitTracks(trackIds,
                           mode,
                           [&](TrackId, library::TrackView const& track)
                           {
                             if (!query::hasRequiredTrackData(profile, track))
                             {
                               return;
                             }

                             ++ordered.front().count;

                             for (std::size_t i = 1; i < ordered.size(); ++i)
                             {
                               auto& scope = ordered[i];
                               scope.matches =
                                 ordered[scope.parent].matches && evaluator.matches(bindings[i - 1], track);
                               scope.count += static_cast<std::size_t>(scope.matches);
                             }
                           });
      }
    };

    ListNode listNodeDataFromView(ListId id, library::ListView const& view)
    {
      return ListNode{
        .id = id,
        .parentId = view.parentId(),
        .name = std::string{view.name()},
        .description = std::string{view.description()},
        .expression = std::string{view.filter()},
      };
    }
  } // namespace

  struct LibrarySnapshot::Impl final
  {
    library::MusicLibrary const& library;
    library::ReadTransaction transaction;
    std::uint64_t revision = 0;

    explicit Impl(library::MusicLibrary const& library)
      : library{library}, transaction{library.readTransaction()}, revision{library.libraryRevision(transaction)}
    {
    }

    /**
     * A track that no longer exists is skipped rather than reported, so it increments no counter: every count
     * then falls below the selection size, which is what collapses a shared-tag intersection to empty.
     */
    std::vector<std::pair<std::string, std::size_t>> aggregateSelectionTags(
      std::span<TrackId const> const trackIds) const
    {
      if (trackIds.empty())
      {
        return {};
      }

      auto const reader = library.tracks().reader(transaction);
      auto membershipCounts = TagCountsById{};

      for (auto const trackId : trackIds)
      {
        auto const optView = reader.get(trackId, library::TrackStore::Reader::LoadMode::Hot);

        if (!optView || !optView->isHotValid())
        {
          continue;
        }

        countTags(optView->tags(), membershipCounts);
      }

      auto counts = resolveTagCounts(membershipCounts, library.dictionary());
      std::ranges::sort(counts, {}, &std::pair<std::string, std::size_t>::first);
      return counts;
    }
  };

  bool LibrarySnapshot::isFor(library::MusicLibrary const& library) const noexcept
  {
    return _implPtr && &_implPtr->library == &library;
  }

  LibrarySnapshot::LibrarySnapshot(library::MusicLibrary const& library)
    : _implPtr{std::make_unique<Impl>(library)}
  {
  }

  LibrarySnapshot::LibrarySnapshot(LibrarySnapshot&&) noexcept = default;
  LibrarySnapshot& LibrarySnapshot::operator=(LibrarySnapshot&&) noexcept = default;
  LibrarySnapshot::~LibrarySnapshot() = default;

  std::uint64_t LibrarySnapshot::revision() const noexcept
  {
    return _implPtr->revision;
  }

  utility::UuidBytes LibrarySnapshot::libraryId() const
  {
    return _implPtr->library.metadataHeader(_implPtr->transaction).libraryId;
  }

  std::optional<TrackRow> LibrarySnapshot::trackRow(TrackId id) const
  {
    return trackRow(id, TrackRowPathMode::Resolve);
  }

  std::optional<TrackRow> LibrarySnapshot::trackRow(TrackId const id, TrackRowPathMode const pathMode) const
  {
    auto const& library = _implPtr->library;
    auto const& transaction = _implPtr->transaction;
    auto const reader = library.tracks().reader(transaction);
    auto const optView = reader.get(id, library::TrackStore::Reader::LoadMode::Both);

    if (!optView || !optView->isHotValid() || !optView->isColdValid())
    {
      return std::nullopt;
    }

    return rowDataFromView(id, library, *optView, transaction, pathMode);
  }

  std::optional<std::string> LibrarySnapshot::formatTrack(TrackId const id, query::FormatPlan const& plan) const
  {
    auto const& library = _implPtr->library;
    auto const reader = library.tracks().reader(_implPtr->transaction);
    auto const optView = reader.get(id, library::TrackStore::Reader::LoadMode::Both);

    if (!optView || !query::hasRequiredTrackData(plan.accessProfile, *optView))
    {
      return std::nullopt;
    }

    auto const context = library::DictionaryReadContext{library.dictionary()};
    auto const binding = query::FormatBinding{plan, context};
    auto output = std::string{};
    query::FormatEvaluator{}.evaluate(binding, *optView, output);
    return output;
  }

  bool LibrarySnapshot::containsTrack(TrackId const id) const
  {
    auto const reader = _implPtr->library.tracks().reader(_implPtr->transaction);
    return reader.get(id, library::TrackStore::Reader::LoadMode::Hot).has_value();
  }

  std::optional<std::string> LibrarySnapshot::trackUri(TrackId const id) const
  {
    auto const reader = _implPtr->library.tracks().reader(_implPtr->transaction);
    auto const optView = reader.get(id, library::TrackStore::Reader::LoadMode::Cold);

    if (!optView || !optView->isColdValid())
    {
      return std::nullopt;
    }

    return std::string{optView->property().uri()};
  }

  bool LibrarySnapshot::containsTrackUri(std::string_view const uri) const
  {
    // No track can carry text that is not a canonical library URI, and the
    // manifest lookup requires one.
    if (auto const parsedRes = library::LibraryUri::parse(uri); !parsedRes || parsedRes->value() != uri)
    {
      return false;
    }

    // Open admission binds every manifest row to one file's live Tracks.
    return _implPtr->library.manifest().reader(_implPtr->transaction).get(uri).has_value();
  }

  std::optional<library::TrackSegment> LibrarySnapshot::trackSegment(TrackId const id) const
  {
    auto const reader = _implPtr->library.tracks().reader(_implPtr->transaction);
    auto const optView = reader.get(id, library::TrackStore::Reader::LoadMode::Cold);
    return optView && optView->isColdValid() ? optView->property().segment() : std::nullopt;
  }

  bool LibrarySnapshot::containsTrackUri(std::string_view const uri, std::uint16_t const ordinal) const
  {
    if (auto const parsedRes = library::LibraryUri::parse(uri); !parsedRes || parsedRes->value() != uri)
    {
      return false;
    }

    auto const optManifest = _implPtr->library.manifest().reader(_implPtr->transaction).get(uri);

    if (!optManifest)
    {
      return false;
    }

    if (ordinal == 0)
    {
      return optManifest->segmentCount() == 0;
    }

    auto const reader = _implPtr->library.tracks().reader(_implPtr->transaction);

    auto const matchesOrdinal = [&reader, uri, ordinal](TrackId const id)
    {
      auto const optTrack = reader.get(id, library::TrackStore::Reader::LoadMode::Cold);
      AO_INVARIANT(optTrack, "Carrier '{}' references missing Track {}", uri, id.raw());
      auto const optSegment = optTrack->property().segment();
      AO_INVARIANT(optSegment, "Carrier '{}' references non-segment Track {}", uri, id.raw());
      return optSegment->ordinal == ordinal;
    };
    return std::ranges::any_of(optManifest->segmentTrackIds(), matchesOrdinal);
  }

  ResourceId LibrarySnapshot::trackCoverArtId(TrackId id) const
  {
    auto const reader = _implPtr->library.tracks().reader(_implPtr->transaction);
    auto const optView = reader.get(id, library::TrackStore::Reader::LoadMode::Cold);

    if (!optView || !optView->isColdValid())
    {
      return kInvalidResourceId;
    }

    return primaryCoverArtId(*optView);
  }

  TrackFieldRawValue LibrarySnapshot::trackField(TrackId id, TrackField field) const
  {
    auto const& library = _implPtr->library;
    auto const& transaction = _implPtr->transaction;
    auto const reader = library.tracks().reader(transaction);
    auto const optView = reader.get(id, library::TrackStore::Reader::LoadMode::Both);

    if (!optView || !optView->isHotValid() || !optView->isColdValid())
    {
      return std::monostate{};
    }

    auto const manifestReader = library.manifest().reader(transaction);
    return readTrackFieldRawValue(field, *optView, library.dictionary(), &manifestReader);
  }

  std::optional<std::vector<library::Credit>> LibrarySnapshot::trackCredits(TrackId const id) const
  {
    auto const& library = _implPtr->library;
    auto const reader = library.tracks().reader(_implPtr->transaction);
    auto const optView = reader.get(id, library::TrackStore::Reader::LoadMode::Cold);

    if (!optView || !optView->isColdValid())
    {
      return std::nullopt;
    }

    auto const performance = optView->performance();
    auto credits = std::vector<library::Credit>{};
    credits.reserve(performance.credits().size());

    for (std::size_t kindIndex = 0; kindIndex < library::kCreditKindCount; ++kindIndex)
    {
      auto const kind = static_cast<library::CreditKind>(kindIndex);

      for (auto const& entry : performance.credits(kind))
      {
        credits.push_back(library::Credit{
          .name = resolveDictionaryId(library.dictionary(), entry.nameId),
          .kind = kind,
          .role = resolveDictionaryId(library.dictionary(), entry.roleId),
        });
      }
    }

    return credits;
  }

  std::optional<std::string> LibrarySnapshot::trackCustomMetadataValue(TrackId const id, std::string_view key) const
  {
    auto const& library = _implPtr->library;
    auto const optKeyId = library.dictionary().findId(key);

    if (!optKeyId)
    {
      return std::nullopt;
    }

    auto const reader = library.tracks().reader(_implPtr->transaction);
    auto const optView = reader.get(id, library::TrackStore::Reader::LoadMode::Cold);

    if (!optView || !optView->isColdValid())
    {
      return std::nullopt;
    }

    return std::optional<std::string>{optView->customMetadata().get(*optKeyId)};
  }

  std::string LibrarySnapshot::resolve(DictionaryId id) const
  {
    return resolveDictionaryId(_implPtr->library.dictionary(), id);
  }

  std::vector<ListNode> LibrarySnapshot::lists() const
  {
    auto const reader = _implPtr->library.lists().reader(_implPtr->transaction);
    auto result = std::vector<ListNode>{};

    for (auto const& [id, view] : reader)
    {
      result.push_back(listNodeDataFromView(id, view));
    }

    return result;
  }

  std::optional<ListNode> LibrarySnapshot::listNode(ListId id) const
  {
    auto const reader = _implPtr->library.lists().reader(_implPtr->transaction);
    auto const optView = reader.get(id);

    if (!optView)
    {
      return std::nullopt;
    }

    return listNodeDataFromView(id, *optView);
  }

  std::vector<TrackId> LibrarySnapshot::listOrderTrackIds(ListId id) const
  {
    auto const reader = _implPtr->library.lists().reader(_implPtr->transaction);
    auto const optView = reader.get(id);

    if (!optView)
    {
      return {};
    }

    auto ids = std::vector<TrackId>{};

    for (auto const trackId : optView->orderTrackIds())
    {
      ids.push_back(trackId);
    }

    return ids;
  }

  std::vector<std::optional<ListSelectionCount>> LibrarySnapshot::selectionListCounts(
    std::span<TrackId const> const trackIds,
    std::span<ListId const> const listIds) const
  {
    auto const& library = _implPtr->library;
    auto const reader = library.lists().reader(_implPtr->transaction);
    auto scopes = SelectionScopes{};

    for (auto const listId : listIds)
    {
      scopes.include(reader, listId);
    }

    auto counts = std::vector<std::optional<ListSelectionCount>>(listIds.size());

    if (scopes.ordered.size() == 1)
    {
      return counts;
    }

    auto const dictionary = library::DictionaryReadContext{library.dictionary()};
    scopes.count(library.tracks().reader(_implPtr->transaction), dictionary, trackIds);

    for (std::size_t i = 0; i < listIds.size(); ++i)
    {
      if (auto const optIndex = scopes.indices.at(listIds[i]); optIndex && *optIndex != 0)
      {
        auto const& scope = scopes.ordered[*optIndex];
        counts[i] = ListSelectionCount{.inParent = scopes.ordered[scope.parent].count, .members = scope.count};
      }
    }

    return counts;
  }

  std::vector<std::string> LibrarySnapshot::selectionTags(std::span<TrackId const> const trackIds) const
  {
    if (trackIds.empty())
    {
      return {};
    }

    auto membershipCounts = _implPtr->aggregateSelectionTags(trackIds);
    auto const selectionCount = trackIds.size();
    auto shared = std::vector<std::string>{};

    // A tag shared by the whole selection is carried by exactly as many tracks
    // as the selection holds; anything less is carried by only some of them.
    for (auto& [tag, count] : membershipCounts)
    {
      if (count == selectionCount)
      {
        shared.push_back(std::move(tag));
      }
    }

    return shared;
  }

  std::vector<std::pair<std::string, std::size_t>> LibrarySnapshot::selectionTagCounts(
    std::span<TrackId const> const trackIds) const
  {
    return _implPtr->aggregateSelectionTags(trackIds);
  }

  std::vector<std::pair<std::string, std::size_t>> LibrarySnapshot::allTagsByFrequency() const
  {
    auto const& library = _implPtr->library;
    auto const reader = library.tracks().reader(_implPtr->transaction);
    auto frequencyByTag = TagCountsById{};

    for (auto const& [_, view] : reader.hot())
    {
      if (!view.isHotValid())
      {
        continue;
      }

      countTags(view.tags(), frequencyByTag);
    }

    auto byFrequency = resolveTagCounts(frequencyByTag, library.dictionary());
    std::ranges::sort(byFrequency,
                      [](auto const& lhs, auto const& rhs)
                      { return lhs.second > rhs.second || (lhs.second == rhs.second && lhs.first < rhs.first); });

    return byFrequency;
  }
} // namespace ao::rt
