// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include <ao/media/mp4/Demuxer.h>

#include "media/detail/MediaError.h"
#include <ao/Error.h>
#include <ao/media/mp4/Atom.h>
#include <ao/media/mp4/AtomLayout.h>
#include <ao/media/mp4/TrackSelection.h>
#include <ao/utility/ByteView.h>

#include <boost/endian/buffers.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <numeric>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::media::mp4
{
  namespace
  {
    constexpr std::byte kEsDescriptorTag{0x03};
    constexpr std::byte kDecoderConfigDescriptorTag{0x04};
    constexpr std::byte kDecoderSpecificInfoTag{0x05};
    constexpr std::uint8_t kDescriptorLengthBitsPerByte = 7;
    constexpr std::uint8_t kDescriptorLengthByteMask = 0x7F;
    constexpr std::uint8_t kDescriptorLengthContinuationBit = 0x80;
    constexpr std::uint8_t kEsStreamDependenceFlag = 0x80;
    constexpr std::uint8_t kEsUrlFlag = 0x40;
    constexpr std::uint8_t kEsOcrStreamFlag = 0x20;
    constexpr std::uint32_t kVersion1NoFlags = 0x01000000;
    constexpr std::size_t kMvhdVersion0PayloadSize = 100;
    constexpr std::size_t kMvhdVersion1PayloadSize = 112;
    constexpr std::size_t kMdhdVersion0PayloadSize = 24;
    constexpr std::size_t kMdhdVersion1PayloadSize = 36;

    struct MdhdVersion0BodyLayout final
    {
      boost::endian::big_uint32_buf_t versionAndFlags;
      boost::endian::big_uint32_buf_t creationTime;
      boost::endian::big_uint32_buf_t modificationTime;
      boost::endian::big_uint32_buf_t timescale;
      boost::endian::big_uint32_buf_t duration;
    };

    constexpr std::size_t kMdhdVersion0BodySize = 20;
    static_assert(sizeof(MdhdVersion0BodyLayout) == kMdhdVersion0BodySize);
    static_assert(alignof(MdhdVersion0BodyLayout) == 1);
    static_assert(utility::layout::kIsBinaryLayoutType<MdhdVersion0BodyLayout>);

    struct MdhdVersion1BodyLayout final
    {
      boost::endian::big_uint32_buf_t versionAndFlags;
      boost::endian::big_uint64_buf_t creationTime;
      boost::endian::big_uint64_buf_t modificationTime;
      boost::endian::big_uint32_buf_t timescale;
      boost::endian::big_uint64_buf_t duration;
    };

    static_assert(sizeof(MdhdVersion1BodyLayout) == 32);
    static_assert(alignof(MdhdVersion1BodyLayout) == 1);
    static_assert(utility::layout::kIsBinaryLayoutType<MdhdVersion1BodyLayout>);

    struct EntryCountBodyLayout final
    {
      boost::endian::big_uint32_buf_t versionAndFlags;
      boost::endian::big_uint32_buf_t entryCount;
    };

    static_assert(sizeof(EntryCountBodyLayout) == 8);
    static_assert(alignof(EntryCountBodyLayout) == 1);
    static_assert(utility::layout::kIsBinaryLayoutType<EntryCountBodyLayout>);

    struct SampleSizeBodyLayout final
    {
      boost::endian::big_uint32_buf_t versionAndFlags;
      boost::endian::big_uint32_buf_t sampleSize;
      boost::endian::big_uint32_buf_t sampleCount;
    };

    constexpr std::size_t kSampleSizeBodySize = 12;
    static_assert(sizeof(SampleSizeBodyLayout) == kSampleSizeBodySize);
    static_assert(alignof(SampleSizeBodyLayout) == 1);
    static_assert(utility::layout::kIsBinaryLayoutType<SampleSizeBodyLayout>);

    struct TrackTiming final
    {
      std::uint32_t timescale = 0;
      std::uint64_t duration = 0;
    };

    template<typename Duration, typename MediaTime>
    struct SingleEditLayout final
    {
      EntryCountBodyLayout header;
      Duration duration;
      MediaTime mediaTime;
      boost::endian::big_uint32_buf_t mediaRate;
    };

    using SingleEditV0 = SingleEditLayout<boost::endian::big_uint32_buf_t, boost::endian::big_int32_buf_t>;
    using SingleEditV1 = SingleEditLayout<boost::endian::big_uint64_buf_t, boost::endian::big_int64_buf_t>;
    constexpr std::size_t kSingleEditV0Size = 20;
    constexpr std::size_t kSingleEditV1Size = 28;
    static_assert(sizeof(SingleEditV0) == kSingleEditV0Size && utility::layout::kIsBinaryLayoutType<SingleEditV0>);
    static_assert(sizeof(SingleEditV1) == kSingleEditV1Size && utility::layout::kIsBinaryLayoutType<SingleEditV1>);

    struct MovieEdit final
    {
      std::uint64_t mediaTime;
      std::uint64_t movieDuration;
    };

    template<typename Header, typename Entry>
    std::optional<std::span<Entry const>> validatedEntries(std::span<std::byte const> bytes, std::uint32_t count)
    {
      if (bytes.size() < sizeof(Header))
      {
        return std::nullopt;
      }

      auto const entryBytes = bytes.subspan(sizeof(Header));

      if ((entryBytes.size() % sizeof(Entry)) != 0 || entryBytes.size() / sizeof(Entry) != count)
      {
        return std::nullopt;
      }

      return utility::layout::viewArray<Entry>(entryBytes);
    }

    std::uint8_t byteValue(std::byte byte) noexcept
    {
      return static_cast<std::uint8_t>(byte);
    }

    std::optional<std::size_t> readDescriptorLength(std::span<std::byte const> bytes, std::size_t& offset) noexcept
    {
      std::size_t length = 0;

      for (std::size_t i = 0; i < 4; ++i)
      {
        if (offset >= bytes.size())
        {
          return std::nullopt;
        }

        auto const value = byteValue(bytes[offset++]);
        length = (length << kDescriptorLengthBitsPerByte) | (value & kDescriptorLengthByteMask);

        if ((value & kDescriptorLengthContinuationBit) == 0)
        {
          return length;
        }
      }

      return std::nullopt;
    }

    std::span<std::byte const> skipEsDescriptorHeader(std::span<std::byte const> payload) noexcept
    {
      constexpr std::size_t kBaseHeaderSize = 3;

      if (payload.size() < kBaseHeaderSize)
      {
        return {};
      }

      auto offset = kBaseHeaderSize;
      auto const flags = byteValue(payload[2]);

      if ((flags & kEsStreamDependenceFlag) != 0)
      {
        offset += 2;
      }

      if ((flags & kEsUrlFlag) != 0)
      {
        if (offset >= payload.size())
        {
          return {};
        }

        offset += 1U + byteValue(payload[offset]);
      }

      if ((flags & kEsOcrStreamFlag) != 0)
      {
        offset += 2;
      }

      if (offset > payload.size())
      {
        return {};
      }

      return payload.subspan(offset);
    }

    std::span<std::byte const> skipDecoderConfigDescriptorHeader(std::span<std::byte const> payload) noexcept
    {
      constexpr std::size_t kHeaderSize = 13;

      if (payload.size() < kHeaderSize)
      {
        return {};
      }

      return payload.subspan(kHeaderSize);
    }

    std::optional<std::span<std::byte const>> findDescriptorPayload(std::span<std::byte const> bytes,
                                                                    std::byte targetTag)
    {
      // Visit children before siblings. Only defer nonempty sibling ranges;
      // the ranges are disjoint and their count is bounded by the input bytes.
      auto siblings = std::vector<std::span<std::byte const>>{};

      while (true)
      {
        if (bytes.empty())
        {
          if (siblings.empty())
          {
            return std::nullopt;
          }

          bytes = siblings.back();
          siblings.pop_back();
        }

        auto const tag = bytes.front();
        std::size_t offset = 1;
        auto const optLength = readDescriptorLength(bytes, offset);

        if (!optLength || *optLength > bytes.size() - offset)
        {
          // A malformed list stops just this branch, not its parent's siblings.
          bytes = {};
          continue;
        }

        auto const payload = bytes.subspan(offset, *optLength);

        if (tag == targetTag)
        {
          return payload;
        }

        bytes = bytes.subspan(offset + *optLength);
        auto nested = std::span<std::byte const>{};

        if (tag == kEsDescriptorTag)
        {
          nested = skipEsDescriptorHeader(payload);
        }
        else if (tag == kDecoderConfigDescriptorTag)
        {
          nested = skipDecoderConfigDescriptorHeader(payload);
        }

        if (!nested.empty())
        {
          if (!bytes.empty())
          {
            siblings.push_back(bytes);
          }

          bytes = nested;
        }
      }
    }

    std::vector<std::byte> extractAacMagicCookie(AtomView const& esdsView)
    {
      auto const payload = esdsView.payload();

      constexpr std::size_t kFullBoxHeaderSize = 4;

      if (payload.size() <= kFullBoxHeaderSize)
      {
        return {};
      }

      auto const descriptors = payload.subspan(kFullBoxHeaderSize);
      auto const optCookie = findDescriptorPayload(descriptors, kDecoderSpecificInfoTag);
      return optCookie ? std::vector<std::byte>{optCookie->begin(), optCookie->end()} : std::vector<std::byte>{};
    }

    OptionalAtom findAtomOrThrow(AtomView const& root, std::span<std::string_view const> path)
    {
      auto nodeRes = findAtom(root, path);

      if (!nodeRes)
      {
        detail::throwMediaError(Error::Code::FormatRejected, nodeRes.error().message);
      }

      return *nodeRes;
    }

    OptionalAtom uniqueChild(AtomView const& parent, std::string_view type)
    {
      auto optMatch = OptionalAtom{};
      auto const visitRes = visitChildren(parent,
                                          [&](AtomView const& child)
                                          {
                                            if (child.type() == type)
                                            {
                                              if (optMatch)
                                              {
                                                optMatch.reset();
                                                return false;
                                              }

                                              optMatch = child;
                                            }

                                            return true;
                                          });
      return visitRes ? optMatch : std::nullopt;
    }

    template<typename Layout>
    std::optional<MovieEdit> readSingleEdit(std::span<std::byte const> payload, std::uint32_t versionAndFlags)
    {
      constexpr std::uint32_t kUnitMediaRate = 0x00010000;
      auto const* const edit = utility::bytes::tryLayout<Layout>(payload);

      if (payload.size() != sizeof(Layout) || edit == nullptr ||
          edit->header.versionAndFlags.value() != versionAndFlags || edit->header.entryCount.value() != 1 ||
          edit->mediaTime.value() < 0 || edit->duration.value() == 0 || edit->mediaRate.value() != kUnitMediaRate)
      {
        return std::nullopt;
      }

      return MovieEdit{static_cast<std::uint64_t>(edit->mediaTime.value()), edit->duration.value()};
    }

    std::uint32_t movieTimescale(AtomView const& movie)
    {
      auto const optHeader = uniqueChild(movie, "mvhd");

      if (!optHeader)
      {
        return 0;
      }

      // The timing prefixes have the same layout as mdhd, but validate the
      // complete fixed-size movie header before using its timescale.
      auto const payload = optHeader->payload();

      if (payload.size() == kMvhdVersion0PayloadSize)
      {
        auto const* const layout = utility::layout::view<MdhdVersion0BodyLayout>(payload);
        return layout->versionAndFlags.value() == 0 ? layout->timescale.value() : 0;
      }

      if (payload.size() == kMvhdVersion1PayloadSize)
      {
        auto const* const layout = utility::layout::view<MdhdVersion1BodyLayout>(payload);
        return layout->versionAndFlags.value() == kVersion1NoFlags ? layout->timescale.value() : 0;
      }

      return 0;
    }

    bool hasTrustworthyMediaHeader(AtomView const& media, std::uint64_t duration)
    {
      auto const optHeader = uniqueChild(media, "mdhd");

      if (!optHeader || duration == 0)
      {
        return false;
      }

      auto const payload = optHeader->payload();

      if (payload.size() == kMdhdVersion0PayloadSize)
      {
        return utility::layout::view<MdhdVersion0BodyLayout>(payload)->versionAndFlags.value() == 0 &&
               duration != std::numeric_limits<std::uint32_t>::max();
      }

      return payload.size() == kMdhdVersion1PayloadSize &&
             utility::layout::view<MdhdVersion1BodyLayout>(payload)->versionAndFlags.value() == kVersion1NoFlags &&
             duration != std::numeric_limits<std::uint64_t>::max();
    }

    bool hasUnambiguousDecodeTiming(AtomView const& table)
    {
      bool hasStts = false;
      auto cursor = table.children();

      while (true)
      {
        auto const childRes = cursor.next();

        if (!childRes)
        {
          return false;
        }

        if (!*childRes)
        {
          return hasStts;
        }

        auto const type = (**childRes).type();

        if (type == "ctts" || type == "cslg")
        {
          return false;
        }

        if (type == "stts")
        {
          auto const* const layout = utility::bytes::tryLayout<EntryCountBodyLayout>((**childRes).payload());

          if (hasStts || layout == nullptr || layout->versionAndFlags.value() != 0)
          {
            return false;
          }

          hasStts = true;
        }
      }
    }

    TrackTiming parseTrackTiming(AtomView const& track)
    {
      static constexpr auto kMdhdPath = std::to_array<std::string_view>({
        "trak",
        "mdia",
        "mdhd",
      });

      auto timing = TrackTiming{};
      auto const optNode = findAtomOrThrow(track, kMdhdPath);

      if (!optNode)
      {
        return timing;
      }

      auto const payload = optNode->payload();

      if (payload.size() < sizeof(std::uint32_t))
      {
        detail::throwMediaError(Error::Code::FormatRejected, "Malformed mdhd atom");
      }

      auto const version = std::to_integer<std::uint8_t>(payload[0]);

      if (version == 0)
      {
        if (payload.size() < sizeof(MdhdVersion0BodyLayout))
        {
          detail::throwMediaError(Error::Code::FormatRejected, "Malformed version 0 mdhd atom");
        }

        auto const* layout = utility::layout::view<MdhdVersion0BodyLayout>(payload);
        timing.timescale = layout->timescale.value();
        timing.duration = layout->duration.value();
        return timing;
      }

      if (version == 1)
      {
        if (payload.size() < sizeof(MdhdVersion1BodyLayout))
        {
          detail::throwMediaError(Error::Code::FormatRejected, "Malformed version 1 mdhd atom");
        }

        auto const* layout = utility::layout::view<MdhdVersion1BodyLayout>(payload);
        timing.timescale = layout->timescale.value();
        timing.duration = layout->duration.value();
        return timing;
      }

      detail::throwMediaError(Error::Code::FormatRejected, "Unsupported mdhd version");
    }
  } // namespace

  struct Demuxer::SampleSizes final
  {
    std::uint32_t count = 0;
    std::uint32_t fixedSize = 0;
    std::span<StszAtomLayout::Entry const> entries = {};
  };

  Demuxer::Demuxer(std::span<std::byte const> fileData)
    : _fileData{fileData}
  {
  }

  Result<Demuxer> Demuxer::parse(std::span<std::byte const> fileData, std::string_view targetFormat)
  {
    auto demuxer = Demuxer{fileData};

    if (auto const res = demuxer.parseTrack(targetFormat); !res)
    {
      return std::unexpected{res.error()};
    }

    return Result<Demuxer>{std::in_place, std::move(demuxer)};
  }

  void Demuxer::validateSampleChunks(SampleSizes const& sizes,
                                     std::span<std::uint64_t const> chunkOffsets,
                                     std::span<SampleToChunkEntry const> sampleToChunk)
  {
    if (sizes.count == 0 || chunkOffsets.empty() || sampleToChunk.empty())
    {
      detail::throwMediaError(
        Error::Code::FormatRejected, "Missing MP4 samples, chunk offsets, or sample-to-chunk table");
    }

    std::uint64_t mappedSampleCount = 0;

    for (std::size_t entryIndex = 0; entryIndex < sampleToChunk.size(); ++entryIndex)
    {
      auto const& entry = sampleToChunk[entryIndex];

      if (entry.firstChunk == 0 || entry.samplesPerChunk == 0 || entry.sampleDescriptionIndex != 1)
      {
        detail::throwMediaError(Error::Code::FormatRejected, "Invalid MP4 sample-to-chunk entry");
      }

      auto const chunkStartIndex = static_cast<std::size_t>(entry.firstChunk - 1);

      if ((entryIndex == 0 && entry.firstChunk != 1) || chunkStartIndex >= chunkOffsets.size())
      {
        detail::throwMediaError(Error::Code::FormatRejected, "MP4 sample-to-chunk entry references an invalid chunk");
      }

      auto chunkEndIndex = chunkOffsets.size();

      if (entryIndex + 1 < sampleToChunk.size())
      {
        auto const nextFirstChunk = sampleToChunk[entryIndex + 1].firstChunk;

        if (nextFirstChunk <= entry.firstChunk)
        {
          detail::throwMediaError(Error::Code::FormatRejected, "MP4 sample-to-chunk entries are not ordered");
        }

        chunkEndIndex = std::min(chunkEndIndex, static_cast<std::size_t>(nextFirstChunk - 1));
      }

      // Admit the chunk run against the remaining sample count before
      // multiplying, so expansion does not depend on the factors' widths.
      auto const runChunkCount = chunkEndIndex - chunkStartIndex;

      if (runChunkCount > (sizes.count - mappedSampleCount) / entry.samplesPerChunk)
      {
        detail::throwMediaError(Error::Code::FormatRejected, "MP4 sample-to-chunk table has too many samples");
      }

      mappedSampleCount += static_cast<std::uint64_t>(runChunkCount) * entry.samplesPerChunk;

      if (sizes.fixedSize != 0)
      {
        auto const chunkByteCount = static_cast<std::uint64_t>(entry.samplesPerChunk) * sizes.fixedSize;

        for (auto chunkIndex = chunkStartIndex; chunkIndex < chunkEndIndex; ++chunkIndex)
        {
          if (chunkByteCount > std::numeric_limits<std::uint64_t>::max() - chunkOffsets[chunkIndex])
          {
            detail::throwMediaError(Error::Code::FormatRejected, "MP4 sample offset overflow");
          }
        }
      }
    }

    if (mappedSampleCount != sizes.count)
    {
      detail::throwMediaError(Error::Code::FormatRejected, "MP4 sample-to-chunk table does not cover every sample");
    }
  }

  void Demuxer::buildSamples(SampleSizes const& sizes,
                             std::span<std::uint64_t const> chunkOffsets,
                             std::span<SampleToChunkEntry const> sampleToChunk,
                             std::span<TimeToSampleEntry const> timeToSample)
  {
    validateSampleChunks(sizes, chunkOffsets, sampleToChunk);

    std::uint64_t timedSampleCount = 0;

    for (auto const& entry : timeToSample)
    {
      if (entry.sampleCount == 0 || entry.sampleDelta == 0)
      {
        detail::throwMediaError(Error::Code::FormatRejected, "Invalid MP4 time-to-sample entry");
      }

      if (entry.sampleCount > sizes.count - timedSampleCount)
      {
        detail::throwMediaError(Error::Code::FormatRejected, "MP4 timing table has too many samples");
      }

      timedSampleCount += entry.sampleCount;
    }

    if (!timeToSample.empty() && timedSampleCount != sizes.count)
    {
      detail::throwMediaError(Error::Code::FormatRejected, "MP4 timing table does not cover every sample");
    }

    // Fixed-size stsz has no per-sample bytes to bound its declared count.
    // Bound both its payload bytes and expanded index bytes by the file size.
    // Individual missing packets still return an empty span in samplePayload;
    // this admission does not traverse unrelated tracks or trailing atoms.
    if (sizes.fixedSize != 0 &&
        sizes.count > _fileData.size() / std::max<std::size_t>(sizes.fixedSize, sizeof(SampleEntry)))
    {
      detail::throwMediaError(Error::Code::FormatRejected, "MP4 fixed-size samples or index exceed file size");
    }

    _samples.resize(sizes.count);

    for (auto const& [index, sample] : std::views::enumerate(_samples))
    {
      sample.size =
        sizes.fixedSize != 0 ? sizes.fixedSize : sizes.entries[static_cast<std::size_t>(index)].size.value();
    }

    buildSampleOffsets(_samples, chunkOffsets, sampleToChunk);

    if (!timeToSample.empty())
    {
      applySampleTiming(_samples, timeToSample);
    }
  }

  void Demuxer::applySampleTiming(std::vector<SampleEntry>& samples, std::span<TimeToSampleEntry const> timeToSample)
  {
    std::size_t sampleIndex = 0;
    std::uint64_t sampleTime = 0;

    for (auto const& entry : timeToSample)
    {
      for (std::uint32_t sample = 0; sample < entry.sampleCount; ++sample)
      {
        samples[sampleIndex].startTime = sampleTime;
        samples[sampleIndex].duration = entry.sampleDelta;
        sampleTime += entry.sampleDelta;
        ++sampleIndex;
      }
    }
  }

  void Demuxer::buildSampleOffsets(std::vector<SampleEntry>& samples,
                                   std::span<std::uint64_t const> chunkOffsets,
                                   std::span<SampleToChunkEntry const> sampleToChunk)
  {
    std::size_t sampleIndex = 0;

    for (std::size_t entryIndex = 0; entryIndex < sampleToChunk.size(); ++entryIndex)
    {
      auto const& entry = sampleToChunk[entryIndex];

      auto const chunkStartIndex = static_cast<std::size_t>(entry.firstChunk - 1);

      std::size_t chunkEndIndex = chunkOffsets.size();

      if (entryIndex + 1 < sampleToChunk.size())
      {
        auto const nextFirstChunk = sampleToChunk[entryIndex + 1].firstChunk;

        chunkEndIndex = std::min(chunkEndIndex, static_cast<std::size_t>(nextFirstChunk - 1));
      }

      for (auto chunkIndex = chunkStartIndex; chunkIndex < chunkEndIndex; ++chunkIndex)
      {
        auto sampleOffset = chunkOffsets[chunkIndex];

        for (std::uint32_t sampleInChunk = 0; sampleInChunk < entry.samplesPerChunk; ++sampleInChunk)
        {
          samples[sampleIndex].offset = sampleOffset;

          if (samples[sampleIndex].size > std::numeric_limits<std::uint64_t>::max() - sampleOffset)
          {
            detail::throwMediaError(Error::Code::FormatRejected, "MP4 sample offset overflow");
          }

          sampleOffset += samples[sampleIndex].size;
          ++sampleIndex;
        }
      }
    }
  }

  void Demuxer::parseStts(std::span<std::byte const> bytes, std::vector<TimeToSampleEntry>& out)
  {
    if (bytes.size() < sizeof(EntryCountBodyLayout))
    {
      detail::throwMediaError(Error::Code::FormatRejected, "Malformed stts atom");
    }

    auto const* header = utility::layout::view<EntryCountBodyLayout>(bytes);
    auto const count = header->entryCount.value();
    auto const optEntries = validatedEntries<EntryCountBodyLayout, SttsAtomLayout::Entry>(bytes, count);

    if (!optEntries)
    {
      detail::throwMediaError(Error::Code::FormatRejected, "Malformed stts entry table");
    }

    out.assign_range(std::views::transform(*optEntries,
                                           [](SttsAtomLayout::Entry const& entry)
                                           {
                                             return TimeToSampleEntry{
                                               .sampleCount = entry.sampleCount.value(),
                                               .sampleDelta = entry.sampleDelta.value(),
                                             };
                                           }));
  }

  Demuxer::SampleSizes Demuxer::parseStsz(std::span<std::byte const> bytes)
  {
    if (bytes.size() < sizeof(SampleSizeBodyLayout))
    {
      detail::throwMediaError(Error::Code::FormatRejected, "Malformed stsz atom");
    }

    auto const* header = utility::layout::view<SampleSizeBodyLayout>(bytes);
    auto const sampleSize = header->sampleSize.value();
    auto const count = header->sampleCount.value();

    if (sampleSize == 0)
    {
      auto const optEntries = validatedEntries<SampleSizeBodyLayout, StszAtomLayout::Entry>(bytes, count);

      if (!optEntries)
      {
        detail::throwMediaError(Error::Code::FormatRejected, "Malformed stsz entry table");
      }

      return {.count = count, .entries = *optEntries};
    }

    if (bytes.size() != sizeof(SampleSizeBodyLayout))
    {
      detail::throwMediaError(Error::Code::FormatRejected, "Malformed fixed-size stsz atom");
    }

    return {.count = count, .fixedSize = sampleSize};
  }

  void Demuxer::parseStsc(std::span<std::byte const> bytes, std::vector<SampleToChunkEntry>& out)
  {
    if (bytes.size() < sizeof(EntryCountBodyLayout))
    {
      detail::throwMediaError(Error::Code::FormatRejected, "Malformed stsc atom");
    }

    auto const* header = utility::layout::view<EntryCountBodyLayout>(bytes);
    auto const count = header->entryCount.value();
    auto const optEntries = validatedEntries<EntryCountBodyLayout, StscAtomLayout::Entry>(bytes, count);

    if (!optEntries)
    {
      detail::throwMediaError(Error::Code::FormatRejected, "Malformed stsc entry table");
    }

    out.assign_range(std::views::transform(*optEntries,
                                           [](StscAtomLayout::Entry const& entry)
                                           {
                                             return SampleToChunkEntry{
                                               .firstChunk = entry.firstChunk.value(),
                                               .samplesPerChunk = entry.samplesPerChunk.value(),
                                               .sampleDescriptionIndex = entry.sampleDescIndex.value(),
                                             };
                                           }));
  }

  void Demuxer::parseStco(std::span<std::byte const> bytes, std::vector<std::uint64_t>& out)
  {
    if (bytes.size() < sizeof(EntryCountBodyLayout))
    {
      detail::throwMediaError(Error::Code::FormatRejected, "Malformed stco atom");
    }

    auto const* header = utility::layout::view<EntryCountBodyLayout>(bytes);
    auto const count = header->entryCount.value();
    auto const optEntries = validatedEntries<EntryCountBodyLayout, StcoAtomLayout::Entry>(bytes, count);

    if (!optEntries)
    {
      detail::throwMediaError(Error::Code::FormatRejected, "Malformed stco entry table");
    }

    out.assign_range(
      std::views::transform(*optEntries, [](StcoAtomLayout::Entry const& entry) { return entry.chunkOffset.value(); }));
  }

  void Demuxer::parseCo64(std::span<std::byte const> bytes, std::vector<std::uint64_t>& out)
  {
    if (bytes.size() < sizeof(EntryCountBodyLayout))
    {
      detail::throwMediaError(Error::Code::FormatRejected, "Malformed co64 atom");
    }

    auto const* header = utility::layout::view<EntryCountBodyLayout>(bytes);
    auto const count = header->entryCount.value();
    auto const optEntries = validatedEntries<EntryCountBodyLayout, Co64AtomLayout::Entry>(bytes, count);

    if (!optEntries)
    {
      detail::throwMediaError(Error::Code::FormatRejected, "Malformed co64 entry table");
    }

    out.assign_range(
      std::views::transform(*optEntries, [](Co64AtomLayout::Entry const& entry) { return entry.chunkOffset.value(); }));
  }

  Demuxer::SampleSizes Demuxer::parseSampleTable(AtomView const& table,
                                                 std::vector<std::uint64_t>& chunkOffsets,
                                                 std::vector<SampleToChunkEntry>& sampleToChunk,
                                                 std::vector<TimeToSampleEntry>& timeToSample)
  {
    auto sizes = SampleSizes{};
    auto const visitRes =
      visitChildren(table,
                    [this, &sizes, &chunkOffsets, &sampleToChunk, &timeToSample](AtomView const& atom)
                    {
                      auto const type = atom.type();

                      if (auto const atomPayload = atom.payload(); type == "stsz")
                      {
                        sizes = parseStsz(atomPayload);
                      }
                      else if (type == "stts")
                      {
                        parseStts(atomPayload, timeToSample);
                      }
                      else if (type == "stsc")
                      {
                        parseStsc(atomPayload, sampleToChunk);
                      }
                      else if (type == "stco")
                      {
                        parseStco(atomPayload, chunkOffsets);
                      }
                      else if (type == "co64")
                      {
                        parseCo64(atomPayload, chunkOffsets);
                      }

                      return true;
                    });

    if (!visitRes)
    {
      detail::throwMediaError(Error::Code::FormatRejected, visitRes.error().message);
    }

    return sizes;
  }

  std::optional<Demuxer::PresentationEdit> Demuxer::readPresentationEdit(
    AtomView const& movie,
    AtomView const& track,
    std::span<TimeToSampleEntry const> timing) const
  {
    if (_timescale == 0 || timing.empty() || _samples.back().startTime + _samples.back().duration != _duration)
    {
      return std::nullopt;
    }

    auto const optEdits = uniqueChild(track, "edts");
    auto const optList = optEdits ? uniqueChild(optEdits->asContainer(), "elst") : std::nullopt;

    if (!optList)
    {
      return std::nullopt;
    }

    auto const payload = optList->payload();
    auto const optEdit = payload.size() == sizeof(SingleEditV0)
                           ? readSingleEdit<SingleEditV0>(payload, 0)
                           : readSingleEdit<SingleEditV1>(payload, kVersion1NoFlags);

    if (!optEdit || optEdit->mediaTime >= _duration)
    {
      return std::nullopt;
    }

    auto const movieScale = movieTimescale(movie);

    if (movieScale == 0)
    {
      return std::nullopt;
    }

    // Reduce before multiplying, then bound the exact length by the remaining media extent.
    auto const divisor = std::gcd(movieScale, _timescale);
    auto const denominator = movieScale / divisor;
    auto const numerator = _timescale / divisor;
    auto const units = optEdit->movieDuration / denominator;

    if (optEdit->movieDuration % denominator != 0 || units > (_duration - optEdit->mediaTime) / numerator)
    {
      return std::nullopt;
    }

    // The required path lookups stop at the first match. Require unique owners
    // here so the edit, mdhd, and parsed stts all describe the selected sample table.
    auto const optMedia = uniqueChild(track, "mdia");

    if (!optMedia || !hasTrustworthyMediaHeader(*optMedia, _duration))
    {
      return std::nullopt;
    }

    auto const optInfo = uniqueChild(*optMedia, "minf");
    auto const optTable = optInfo ? uniqueChild(*optInfo, "stbl") : std::nullopt;

    if (!optTable || !hasUnambiguousDecodeTiming(*optTable))
    {
      return std::nullopt;
    }

    auto const lastDelta = timing.back().sampleDelta;
    auto const regularDelta = _samples.size() > 1 ? timing.front().sampleDelta : 0;
    auto const regularRuns = timing.first(timing.size() - (timing.back().sampleCount == 1 ? 1U : 0U));

    if (!std::ranges::all_of(regularRuns, [regularDelta](auto const& run) { return run.sampleDelta == regularDelta; }))
    {
      return std::nullopt;
    }

    return PresentationEdit{
      .firstTime = optEdit->mediaTime,
      .duration = units * numerator,
      .regularPacketDuration = regularDelta,
      .lastPacketDuration = lastDelta,
    };
  }

  Result<> Demuxer::parseTrack(std::string_view targetFormat)
  {
    try
    {
      auto const root = AtomView::root(_fileData);
      auto chunkOffsets = std::vector<std::uint64_t>{};
      auto sampleToChunk = std::vector<SampleToChunkEntry>{};
      auto timeToSample = std::vector<TimeToSampleEntry>{};

      auto const selectionRes = findAudioTrack(root, targetFormat);

      if (!selectionRes)
      {
        return makeError(Error::Code::FormatRejected, selectionRes.error().message);
      }

      auto const& track = selectionRes->track;

      auto const timing = parseTrackTiming(track);
      _timescale = timing.timescale;
      _duration = timing.duration;

      auto const kCookiePath = std::to_array<std::string_view>({
        "trak",
        "mdia",
        "minf",
        "stbl",
        "stsd",
        targetFormat,
        targetFormat,
      });

      if (auto const optNode = findAtomOrThrow(track, kCookiePath); optNode)
      {
        auto const bytes = optNode->bytes();
        _magicCookie.assign(bytes.begin(), bytes.end());

        if (targetFormat == "alac")
        {
          static constexpr auto kEntryPath = std::to_array<std::string_view>({"stsd", "alac"});
          auto const entryRes = findAtom(selectionRes->stsd, kEntryPath);

          if (entryRes && *entryRes)
          {
            // Both spans borrow the same file buffer. A later physical entry or
            // stsd may supply the required cookie, but must not supply this view.
            if (auto const entryBytes = (**entryRes).bytes();
                bytes.data() >= entryBytes.data() &&
                bytes.data() + bytes.size() <= entryBytes.data() + entryBytes.size())
            {
              _optAlacSampleEntry = **entryRes;
            }
          }
        }
      }

      if (targetFormat == "mp4a")
      {
        static constexpr auto kEsdsPath = std::to_array<std::string_view>({
          "trak",
          "mdia",
          "minf",
          "stbl",
          "stsd",
          "mp4a",
          "esds",
        });

        if (auto const optNode = findAtomOrThrow(track, kEsdsPath); optNode)
        {
          _magicCookie = extractAacMagicCookie(*optNode);
        }
      }

      static constexpr auto kStblPath = std::to_array<std::string_view>({
        "trak",
        "mdia",
        "minf",
        "stbl",
      });

      auto const optStbl = findAtomOrThrow(track, kStblPath);

      if (!optStbl)
      {
        return makeError(Error::Code::FormatRejected, "Missing stbl atom");
      }

      auto const sizes = parseSampleTable(*optStbl, chunkOffsets, sampleToChunk, timeToSample);

      if (_magicCookie.empty() || sizes.count == 0)
      {
        return makeError(Error::Code::FormatRejected, "Failed to extract track extradata or sample table");
      }

      buildSamples(sizes, chunkOffsets, sampleToChunk, timeToSample);

      if (targetFormat == "mp4a")
      {
        _optPresentationEdit = readPresentationEdit(selectionRes->movie, track, timeToSample);
      }

      return {};
    }
    catch (detail::MediaException const& ex)
    {
      return std::unexpected{ex.error()};
    }
  }

  std::span<std::byte const> Demuxer::magicCookie() const
  {
    return _magicCookie;
  }

  OptionalAtom Demuxer::alacSampleEntry() const noexcept
  {
    return _optAlacSampleEntry;
  }

  std::uint32_t Demuxer::sampleCount() const
  {
    return static_cast<std::uint32_t>(_samples.size());
  }

  Demuxer::SampleEntry Demuxer::sampleInfo(std::uint32_t index) const
  {
    if (index >= _samples.size())
    {
      return {.offset = 0, .size = 0};
    }

    return _samples[index];
  }

  std::span<std::byte const> Demuxer::samplePayload(std::uint32_t index) const
  {
    if (index >= _samples.size())
    {
      return {};
    }

    auto const& entry = _samples[index];

    if (entry.offset > _fileData.size() || entry.size > _fileData.size() - entry.offset)
    {
      return {};
    }

    return _fileData.subspan(entry.offset, entry.size);
  }

  std::uint32_t Demuxer::sampleIndexAtTime(std::uint64_t const time) const noexcept
  {
    if (_samples.empty())
    {
      return 0;
    }

    if (_samples.front().duration == 0)
    {
      if (_duration == 0)
      {
        return 0;
      }

      if (time >= _duration)
      {
        return sampleCount();
      }

      auto const scaledIndex = (static_cast<long double>(time) * static_cast<long double>(_samples.size())) /
                               static_cast<long double>(_duration);

      return static_cast<std::uint32_t>(
        std::min<std::uint64_t>(static_cast<std::uint64_t>(scaledIndex), _samples.size()));
    }

    auto const sample = std::ranges::upper_bound(
      _samples, time, std::less<>{}, [](SampleEntry const& entry) { return entry.startTime + entry.duration; });
    return static_cast<std::uint32_t>(sample - _samples.begin());
  }

  std::uint32_t Demuxer::timescale() const
  {
    return _timescale;
  }

  std::uint64_t Demuxer::duration() const
  {
    return _duration;
  }

  std::optional<Demuxer::PresentationEdit> Demuxer::presentationEdit() const noexcept
  {
    return _optPresentationEdit;
  }
} // namespace ao::media::mp4
