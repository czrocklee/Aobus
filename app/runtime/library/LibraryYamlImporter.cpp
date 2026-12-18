// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "runtime/library/LibraryYamlImporter.h"

#include "MediaTrack.h"
#include "TrackBuilderSnapshot.h"
#include <ao/AudioCodecText.h>
#include <ao/AudioScalars.h>
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/FileTimestamp.h>
#include <ao/PictureType.h>
#include <ao/library/Credits.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/FileManifestView.h>
#include <ao/library/FileTimeConversion.h>
#include <ao/library/LibraryUri.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListStore.h>
#include <ao/library/ListWriter.h>
#include <ao/library/MetadataLayout.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/PlayStatsLayout.h>
#include <ao/library/PlayStatsWriter.h>
#include <ao/library/ReadTransaction.h>
#include <ao/library/RecordingDate.h>
#include <ao/library/ResourceLayout.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/library/TrackWriter.h>
#include <ao/library/WritableMusicLibrary.h>
#include <ao/media/file/File.h>
#include <ao/query/Parser.h>
#include <ao/query/QueryCompilation.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/utility/FileAccessPath.h>
#include <ao/utility/Path.h>
#include <ao/utility/Sha256.h>
#include <ao/utility/String.h>
#include <ao/yaml/RymlAdapter.h>

