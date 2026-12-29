// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/TrackRecordValidation.h"

#include "library/LibraryUriValidation.h"
#include "library/TextAdmission.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackView.h>
#include <ao/library/detail/TrackColdReader.h>
#include <ao/utility/ByteView.h>
#include <ao/utility/String.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_set>

namespace ao::library
{
  namespace
  {
    constexpr std::size_t kSerializedAlignmentBytes = 4;
    constexpr std::size_t kSerializedAlignmentMask = kSerializedAlignmentBytes - 1;
    constexpr std::uint32_t kBloomBitMask = 31;

    constexpr std::size_t align4(std::size_t size) noexcept
    {
      return (size + kSerializedAlignmentMask) & ~kSerializedAlignmentMask;
    }

    bool isZero(std::byte value) noexcept
    {
      return value == std::byte{0};
    }

    bool isTrimmedNonEmptyText(std::string_view value) noexcept
    {
      return !value.empty() && !utility::isAsciiWhitespace(value.front()) && !utility::isAsciiWhitespace(value.back());
    }
  } // namespace

  Result<> validateSerializedHotTrack(std::span<std::byte const> bytes)
  {
    auto const view = TrackView{bytes, {}};

    if (bytes.empty() || bytes.size() % kSerializedAlignmentBytes != 0 ||
        !utility::bytes::isAligned(bytes.data(), kSerializedAlignmentBytes) || !view.isHotValid())
    {
      return makeFailure(Error::Code::CorruptData, "Hot Track record has an invalid structural layout");
    }

    auto const* header = utility::layout::view<TrackHotHeader>(bytes);
    auto const tagPayloadBytes = trackHotTagPayloadBytes(header->tagLengthAndFlags);
    auto const logicalSize = sizeof(TrackHotHeader) + tagPayloadBytes + header->titleLength;

    if (align4(logicalSize) != bytes.size() || !std::ranges::all_of(bytes.subspan(logicalSize), isZero))
    {
      return makeFailure(Error::Code::CorruptData, "Hot Track record has a non-canonical size or padding");
    }

    auto const tagBytes = bytes.subspan(sizeof(TrackHotHeader), tagPayloadBytes);
    auto const tags = utility::layout::viewArray<DictionaryId>(tagBytes);
    std::uint32_t expectedBloom = 0;
    auto seenTags = std::unordered_set<DictionaryId>{};
    seenTags.reserve(tags.size());

    for (auto const id : tags)
    {
      if (id == kInvalidDictionaryId)
      {
        return makeFailure(Error::Code::CorruptData, "Hot Track record contains an invalid tag ID");
      }

      if (!seenTags.insert(id).second)
      {
        return makeFailure(Error::Code::CorruptData, "Hot Track record contains a duplicate tag ID");
      }

      expectedBloom |= std::uint32_t{1} << (id.raw() & kBloomBitMask);
    }

    if (header->tagBloom != expectedBloom)
    {
      return makeFailure(Error::Code::CorruptData, "Hot Track record tag bloom does not match its tag IDs");
    }

    auto const title = view.metadata().title();

    if (auto titleRes = detail::validatePersistedLibraryText(title, "Track title"); !titleRes)
    {
      return makeFailure(titleRes.error());
    }

    return {};
  }

  Result<> validateSerializedColdTrack(std::span<std::byte const> bytes)
  {
    auto const reader = detail::TrackColdReader{bytes};

    if (!reader.isValid())
    {
      return makeFailure(Error::Code::CorruptData, "Cold Track record has a non-canonical structural layout");
    }

    if (auto const uri = reader.uri(); !detail::isCanonicalLibraryUri(uri))
    {
      return makeFailure(Error::Code::CorruptData, "Cold Track record contains a non-canonical library URI");
    }

    auto const segmentOffset = reader.header().blockOffsets[trackColdBlockSlotIndex(TrackColdBlockSlot::Segment)];

    // Segment duration is checked against its derived range once the hot sample
    // rate is available. A whole file has no derived duration, so a negative
    // stored value is its own canonical rejection. The shallow cold gate still
    // admits the bytes so a view can report them.
    if (segmentOffset == 0 && reader.header().duration < TrackDuration::zero())
    {
      return makeFailure(Error::Code::CorruptData, "Cold Track record contains a negative duration");
    }

    for (auto const& [keyId, value] : reader.custom())
    {
      std::ignore = keyId;

      if (auto valueRes = detail::validatePersistedLibraryText(value, "Custom metadata value"); !valueRes)
      {
        return makeFailure(valueRes.error());
      }
    }

    return {};
  }

  Result<> validateSerializedTrackReferences(std::span<std::byte const> const hotBytes,
                                             std::span<std::byte const> const coldBytes,
                                             DictionaryStore const& dictionary)
  {
    if (auto const validationRes = validateSerializedHotTrack(hotBytes); !validationRes)
    {
      return validationRes;
    }

    if (auto const validationRes = validateSerializedColdTrack(coldBytes); !validationRes)
    {
      return validationRes;
    }

    auto const validReference = [dictionarySize = dictionary.size()](
                                  DictionaryId const id, bool const optional) noexcept
    {
      return (optional && id == kInvalidDictionaryId) ||
             (id != kInvalidDictionaryId && static_cast<std::size_t>(id.raw()) <= dictionarySize);
    };
    auto const view = TrackView{hotBytes, coldBytes};

    if (auto const optSegment = view.property().segment(); optSegment)
    {
      auto const optDuration = segmentDuration(optSegment->frameCount, view.property().sampleRate());

      if (!optDuration || *optDuration != view.property().duration())
      {
        return makeFailure(Error::Code::CorruptData, "Segment duration disagrees with its range and hot sample rate");
      }
    }

    auto const metadata = view.metadata();

    for (auto const id :
         {metadata.artistId(), metadata.albumId(), metadata.genreId(), metadata.albumArtistId(), metadata.composerId()})
    {
      if (!validReference(id, true))
      {
        return makeFailure(Error::Code::CorruptData, "Track record contains an unresolved metadata dictionary id");
      }
    }

    for (auto const id : view.tags())
    {
      if (!validReference(id, false))
      {
        return makeFailure(Error::Code::CorruptData, "Track record contains an unresolved tag dictionary id");
      }
    }

    auto const work = view.work();
    auto const performance = view.performance();

    for (auto const id : {work.workId(), work.movementId()})
    {
      if (!validReference(id, true))
      {
        return makeFailure(
          Error::Code::CorruptData, "Track record contains an unresolved work/performance dictionary id");
      }
    }

    for (auto const& entry : performance.credits())
    {
      if (!validReference(entry.nameId, false) || !validReference(entry.roleId, true))
      {
        return makeFailure(Error::Code::CorruptData, "Track record contains an unresolved credit dictionary id");
      }

      // Dictionary admission already proves scalar UTF-8 and NFC. Credits
      // additionally require trimmed nonempty text, without per-entry copies.
      if (!isTrimmedNonEmptyText(dictionary.get(entry.nameId)) ||
          (entry.roleId != kInvalidDictionaryId && !isTrimmedNonEmptyText(dictionary.get(entry.roleId))))
      {
        return makeFailure(Error::Code::CorruptData, "Track record contains non-canonical credit text");
      }
    }

    for (auto const& [id, value] : view.customMetadata())
    {
      std::ignore = value;

      if (!validReference(id, false))
      {
        return makeFailure(Error::Code::CorruptData, "Track record contains an unresolved custom dictionary id");
      }
    }

    return {};
  }
} // namespace ao::library
