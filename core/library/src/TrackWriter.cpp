// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/library/TrackWriter.h>

#include "library/LibraryUriValidation.h"
#include "library/TrackPreparation.h"
#include "library/TrackWrite.h"
#include "library/WriteTransactionAccess.h"
#include "lmdb/detail/TransactionFailure.h"
#include <ao/AudioScalars.h>
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/FileManifestView.h>
#include <ao/library/ResourceStore.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackStore.h>
#include <ao/library/WriteTransaction.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ao::library
{
  namespace
  {
    void requireManifestBinding(FileManifestView const& manifest, std::string_view const uri, TrackId const id)
    {
      AO_INVARIANT(manifest.trackId() == id || std::ranges::contains(manifest.segmentTrackIds(), id),
                   "Manifest '{}' does not bind Track {} after library validation",
                   uri,
                   id.raw());
    }

    FileManifestView requireManifestBinding(FileManifestStore::Writer const& writer,
                                            std::string_view const uri,
                                            TrackId const id)
    {
      auto const optManifest = writer.get(uri);
      AO_INVARIANT(optManifest, "Track {} has no manifest binding for '{}' after library validation", id.raw(), uri);
      requireManifestBinding(*optManifest, uri, id);
      return *optManifest;
    }

    void throwAfterMutation(Error error)
    {
      lmdb::detail::throwTransactionFailure(std::move(error));
    }
  } // namespace

  struct TrackWriter::CurrentTrack final
  {
    std::string uri;
    bool isSegment;
  };

  struct TrackWriter::CarrierMember final
  {
    std::variant<TrackId, std::size_t> idSource;
    TrackSegment segment{};
    SampleRate sampleRate{};
  };

  Result<> TrackWriter::validateCarrier(std::span<CarrierMember> members, std::uint64_t totalFrames)
  {
    if (members.empty() || members.size() > kMaxTrackSegmentOrdinal || totalFrames == 0)
    {
      return makeError(Error::Code::InvalidInput, "Carrier must have 1..99 members and a positive extent");
    }

    std::ranges::sort(members, {}, [](CarrierMember const& member) { return member.segment.ordinal; });
    std::uint16_t previousOrdinal = 0;
    std::uint64_t previousEnd = 0;
    auto const rate = members.front().sampleRate;

    for (auto const& member : members)
    {
      auto const& segment = member.segment;

      if (segment.ordinal == 0 || segment.ordinal > kMaxTrackSegmentOrdinal || segment.ordinal <= previousOrdinal ||
          segment.startFrame < previousEnd || segment.startFrame > totalFrames || segment.frameCount == 0 ||
          segment.frameCount > totalFrames - segment.startFrame || member.sampleRate != rate ||
          !segmentDuration(segment.frameCount, rate))
      {
        return makeError(Error::Code::InvalidInput, "Carrier ranges, ordinals, extent, or sample rates disagree");
      }

      previousOrdinal = segment.ordinal;
      previousEnd = segment.startFrame + segment.frameCount;
    }

    return {};
  }

  TrackWriter::TrackWriter(WriteTransaction& transaction)
    : _transaction{&transaction}
  {
  }

  Result<> TrackWriter::validate(TrackBuilder const& track) const
  {
    requireActiveOperation();

    if (auto hotRes = track.validateHotSerializable(); !hotRes)
    {
      return hotRes;
    }

    if (track._baselineKind == TrackBuilder::BaselineKind::HotOnly)
    {
      return makeError(Error::Code::InvalidInput, "A hot-only Track builder cannot represent a complete Track");
    }

    if (auto coldRes = track.validateColdSerializable(); !coldRes)
    {
      return coldRes;
    }

    return validateResourceReferences(track);
  }

  Result<TrackWriter::CurrentTrack> TrackWriter::validateStructure(TrackId id,
                                                                   TrackBuilder const& track,
                                                                   bool hotOnly) const
  {
    auto const optCurrent = get(id);

    if (!optCurrent)
    {
      return makeError(Error::Code::NotFound, "Track does not exist");
    }

    auto const property = optCurrent->property();
    auto const optSegment = property.segment();

    auto const consumesStructure = !hotOnly || track._baselineKind == TrackBuilder::BaselineKind::Complete;

    if ((consumesStructure && optSegment != track.property().segment()) ||
        (optSegment && (property.sampleRate() != track.property().sampleRate() ||
                        (consumesStructure && (property.uri() != track.property().uri() ||
                                               property.duration() != track.property().duration())))))
    {
      return makeError(
        Error::Code::InvalidInput, "Track mutation cannot change segment structure, URI, or sample rate");
    }

    return CurrentTrack{.uri = std::string{property.uri()}, .isSegment = optSegment.has_value()};
  }

  Result<> TrackWriter::validateResourceReferences(TrackBuilder const& track) const
  {
    auto const& writer =
      detail::WriteTransactionAccess::resourceStoreWriter(*_transaction, _transaction->resourceStore());

    for (auto const& pending : track.coverArt().entries())
    {
      auto const* resourceId = std::get_if<ResourceId>(&pending.source);

      if (resourceId != nullptr && !writer.get(*resourceId))
      {
        return makeError(Error::Code::NotFound, std::format("Cover-art Resource {} does not exist", resourceId->raw()));
      }
    }

    return {};
  }

  std::optional<TrackView> TrackWriter::get(TrackId const id, TrackStore::Reader::LoadMode const mode) const
  {
    requireActiveOperation();
    return detail::WriteTransactionAccess::trackStoreWriter(*_transaction).get(id, mode);
  }

  std::optional<TrackBuilder> TrackWriter::loadForEdit(TrackId id, EditTier tier) const
  {
    auto const hotOnly = tier == EditTier::Hot;
    auto const optView = get(id, hotOnly ? TrackStore::Reader::LoadMode::Hot : TrackStore::Reader::LoadMode::Both);

    if (!optView)
    {
      return std::nullopt;
    }

    auto const& dictionary = detail::WriteTransactionAccess::dictionary(*_transaction);
    auto const resolve = [&dictionary](DictionaryId reference)
    {
      auto const optText = dictionary.findText(reference);
      AO_INVARIANT(optText, "Admitted Track references missing dictionary ID {}", reference.raw());
      return *optText;
    };

    auto const baseline = hotOnly ? TrackBuilder::BaselineKind::HotOnly : TrackBuilder::BaselineKind::Complete;
    return TrackBuilder::projectView(*optView, baseline, resolve);
  }

  std::optional<FileManifestView> TrackWriter::manifest(std::string_view const uri) const
  {
    requireActiveOperation();
    return detail::WriteTransactionAccess::manifestStoreWriter(*_transaction).get(uri);
  }

  Result<TrackId> TrackWriter::create(TrackBuilder const& track, FileManifestBuilder manifestBuilder)
  {
    requireActiveOperation();

    if (track.property().segment())
    {
      return makeError(Error::Code::InvalidInput, "Segments must be created through createCarrier");
    }

    if (auto resourceRes = validateResourceReferences(track); !resourceRes)
    {
      return std::unexpected{resourceRes.error()};
    }

    auto& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);
    // Manifest validation does not depend on the Track id that creation
    // allocates, so it completes before Track preparation can stage effects and
    // binds the real id only once the Track record exists.
    auto unboundManifestRes = manifestBuilder.validate(track.property().uri());

    if (!unboundManifestRes)
    {
      return std::unexpected{unboundManifestRes.error()};
    }

    if (manifestWriter.get(unboundManifestRes->uri()))
    {
      return makeError(Error::Code::Conflict, std::format("Manifest '{}' already exists", unboundManifestRes->uri()));
    }

    auto preparedTrackRes = track.prepare(*_transaction, _transaction->resourceStore());

    if (!preparedTrackRes)
    {
      return std::unexpected{preparedTrackRes.error()};
    }

    auto const& [hot, cold] = *preparedTrackRes;
    AO_INVARIANT(cold.uri() == unboundManifestRes->uri(), "Track and manifest URI validation disagreed");
    auto& trackWriter = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);
    auto idRes = createPreparedTrackRecord(trackWriter, hot, cold);

    if (!idRes)
    {
      throwAfterMutation(std::move(idRes.error()));
    }

    if (auto putRes = manifestWriter.put(std::move(*unboundManifestRes).bind(*idRes)); !putRes)
    {
      throwAfterMutation(std::move(putRes.error()));
    }

    return *idRes;
  }

  Result<std::vector<TrackId>> TrackWriter::createCarrier(std::span<TrackBuilder const> tracks,
                                                          FileManifestBuilder manifestBuilder,
                                                          std::uint64_t totalFrames)
  {
    requireActiveOperation();

    if (tracks.empty())
    {
      return makeError(Error::Code::InvalidInput, "A carrier needs members");
    }

    auto const uri = tracks.front().property().uri();
    auto unboundRes = manifestBuilder.validate(uri);

    if (!unboundRes)
    {
      return std::unexpected{unboundRes.error()};
    }

    // validate() canonicalizes the builder URI. Manifest lookup requires that
    // same spelling and aborts on any other text, so a noncanonical builder URI
    // is rejected here instead of being normalized or probed.
    if (uri != unboundRes->uri())
    {
      return makeError(Error::Code::InvalidInput, "Carrier URI is not canonical");
    }

    auto const& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);

    if (manifestWriter.get(uri))
    {
      return makeError(Error::Code::Conflict, "Carrier URI already exists");
    }

    auto members = std::vector<CarrierMember>{};

    for (std::size_t index = 0; index < tracks.size(); ++index)
    {
      auto const& track = tracks[index];

      if (auto validationRes = validate(track); !validationRes)
      {
        return std::unexpected{validationRes.error()};
      }

      auto const optSegment = track.property().segment();

      if (!optSegment || track.property().uri() != uri)
      {
        return makeError(Error::Code::InvalidInput, "Carrier members must be segments of the same URI");
      }

      members.push_back({.idSource = index, .segment = *optSegment, .sampleRate = track.property().sampleRate()});
    }

    if (auto validationRes = validateCarrier(members, totalFrames); !validationRes)
    {
      return std::unexpected{validationRes.error()};
    }

    return createCarrierMembers(tracks, members, std::move(*unboundRes), totalFrames);
  }

  Result<std::vector<TrackId>> TrackWriter::addCarrierMembers(std::string_view uri,
                                                              std::span<TrackBuilder const> tracks)
  {
    requireActiveOperation();

    // Manifest lookup aborts on noncanonical text, so reject it as input first.
    if (!detail::isCanonicalLibraryUri(uri))
    {
      return makeError(Error::Code::InvalidInput, "Carrier URI is not canonical");
    }

    auto const optManifest = manifest(uri);

    if (!optManifest)
    {
      return makeError(Error::Code::NotFound, "Carrier does not exist");
    }

    if (optManifest->segmentCount() == 0)
    {
      return makeError(Error::Code::InvalidInput, "Cannot add segments to a whole-file Track");
    }

    auto const manifestBuilder = FileManifestBuilder::fromView(*optManifest);
    auto const totalFrames = optManifest->totalFrames();
    auto members = std::vector<CarrierMember>{};

    for (auto const id : optManifest->segmentTrackIds())
    {
      auto const optView = get(id);
      AO_INVARIANT(optView, "Validated carrier references a missing Track");
      auto const optSegment = optView->property().segment();
      AO_INVARIANT(optSegment, "Validated carrier member lost its segment");
      members.push_back({.idSource = id, .segment = *optSegment, .sampleRate = optView->property().sampleRate()});
    }

    for (std::size_t index = 0; index < tracks.size(); ++index)
    {
      auto const& track = tracks[index];

      if (auto validationRes = validate(track); !validationRes)
      {
        return std::unexpected{validationRes.error()};
      }

      auto const optSegment = track.property().segment();

      if (!optSegment || track.property().uri() != uri)
      {
        return makeError(Error::Code::InvalidInput, "New carrier members must name the carrier URI");
      }

      members.push_back({.idSource = index, .segment = *optSegment, .sampleRate = track.property().sampleRate()});
    }

    if (auto validationRes = validateCarrier(members, totalFrames); !validationRes)
    {
      return std::unexpected{validationRes.error()};
    }

    auto unboundRes = manifestBuilder.validate(uri);
    AO_INVARIANT(unboundRes);
    return createCarrierMembers(tracks, members, std::move(*unboundRes), totalFrames);
  }

  std::vector<TrackId> TrackWriter::createCarrierMembers(std::span<TrackBuilder const> tracks,
                                                         std::span<CarrierMember const> members,
                                                         FileManifestBuilder::Unbound manifest,
                                                         std::uint64_t totalFrames)
  {
    auto ids = std::vector<TrackId>{};
    ids.reserve(tracks.size());
    auto orderedIds = std::vector<TrackId>{};
    orderedIds.reserve(members.size());
    auto const prepared =
      detail::TrackPreparation::stageValidatedMembers(tracks, *_transaction, _transaction->resourceStore()).finish();
    auto& writer = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);

    for (auto const& [hot, cold] : prepared)
    {
      auto idRes = createPreparedTrackRecord(writer, hot, cold);

      if (!idRes)
      {
        throwAfterMutation(std::move(idRes.error()));
      }

      ids.push_back(*idRes);
    }

    for (auto const& member : members)
    {
      auto const* const existingId = std::get_if<TrackId>(&member.idSource);
      orderedIds.push_back(existingId != nullptr ? *existingId : ids[std::get<std::size_t>(member.idSource)]);
    }

    if (auto putRes = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction)
                        .put(std::move(manifest).bindCarrier(orderedIds, totalFrames));
        !putRes)
    {
      throwAfterMutation(std::move(putRes.error()));
    }

    return ids;
  }

  Result<> TrackWriter::relinkCarrier(std::string_view oldUri,
                                      std::string_view newUri,
                                      FileManifestBuilder manifestBuilder)
  {
    return applyCarrierRelink(oldUri, newUri, std::move(manifestBuilder), std::nullopt);
  }

  Result<> TrackWriter::relinkCarrierWithMembers(std::string_view oldUri,
                                                 std::string_view newUri,
                                                 FileManifestBuilder manifestBuilder,
                                                 std::span<TrackBuilder const> finalMembers)
  {
    return applyCarrierRelink(oldUri, newUri, std::move(manifestBuilder), finalMembers);
  }

  Result<> TrackWriter::applyCarrierRelink(std::string_view oldUri,
                                           std::string_view newUri,
                                           FileManifestBuilder manifestBuilder,
                                           std::optional<std::span<TrackBuilder const>> optFinalMembers)
  {
    requireActiveOperation();

    if (!detail::isCanonicalLibraryUri(oldUri))
    {
      return makeError(Error::Code::InvalidInput, "Carrier URI is not canonical");
    }

    auto const optManifest = manifest(oldUri);

    if (!optManifest)
    {
      return makeError(Error::Code::NotFound, "Carrier does not exist");
    }

    if (optManifest->segmentCount() == 0)
    {
      return makeError(Error::Code::InvalidInput, "Whole-file Track is not a carrier");
    }

    auto const sameUri = oldUri == newUri;

    if (sameUri && optFinalMembers)
    {
      return makeError(Error::Code::InvalidInput, "Carrier move requires a distinct destination URI");
    }

    if (sameUri)
    {
      return updateExistingManifest(oldUri, *optManifest, manifestBuilder);
    }

    auto unboundRes = manifestBuilder.validate(newUri);

    if (!unboundRes)
    {
      return std::unexpected{unboundRes.error()};
    }

    if (newUri != unboundRes->uri())
    {
      return makeError(Error::Code::InvalidInput, "Relink URI is not canonical");
    }

    if (manifest(newUri))
    {
      return makeError(Error::Code::Conflict, "Relink destination already exists");
    }

    auto const oldUriText = std::string{oldUri};
    auto const destination =
      std::move(*unboundRes).bindCarrier(optManifest->segmentTrackIds(), optManifest->totalFrames());
    auto const ids = FileManifestView{destination.bytes()}.segmentTrackIds();
    AO_INVARIANT(!ids.empty(), "Prepared carrier lost its members");

    if (optFinalMembers)
    {
      if (auto res = replaceCarrierMembers(ids, destination.uri(), *optFinalMembers); !res)
      {
        return res;
      }
    }
    else
    {
      auto prepared = std::vector<TrackBuilder::PreparedCold>{};
      prepared.reserve(ids.size());

      for (auto const id : ids)
      {
        auto const optView = get(id);
        AO_INVARIANT(optView, "Validated carrier references a missing Track");
        prepared.push_back(TrackBuilder::PreparedCold::relink(*optView, destination.uri()));
      }

      auto& writer = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);

      for (std::size_t index = 0; index < ids.size(); ++index)
      {
        if (auto updateRes = updatePreparedColdTrackRecord(writer, ids[index], prepared[index]); !updateRes)
        {
          throwAfterMutation(std::move(updateRes.error()));
        }
      }
    }

    auto& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);
    auto const removed = manifestWriter.tryRemove(oldUriText);
    AO_INVARIANT(removed);

    if (auto putRes = manifestWriter.put(destination); !putRes)
    {
      throwAfterMutation(std::move(putRes.error()));
    }

    return {};
  }

  Result<> TrackWriter::replaceCarrierMembers(std::span<TrackId const> ids,
                                              std::string_view newUri,
                                              std::span<TrackBuilder const> finalMembers)
  {
    if (finalMembers.size() != ids.size())
    {
      return makeError(Error::Code::InvalidInput, "Carrier move requires every member in manifest order");
    }

    for (std::size_t index = 0; index < ids.size(); ++index)
    {
      auto const optView = get(ids[index]);
      AO_INVARIANT(optView, "Validated carrier references a missing Track");
      auto const current = optView->property();
      auto const optSegment = current.segment();
      AO_INVARIANT(optSegment, "Validated carrier member lost its segment");

      if (auto const& candidate = finalMembers[index].property();
          candidate.uri() != newUri || candidate.segment() != optSegment ||
          candidate.sampleRate() != current.sampleRate() || candidate.duration() != current.duration())
      {
        return makeError(Error::Code::InvalidInput,
                         "Carrier member must name the destination and preserve its segment and sample rate");
      }

      if (auto res = validate(finalMembers[index]); !res)
      {
        return res;
      }
    }

    auto const prepared =
      detail::TrackPreparation::stageValidatedMembers(finalMembers, *_transaction, _transaction->resourceStore())
        .finish();
    auto& writer = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);

    for (std::size_t index = 0; index < ids.size(); ++index)
    {
      auto const& [hot, cold] = prepared[index];

      if (auto res = updatePreparedTrackRecord(writer, ids[index], hot, cold); !res)
      {
        throwAfterMutation(std::move(res.error()));
      }
    }

    return {};
  }

  Result<> TrackWriter::updateManifest(std::string_view uri, FileManifestBuilder manifestBuilder)
  {
    requireActiveOperation();

    if (!detail::isCanonicalLibraryUri(uri))
    {
      return makeError(Error::Code::InvalidInput, "Manifest URI is not canonical");
    }

    auto const optManifest = manifest(uri);

    if (!optManifest)
    {
      return makeError(Error::Code::NotFound, "Manifest does not exist");
    }

    return updateExistingManifest(uri, *optManifest, manifestBuilder);
  }

  Result<> TrackWriter::updateExistingManifest(std::string_view uri,
                                               FileManifestView const& current,
                                               FileManifestBuilder const& manifestBuilder)
  {
    auto unboundRes = manifestBuilder.validate(uri);

    if (!unboundRes)
    {
      return std::unexpected{unboundRes.error()};
    }

    auto const ids = current.segmentTrackIds();
    auto const prepared = ids.empty() ? std::move(*unboundRes).bind(current.trackId())
                                      : std::move(*unboundRes).bindCarrier(ids, current.totalFrames());
    return detail::WriteTransactionAccess::manifestStoreWriter(*_transaction).put(prepared);
  }

  Result<> TrackWriter::update(TrackId const id, TrackBuilder const& track)
  {
    requireActiveOperation();
    auto const currentRes = validateStructure(id, track);

    if (!currentRes)
    {
      return std::unexpected{currentRes.error()};
    }

    if (currentRes->uri != track.property().uri())
    {
      return makeError(Error::Code::InvalidInput, "A normal Track update cannot change its URI; use relink");
    }

    auto const& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);
    requireManifestBinding(manifestWriter, currentRes->uri, id);
    return updateValidated(id, track, *currentRes);
  }

  Result<> TrackWriter::updateValidated(TrackId id, TrackBuilder const& track, CurrentTrack const& current)
  {
    auto& writer = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);

    if (auto resourceRes = validateResourceReferences(track); !resourceRes)
    {
      return resourceRes;
    }

    auto preparedRes = track.prepare(*_transaction, _transaction->resourceStore());

    if (!preparedRes)
    {
      return std::unexpected{preparedRes.error()};
    }

    auto const& [hot, cold] = *preparedRes;
    AO_INVARIANT(cold.uri() == current.uri, "Validated Track update changed its URI");

    if (auto updateRes = updatePreparedTrackRecord(writer, id, hot, cold); !updateRes)
    {
      throwAfterMutation(std::move(updateRes.error()));
    }

    return {};
  }

  Result<> TrackWriter::updateHot(TrackId const id, TrackBuilder const& track)
  {
    requireActiveOperation();
    auto const currentRes = validateStructure(id, track, true);

    if (!currentRes)
    {
      return std::unexpected{currentRes.error()};
    }

    auto& writer = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);
    auto const& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);
    requireManifestBinding(manifestWriter, currentRes->uri, id);

    auto preparedRes = track.prepareHot(*_transaction);

    if (!preparedRes)
    {
      return std::unexpected{preparedRes.error()};
    }

    if (auto updateRes = updatePreparedHotTrackRecord(writer, id, *preparedRes); !updateRes)
    {
      throwAfterMutation(std::move(updateRes.error()));
    }

    return {};
  }

  Result<> TrackWriter::updateCold(TrackId const id, TrackBuilder const& track)
  {
    requireActiveOperation();
    auto const currentRes = validateStructure(id, track);

    if (!currentRes)
    {
      return std::unexpected{currentRes.error()};
    }

    if (currentRes->uri != track.property().uri())
    {
      return makeError(Error::Code::InvalidInput, "A normal Track update cannot change its URI; use relink");
    }

    auto& writer = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);
    auto const& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);
    requireManifestBinding(manifestWriter, currentRes->uri, id);

    if (auto resourceRes = validateResourceReferences(track); !resourceRes)
    {
      return resourceRes;
    }

    auto preparedRes = track.prepareCold(*_transaction, _transaction->resourceStore());

    if (!preparedRes)
    {
      return std::unexpected{preparedRes.error()};
    }

    AO_INVARIANT(preparedRes->uri() == currentRes->uri, "Validated cold Track update changed its URI");

    if (auto updateRes = updatePreparedColdTrackRecord(writer, id, *preparedRes); !updateRes)
    {
      throwAfterMutation(std::move(updateRes.error()));
    }

    return {};
  }

  Result<TrackNumberPatch> TrackWriter::updateNumbers(TrackId id, TrackNumberPatch const& patch)
  {
    requireActiveOperation();

    if (id == kInvalidTrackId)
    {
      return makeError(Error::Code::NotFound, "Track 0 does not exist");
    }

    return updateTrackRecordNumbers(detail::WriteTransactionAccess::trackStoreWriter(*_transaction), id, patch);
  }

  Result<> TrackWriter::replace(TrackId const id, TrackBuilder const& track, FileManifestBuilder manifestBuilder)
  {
    requireActiveOperation();
    auto const currentRes = validateStructure(id, track);

    if (!currentRes)
    {
      return std::unexpected{currentRes.error()};
    }

    if (!currentRes->isSegment)
    {
      if (currentRes->uri != track.property().uri())
      {
        return makeError(Error::Code::InvalidInput, "A Track replacement cannot change its URI; use relink");
      }

      return replaceWhole(id, track, manifestBuilder, *currentRes);
    }

    auto unboundRes = manifestBuilder.validate(currentRes->uri);

    if (!unboundRes)
    {
      return std::unexpected{unboundRes.error()};
    }

    auto const optCurrent = manifest(currentRes->uri);
    AO_INVARIANT(optCurrent, "Validated segment Track has no carrier manifest");
    auto const preparedManifest =
      std::move(*unboundRes).bindCarrier(optCurrent->segmentTrackIds(), optCurrent->totalFrames());
    requireManifestBinding(*optCurrent, currentRes->uri, id);

    if (auto updateRes = updateValidated(id, track, *currentRes); !updateRes)
    {
      return updateRes;
    }

    if (auto putRes = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction).put(preparedManifest); !putRes)
    {
      throwAfterMutation(std::move(putRes.error()));
    }

    return {};
  }

  Result<> TrackWriter::replaceWhole(TrackId id,
                                     TrackBuilder const& track,
                                     FileManifestBuilder const& manifestBuilder,
                                     CurrentTrack const& current)
  {
    auto& writer = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);
    auto& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);
    requireManifestBinding(manifestWriter, current.uri, id);

    if (auto resourceRes = validateResourceReferences(track); !resourceRes)
    {
      return resourceRes;
    }

    auto unboundManifestRes = manifestBuilder.validate(current.uri);

    if (!unboundManifestRes)
    {
      return std::unexpected{unboundManifestRes.error()};
    }

    auto preparedTrackRes = track.prepare(*_transaction, _transaction->resourceStore());

    if (!preparedTrackRes)
    {
      return std::unexpected{preparedTrackRes.error()};
    }

    auto const& [hot, cold] = *preparedTrackRes;
    AO_INVARIANT(cold.uri() == current.uri, "Validated Track replacement changed its URI");

    if (auto updateRes = updatePreparedTrackRecord(writer, id, hot, cold); !updateRes)
    {
      throwAfterMutation(std::move(updateRes.error()));
    }

    if (auto putRes = manifestWriter.put(std::move(*unboundManifestRes).bind(id)); !putRes)
    {
      throwAfterMutation(std::move(putRes.error()));
    }

    return {};
  }

  Result<> TrackWriter::updateManifest(TrackId const id, FileManifestBuilder manifestBuilder)
  {
    requireActiveOperation();

    auto const& writer = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);
    auto const optView = writer.get(id, TrackStore::Reader::LoadMode::Both);

    if (!optView)
    {
      return makeError(Error::Code::NotFound, std::format("Track {} does not exist", id.raw()));
    }

    auto const uri = optView->property().uri();
    auto const& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);
    auto const current = requireManifestBinding(manifestWriter, uri, id);
    return updateExistingManifest(uri, current, manifestBuilder);
  }

  Result<> TrackWriter::relink(TrackId const id, TrackBuilder const& track, FileManifestBuilder manifestBuilder)
  {
    requireActiveOperation();
    auto const currentRes = validateStructure(id, track);

    if (!currentRes)
    {
      return std::unexpected{currentRes.error()};
    }

    if (currentRes->isSegment)
    {
      return makeError(Error::Code::InvalidInput, "A segment must be relinked through relinkCarrier");
    }

    if (currentRes->uri == track.property().uri())
    {
      return replaceWhole(id, track, manifestBuilder, *currentRes);
    }

    auto& writer = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);
    auto& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);
    requireManifestBinding(manifestWriter, currentRes->uri, id);

    auto unboundManifestRes = manifestBuilder.validate(track.property().uri());

    if (!unboundManifestRes)
    {
      return std::unexpected{unboundManifestRes.error()};
    }

    if (manifestWriter.get(unboundManifestRes->uri()))
    {
      return makeError(Error::Code::Conflict, std::format("Manifest '{}' already exists", unboundManifestRes->uri()));
    }

    if (auto resourceRes = validateResourceReferences(track); !resourceRes)
    {
      return resourceRes;
    }

    auto preparedTrackRes = track.prepare(*_transaction, _transaction->resourceStore());

    if (!preparedTrackRes)
    {
      return std::unexpected{preparedTrackRes.error()};
    }

    auto const& [hot, cold] = *preparedTrackRes;
    AO_INVARIANT(cold.uri() == unboundManifestRes->uri(), "Track and manifest URI validation disagreed");

    if (auto updateRes = updatePreparedTrackRecord(writer, id, hot, cold); !updateRes)
    {
      throwAfterMutation(std::move(updateRes.error()));
    }

    auto const removedOldManifest = manifestWriter.tryRemove(currentRes->uri);
    AO_INVARIANT(removedOldManifest, "Validated old manifest binding disappeared during relink");

    if (auto putRes = manifestWriter.put(std::move(*unboundManifestRes).bind(id)); !putRes)
    {
      throwAfterMutation(std::move(putRes.error()));
    }

    return {};
  }

  Result<bool> TrackWriter::remove(TrackId const id)
  {
    requireActiveOperation();

    auto& writer = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);
    auto const optView = writer.get(id, TrackStore::Reader::LoadMode::Both);

    if (!optView)
    {
      return false;
    }

    auto const uri = optView->property().uri();
    auto& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);
    auto const current = requireManifestBinding(manifestWriter, uri, id);

    if (auto const members = current.segmentTrackIds(); members.size() <= 1)
    {
      auto const removedManifest = manifestWriter.tryRemove(uri);
      AO_INVARIANT(removedManifest, "Validated Track manifest binding disappeared during deletion");
    }
    else
    {
      auto ids = std::vector<TrackId>{members.begin(), members.end()};
      std::erase(ids, id);
      auto unboundRes = FileManifestBuilder::fromView(current).validate(uri);
      AO_INVARIANT(unboundRes);

      if (auto putRes = manifestWriter.put(std::move(*unboundRes).bindCarrier(ids, current.totalFrames())); !putRes)
      {
        throwAfterMutation(std::move(putRes.error()));
      }
    }

    auto const removedTrack = writer.tryRemove(id);
    AO_INVARIANT(removedTrack, "Validated Track disappeared during deletion");
    return true;
  }

  Result<> TrackWriter::clear()
  {
    requireActiveOperation();

    auto& manifestWriter = detail::WriteTransactionAccess::manifestStoreWriter(*_transaction);

    if (auto manifestRes = manifestWriter.clear(); !manifestRes)
    {
      return manifestRes;
    }

    auto& trackWriter = detail::WriteTransactionAccess::trackStoreWriter(*_transaction);

    if (auto trackRes = trackWriter.clear(); !trackRes)
    {
      throwAfterMutation(std::move(trackRes.error()));
    }

    return {};
  }

  void TrackWriter::requireActiveOperation() const
  {
    _transaction->requireOperationActive();
  }
} // namespace ao::library