#include <boost/filesystem/cstdio.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/unordered/unordered_flat_set.hpp>
#include <c4/yml/node.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt
{
  namespace
  {
    struct SegmentFacts final
    {
      library::TrackSegment segment;
      std::uint64_t totalFrames = 0;
      SampleRate sampleRate{};
    };

    struct ValidatedTrack final
    {
      std::uint32_t yamlId = 0;
      std::string uri;
      std::optional<SegmentFacts> optSegment;
      ryml::ConstNodeRef node;
    };

    struct ValidatedListOrderIdReference final
    {
      std::uint32_t yamlId = 0;
    };

    struct ValidatedListOrderUriReference final
    {
      std::string uri;
      std::optional<std::uint16_t> optOrdinal;
    };

    using ValidatedListOrderReference = std::variant<ValidatedListOrderIdReference, ValidatedListOrderUriReference>;

    struct ValidatedList final
    {
      std::uint32_t yamlId = 0;
      std::uint32_t yamlParentId = 0;
      std::string_view name;
      std::string_view description;
      std::string_view filter;
      bool filterInvalid = false;
      std::vector<ValidatedListOrderReference> orderReferences;
    };

    /**
     * The descriptors a document declares, by the exact digest text it spells.
     *
     * A document carries no bytes, so nothing here can be checked against
     * content: an unverifiable digest can only ever name content, never introduce
     * it, which is precisely the case a collision-resistant digest exists for.
     * The declared length is a hint that fills a gap and never overwrites a
     * counted one.
     *
     * The format pins one spelling per digest, which is what lets a cover
     * reference be resolved as text rather than normalized first.
     */
    using ValidatedResourceMap = std::unordered_map<std::string_view, library::ResourceDescriptor>;

    struct ValidatedImport final
    {
      std::uint32_t version = 0;
      ExportMode payloadMode = ExportMode::Full;
      ValidatedResourceMap resources;
      std::vector<ValidatedTrack> tracks;
      std::vector<ValidatedList> lists;
    };

    struct PreparedTrack final
    {
      std::uint32_t yamlId = 0;
      std::string uri;
      std::optional<TrackId> optExistingTrackId;
      std::optional<SegmentFacts> optSegment;
      TrackBuilderSnapshot builder;
      library::FileManifestBuilder manifest;
      std::optional<library::PlayStats> optPlayStats;
      // Whether the record changes the size or mtime its existing file stores.
      bool fileFactsChanged = false;
    };

    std::unexpected<Error> yamlRepresentationError(Error error, std::string_view const context)
    {
      if (error.code == Error::Code::InvalidInput || error.code == Error::Code::ValueTooLarge)
      {
        return makeError(Error::Code::FormatRejected,
                         std::format("{} cannot be represented in the library: {}", context, error.message));
      }

      return std::unexpected{std::move(error)};
    }

    Result<ryml::ConstNodeRef> requireField(ryml::ConstNodeRef const& node,
                                            std::string_view field,
                                            std::string_view context)
    {
      auto const child = yaml::findChild(node, field);

      if (!child.readable())
      {
        return makeError(Error::Code::FormatRejected, std::format("{} missing required '{}' field", context, field));
      }

      return child;
    }

    Result<std::string_view> requireScalar(ryml::ConstNodeRef const& node, std::string_view context)
    {
      if (!node.has_val())
      {
        return makeError(Error::Code::FormatRejected, std::format("{} must be a scalar", context));
      }

      return yaml::scalarView(node);
    }

    Result<std::string_view> requireScalarInFieldContext(ryml::ConstNodeRef const& node,
                                                         std::string_view context,
                                                         std::string_view field)
    {
      if (!node.has_val())
      {
        return makeError(Error::Code::FormatRejected, std::format("{}.{} must be a scalar", context, field));
      }

      return yaml::scalarView(node);
    }

    Result<std::string_view> requireScalarField(ryml::ConstNodeRef const& node,
                                                std::string_view field,
                                                std::string_view context)
    {
      auto childRes = requireField(node, field, context);

      if (!childRes)
      {
        return std::unexpected{childRes.error()};
      }

      return requireScalarInFieldContext(*childRes, context, field);
    }

    template<typename T>
    Result<T> requireScalarInFieldContextAs(ryml::ConstNodeRef const& node,
                                            std::string_view context,
                                            std::string_view field)
    {
      if (T value = {}; yaml::tryReadScalar(node, value))
      {
        return value;
      }

      return makeError(Error::Code::FormatRejected, std::format("{}.{} must be a valid scalar", context, field));
    }

    template<typename T>
    Result<T> requireScalarFieldAs(ryml::ConstNodeRef const& node, std::string_view field, std::string_view context)
    {
      auto childRes = requireField(node, field, context);

      if (!childRes)
      {
        return std::unexpected{childRes.error()};
      }

      return requireScalarInFieldContextAs<T>(*childRes, context, field);
    }

    Result<> requireMap(ryml::ConstNodeRef const& node, std::string_view context)
    {
      if (!node.is_map())
      {
        return makeError(Error::Code::FormatRejected, std::format("{} must be a map", context));
      }

      return {};
    }

    Result<> requireSequence(ryml::ConstNodeRef const& node, std::string_view context)
    {
      if (!node.is_seq())
      {
        return makeError(Error::Code::FormatRejected, std::format("{} must be a sequence", context));
      }

      return {};
    }

    Result<std::string> parseLibraryUri(std::string_view uri, std::string_view context)
    {
      auto parsedRes = library::LibraryUri::parse(uri);

      if (!parsedRes)
      {
        return makeError(Error::Code::FormatRejected, std::format("{}: {}", context, parsedRes.error().message));
      }

      return std::string{parsedRes->value()};
    }

    Result<> rejectUnknownFields(ryml::ConstNodeRef const& node,
                                 std::span<std::string_view const> allowedFields,
                                 std::string_view context)
    {
      auto seenFields = std::unordered_set<std::string_view>{};

      for (auto const& child : node.children())
      {
        auto const key = yaml::keyView(child);

        if (!std::ranges::contains(allowedFields, key))
        {
          return makeError(Error::Code::FormatRejected, std::format("{} contains unknown field '{}'", context, key));
        }

        if (!seenFields.insert(key).second)
        {
          return makeError(Error::Code::FormatRejected, std::format("{} contains duplicate field '{}'", context, key));
        }
      }

      return {};
    }

    constexpr auto kRootFields = std::to_array<std::string_view>({"version", "export-mode", "library"});
    constexpr auto kLibraryFields = std::to_array<std::string_view>({"resources", "tracks", "lists"});
    constexpr auto kResourceFields = std::to_array<std::string_view>({"digest", "length"});
    constexpr auto kTrackFields = std::to_array<std::string_view>({
      "id",
      "uri",
      "title",
      "artist",
      "album",
      "album-artist",
      "genre",
      "composer",
      "work",
      "movement",
      "year",
      "track-number",
      "track-total",
      "disc-number",
      "disc-total",
      "movement-number",
      "movement-total",
      "recording-date",
      kCreditsMetadataKey,
      "custom",
      "segment",
      "tags",
      "play-count",
      "last-played",
      "covers",
      "duration",
      "bitrate",
      "sample-rate",
      "codec",
      "channels",
      "bit-depth",
      "file-size",
      "mtime",
    });
    constexpr auto kCreditFields = std::to_array<std::string_view>({"name", "kind", "role"});
    constexpr auto kCoverFields = std::to_array<std::string_view>({"type", "resource"});
    constexpr auto kListFields =
      std::to_array<std::string_view>({"id", "parent-id", "name", "description", "filter", "order"});
    constexpr auto kListReferenceFields = std::to_array<std::string_view>({"id", "uri", "ordinal"});
    constexpr auto kSegmentFields =
      std::to_array<std::string_view>({"ordinal", "start-frame", "frame-count", "total-frames", "sample-rate"});
    constexpr auto kMtimeFields = std::to_array<std::string_view>({"seconds", "nanoseconds"});

    // Matches CUE binding, which divides only FLAC and WAV files.
    bool isCarrierExtension(std::string_view const uri)
    {
      auto extension = utility::pathToUtf8(utility::pathFromUtf8(uri).extension());
      std::ranges::transform(extension, extension.begin(), utility::toAsciiLower);
      return extension == ".flac" || extension == ".wav";
    }

    Result<SegmentFacts> parseSegment(ryml::ConstNodeRef const& node, ryml::ConstNodeRef const& trackNode)
    {
      if (auto res = requireMap(node, "Track record.segment"); !res)
      {
        return std::unexpected{res.error()};
      }

      if (auto res = rejectUnknownFields(node, kSegmentFields, "Track record.segment"); !res)
      {
        return std::unexpected{res.error()};
      }

      auto ordinalRes = requireScalarFieldAs<std::uint16_t>(node, "ordinal", "Track record.segment");
      auto startRes = requireScalarFieldAs<std::uint64_t>(node, "start-frame", "Track record.segment");
      auto countRes = requireScalarFieldAs<std::uint64_t>(node, "frame-count", "Track record.segment");
      auto totalRes = requireScalarFieldAs<std::uint64_t>(node, "total-frames", "Track record.segment");
      auto rateRes = requireScalarFieldAs<std::uint32_t>(node, "sample-rate", "Track record.segment");

      if (!ordinalRes)
      {
        return std::unexpected{ordinalRes.error()};
      }

      if (!startRes)
      {
        return std::unexpected{startRes.error()};
      }

      if (!countRes)
      {
        return std::unexpected{countRes.error()};
      }

      if (!totalRes)
      {
        return std::unexpected{totalRes.error()};
      }

      if (!rateRes)
      {
        return std::unexpected{rateRes.error()};
      }

      if (*ordinalRes == 0 || *ordinalRes > library::kMaxTrackSegmentOrdinal || *countRes == 0 || *totalRes == 0 ||
          *rateRes == 0 || *startRes > *totalRes || *countRes > *totalRes - *startRes)
      {
        return makeError(
          Error::Code::FormatRejected, "Track record.segment has invalid ordinal, range, extent or sample-rate");
      }

      auto const optDuration = library::segmentDuration(*countRes, SampleRate{*rateRes});

      if (!optDuration)
      {
        return makeError(Error::Code::FormatRejected, "Track record.segment duration cannot be represented");
      }

      for (auto const* field : {"duration", "sample-rate"})
      {
        if (auto const scalar = yaml::findChild(trackNode, field); scalar.readable())
        {
          auto valueRes = yaml::scalarAs<std::uint32_t>(scalar, field);

          if (!valueRes)
          {
            return std::unexpected{valueRes.error()};
          }

          auto const expected =
            std::string_view{field} == "duration" ? static_cast<std::uint32_t>(optDuration->count()) : *rateRes;

          if (*valueRes != expected)
          {
            return makeError(Error::Code::FormatRejected, std::format("Track record.{} contradicts segment", field));
          }
        }
      }

      return SegmentFacts{
        .segment = {.startFrame = *startRes, .frameCount = *countRes, .ordinal = *ordinalRes},
        .totalFrames = *totalRes,
        .sampleRate = SampleRate{*rateRes},
      };
    }

    Result<> validateCarrierRanges(std::vector<library::TrackSegment> segments, std::uint64_t totalFrames)
    {
      std::ranges::sort(segments, {}, &library::TrackSegment::ordinal);
      std::uint16_t previousOrdinal = 0;
      std::uint64_t previousEnd = 0;

      for (auto const& segment : segments)
      {
        if (segment.ordinal <= previousOrdinal || segment.startFrame < previousEnd ||
            segment.startFrame > totalFrames || segment.frameCount == 0 ||
            segment.frameCount > totalFrames - segment.startFrame)
        {
          return makeError(
            Error::Code::FormatRejected, "Carrier has duplicate ordinals, overlapping or out-of-bounds ranges");
        }

        previousOrdinal = segment.ordinal;
        previousEnd = segment.startFrame + segment.frameCount;
      }

      return {};
    }

    std::optional<TrackId> findTrack(library::FileManifestView const& manifest,
                                     std::optional<std::uint16_t> optOrdinal,
                                     library::TrackStore::Reader const& trackReader)
    {
      if (manifest.segmentCount() == 0)
      {
        return optOrdinal ? std::nullopt : std::optional{manifest.trackId()};
      }

      if (optOrdinal)
      {
        for (auto const id : manifest.segmentTrackIds())
        {
          auto const optView = trackReader.get(id, library::TrackStore::Reader::LoadMode::Both);
          AO_INVARIANT(optView, "Carrier member missing after library validation");

          auto const optSegment = optView->property().segment();
          AO_INVARIANT(optSegment, "Carrier member has no segment after library validation");

          if (optSegment->ordinal == *optOrdinal)
          {
            return id;
          }
        }
      }

      return std::nullopt;
    }

    std::optional<std::uint16_t> segmentOrdinal(std::optional<SegmentFacts> const& optSegment)
    {
      return optSegment ? std::optional<std::uint16_t>{optSegment->segment.ordinal} : std::nullopt;
    }

    SegmentFacts const& carrierFacts(PreparedTrack const& track)
    {
      auto const& optSegment = track.optSegment;
      AO_INVARIANT(optSegment, "Prepared carrier member has no segment");
      return *optSegment;
    }

    Result<std::vector<library::TrackSegment>> readTargetCarrierSegments(library::FileManifestView const& manifest,
                                                                         SegmentFacts const& facts,
                                                                         library::TrackStore::Reader const& trackReader)
    {
      if (manifest.totalFrames() != facts.totalFrames)
      {
        return makeError(Error::Code::FormatRejected, "YAML carrier extent differs from target");
      }

      auto segments = std::vector<library::TrackSegment>{};

      for (auto const id : manifest.segmentTrackIds())
      {
        auto const optView = trackReader.get(id, library::TrackStore::Reader::LoadMode::Both);
        AO_INVARIANT(optView, "Carrier member missing after library validation");

        if (optView->property().sampleRate() != facts.sampleRate)
        {
          return makeError(Error::Code::FormatRejected, "YAML carrier sample-rate differs from target");
        }

        auto const optSegment = optView->property().segment();
        AO_INVARIANT(optSegment, "Carrier member has no segment after library validation");
        segments.push_back(*optSegment);
      }

      return segments;
    }

    Result<> validatePreparedCarrierMember(PreparedTrack const& member,
                                           PreparedTrack const& first,
                                           std::vector<library::TrackSegment>& segments)
    {
      if (member.manifest.serialize() != first.manifest.serialize())
      {
        return makeError(Error::Code::FormatRejected, "Carrier records disagree on file facts");
      }

      auto const& segment = carrierFacts(member).segment;
      auto const found = std::ranges::find(segments, segment.ordinal, &library::TrackSegment::ordinal);

      if (found == segments.end())
      {
        segments.push_back(segment);
      }
      else if (*found != segment)
      {
        return makeError(Error::Code::FormatRejected, "YAML merge cannot change a stored segment range");
      }

      return {};
    }

    Result<> validatePreparedCarrierGroup(std::span<PreparedTrack const* const> members,
                                          library::TrackStore::Reader const& trackReader,
                                          library::FileManifestStore::Reader const& manifestReader,
                                          ImportMode mode)
    {
      auto const& first = *members.front();
      auto const optManifest = mode == ImportMode::Merge ? manifestReader.get(first.uri) : std::nullopt;
      auto segments = std::vector<library::TrackSegment>{};

      if (optManifest)
      {
        auto segmentsRes = readTargetCarrierSegments(*optManifest, carrierFacts(first), trackReader);

        if (!segmentsRes)
        {
          return std::unexpected{segmentsRes.error()};
        }

        segments = std::move(*segmentsRes);
      }

      for (auto const* member : members)
      {
        if (auto res = validatePreparedCarrierMember(*member, first, segments); !res)
        {
          return res;
        }
      }

      return validateCarrierRanges(std::move(segments), carrierFacts(first).totalFrames);
    }

    std::unordered_map<std::string_view, std::vector<PreparedTrack const*>> groupCarrierMembers(
      std::vector<PreparedTrack> const& tracks)
    {
      auto groups = std::unordered_map<std::string_view, std::vector<PreparedTrack const*>>{};

      for (auto const& track : tracks)
      {
        if (track.optSegment)
        {
          groups[track.uri].push_back(&track);
        }
      }

      return groups;
    }

    Result<> validatePreparedCarriers(std::vector<PreparedTrack> const& tracks,
                                      library::TrackStore::Reader const& trackReader,
                                      library::FileManifestStore::Reader const& manifestReader,
                                      ImportMode mode)
    {
      auto const groups = groupCarrierMembers(tracks);

      // Validate groups in record order so the reported error does not depend on hashing.
      for (auto const& track : tracks)
      {
        if (!track.optSegment)
        {
          continue;
        }

        auto const& group = groups.at(track.uri);

        if (group.front() != &track)
        {
          continue;
        }

        if (auto res = validatePreparedCarrierGroup(group, trackReader, manifestReader, mode); !res)
        {
          return res;
        }
      }

      return {};
    }

    /**
     * Each present field rises to the payload's value and never falls, so a
     * Merge cannot roll statistics back. The stored row is read in the apply
     * transaction rather than captured when the import is prepared. A Track the
     * import created has no row, so it takes the payload exactly.
     */
    Result<> importPlayStats(PreparedTrack const& track, TrackId const target, library::PlayStatsWriter& writer)
    {
      if (!track.optPlayStats)
      {
        return {};
      }

      auto stats = *track.optPlayStats;

      if (auto const optStored = writer.get(target); optStored)
      {
        stats.playCount = std::max(stats.playCount, optStored->playCount);
        stats.lastPlayedTime = std::max(stats.lastPlayedTime, optStored->lastPlayedTime);
      }

      return writer.set(target, stats);
    }

    Result<> importCarrierGroup(std::span<PreparedTrack const* const> members,
                                library::TrackWriter& trackWriter,
                                library::PlayStatsWriter& playStatsWriter,
                                library::FileManifestStore::Reader const& manifestReader,
                                std::unordered_map<std::uint32_t, TrackId>& yamlTrackIdToInternalId,
                                ImportReport& report)
    {
      auto const& first = *members.front();
      auto const& facts = carrierFacts(first);
      auto newMembers = std::vector<PreparedTrack const*>{};

      for (auto const* member : members)
      {
        auto const optExistingTrackId = member->optExistingTrackId;

        if (!optExistingTrackId)
        {
          newMembers.push_back(member);
          continue;
        }

        auto const builder = member->builder.makeBuilder();

        if (auto res = trackWriter.update(*optExistingTrackId, builder); !res)
        {
          return yamlRepresentationError(res.error(), member->uri);
        }

        if (auto res = importPlayStats(*member, *optExistingTrackId, playStatsWriter); !res)
        {
          return yamlRepresentationError(res.error(), member->uri);
        }

        ++report.tracksUpdated;

        if (member->yamlId != 0)
        {
          yamlTrackIdToInternalId[member->yamlId] = *optExistingTrackId;
        }
      }

      std::ranges::sort(newMembers, {}, [](auto const* member) { return carrierFacts(*member).segment.ordinal; });
      auto builders = std::vector<library::TrackBuilder>{};
      builders.reserve(newMembers.size());

      for (auto const* member : newMembers)
      {
        builders.push_back(member->builder.makeBuilder());
      }

      bool const hasCarrier = manifestReader.get(first.uri).has_value();

      if (!builders.empty())
      {
        auto idsRes = hasCarrier ? trackWriter.addCarrierMembers(first.uri, builders)
                                 : trackWriter.createCarrier(builders, first.manifest, facts.totalFrames);

        if (!idsRes)
        {
          return yamlRepresentationError(idsRes.error(), first.uri);
        }

        AO_INVARIANT(idsRes->size() == newMembers.size(), "Carrier creation returned a different member count");

        for (std::size_t index = 0; index < newMembers.size(); ++index)
        {
          if (auto res = importPlayStats(*newMembers[index], (*idsRes)[index], playStatsWriter); !res)
          {
            return yamlRepresentationError(res.error(), first.uri);
          }

          if (newMembers[index]->yamlId != 0)
          {
            yamlTrackIdToInternalId[newMembers[index]->yamlId] = (*idsRes)[index];
          }

          ++report.tracksCreated;
        }
      }

      if (hasCarrier)
      {
        if (auto res = trackWriter.updateManifest(first.uri, first.manifest); !res)
        {
          return yamlRepresentationError(res.error(), first.uri);
        }
      }

      return {};
    }

    /**
     * A present field is an explicit null, returned disengaged, or a map with both halves of a Unix/POSIX instant
     * at their exact scalar widths and the fraction inside one second; anything else rejects. The field's
     * absence is the caller's overlay decision.
     */
    Result<std::optional<FileTimestamp>> parseTrackMtime(ryml::ConstNodeRef const& mtimeNode)
    {
      if (mtimeNode.has_val() && mtimeNode.val_is_null())
      {
        return std::optional<FileTimestamp>{};
      }

      if (!mtimeNode.is_map())
      {
        return makeError(Error::Code::FormatRejected, "Track record.mtime must be a map or null");
      }

      if (auto res = rejectUnknownFields(mtimeNode, kMtimeFields, "Track record.mtime"); !res)
      {
        return std::unexpected{res.error()};
      }

      auto secondsRes = requireScalarFieldAs<std::int64_t>(mtimeNode, "seconds", "Track record.mtime");

      if (!secondsRes)
      {
        return std::unexpected{secondsRes.error()};
      }

      auto nanosecondsRes = requireScalarFieldAs<std::uint32_t>(mtimeNode, "nanoseconds", "Track record.mtime");

      if (!nanosecondsRes)
      {
        return std::unexpected{nanosecondsRes.error()};
      }

      auto const mtime = FileTimestamp{.seconds = *secondsRes, .nanoseconds = *nanosecondsRes};

      if (!mtime.isNormalized())
      {
        return makeError(
          Error::Code::FormatRejected,
          std::format("Track record.mtime.nanoseconds must be below {}", FileTimestamp::kNanosecondsPerSecond));
      }

      return std::optional<FileTimestamp>{mtime};
    }

    /**
     * Both statistics fields or neither, each at least 1: only a played Track has
     * statistics, so a record has nothing to say about one that never played.
     * Absence is the caller's overlay decision.
     */
    Result<std::optional<library::PlayStats>> parseTrackPlayStats(ryml::ConstNodeRef const& trackNode)
    {
      auto const countNode = yaml::findChild(trackNode, "play-count");
      auto const lastPlayedNode = yaml::findChild(trackNode, "last-played");

      if (!countNode.readable() && !lastPlayedNode.readable())
      {
        return std::optional<library::PlayStats>{};
      }

      if (!countNode.readable() || !lastPlayedNode.readable())
      {
        return makeError(Error::Code::FormatRejected, "Track record must carry play-count and last-played together");
      }

      auto countRes = requireScalarInFieldContextAs<std::uint32_t>(countNode, "Track record", "play-count");

      if (!countRes)
      {
        return std::unexpected{countRes.error()};
      }

      auto lastPlayedRes = requireScalarInFieldContextAs<std::int64_t>(lastPlayedNode, "Track record", "last-played");

      if (!lastPlayedRes)
      {
        return std::unexpected{lastPlayedRes.error()};
      }

      auto const stats = library::PlayStats{
        .playCount = *countRes,
        .lastPlayedTime = std::chrono::sys_time<std::chrono::milliseconds>{std::chrono::milliseconds{*lastPlayedRes}},
      };

      if (!library::isStorablePlayStats(stats))
      {
        return makeError(Error::Code::FormatRejected, "Track record.play-count and last-played must be at least 1");
      }

      return std::optional<library::PlayStats>{stats};
    }

    Result<std::optional<std::filesystem::path>> resolvePresentMediaPath(std::string_view uri,
                                                                         std::filesystem::path const& root)
    {
      auto uriRes = library::LibraryUri::parse(uri);

      if (!uriRes)
      {
        return makeError(Error::Code::FormatRejected, uriRes.error().message);
      }

      auto optFullPathRes = uriRes->resolveOptionalFileUnder(root);

      if (!optFullPathRes)
      {
        auto const& error = optFullPathRes.error();
        auto const code = error.code == Error::Code::InvalidInput ? Error::Code::FormatRejected : error.code;
        return makeError(code, error.message);
      }

      auto const& optFullPath = *optFullPathRes;

      if (!optFullPath)
      {
        return std::nullopt;
      }

      auto fileEc = std::error_code{};
      auto const& fullPath = *optFullPath;
      auto const exists = std::filesystem::exists(fullPath, fileEc);

      if (fileEc)
      {
        return makeError(Error::Code::IoError,
                         std::format("Failed to inspect file '{}': {}",
                                     utility::pathToUtf8(utility::ordinaryFilePath(fullPath)),
                                     fileEc.message()));
      }

      if (!exists)
      {
        return std::nullopt;
      }

      return optFullPathRes;
    }

    /**
     * Only facts the track record leaves out are read, so a fact its overlay replaces is never read and cannot
     * fail the import.
     */
    Result<> seedOmittedFileFacts(std::filesystem::path const& fullPath,
                                  bool const seedFileSize,
                                  bool const seedMtime,
                                  library::FileManifestBuilder& manifestBuilder)
    {
      if (seedFileSize)
      {
        auto fileEc = std::error_code{};
        auto const fileSize = std::filesystem::file_size(fullPath, fileEc);

        if (fileEc)
        {
          return makeError(Error::Code::IoError,
                           std::format("Failed to read file size for '{}': {}",
                                       utility::pathToUtf8(utility::ordinaryFilePath(fullPath)),
                                       fileEc.message()));
        }

        manifestBuilder.fileSize(fileSize);
      }

      if (seedMtime)
      {
        // The native instant is converted, not narrowed: a filesystem clock
        // that does not share Unix's epoch or precision keeps its exact value,
        // and a conversion that cannot represent it is an input error here.
        auto const mtimeRes = library::lastWriteTimestamp(fullPath);

        if (!mtimeRes)
        {
          return makeError(Error::Code::IoError,
                           std::format("Failed to read modification time for '{}': {}",
                                       utility::pathToUtf8(utility::ordinaryFilePath(fullPath)),
                                       mtimeRes.error().message));
        }

        manifestBuilder.mtime(*mtimeRes);
      }

      return {};
    }

    /**
     * The portable grammar adds exactly one form the strict core parser rejects: an explicit empty scalar is the
     * clear form and yields the absence sentinel, so a document can clear a stored date. Present text stays
     * strictly canonical, with no trimming.
     */
    Result<library::RecordingDate> decodePortableRecordingDate(std::string_view text)
    {
      if (text.empty())
      {
        return library::RecordingDate{};
      }

      return library::parseRecordingDate(text);
    }

    // Strings borrow the document tree through builder preparation. Use the
    // same closed schema for preflight and overlay; admission owns canonical text.
    Result<std::vector<library::CreditView>> readCreditEntries(ryml::ConstNodeRef const& creditsNode)
    {
      auto entries = std::vector<library::CreditView>{};

      for (auto const& entryNode : creditsNode.children())
      {
        if (auto res = requireMap(entryNode, "Track record.credits[]"); !res)
        {
          return std::unexpected{res.error()};
        }

        if (auto res = rejectUnknownFields(entryNode, kCreditFields, "Track credit"); !res)
        {
          return std::unexpected{res.error()};
        }

        auto nameRes = requireScalarField(entryNode, "name", "Track credit");

        if (!nameRes)
        {
          return std::unexpected{nameRes.error()};
        }

        auto kindRes = requireScalarField(entryNode, "kind", "Track credit");

        if (!kindRes)
        {
          return std::unexpected{kindRes.error()};
        }

        auto const optKind = library::parseCreditKind(*kindRes);

        if (!optKind)
        {
          return makeError(Error::Code::FormatRejected, std::format("Unknown credit kind '{}'", *kindRes));
        }

        auto entry = library::CreditView{.name = *nameRes, .kind = *optKind, .role = {}};

        if (auto const roleNode = yaml::findChild(entryNode, "role"); roleNode.readable())
        {
          auto roleRes = requireScalar(roleNode, "Track credit.role");

          if (!roleRes)
          {
            return std::unexpected{roleRes.error()};
          }

          entry.role = *roleRes;
        }

        entries.push_back(entry);
      }

      return entries;
    }

    Result<> validateTrackCredits(ryml::ConstNodeRef const& creditsNode)
    {
      if (auto res = requireSequence(creditsNode, "Track record.credits"); !res)
      {
        return std::unexpected{res.error()};
      }

      auto entriesRes = readCreditEntries(creditsNode);

      if (!entriesRes)
      {
        return std::unexpected{entriesRes.error()};
      }

      if (auto normalizedRes = library::normalizeCredits(*entriesRes); !normalizedRes)
      {
        return yamlRepresentationError(normalizedRes.error(), "Track record.credits");
      }

      return {};
    }

    Result<> validateTrackTitle(ryml::ConstNodeRef const& title)
    {
      if (!title.readable() || title.has_val())
      {
        return {};
      }

      if (title.is_map() && title.num_children() == 1)
      {
        if (auto const action = title.first_child();
            yaml::keyView(action) == "clear" && yaml::scalarView(action) == "true")
        {
          return {};
        }
      }

      return makeError(Error::Code::FormatRejected, "Track record.title must be a scalar or {clear: true}");
    }

    Result<> validateTrackCustom(ryml::ConstNodeRef const& custom)
    {
      if (auto res = requireMap(custom, "Track record.custom"); !res)
      {
        return res;
      }

      auto keys = std::unordered_set<std::string_view>{};

      for (auto const& entry : custom.children())
      {
        auto const key = yaml::keyView(entry);

        // Runtime authoring tests the NFC-normalized key instead. Reserved keys are
        // lowercase ASCII identifiers, which no other text normalizes to, so the
        // raw key reaches the same decision.
        if (isReservedCustomMetadataKey(key))
        {
          return makeError(
            Error::Code::FormatRejected, std::format("Track record.custom contains reserved metadata key '{}'", key));
        }

        if (!keys.insert(key).second)
        {
          return makeError(
            Error::Code::FormatRejected, std::format("Track record.custom contains duplicate field '{}'", key));
        }
      }

      return {};
    }

    Result<> validateTrackNestedSchema(ryml::ConstNodeRef const& trackNode)
    {
      if (auto res = validateTrackTitle(yaml::findChild(trackNode, "title")); !res)
      {
        return res;
      }

      if (auto const custom = yaml::findChild(trackNode, "custom"); custom.readable())
      {
        if (auto res = validateTrackCustom(custom); !res)
        {
          return res;
        }
      }

      // The entire instant is validated here, in the document's preflight:
      // a malformed one rejects the payload before any durable import
      // effects, whatever the filesystem or the library happens to hold. The
      // manifest overlay later reuses the same helper to apply it.
      if (auto const mtime = yaml::findChild(trackNode, "mtime"); mtime.readable())
      {
        if (auto parsedRes = parseTrackMtime(mtime); !parsedRes)
        {
          return std::unexpected{parsedRes.error()};
        }
      }

      if (auto statsRes = parseTrackPlayStats(trackNode); !statsRes)
      {
        return std::unexpected{statsRes.error()};
      }

      // Like mtime, the recording date and the whole Credits list are
      // validated here, in the document's preflight: a noncanonical date or a
      // name the shared admission gate rejects fails the payload before any
      // durable import effects. The metadata overlay later reuses the same
      // helpers to apply them.
      if (auto const date = yaml::findChild(trackNode, "recording-date"); date.readable())
      {
        auto textRes = requireScalar(date, "Track record.recording-date");

        if (!textRes)
        {
          return std::unexpected{textRes.error()};
        }

        if (auto const parsedRes = decodePortableRecordingDate(*textRes); !parsedRes)
        {
          return makeError(Error::Code::FormatRejected,
                           "Track record.recording-date must be an empty scalar or a canonical "
                           "YYYY, YYYY-MM, or YYYY-MM-DD date");
        }
      }

      if (auto const credits = yaml::findChild(trackNode, kCreditsMetadataKey); credits.readable())
      {
        if (auto res = validateTrackCredits(credits); !res)
        {
          return res;
        }
      }

      auto const covers = yaml::findChild(trackNode, "covers");

      if (!covers.readable())
      {
        return {};
      }

      if (auto res = requireSequence(covers, "Track record.covers"); !res)
      {
        return res;
      }

      for (auto const& cover : covers.children())
      {
        if (auto res = requireMap(cover, "Track cover"); !res)
        {
          return res;
        }

        if (auto res = rejectUnknownFields(cover, kCoverFields, "Track cover"); !res)
        {
          return res;
        }
      }

      return {};
    }

    Result<ValidatedTrack> validateTrackRecord(ryml::ConstNodeRef const& trackNode,
                                               std::unordered_set<std::uint32_t>& seenYamlIds)
    {
      if (auto res = requireMap(trackNode, "Track record"); !res)
      {
        return std::unexpected{res.error()};
      }

      if (auto res = rejectUnknownFields(trackNode, kTrackFields, "Track record"); !res)
      {
        return std::unexpected{res.error()};
      }

      if (auto res = validateTrackNestedSchema(trackNode); !res)
      {
        return std::unexpected{res.error()};
      }

      auto uriRes = requireScalarField(trackNode, "uri", "Track record");

      if (!uriRes)
      {
        return std::unexpected{uriRes.error()};
      }

      auto parsedUriRes = parseLibraryUri(*uriRes, "Track record.uri");

      if (!parsedUriRes)
      {
        return std::unexpected{parsedUriRes.error()};
      }

      auto track = ValidatedTrack{};
      track.uri = std::move(*parsedUriRes);
      track.node = trackNode;

      if (auto const segmentNode = yaml::findChild(trackNode, "segment"); segmentNode.readable())
      {
        auto segmentRes = parseSegment(segmentNode, trackNode);

        if (!segmentRes)
        {
          return std::unexpected{segmentRes.error()};
        }

        track.optSegment = *segmentRes;
      }

      // Match manual creation and scanning: unsupported extensions are rejected,
      // while supported but absent files remain restorable.
      if (!media::file::File::isSupported(utility::pathFromUtf8(track.uri)))
      {
        return makeError(Error::Code::FormatRejected,
                         std::format("Track record.uri '{}' has an unsupported media file extension", track.uri));
      }

      if (track.optSegment && !isCarrierExtension(track.uri))
      {
        return makeError(Error::Code::FormatRejected,
                         std::format("Track record.segment names '{}', which is not a FLAC or WAV carrier", track.uri));
      }

      if (auto const idNode = yaml::findChild(trackNode, "id"); idNode.readable())
      {
        auto yamlIdRes = yaml::scalarAs<std::uint32_t>(idNode, "Track record.id");

        if (!yamlIdRes)
        {
          return std::unexpected{yamlIdRes.error()};
        }

        track.yamlId = *yamlIdRes;

        if (track.yamlId != 0 && !seenYamlIds.insert(track.yamlId).second)
        {
          return makeError(
            Error::Code::FormatRejected, std::format("Duplicate track YAML id {} in payload", track.yamlId));
        }
      }

      return track;
    }

    Result<> validatePayloadTrackGroup(std::span<std::size_t const> indices, std::span<ValidatedTrack const> tracks)
    {
      auto const& first = tracks[indices.front()];
      auto const& optFirstSegment = first.optSegment;

      if (!optFirstSegment)
      {
        if (indices.size() == 1)
        {
          return {};
        }

        auto const mixesCarrier = std::ranges::any_of(
          indices, [tracks](std::size_t const index) { return tracks[index].optSegment.has_value(); });
        return makeError(
          Error::Code::FormatRejected,
          mixesCarrier
            ? std::format("Duplicate canonical track URI '{}' mixes whole-file and carrier records", first.uri)
            : std::format("Duplicate canonical track URI '{}' in payload", first.uri));
      }

      auto segments = std::vector<library::TrackSegment>{};

      for (auto const index : indices)
      {
        auto const& optSegment = tracks[index].optSegment;

        if (!optSegment)
        {
          return makeError(
            Error::Code::FormatRejected,
            std::format("Duplicate canonical track URI '{}' mixes whole-file and carrier records", first.uri));
        }

        if (optSegment->totalFrames != optFirstSegment->totalFrames ||
            optSegment->sampleRate != optFirstSegment->sampleRate)
        {
          return makeError(Error::Code::FormatRejected, "Carrier records disagree on extent or sample-rate");
        }

        segments.push_back(optSegment->segment);
      }

      return validateCarrierRanges(std::move(segments), optFirstSegment->totalFrames);
    }

    std::optional<ExportMode> parseExportMode(std::string_view modeStr)
    {
      if (modeStr == "delta")
      {
        return ExportMode::Delta;
      }

      if (modeStr == "metadata")
      {
        return ExportMode::Metadata;
      }

      if (modeStr == "full")
      {
        return ExportMode::Full;
      }

      if (modeStr == "list-only")
      {
        return ExportMode::ListOnly;
      }

      return std::nullopt;
    }

    Result<> validateListIdentity(ryml::ConstNodeRef const& listNode,
                                  std::unordered_set<std::uint32_t>& seenYamlIds,
                                  ValidatedList& list)
    {
      auto yamlIdRes = requireScalarFieldAs<std::uint32_t>(listNode, "id", "List record");

      if (!yamlIdRes)
      {
        return std::unexpected{yamlIdRes.error()};
      }

      list.yamlId = *yamlIdRes;

      if (list.yamlId == 0)
      {
        return makeError(Error::Code::FormatRejected, "List id 0 is reserved for the root");
      }

      if (!seenYamlIds.insert(list.yamlId).second)
      {
        return makeError(Error::Code::FormatRejected, std::format("Duplicate list YAML id {} in payload", list.yamlId));
      }

      auto nameRes = requireScalarField(listNode, "name", "List record");

      if (!nameRes)
      {
        return std::unexpected{nameRes.error()};
      }

      list.name = *nameRes;
      return {};
    }

    Result<> validateListMetadata(ryml::ConstNodeRef const& listNode, ValidatedList& list)
    {
      if (auto const parentIdNode = yaml::findChild(listNode, "parent-id"); parentIdNode.readable())
      {
        auto parentIdRes = yaml::scalarAs<std::uint32_t>(parentIdNode, "List record.parent-id");

        if (!parentIdRes)
        {
          return std::unexpected{parentIdRes.error()};
        }

        list.yamlParentId = *parentIdRes;
      }

      if (auto const descriptionNode = yaml::findChild(listNode, "description"); descriptionNode.readable())
      {
        auto descriptionRes = requireScalar(descriptionNode, "List record.description");

        if (!descriptionRes)
        {
          return std::unexpected{descriptionRes.error()};
        }

        list.description = *descriptionRes;
      }

      return {};
    }

    Result<ValidatedListOrderReference> validateListOrderReference(ryml::ConstNodeRef const& orderRef)
    {
      if (orderRef.is_val())
      {
        auto trackIdRes = yaml::scalarAs<std::uint32_t>(orderRef, "List record.order[]");

        if (!trackIdRes)
        {
          return std::unexpected{trackIdRes.error()};
        }

        return ValidatedListOrderIdReference{.yamlId = *trackIdRes};
      }

      if (!orderRef.is_map())
      {
        return makeError(Error::Code::FormatRejected, "List order reference must be a scalar or map");
      }

      if (auto res = rejectUnknownFields(orderRef, kListReferenceFields, "List order reference"); !res)
      {
        return std::unexpected{res.error()};
      }

      auto const trackIdNode = yaml::findChild(orderRef, "id");
      auto const uriNode = yaml::findChild(orderRef, "uri");

      if (trackIdNode.readable() == uriNode.readable())
      {
        return makeError(Error::Code::FormatRejected, "List order reference must contain exactly one of 'id' or 'uri'");
      }

      auto const ordinalNode = yaml::findChild(orderRef, "ordinal");

      if (trackIdNode.readable())
      {
        if (ordinalNode.readable())
        {
          return makeError(Error::Code::FormatRejected, "List order ordinal requires uri");
        }

        auto trackIdRes = yaml::scalarAs<std::uint32_t>(trackIdNode, "List record.order[].id");

        if (!trackIdRes)
        {
          return std::unexpected{trackIdRes.error()};
        }

        return ValidatedListOrderIdReference{.yamlId = *trackIdRes};
      }

      auto uriRes = requireScalar(uriNode, "List record.order[].uri");

      if (!uriRes)
      {
        return std::unexpected{uriRes.error()};
      }

      auto normalizedRes = parseLibraryUri(*uriRes, "List record.order[].uri");

      if (!normalizedRes)
      {
        return std::unexpected{normalizedRes.error()};
      }

      auto optOrdinal = std::optional<std::uint16_t>{};

      if (ordinalNode.readable())
      {
        auto ordinalRes = yaml::scalarAs<std::uint16_t>(ordinalNode, "List record.order[].ordinal");

        if (!ordinalRes)
        {
          return std::unexpected{ordinalRes.error()};
        }

        if (*ordinalRes == 0 || *ordinalRes > library::kMaxTrackSegmentOrdinal)
        {
          return makeError(Error::Code::FormatRejected, "List order ordinal must be between 1 and 99");
        }

        optOrdinal = *ordinalRes;
      }

      return ValidatedListOrderUriReference{.uri = std::move(*normalizedRes), .optOrdinal = optOrdinal};
    }

    Result<> validateListOrder(ryml::ConstNodeRef const& orderNode, ValidatedList& list)
    {
      if (auto res = requireSequence(orderNode, "List record.order"); !res)
      {
        return std::unexpected{res.error()};
      }

      for (auto const& orderRef : orderNode.children())
      {
        auto referenceRes = validateListOrderReference(orderRef);

        if (!referenceRes)
        {
          return std::unexpected{referenceRes.error()};
        }

        list.orderReferences.push_back(std::move(*referenceRes));
      }

      return {};
    }

    Result<> validateListContents(ryml::ConstNodeRef const& listNode, ValidatedList& list)
    {
      auto const filterNode = yaml::findChild(listNode, "filter");
      auto const orderNode = yaml::findChild(listNode, "order");

      if (filterNode.readable())
      {
        auto filterRes = requireScalar(filterNode, "List record.filter");

        if (!filterRes)
        {
          return std::unexpected{filterRes.error()};
        }

        // A filter that does not parse or compile is kept byte-exactly, as the
        // database keeps it, so every exported backup stays restorable; the
        // List then reports the same expression error it did before export.
        if (!filterRes->empty())
        {
          auto expressionRes = query::parse(*filterRes);
          list.filterInvalid = !expressionRes || !query::compileQuery(*expressionRes);
        }

        list.filter = *filterRes;
      }

      if (orderNode.readable())
      {
        return validateListOrder(orderNode, list);
      }

      return {};
    }

    Result<ValidatedList> validateListRecord(ryml::ConstNodeRef const& listNode,
                                             std::unordered_set<std::uint32_t>& seenYamlIds)
    {
      if (auto res = requireMap(listNode, "List record"); !res)
      {
        return std::unexpected{res.error()};
      }

      if (auto res = rejectUnknownFields(listNode, kListFields, "List record"); !res)
      {
        return std::unexpected{res.error()};
      }

      auto list = ValidatedList{};

      if (auto res = validateListIdentity(listNode, seenYamlIds, list); !res)
      {
        return std::unexpected{res.error()};
      }

      if (auto res = validateListMetadata(listNode, list); !res)
      {
        return std::unexpected{res.error()};
      }

      if (auto res = validateListContents(listNode, list); !res)
      {
        return std::unexpected{res.error()};
      }

      return list;
    }

    Result<bool> matchesPreviewBytes(std::filesystem::path const& path, std::span<char const> remaining)
    {
      auto ec = std::error_code{};

      if (auto const status = std::filesystem::status(path, ec);
          !ec && std::filesystem::exists(status) && !std::filesystem::is_regular_file(status))
      {
        return makeError(
          Error::Code::IoError, std::format("Cannot reread '{}': not a regular file", utility::pathToUtf8(path)));
      }

      auto const filePtr = std::unique_ptr<std::FILE, int (*)(std::FILE*)>{
        boost::filesystem::fopen(boost::filesystem::path{path.native()}, "rb"), &std::fclose};

      if (!filePtr)
      {
        return makeError(
          Error::Code::IoError, std::format("Failed to open '{}' for rereading", utility::pathToUtf8(path)));
      }

      constexpr std::size_t kChunkBytes = 8192;
      auto buffer = std::array<char, kChunkBytes>{};

      for (;;)
      {
        auto const count = std::fread(buffer.data(), 1, buffer.size(), filePtr.get());
        bool const atEnd = std::feof(filePtr.get()) != 0;

        if (std::ferror(filePtr.get()) != 0 || (count < buffer.size() && !atEnd))
        {
          return makeError(
            Error::Code::IoError, std::format("Read error while rereading '{}'", utility::pathToUtf8(path)));
        }

        auto const bytes = std::span<char const>{buffer.data(), count};

        if (bytes.size() > remaining.size() || !std::ranges::equal(bytes, remaining.first(bytes.size())))
        {
          return false;
        }

        remaining = remaining.subspan(bytes.size());

        if (atEnd)
        {
          return remaining.empty();
        }
      }
    }
  } // namespace

  struct LibraryYamlImporter::PreparedImport::Impl final
  {
    Impl(std::filesystem::path sourcePathValue, ImportMode modeValue, bool buildChangeSetValue)
      : sourcePath{std::move(sourcePathValue)}
      , mode{modeValue}
      , buildChangeSet{buildChangeSetValue}
      , yamlErrorState{utility::pathToUtf8(sourcePath)}
      , tree{yaml::callbacks()}
    {
    }

    bool matchesTarget(library::MetadataHeader const& header, std::uint64_t revision) const noexcept
    {
      return header.libraryId == targetLibraryId && revision == targetRevision;
    }

    std::array<std::byte, 16> targetLibraryId{};
    std::uint64_t targetRevision = 0;
    std::filesystem::path sourcePath;
    ImportMode mode = ImportMode::Restore;
    bool buildChangeSet = false;
    std::vector<char> sourceBytes;
    std::vector<char> buffer;
    yaml::ErrorCallbackState yamlErrorState;
    ryml::Tree tree;
    ValidatedImport validated;
    std::vector<PreparedTrack> tracks;
    ImportReport initialReport;
    std::vector<TrackId> beforeTrackIds;
    std::vector<ListId> beforeListIds;
  };

  struct LibraryYamlImporter::Impl final
  {
    explicit Impl(library::MusicLibrary& ml)
      : ml{ml}
    {
    }

    Result<ImportReport> applyPreparedImport(PreparedImport::Impl const& prepared,
                                             library::LibraryWrite& transaction) const;
    Result<> applyPreparedRecords(PreparedImport::Impl const& prepared,
                                  library::LibraryWrite& transaction,
                                  ImportReport& report) const;
    LibraryChangeSet buildPreparedChangeSet(PreparedImport::Impl const& prepared,
                                            library::LibraryWrite const& transaction) const;
    Result<std::vector<PreparedTrack>> prepareTracks(ValidatedImport const& validated,
                                                     ImportMode mode,
                                                     library::ReadTransaction const& transaction) const;
    Result<PreparedTrack> prepareTrackRecord(ValidatedTrack const& track,
                                             ExportMode payloadMode,
                                             ValidatedResourceMap const& resources,
                                             library::TrackStore::Reader const& trackReader,
                                             std::optional<library::FileManifestView> const& optManifest) const;

    void populateDeletionStats(ValidatedImport const& val,
                               library::ReadTransaction const& transaction,
                               ImportReport& rep) const;
    Result<> clearDatabase(ValidatedImport const& val, library::LibraryWrite& writeTransaction) const;

    Result<ValidatedImport> validate(ryml::ConstNodeRef const& root) const;
    Result<> validateHeader(ryml::ConstNodeRef const& root, ValidatedImport& validated) const;
    Result<> validateLibrary(ryml::ConstNodeRef const& root, ValidatedImport& validated) const;
    Result<> validateResources(ryml::ConstNodeRef const& library, ValidatedImport& validated) const;
    Result<> validateCoverReferences(ValidatedImport const& validated) const;
    Result<> validateTracks(ryml::ConstNodeRef const& tracks, ValidatedImport& validated) const;
    Result<> validateLists(ryml::ConstNodeRef const& lists, ValidatedImport& validated) const;

    Result<> importTracks(std::vector<PreparedTrack> const& tracks,
                          library::LibraryWrite& transaction,
                          std::unordered_map<std::uint32_t, TrackId>& yamlTrackIdToInternalId,
                          ImportReport& report) const;
    Result<> importTrackRecord(PreparedTrack const& preparedTrack,
                               library::TrackWriter& trackWriter,
                               library::PlayStatsWriter& playStatsWriter,
                               std::unordered_map<std::uint32_t, TrackId>& yamlTrackIdToInternalId,
                               ImportReport& report) const;

    Result<> loadTrackBaseline(std::string_view uriStr,
                               std::optional<TrackId> const& optExistingTrackId,
                               ExportMode payloadMode,
                               std::optional<library::TrackBuilder>& optBuilder,
                               std::optional<MediaTrack>& optMediaTrack,
                               library::TrackStore::Reader const& trackReader) const;

    Result<> importLists(std::vector<ValidatedList> const& lists,
                         library::LibraryWrite& transaction,
                         std::unordered_map<std::uint32_t, TrackId> const& yamlTrackIdToInternalId,
                         ImportReport& report) const;

    Result<> importCovers(ryml::ConstNodeRef const& trackNode,
                          ValidatedResourceMap const& resources,
                          library::TrackBuilder& builder) const;
    // Returns whether the record changes the size or mtime @p optManifest stores.
    Result<bool> applyFileMetadata(ryml::ConstNodeRef const& trackNode,
                                   std::string_view uriStr,
                                   std::optional<library::FileManifestView> const& optManifest,
                                   library::FileManifestBuilder& manifestBuilder) const;
    void buildListOrder(library::ListBuilder& builder,
                        ValidatedList const& importedList,
                        std::unordered_map<std::uint32_t, TrackId> const& yamlTrackIdToInternalId,
                        library::FileManifestStore::Reader const& manifestReader,
                        library::TrackStore::Reader const& trackReader,
                        ImportReport& report) const;
    Result<> updateListParent(ValidatedList const& importedList,
                              std::unordered_map<std::uint32_t, ListId> const& yamlListIdToNewListId,
                              library::ListWriter& listWriter,
                              ImportReport& report) const;

    Result<> overlayMetadata(library::TrackBuilder& builder, ryml::ConstNodeRef const& trackNode) const;
    Result<> overlayTagsAndCustomMetadata(library::TrackBuilder& builder, ryml::ConstNodeRef const& trackNode) const;
    Result<> overlayTechnicalProperties(library::TrackBuilder& builder, ryml::ConstNodeRef const& trackNode) const;

    Result<> loadFileBaseline(std::string_view uriStr,
                              ExportMode payloadMode,
                              std::optional<library::TrackBuilder>& optBuilder,
                              std::optional<MediaTrack>& optMediaTrack) const;

    library::MusicLibrary& ml;
  };

  LibraryYamlImporter::LibraryYamlImporter(library::MusicLibrary& library)
    : _implPtr{std::make_unique<Impl>(library)}
  {
  }

  LibraryYamlImporter::~LibraryYamlImporter() = default;
  LibraryYamlImporter::LibraryYamlImporter(LibraryYamlImporter&&) noexcept = default;
  LibraryYamlImporter& LibraryYamlImporter::operator=(LibraryYamlImporter&&) noexcept = default;

  LibraryYamlImporter::PreparedImport::PreparedImport(std::unique_ptr<Impl> implPtr)
    : _implPtr{std::move(implPtr)}
  {
  }

  LibraryYamlImporter::PreparedImport::~PreparedImport() = default;
  LibraryYamlImporter::PreparedImport::PreparedImport(PreparedImport&&) noexcept = default;
  LibraryYamlImporter::PreparedImport& LibraryYamlImporter::PreparedImport::operator=(PreparedImport&&) noexcept =
    default;

  Result<ImportReport> LibraryYamlImporter::importFromYamlOffline(std::filesystem::path const& path, ImportMode mode)
  {
    auto preparedRes = prepare(path, mode, false);

    if (!preparedRes)
    {
      return std::unexpected{preparedRes.error()};
    }

    auto writableRes = library::WritableMusicLibrary::acquire(_implPtr->ml);

    if (!writableRes)
    {
      return std::unexpected{writableRes.error()};
    }

    auto transaction = writableRes->writeTransaction();
    auto reportRes = transaction.apply([this, &preparedRes](library::LibraryWrite& activeTransaction)
                                       { return apply(*preparedRes, activeTransaction); });

    if (!reportRes)
    {
      return reportRes;
    }

    if (auto commitRes = transaction.commit(); !commitRes)
    {
      return std::unexpected{commitRes.error()};
    }

    return reportRes;
  }

  Result<ImportReport> LibraryYamlImporter::previewImportFromYamlOffline(std::filesystem::path const& path,
                                                                         ImportMode mode)
  {
    auto preparedRes = prepare(path, mode, false);

    if (!preparedRes)
    {
      return std::unexpected{preparedRes.error()};
    }

    auto writableRes = library::WritableMusicLibrary::acquire(_implPtr->ml);

    if (!writableRes)
    {
      return std::unexpected{writableRes.error()};
    }

    auto transaction = writableRes->writeTransaction();
    return transaction.apply([this, &preparedRes](library::LibraryWrite& activeTransaction)
                             { return preview(*preparedRes, activeTransaction); });
  }

  Result<LibraryYamlImporter::PreparedImport> LibraryYamlImporter::prepare(std::filesystem::path const& path,
                                                                           ImportMode mode,
                                                                           bool buildChangeSet)
  {
    auto preparedPtr = std::make_unique<PreparedImport::Impl>(path, mode, buildChangeSet);
    auto bufferRes = yaml::readFileResult(path);

    if (!bufferRes)
    {
      return makeError(Error::Code::IoError,
                       std::format("Failed to read '{}': {}", utility::pathToUtf8(path), bufferRes.error().message));
    }

    preparedPtr->buffer = std::move(*bufferRes);
    preparedPtr->sourceBytes = preparedPtr->buffer;

    if (auto const parsedRes = yaml::parseInPlace(preparedPtr->tree, preparedPtr->buffer, preparedPtr->yamlErrorState);
        !parsedRes)
    {
      return makeError(Error::Code::FormatRejected,
                       std::format("Failed to parse '{}': {}", utility::pathToUtf8(path), parsedRes.error().message));
    }

    // Literal records, including every record written by the exporter, spend none of this allowance.
    constexpr auto kAliasBudget =
      yaml::AliasExpansionBudget{.nodes = 65'536, .scalarBytes = std::size_t{8} * 1024 * 1024};

    if (auto const resolvedRes = yaml::resolve(preparedPtr->tree, preparedPtr->yamlErrorState, kAliasBudget);
        !resolvedRes)
    {
      return makeError(
        Error::Code::FormatRejected,
        std::format("Failed to resolve '{}': {}", utility::pathToUtf8(path), resolvedRes.error().message));
    }

    auto validationRes = _implPtr->validate(preparedPtr->tree.rootref());

    if (!validationRes)
    {
      return std::unexpected{validationRes.error()};
    }

    preparedPtr->validated = std::move(*validationRes);
    preparedPtr->initialReport.payloadVersion = preparedPtr->validated.version;
    preparedPtr->initialReport.payloadMode = preparedPtr->validated.payloadMode;
    preparedPtr->initialReport.targetScope = preparedPtr->validated.payloadMode == ExportMode::ListOnly
                                               ? ImportTargetScope::Lists
                                               : ImportTargetScope::Library;

    auto const& ml = _implPtr->ml;
    auto const readTransaction = ml.readTransaction();
    preparedPtr->targetLibraryId = ml.metadataHeader(readTransaction).libraryId;
    preparedPtr->targetRevision = ml.libraryRevision(readTransaction);

    if (mode == ImportMode::Restore)
    {
      _implPtr->populateDeletionStats(preparedPtr->validated, readTransaction, preparedPtr->initialReport);
    }

    if (buildChangeSet && mode == ImportMode::Merge)
    {
      for (auto const [trackId, view] : ml.tracks().reader(readTransaction).hot())
      {
        std::ignore = view;
        preparedPtr->beforeTrackIds.push_back(trackId);
      }

      for (auto const [listId, view] : ml.lists().reader(readTransaction))
      {
        std::ignore = view;
        preparedPtr->beforeListIds.push_back(listId);
      }
    }

    auto tracksRes = _implPtr->prepareTracks(preparedPtr->validated, mode, readTransaction);

    if (!tracksRes)
    {
      return std::unexpected{tracksRes.error()};
    }

    preparedPtr->tracks = std::move(*tracksRes);
    return PreparedImport{std::move(preparedPtr)};
  }

  Result<> LibraryYamlImporter::checkPreviewBindings(PreparedImport const& prepared) const
  {
    {
      auto const& ml = _implPtr->ml;
      auto const read = ml.readTransaction();

      if (!prepared._implPtr->matchesTarget(ml.metadataHeader(read), ml.libraryRevision(read)))
      {
        return makeError(Error::Code::Conflict, "Target library changed after the import preview");
      }
    }

    auto const matchesRes = matchesPreviewBytes(prepared._implPtr->sourcePath, prepared._implPtr->sourceBytes);

    if (!matchesRes)
    {
      return std::unexpected{matchesRes.error()};
    }

    if (!*matchesRes)
    {
      return makeError(Error::Code::Conflict, "Import file changed after its preview was prepared");
    }

    return {};
  }

  Result<ImportReport> LibraryYamlImporter::apply(PreparedImport const& prepared, library::LibraryWrite& write)
  {
    return _implPtr->applyPreparedImport(*prepared._implPtr, write);
  }

  LibraryChangeSet LibraryYamlImporter::buildChangeSet(PreparedImport const& prepared,
                                                       library::LibraryWrite const& write) const
  {
    return _implPtr->buildPreparedChangeSet(*prepared._implPtr, write);
  }

  Result<ImportReport> LibraryYamlImporter::preview(PreparedImport const& prepared, library::LibraryWrite& write)
  {
    return apply(prepared, write);
  }

  Result<> LibraryYamlImporter::Impl::applyPreparedRecords(PreparedImport::Impl const& prepared,
                                                           library::LibraryWrite& transaction,
                                                           ImportReport& report) const
  {
    auto const& validated = prepared.validated;

    if (prepared.mode == ImportMode::Restore)
    {
      if (auto const clearRes = clearDatabase(validated, transaction); !clearRes)
      {
        return clearRes;
      }
    }

    auto yamlTrackIdToInternalId = std::unordered_map<std::uint32_t, TrackId>{};

    if (!prepared.tracks.empty())
    {
      if (auto res = importTracks(prepared.tracks, transaction, yamlTrackIdToInternalId, report); !res)
      {
        return res;
      }
    }

    if (!validated.lists.empty())
    {
      return importLists(validated.lists, transaction, yamlTrackIdToInternalId, report);
    }

    return {};
  }

  LibraryChangeSet LibraryYamlImporter::Impl::buildPreparedChangeSet(PreparedImport::Impl const& prepared,
                                                                     library::LibraryWrite const& transaction) const
  {
    auto changeSet = LibraryChangeSet{.libraryReset = prepared.mode == ImportMode::Restore};

    if (!prepared.buildChangeSet || prepared.mode != ImportMode::Merge)
    {
      return changeSet;
    }

    auto const beforeTracks = boost::unordered_flat_set<TrackId, std::hash<TrackId>>{
      prepared.beforeTrackIds.begin(), prepared.beforeTrackIds.end()};
    auto const beforeLists = boost::unordered_flat_set<ListId, std::hash<ListId>>{
      prepared.beforeListIds.begin(), prepared.beforeListIds.end()};

    for (auto const [trackId, view] : ml.tracks().reader(transaction).hot())
    {
      std::ignore = view;

      if (!beforeTracks.contains(trackId))
      {
        changeSet.tracksInserted.push_back(trackId);
      }
    }

    auto const manifestReader = ml.manifest().reader(transaction);
    auto expandedCarriers = boost::unordered_flat_set<std::string_view>{};

    for (auto const& importedTrack : prepared.tracks)
    {
      if (importedTrack.optExistingTrackId && beforeTracks.contains(*importedTrack.optExistingTrackId))
      {
        changeSet.tracksMutated.push_back(*importedTrack.optExistingTrackId);
      }

      // Every segment of a carrier reads the file's size and mtime, so a record
      // that changes them mutates the segments the document leaves out too.
      // The records of one carrier agree on those facts, so its segments are
      // added once.
      if (!importedTrack.optSegment || !importedTrack.fileFactsChanged ||
          !expandedCarriers.insert(importedTrack.uri).second)
      {
        continue;
      }

      if (auto const optManifest = manifestReader.get(importedTrack.uri); optManifest)
      {
        for (auto const segmentTrackId : optManifest->segmentTrackIds())
        {
          if (beforeTracks.contains(segmentTrackId))
          {
            changeSet.tracksMutated.push_back(segmentTrackId);
          }
        }
      }
    }

    // A carrier's segments include the ones its records matched above.
    std::ranges::sort(changeSet.tracksMutated);
    auto const uniqueEnd = std::ranges::unique(changeSet.tracksMutated).begin();
    changeSet.tracksMutated.erase(uniqueEnd, changeSet.tracksMutated.end());

    for (auto const [listId, view] : ml.lists().reader(transaction))
    {
      std::ignore = view;

      if (!beforeLists.contains(listId))
      {
        changeSet.listsUpserted.push_back(listId);
      }
    }

    return changeSet;
  }

  Result<ImportReport> LibraryYamlImporter::Impl::applyPreparedImport(PreparedImport::Impl const& prepared,
                                                                      library::LibraryWrite& transaction) const
  {
    if (!prepared.matchesTarget(ml.metadataHeader(transaction), transaction.baseRevision()))
    {
      return makeError(Error::Code::InvalidState, "Target library changed after preparing YAML import");
    }

    auto report = prepared.initialReport;
    auto applyRes = applyPreparedRecords(prepared, transaction, report);

    if (!applyRes)
    {
      return std::unexpected{applyRes.error()};
    }

    return report;
  }

  void LibraryYamlImporter::Impl::populateDeletionStats(ValidatedImport const& val,
                                                        library::ReadTransaction const& readTransaction,
                                                        ImportReport& rep) const
  {
    if (val.payloadMode != ExportMode::ListOnly)
    {
      rep.tracksDeleted = ml.tracks().reader(readTransaction).entryCount();
    }

    for ([[maybe_unused]] auto const& row : ml.lists().reader(readTransaction))
    {
      ++rep.listsDeleted;
    }
  }

  Result<> LibraryYamlImporter::Impl::clearDatabase(ValidatedImport const& val,
                                                    library::LibraryWrite& writeTransaction) const
  {
    if (val.payloadMode != ExportMode::ListOnly)
    {
      if (auto res = writeTransaction.tracks().clear(); !res)
      {
        return res;
      }
    }

    return writeTransaction.lists().clear();
  }

  Result<ValidatedImport> LibraryYamlImporter::Impl::validate(ryml::ConstNodeRef const& root) const
  {
    if (auto res = requireMap(root, "YAML root"); !res)
    {
      return std::unexpected{res.error()};
    }

    auto validated = ValidatedImport{};

    if (auto res = validateHeader(root, validated); !res)
    {
      return std::unexpected{res.error()};
    }

    if (auto res = validateLibrary(root, validated); !res)
    {
      return std::unexpected{res.error()};
    }

    return validated;
  }

  Result<> LibraryYamlImporter::Impl::validateHeader(ryml::ConstNodeRef const& root, ValidatedImport& validated) const
  {
    auto const versionNode = yaml::findChild(root, "version");

    if (!versionNode.readable())
    {
      return makeError(Error::Code::FormatRejected, "Missing 'version' field in YAML");
    }

    auto versionRes = yaml::scalarAs<std::uint32_t>(versionNode, "version");

    if (!versionRes)
    {
      return std::unexpected{versionRes.error()};
    }

    // Version 1 is the first version any release writes, so a document of
    // another version is newer or one no build writes. The first format change
    // adds the tree steps for older versions here.
    static_assert(kYamlFormatVersion == 1, "an older YAML version needs the tree steps of decision 0020");

    if (*versionRes > kYamlFormatVersion)
    {
      return makeError(Error::Code::FormatRejected,
                       std::format("Unsupported YAML version {} (current {}): a newer version of Aobus exported this "
                                   "document. Import it with that version or a later one; nothing was imported. A "
                                   "fresh media scan does not recover the tags, lists, and custom fields it holds.",
                                   *versionRes,
                                   kYamlFormatVersion));
    }

    if (*versionRes != kYamlFormatVersion)
    {
      return makeError(Error::Code::FormatRejected,
                       std::format("Unsupported YAML version {}, which no Aobus build writes", *versionRes));
    }

    validated.version = *versionRes;

    if (auto res = rejectUnknownFields(root, kRootFields, "YAML root"); !res)
    {
      return res;
    }

    auto exportModeTextRes = requireScalarField(root, "export-mode", "YAML root");

    if (!exportModeTextRes)
    {
      return std::unexpected{exportModeTextRes.error()};
    }

    auto optExportMode = parseExportMode(*exportModeTextRes);

    if (!optExportMode)
    {
      return makeError(Error::Code::FormatRejected, std::format("Unknown export-mode '{}'", *exportModeTextRes));
    }

    validated.payloadMode = *optExportMode;
    return {};
  }

  Result<> LibraryYamlImporter::Impl::validateLibrary(ryml::ConstNodeRef const& root, ValidatedImport& validated) const
  {
    auto const library = yaml::findChild(root, "library");

    if (!library.readable())
    {
      return makeError(Error::Code::FormatRejected, "Missing 'library' section in YAML");
    }

    if (auto res = requireMap(library, "library"); !res)
    {
      return std::unexpected{res.error()};
    }

    if (auto res = rejectUnknownFields(library, kLibraryFields, "library"); !res)
    {
      return res;
    }

    auto const tracks = yaml::findChild(library, "tracks");
    auto const lists = yaml::findChild(library, "lists");

    if (validated.payloadMode == ExportMode::ListOnly)
    {
      if (tracks.readable())
      {
        return makeError(Error::Code::FormatRejected, "library.tracks is forbidden for a list-only payload");
      }
    }
    else
    {
      if (!tracks.readable())
      {
        return makeError(Error::Code::FormatRejected, "library missing required 'tracks' field");
      }

      if (auto res = requireSequence(tracks, "library.tracks"); !res)
      {
        return std::unexpected{res.error()};
      }

      if (auto res = validateTracks(tracks, validated); !res)
      {
        return std::unexpected{res.error()};
      }
    }

    // Report track faults before resource table or cover-reference faults.
    if (auto res = validateResources(library, validated); !res)
    {
      return res;
    }

    if (validated.payloadMode != ExportMode::ListOnly)
    {
      if (auto res = validateCoverReferences(validated); !res)
      {
        return res;
      }
    }

    if (!lists.readable())
    {
      return makeError(Error::Code::FormatRejected, "library missing required 'lists' field");
    }

    if (auto res = requireSequence(lists, "library.lists"); !res)
    {
      return std::unexpected{res.error()};
    }

    if (auto res = validateLists(lists, validated); !res)
    {
      return std::unexpected{res.error()};
    }

    return {};
  }

  /**
   * Presence follows the mode that carries cover references: a `full` document always has the table, including
   * when it is empty, and every other mode is forbidden one. A mode that carries no cover reference has nothing
   * to name, so a table in it is a document asserting content no track uses — rejected rather than ignored,
   * which is how this format treats every other unexpected field.
   */
  Result<> LibraryYamlImporter::Impl::validateResources(ryml::ConstNodeRef const& library,
                                                        ValidatedImport& validated) const
  {
    auto const resources = yaml::findChild(library, "resources");

    if (validated.payloadMode != ExportMode::Full)
    {
      if (resources.readable())
      {
        return makeError(
          Error::Code::FormatRejected,
          std::format("library.resources is forbidden for a {} payload", exportModeName(validated.payloadMode)));
      }

      return {};
    }

    if (!resources.readable())
    {
      return makeError(Error::Code::FormatRejected, "library missing required 'resources' field");
    }

    if (auto res = requireSequence(resources, "library.resources"); !res)
    {
      return res;
    }

    for (auto const& rowNode : resources.children())
    {
      if (auto res = requireMap(rowNode, "Resource record"); !res)
      {
        return res;
      }

      if (auto res = rejectUnknownFields(rowNode, kResourceFields, "Resource record"); !res)
      {
        return res;
      }

      auto digestTextRes = requireScalarField(rowNode, "digest", "Resource record");

      if (!digestTextRes)
      {
        return std::unexpected{digestTextRes.error()};
      }

      auto const optDigest = utility::parseSha256Hex(*digestTextRes);

      if (!optDigest)
      {
        return makeError(
          Error::Code::FormatRejected,
          std::format("Resource digest '{}' is not 64 lowercase hexadecimal characters", *digestTextRes));
      }

      auto lengthRes = requireScalarFieldAs<std::uint32_t>(rowNode, "length", "Resource record");

      if (!lengthRes)
      {
        return std::unexpected{lengthRes.error()};
      }

      // Two rows carrying one digest have no defined meaning at all: they would
      // leave the importer choosing between their lengths, which is what makes
      // this a table rather than a list.
      if (!validated.resources
             .emplace(*digestTextRes, library::ResourceDescriptor{.digest = *optDigest, .byteLength = *lengthRes})
             .second)
      {
        return makeError(
          Error::Code::FormatRejected, std::format("library.resources repeats the digest '{}'", *digestTextRes));
      }
    }

    return {};
  }

  /**
   * Only a `full` document carries a cover reference, so one in any other mode is a document asserting content
   * that mode does not carry — rejected rather than ignored, on the same grounds as the resource table itself.
   *
   * Within `full`, the closure is exact in both directions: every reference resolves to exactly one row, and
   * every row is named by at least one track. Rejecting the unreferenced row is the half that needs
   * justifying, because ignoring it looks harmless: importing it would put a descriptor in the database that
   * nothing references and that no scan will ever produce, which is the append-only store's one genuinely
   * useless entry — garbage arriving from outside rather than accumulating from real content the library saw.
   */
  Result<> LibraryYamlImporter::Impl::validateCoverReferences(ValidatedImport const& validated) const
  {
    auto referenced = std::unordered_set<std::string_view>{};

    for (auto const& validatedTrack : validated.tracks)
    {
      auto const covers = yaml::findChild(validatedTrack.node, "covers");

      if (!covers.readable())
      {
        continue;
      }

      if (validated.payloadMode != ExportMode::Full)
      {
        return makeError(
          Error::Code::FormatRejected,
          std::format("Track covers are forbidden for a {} payload", exportModeName(validated.payloadMode)));
      }

      for (auto const& coverNode : covers.children())
      {
        auto resourceTextRes = requireScalarField(coverNode, "resource", "Track cover");

        if (!resourceTextRes)
        {
          return std::unexpected{resourceTextRes.error()};
        }

        if (!validated.resources.contains(*resourceTextRes))
        {
          return makeError(
            Error::Code::FormatRejected,
            std::format("Track cover names resource '{}', which library.resources does not declare", *resourceTextRes));
        }

        referenced.insert(*resourceTextRes);
      }
    }

    if (referenced.size() != validated.resources.size())
    {
      for (auto const& [digestText, descriptor] : validated.resources)
      {
        if (!referenced.contains(digestText))
        {
          return makeError(Error::Code::FormatRejected,
                           std::format("library.resources declares '{}', which no track references", digestText));
        }
      }
    }

    return {};
  }

  Result<> LibraryYamlImporter::Impl::validateTracks(ryml::ConstNodeRef const& tracks, ValidatedImport& validated) const
  {
    auto seenYamlIds = std::unordered_set<std::uint32_t>{};
    auto uriGroups = std::unordered_map<std::string, std::vector<std::size_t>>{};

    auto const firstIndex = validated.tracks.size();

    for (auto const& trackNode : tracks.children())
    {
      auto trackRes = validateTrackRecord(trackNode, seenYamlIds);

      if (!trackRes)
      {
        return std::unexpected{trackRes.error()};
      }

      uriGroups[trackRes->uri].push_back(validated.tracks.size());
      validated.tracks.push_back(std::move(*trackRes));
    }

    // Validate groups in record order so the reported error does not depend on hashing.
    for (auto index = firstIndex; index < validated.tracks.size(); ++index)
    {
      auto const& group = uriGroups.at(validated.tracks[index].uri);

      if (group.front() != index)
      {
        continue;
      }

      if (auto res = validatePayloadTrackGroup(group, validated.tracks); !res)
      {
        return res;
      }
    }

    return {};
  }

  Result<> LibraryYamlImporter::Impl::validateLists(ryml::ConstNodeRef const& lists, ValidatedImport& validated) const
  {
    auto seenYamlIds = std::unordered_set<std::uint32_t>{};

    for (auto const& listNode : lists.children())
    {
      auto listRes = validateListRecord(listNode, seenYamlIds);

      if (!listRes)
      {
        return std::unexpected{listRes.error()};
      }

      validated.lists.push_back(std::move(*listRes));
    }

    auto parents = std::unordered_map<std::uint32_t, std::uint32_t>{};
    parents.reserve(validated.lists.size());

    for (auto const& list : validated.lists)
    {
      parents.emplace(list.yamlId, list.yamlParentId);
    }

    auto resolved = std::unordered_set<std::uint32_t>{};
    resolved.reserve(parents.size());

    for (auto const& list : validated.lists)
    {
      if (resolved.contains(list.yamlId))
      {
        continue;
      }

      auto seenAncestors = std::unordered_set<std::uint32_t>{};
      auto path = std::vector<std::uint32_t>{};
      auto cursor = list.yamlId;

      while (cursor != 0 && !resolved.contains(cursor))
      {
        if (!seenAncestors.insert(cursor).second)
        {
          return makeError(
            Error::Code::FormatRejected, std::format("List parent graph contains a cycle at YAML id {}", cursor));
        }

        path.push_back(cursor);

        auto const parent = parents.find(cursor);

        if (parent == parents.end())
        {
          break;
        }

        cursor = parent->second;
      }

      resolved.insert(path.begin(), path.end());
    }

    return {};
  }

  Result<std::vector<PreparedTrack>> LibraryYamlImporter::Impl::prepareTracks(
    ValidatedImport const& validated,
    ImportMode mode,
    library::ReadTransaction const& transaction) const
  {
    auto preparedTracks = std::vector<PreparedTrack>{};
    preparedTracks.reserve(validated.tracks.size());
    auto const trackReader = ml.tracks().reader(transaction);
    auto const manifestReader = ml.manifest().reader(transaction);

    for (auto const& track : validated.tracks)
    {
      auto const optManifest = mode == ImportMode::Merge ? manifestReader.get(track.uri) : std::nullopt;
      auto trackRes = prepareTrackRecord(track, validated.payloadMode, validated.resources, trackReader, optManifest);

      if (!trackRes)
      {
        return std::unexpected{trackRes.error()};
      }

      preparedTracks.push_back(std::move(*trackRes));
    }

    if (auto res = validatePreparedCarriers(preparedTracks, trackReader, manifestReader, mode); !res)
    {
      return std::unexpected{res.error()};
    }

    return preparedTracks;
  }

  Result<PreparedTrack> LibraryYamlImporter::Impl::prepareTrackRecord(
    ValidatedTrack const& validatedTrack,
    ExportMode payloadMode,
    ValidatedResourceMap const& resources,
    library::TrackStore::Reader const& trackReader,
    std::optional<library::FileManifestView> const& optManifest) const
  {
    auto optExistingTrackId = std::optional<TrackId>{};

    if (optManifest)
    {
      if ((optManifest->segmentCount() != 0) != validatedTrack.optSegment.has_value())
      {
        return makeError(Error::Code::FormatRejected, "YAML whole-file/carrier form conflicts with target");
      }

      optExistingTrackId = findTrack(*optManifest, segmentOrdinal(validatedTrack.optSegment), trackReader);
    }

    auto optMediaTrack = std::optional<MediaTrack>{};
    auto optBuilder = std::optional<library::TrackBuilder>{};

    if (auto baselineRes = loadTrackBaseline(
          validatedTrack.uri, optExistingTrackId, payloadMode, optBuilder, optMediaTrack, trackReader);
        !baselineRes)
    {
      return std::unexpected{baselineRes.error()};
    }

    if (validatedTrack.optSegment && optMediaTrack)
    {
      if (auto const& facts = *validatedTrack.optSegment;
          optMediaTrack->optTotalFrames() != std::optional<std::uint64_t>{facts.totalFrames} ||
          optMediaTrack->builder().property().sampleRate() != facts.sampleRate)
      {
        return makeError(
          Error::Code::FormatRejected, "Readable carrier extent or sample-rate differs from YAML segment");
      }
    }

    auto builder = optBuilder ? *optBuilder : library::TrackBuilder::makeEmpty();

    if (!optBuilder)
    {
      builder.property().uri(validatedTrack.uri);
    }

    if (auto overlayRes = overlayMetadata(builder, validatedTrack.node); !overlayRes)
    {
      return std::unexpected{overlayRes.error()};
    }

    if (auto overlayRes = overlayTagsAndCustomMetadata(builder, validatedTrack.node); !overlayRes)
    {
      return std::unexpected{overlayRes.error()};
    }

    if (auto overlayRes = overlayTechnicalProperties(builder, validatedTrack.node); !overlayRes)
    {
      return std::unexpected{overlayRes.error()};
    }

    if (validatedTrack.optSegment)
    {
      builder.property().sampleRate(validatedTrack.optSegment->sampleRate).segment(validatedTrack.optSegment->segment);
    }

    if (auto coversRes = importCovers(validatedTrack.node, resources, builder); !coversRes)
    {
      return std::unexpected{coversRes.error()};
    }

    auto manifestBuilder = library::FileManifestBuilder::makeEmpty();
    auto const fileFactsRes = applyFileMetadata(validatedTrack.node, validatedTrack.uri, optManifest, manifestBuilder);

    if (!fileFactsRes)
    {
      return std::unexpected{fileFactsRes.error()};
    }

    auto snapshotRes = TrackBuilderSnapshot::make(builder);

    if (!snapshotRes)
    {
      return std::unexpected{snapshotRes.error()};
    }

    auto playStatsRes = parseTrackPlayStats(validatedTrack.node);

    if (!playStatsRes)
    {
      return std::unexpected{playStatsRes.error()};
    }

    return PreparedTrack{
      .yamlId = validatedTrack.yamlId,
      .uri = validatedTrack.uri,
      .optExistingTrackId = optExistingTrackId,
      .optSegment = validatedTrack.optSegment,
      .builder = std::move(*snapshotRes),
      .manifest = std::move(manifestBuilder),
      .optPlayStats = *playStatsRes,
      .fileFactsChanged = *fileFactsRes,
    };
  }

  Result<> LibraryYamlImporter::Impl::importTracks(std::vector<PreparedTrack> const& tracks,
                                                   library::LibraryWrite& transaction,
                                                   std::unordered_map<std::uint32_t, TrackId>& yamlTrackIdToInternalId,
                                                   ImportReport& report) const
  {
    auto trackWriter = transaction.tracks();
    auto playStatsWriter = transaction.playStats();
    auto const manifestReader = ml.manifest().reader(transaction);
    auto const carrierGroups = groupCarrierMembers(tracks);

    for (auto const& preparedTrack : tracks)
    {
      if (!preparedTrack.optSegment)
      {
        if (auto res = importTrackRecord(preparedTrack, trackWriter, playStatsWriter, yamlTrackIdToInternalId, report);
            !res)
        {
          return res;
        }

        continue;
      }

      auto const& group = carrierGroups.at(preparedTrack.uri);

      if (group.front() != &preparedTrack)
      {
        continue;
      }

      if (auto res =
            importCarrierGroup(group, trackWriter, playStatsWriter, manifestReader, yamlTrackIdToInternalId, report);
          !res)
      {
        return res;
      }
    }

    return {};
  }

  Result<> LibraryYamlImporter::Impl::importTrackRecord(
    PreparedTrack const& preparedTrack,
    library::TrackWriter& trackWriter,
    library::PlayStatsWriter& playStatsWriter,
    std::unordered_map<std::uint32_t, TrackId>& yamlTrackIdToInternalId,
    ImportReport& report) const
  {
    auto const& uri = preparedTrack.uri;
    auto const optExistingTrackId = preparedTrack.optExistingTrackId;
    auto const builder = preparedTrack.builder.makeBuilder();
    auto targetTrackId = kInvalidTrackId;

    if (optExistingTrackId)
    {
      targetTrackId = *optExistingTrackId;

      if (auto replaceRes = trackWriter.replace(targetTrackId, builder, preparedTrack.manifest); !replaceRes)
      {
        return yamlRepresentationError(std::move(replaceRes.error()), std::format("Track '{}'", uri));
      }

      ++report.tracksUpdated;
    }
    else
    {
      auto createRes = trackWriter.create(builder, preparedTrack.manifest);

      if (!createRes)
      {
        return yamlRepresentationError(std::move(createRes.error()), std::format("Track '{}'", uri));
      }

      targetTrackId = *createRes;
      ++report.tracksCreated;
    }

    if (auto statsRes = importPlayStats(preparedTrack, targetTrackId, playStatsWriter); !statsRes)
    {
      return yamlRepresentationError(std::move(statsRes.error()), std::format("Track '{}'", uri));
    }

    if (preparedTrack.yamlId != 0)
    {
      yamlTrackIdToInternalId[preparedTrack.yamlId] = targetTrackId;
    }

    return {};
  }

  /**
   * A present `covers` collection replaces the baseline's covers, and an absent one preserves them: that
   * overlay rule is what makes a `metadata` or `delta` restore keep whatever its file baseline read, because
   * neither mode carries a cover.
   *
   * `ResourceId` is derived from the digest rather than read from the document, because a handle is local to
   * the library that minted it.
   */
  Result<> LibraryYamlImporter::Impl::importCovers(ryml::ConstNodeRef const& trackNode,
                                                   ValidatedResourceMap const& resources,
                                                   library::TrackBuilder& builder) const
  {
    auto const coversNode = yaml::findChild(trackNode, "covers");

    if (!coversNode.readable())
    {
      return {};
    }

    if (!coversNode.is_seq())
    {
      return makeError(Error::Code::FormatRejected, "Track covers must be a sequence");
    }

    builder.coverArt().clear();

    for (auto const coverNode : coversNode)
    {
      if (auto res = requireMap(coverNode, "Track cover"); !res)
      {
        return res;
      }

      auto rawTypeRes = requireScalarFieldAs<std::uint32_t>(coverNode, "type", "Track cover");

      if (!rawTypeRes)
      {
        return std::unexpected{rawTypeRes.error()};
      }

      if (*rawTypeRes > static_cast<std::uint32_t>(PictureType::PublisherLogo))
      {
        return makeError(Error::Code::FormatRejected, std::format("Unknown cover type {}", *rawTypeRes));
      }

      auto resourceTextRes = requireScalarField(coverNode, "resource", "Track cover");

      if (!resourceTextRes)
      {
        return std::unexpected{resourceTextRes.error()};
      }

      auto const found = resources.find(*resourceTextRes);
      AO_INVARIANT(found != resources.end(),
                   "Track cover names resource '{}' after the closure check accepted the document",
                   *resourceTextRes);
      builder.coverArt().add(static_cast<PictureType>(*rawTypeRes), found->second);
    }

    return {};
  }

  Result<bool> LibraryYamlImporter::Impl::applyFileMetadata(ryml::ConstNodeRef const& trackNode,
                                                            std::string_view uriStr,
                                                            std::optional<library::FileManifestView> const& optManifest,
                                                            library::FileManifestBuilder& manifestBuilder) const
  {
    auto const fileSizeNode = yaml::findChild(trackNode, "file-size");
    auto const mtimeNode = yaml::findChild(trackNode, "mtime");

    if (optManifest)
    {
      manifestBuilder = library::FileManifestBuilder::fromView(*optManifest);
    }
    // Without omitted facts this is a database-only restore. Its validated
    // portable URI need not be an accessible filename on this host.
    else if (!fileSizeNode.readable() || !mtimeNode.readable())
    {
      auto optFullPathRes = resolvePresentMediaPath(uriStr, ml.rootPath());

      if (!optFullPathRes)
      {
        return std::unexpected{optFullPathRes.error()};
      }

      if (auto const& optFullPath = *optFullPathRes; optFullPath)
      {
        if (auto seedRes =
              seedOmittedFileFacts(*optFullPath, !fileSizeNode.readable(), !mtimeNode.readable(), manifestBuilder);
            !seedRes)
        {
          return std::unexpected{seedRes.error()};
        }
      }
    }

    bool sizeChanged = false;
    bool mtimeChanged = false;

    if (fileSizeNode.readable())
    {
      auto fileSizeRes = yaml::scalarAs<std::uint64_t>(fileSizeNode, "Track record.file-size");

      if (!fileSizeRes)
      {
        return std::unexpected{fileSizeRes.error()};
      }

      sizeChanged = optManifest && *fileSizeRes != optManifest->fileSize();
      manifestBuilder.fileSize(*fileSizeRes);
    }

    if (mtimeNode.readable())
    {
      auto mtimeRes = parseTrackMtime(mtimeNode);

      if (!mtimeRes)
      {
        return std::unexpected{mtimeRes.error()};
      }

      // The overlay is the rule the preflight already enforced: a map carries
      // the document's instant, an explicit null clears the fact, and nothing
      // here rebuilds an absent key from a filesystem the document never saw.
      mtimeChanged = optManifest && *mtimeRes != optManifest->mtime();
      manifestBuilder.mtime(*mtimeRes);
    }

    if (sizeChanged || mtimeChanged)
    {
      // The fingerprint belongs to the physical file, including one shared by
      // CUE segments. A fact override invalidates it without observing availability.
      manifestBuilder.audioPayloadLength(0).audioSignature({});
    }

    return sizeChanged || mtimeChanged;
  }

  Result<> LibraryYamlImporter::Impl::loadTrackBaseline(std::string_view uriStr,
                                                        std::optional<TrackId> const& optExistingTrackId,
                                                        ExportMode payloadMode,
                                                        std::optional<library::TrackBuilder>& optBuilder,
                                                        std::optional<MediaTrack>& optMediaTrack,
                                                        library::TrackStore::Reader const& trackReader) const
  {
    if (optExistingTrackId)
    {
      if (auto optView = trackReader.get(*optExistingTrackId, library::TrackStore::Reader::LoadMode::Both); optView)
      {
        auto builderRes = library::TrackBuilder::fromCommittedCompleteView(*optView, ml.dictionary());

        if (!builderRes)
        {
          return std::unexpected{std::move(builderRes.error())};
        }

        optBuilder = std::move(*builderRes);
      }
    }

    if (payloadMode == ExportMode::Delta || payloadMode == ExportMode::Metadata)
    {
      if (auto res = loadFileBaseline(uriStr, payloadMode, optBuilder, optMediaTrack); !res)
      {
        return std::unexpected{res.error()};
      }
    }

    return {};
  }

  Result<> LibraryYamlImporter::Impl::loadFileBaseline(std::string_view uriStr,
                                                       ExportMode payloadMode,
                                                       std::optional<library::TrackBuilder>& optBuilder,
                                                       std::optional<MediaTrack>& optMediaTrack) const
  {
    auto optFullPathRes = resolvePresentMediaPath(uriStr, ml.rootPath());

    if (!optFullPathRes)
    {
      return std::unexpected{optFullPathRes.error()};
    }

    auto const& optFullPath = *optFullPathRes;

    if (!optFullPath)
    {
      return {};
    }

    auto mediaTrackRes = readMediaTrack(*optFullPath);

    if (!mediaTrackRes)
    {
      return {};
    }

    optMediaTrack.emplace(std::move(*mediaTrackRes));

    if (!optBuilder)
    {
      optBuilder = optMediaTrack->builder();

      if (payloadMode == ExportMode::Metadata)
      {
        optBuilder->metadata()
          .title("")
          .artist("")
          .album("")
          .albumArtist("")
          .composer("")
          .genre("")
          .work("")
          .movement("")
          .year(0)
          .trackNumber(0)
          .trackTotal(0)
          .discNumber(0)
          .discTotal(0)
          .movementNumber(0)
          .movementTotal(0)
          .recordingDate(library::RecordingDate{})
          .credits(std::span<library::CreditView const>{});
        optBuilder->tags().clear();
        optBuilder->customMetadata().clear();
      }

      optBuilder->property().uri(uriStr);
      return {};
    }

    auto const& fileBuilder = optMediaTrack->builder();
    auto const& props = fileBuilder.property();

    if (!optBuilder->property().segment())
    {
      optBuilder->property().duration(props.duration()).sampleRate(props.sampleRate());
    }

    optBuilder->property()
      .bitrate(props.bitrate())
      .codec(props.codec())
      .channels(props.channels())
      .bitDepth(props.bitDepth());

    if (payloadMode == ExportMode::Delta && optBuilder->coverArt().entries().empty())
    {
      for (auto const& pending : fileBuilder.coverArt().entries())
      {
        std::visit([&](auto source) { optBuilder->coverArt().add(pending.type, source); }, pending.source);
      }
    }

    optBuilder->property().uri(uriStr);
    return {};
  }

  Result<> LibraryYamlImporter::Impl::overlayMetadata(library::TrackBuilder& builder,
                                                      ryml::ConstNodeRef const& trackNode) const
  {
    using StringSetter = void (*)(library::TrackBuilder::MetadataBuilder&, std::string_view);
    using NumberSetter = void (*)(library::TrackBuilder::MetadataBuilder&, std::uint16_t);

    struct Dispatch
    {
      rt::TrackField field;
      StringSetter stringSetter = nullptr;
      NumberSetter numberSetter = nullptr;
    };

    constexpr auto kMetadataDispatch = std::to_array<Dispatch>({
      {.field = rt::TrackField::Artist, .stringSetter = [](auto& metadata, auto value) { metadata.artist(value); }},
      {.field = rt::TrackField::Album, .stringSetter = [](auto& metadata, auto value) { metadata.album(value); }},
      {
        .field = rt::TrackField::AlbumArtist,
        .stringSetter = [](auto& metadata, auto value) { metadata.albumArtist(value); },
      },
      {.field = rt::TrackField::Composer, .stringSetter = [](auto& metadata, auto value) { metadata.composer(value); }},
      {.field = rt::TrackField::Genre, .stringSetter = [](auto& metadata, auto value) { metadata.genre(value); }},
      {.field = rt::TrackField::Work, .stringSetter = [](auto& metadata, auto value) { metadata.work(value); }},
      {.field = rt::TrackField::Movement, .stringSetter = [](auto& metadata, auto value) { metadata.movement(value); }},
      {.field = rt::TrackField::Year, .numberSetter = [](auto& metadata, auto value) { metadata.year(value); }},
      {
        .field = rt::TrackField::TrackNumber,
        .numberSetter = [](auto& metadata, auto value) { metadata.trackNumber(value); },
      },
      {
        .field = rt::TrackField::TrackTotal,
        .numberSetter = [](auto& metadata, auto value) { metadata.trackTotal(value); },
      },
      {
        .field = rt::TrackField::DiscNumber,
        .numberSetter = [](auto& metadata, auto value) { metadata.discNumber(value); },
      },
      {
        .field = rt::TrackField::DiscTotal,
        .numberSetter = [](auto& metadata, auto value) { metadata.discTotal(value); },
      },
      {
        .field = rt::TrackField::MovementNumber,
        .numberSetter = [](auto& metadata, auto value) { metadata.movementNumber(value); },
      },
      {
        .field = rt::TrackField::MovementTotal,
        .numberSetter = [](auto& metadata, auto value) { metadata.movementTotal(value); },
      },
    });

    for (auto const& map : kMetadataDispatch)
    {
      auto const key = rt::trackFieldId(map.field);

      if (auto const node = yaml::findChild(trackNode, key); node.readable())
      {
        if (map.stringSetter != nullptr)
        {
          auto textRes = requireScalarInFieldContext(node, "Track record", key);

          if (!textRes)
          {
            return std::unexpected{textRes.error()};
          }

          map.stringSetter(builder.metadata(), *textRes);
        }
        else if (map.numberSetter != nullptr)
        {
          auto valueRes = requireScalarInFieldContextAs<std::uint16_t>(node, "Track record", key);

          if (!valueRes)
          {
            return std::unexpected{valueRes.error()};
          }

          map.numberSetter(builder.metadata(), *valueRes);
        }
      }
    }

    if (auto const title = yaml::findChild(trackNode, "title"); title.readable())
    {
      if (title.is_map())
      {
        // Preflight admits only the explicit clear action as a title map.
        builder.metadata().clearTitleExplicitly();
      }
      else
      {
        builder.metadata().title(yaml::scalarView(title));
      }
    }

    if (auto const dateNode = yaml::findChild(trackNode, "recording-date"); dateNode.readable())
    {
      auto textRes = requireScalarInFieldContext(dateNode, "Track record", "recording-date");

      if (!textRes)
      {
        return std::unexpected{textRes.error()};
      }

      auto parsedRes = decodePortableRecordingDate(*textRes);

      if (!parsedRes)
      {
        return makeError(Error::Code::FormatRejected,
                         "Track record.recording-date must be an empty scalar or a canonical "
                         "YYYY, YYYY-MM, or YYYY-MM-DD date");
      }

      // An empty scalar clears the date; an omitted key preserves it.
      builder.metadata().recordingDate(*parsedRes);
    }

    if (auto const creditsNode = yaml::findChild(trackNode, kCreditsMetadataKey); creditsNode.readable())
    {
      auto entriesRes = readCreditEntries(creditsNode);

      if (!entriesRes)
      {
        return std::unexpected{entriesRes.error()};
      }

      // The list replaces the builder's whole list; admission trims and
      // normalizes each entry when the track is written.
      builder.metadata().credits(*entriesRes);
    }

    return {};
  }

  Result<> LibraryYamlImporter::Impl::overlayTagsAndCustomMetadata(library::TrackBuilder& builder,
                                                                   ryml::ConstNodeRef const& trackNode) const
  {
    if (auto const tagsNode = yaml::findChild(trackNode, "tags"); tagsNode.readable())
    {
      if (auto res = requireSequence(tagsNode, "Track record.tags"); !res)
      {
        return std::unexpected{res.error()};
      }

      builder.tags().clear();

      for (auto const& tag : tagsNode.children())
      {
        auto textRes = requireScalar(tag, "Track record.tags[]");

        if (!textRes)
        {
          return std::unexpected{textRes.error()};
        }

        builder.tags().add(*textRes);
      }
    }

    if (auto const customNode = yaml::findChild(trackNode, "custom"); customNode.readable())
    {
      if (auto res = requireMap(customNode, "Track record.custom"); !res)
      {
        return std::unexpected{res.error()};
      }

      builder.customMetadata().clear();

      for (auto const& it : customNode.children())
      {
        auto valueRes = requireScalar(it, std::format("Track record.custom.{}", yaml::keyView(it)));

        if (!valueRes)
        {
          return std::unexpected{valueRes.error()};
        }

        builder.customMetadata().add(yaml::keyView(it), *valueRes);
      }
    }

    return {};
  }

  Result<> LibraryYamlImporter::Impl::overlayTechnicalProperties(library::TrackBuilder& builder,
                                                                 ryml::ConstNodeRef const& trackNode) const
  {
    using U32Setter = void (*)(library::TrackBuilder::PropertyBuilder&, std::uint32_t);
    using U8Setter = void (*)(library::TrackBuilder::PropertyBuilder&, std::uint8_t);

    struct Dispatch
    {
      rt::TrackField field;
      U32Setter u32Setter = nullptr;
      U8Setter u8Setter = nullptr;
    };

    constexpr auto kPropertyDispatch = std::to_array<Dispatch>({
      {
        .field = rt::TrackField::Duration,
        .u32Setter = [](auto& prop, auto value) { prop.duration(std::chrono::milliseconds{value}); },
      },
      {.field = rt::TrackField::Bitrate, .u32Setter = [](auto& prop, auto value) { prop.bitrate(Bitrate{value}); }},
      {
        .field = rt::TrackField::SampleRate,
        .u32Setter = [](auto& prop, auto value) { prop.sampleRate(SampleRate{value}); },
      },
      {.field = rt::TrackField::Channels, .u8Setter = [](auto& prop, auto value) { prop.channels(Channels{value}); }},
      {.field = rt::TrackField::BitDepth, .u8Setter = [](auto& prop, auto value) { prop.bitDepth(BitDepth{value}); }},
    });

    if (auto const codecNode = yaml::findChild(trackNode, rt::trackFieldId(rt::TrackField::Codec));
        codecNode.readable())
    {
      auto codecRes = requireScalar(codecNode, "Track record.codec");

      if (!codecRes)
      {
        return std::unexpected{codecRes.error()};
      }

      if (auto const optCodec = parseAudioCodecName(*codecRes); optCodec)
      {
        builder.property().codec(*optCodec);
      }
      else
      {
        return makeError(Error::Code::FormatRejected, std::format("Unknown codec '{}'", *codecRes));
      }
    }

    for (auto const& map : kPropertyDispatch)
    {
      auto const key = rt::trackFieldId(map.field);

      if (auto const node = yaml::findChild(trackNode, key); node.readable())
      {
        if (map.u32Setter != nullptr)
        {
          auto valueRes = requireScalarInFieldContextAs<std::uint32_t>(node, "Track record", key);

          if (!valueRes)
          {
            return std::unexpected{valueRes.error()};
          }

          map.u32Setter(builder.property(), *valueRes);
        }
        else if (map.u8Setter != nullptr)
        {
          auto valueRes = requireScalarInFieldContextAs<std::uint8_t>(node, "Track record", key);

          if (!valueRes)
          {
            return std::unexpected{valueRes.error()};
          }

          map.u8Setter(builder.property(), *valueRes);
        }
      }
    }

    return {};
  }

  Result<> LibraryYamlImporter::Impl::importLists(
    std::vector<ValidatedList> const& lists,
    library::LibraryWrite& transaction,
    std::unordered_map<std::uint32_t, TrackId> const& yamlTrackIdToInternalId,
    ImportReport& report) const
  {
    auto listWriter = transaction.lists();
    auto const manifestReader = ml.manifest().reader(transaction);
    auto const trackReader = ml.tracks().reader(transaction);
    auto yamlListIdToNewListId = std::unordered_map<std::uint32_t, ListId>{};
    yamlListIdToNewListId.reserve(lists.size());

    for (auto const& importedList : lists)
    {
      auto builder = library::ListBuilder::makeEmpty()
                       .name(importedList.name)
                       .description(importedList.description)
                       .filter(importedList.filter);

      buildListOrder(builder, importedList, yamlTrackIdToInternalId, manifestReader, trackReader, report);
      auto createRes = listWriter.create(builder);

      if (!createRes)
      {
        if (createRes.error().code == Error::Code::ValueTooLarge || createRes.error().code == Error::Code::InvalidInput)
        {
          return makeError(Error::Code::FormatRejected,
                           std::format("List YAML id {} cannot be represented in the library: {}",
                                       importedList.yamlId,
                                       createRes.error().message));
        }

        return std::unexpected{createRes.error()};
      }

      yamlListIdToNewListId[importedList.yamlId] = *createRes;
      ++report.listsCreated;

      if (importedList.filterInvalid)
      {
        ++report.invalidFiltersKept;
      }
    }

    for (auto const& importedList : lists)
    {
      if (auto res = updateListParent(importedList, yamlListIdToNewListId, listWriter, report); !res)
      {
        return std::unexpected{res.error()};
      }
    }

    return {};
  }

  void LibraryYamlImporter::Impl::buildListOrder(
    library::ListBuilder& builder,
    ValidatedList const& importedList,
    std::unordered_map<std::uint32_t, TrackId> const& yamlTrackIdToInternalId,
    library::FileManifestStore::Reader const& manifestReader,
    library::TrackStore::Reader const& trackReader,
    ImportReport& report) const
  {
    for (auto const& orderReference : importedList.orderReferences)
    {
      if (auto const* idReference = std::get_if<ValidatedListOrderIdReference>(&orderReference); idReference != nullptr)
      {
        if (auto const it = yamlTrackIdToInternalId.find(idReference->yamlId); it != yamlTrackIdToInternalId.end())
        {
          builder.orderTrackIds().add(it->second);
        }
        else
        {
          ++report.danglingReferencesIgnored;
        }

        continue;
      }

      auto const& uriReference = std::get<ValidatedListOrderUriReference>(orderReference);

      auto const optManifest = manifestReader.get(uriReference.uri);
      auto const optTrackId =
        optManifest ? findTrack(*optManifest, uriReference.optOrdinal, trackReader) : std::nullopt;

      if (optTrackId)
      {
        builder.orderTrackIds().add(*optTrackId);
      }
      else
      {
        ++report.danglingReferencesIgnored;
      }
    }
  }

  Result<> LibraryYamlImporter::Impl::updateListParent(
    ValidatedList const& importedList,
    std::unordered_map<std::uint32_t, ListId> const& yamlListIdToNewListId,
    library::ListWriter& listWriter,
    ImportReport& report) const
  {
    if (importedList.yamlParentId == 0)
    {
      return {};
    }

    auto const parentIt = yamlListIdToNewListId.find(importedList.yamlParentId);

    if (parentIt == yamlListIdToNewListId.end())
    {
      ++report.danglingReferencesIgnored;
      return {};
    }

    auto const childId = yamlListIdToNewListId.at(importedList.yamlId);
    auto const optListView = listWriter.get(childId);
    AO_INVARIANT(optListView, "Newly imported List {} is missing while assigning its parent", childId.raw());

    auto const builder = library::ListBuilder::fromView(*optListView).parentId(parentIt->second);

    if (auto res = listWriter.update(childId, builder); !res)
    {
      return std::unexpected{res.error()};
    }

    return {};
  }
} // namespace ao::rt
