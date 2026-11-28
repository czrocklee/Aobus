// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/media/mp4/Atom.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace ao::media::mp4
{
  /**
   * @brief Demuxer for extracting specific streams (like ALAC/AAC packets) from an MP4 file container.
   */
  class Demuxer final
  {
  public:
    struct SampleEntry final
    {
      std::uint64_t offset = 0;
      std::uint32_t size = 0;
      std::uint64_t startTime = 0;
      std::uint32_t duration = 0;
    };

    struct PresentationEdit final
    {
      // All values are in media timescale units. A single packet has no regular delta.
      std::uint64_t firstTime = 0;
      std::uint64_t duration = 0;
      std::uint32_t regularPacketDuration = 0;
      std::uint32_t lastPacketDuration = 0;
    };

    ~Demuxer() = default;

    Demuxer(Demuxer const&) = delete;
    Demuxer& operator=(Demuxer const&) = delete;
    Demuxer(Demuxer&&) noexcept = default;
    Demuxer& operator=(Demuxer&&) = delete;

    /**
     * @brief Parses an MP4 audio track matching the given format (e.g. "alac").
     * @return A ready-to-use demuxer, or a parse error.
     *
     * Error model: the media decode entry returns Result (it sits on the audio open/seek path);
     * malformed required MP4 structures return Error::Code::FormatRejected here.
     * See doc/system/media/file-reading.md.
     */
    static Result<Demuxer> parse(std::span<std::byte const> fileData, std::string_view targetFormat);

    /**
     * @brief Returns the codec-specific magic cookie/extradata found during parsing.
     */
    std::span<std::byte const> magicCookie() const;

    /**
     * @brief Returns the selected ALAC sample entry only when it contains the extracted cookie.
     *
     * The view borrows the fileData buffer supplied to parse(); it does not extend
     * that buffer's lifetime. Absence does not change required extradata parsing.
     */
    OptionalAtom alacSampleEntry() const noexcept;

    /**
     * @brief Returns the total number of audio samples.
     */
    std::uint32_t sampleCount() const;

    /**
     * @brief Gets the offset and size information for a given sample index.
     */
    SampleEntry sampleInfo(std::uint32_t index) const;

    /**
     * @brief Retrieves the payload bytes for a given sample index directly from the file buffer.
     * @return A span of bytes, or an empty span if index is out of range or bytes are missing.
     */
    std::span<std::byte const> samplePayload(std::uint32_t index) const;

    /**
     * @brief Maps a media timestamp in mdhd timescale units to the sample packet containing it.
     * @return The packet index, or sampleCount() when the timestamp is at or beyond the end.
     */
    std::uint32_t sampleIndexAtTime(std::uint64_t time) const noexcept;

    /**
     * @brief The timescale parsed from the media header (mdhd). Useful for calculating durations.
     */
    std::uint32_t timescale() const;

    /**
     * @brief The track duration parsed from the media header (mdhd), in timescale units.
     */
    std::uint64_t duration() const;

    // Exact single normal edit and supporting packet timing for mp4a only.
    // This does not establish PCM geometry or include any decoder delay.
    std::optional<PresentationEdit> presentationEdit() const noexcept;

  private:
    explicit Demuxer(std::span<std::byte const> fileData);

    struct SampleToChunkEntry final
    {
      std::uint32_t firstChunk = 0;
      std::uint32_t samplesPerChunk = 0;
      std::uint32_t sampleDescriptionIndex = 0;
    };

    struct TimeToSampleEntry final
    {
      std::uint32_t sampleCount = 0;
      std::uint32_t sampleDelta = 0;
    };

    struct SampleSizes;

    static void validateSampleChunks(SampleSizes const& sizes,
                                     std::span<std::uint64_t const> chunkOffsets,
                                     std::span<SampleToChunkEntry const> sampleToChunk);
    void buildSamples(SampleSizes const& sizes,
                      std::span<std::uint64_t const> chunkOffsets,
                      std::span<SampleToChunkEntry const> sampleToChunk,
                      std::span<TimeToSampleEntry const> timeToSample);
    static void applySampleTiming(std::vector<SampleEntry>& samples, std::span<TimeToSampleEntry const> timeToSample);
    static void buildSampleOffsets(std::vector<SampleEntry>& samples,
                                   std::span<std::uint64_t const> chunkOffsets,
                                   std::span<SampleToChunkEntry const> sampleToChunk);

    void parseStts(std::span<std::byte const> bytes, std::vector<TimeToSampleEntry>& out);
    static SampleSizes parseStsz(std::span<std::byte const> bytes);
    void parseStsc(std::span<std::byte const> bytes, std::vector<SampleToChunkEntry>& out);
    void parseStco(std::span<std::byte const> bytes, std::vector<std::uint64_t>& out);
    void parseCo64(std::span<std::byte const> bytes, std::vector<std::uint64_t>& out);
    SampleSizes parseSampleTable(AtomView const& table,
                                 std::vector<std::uint64_t>& chunkOffsets,
                                 std::vector<SampleToChunkEntry>& sampleToChunk,
                                 std::vector<TimeToSampleEntry>& timeToSample);
    std::optional<PresentationEdit> readPresentationEdit(AtomView const& movie,
                                                         AtomView const& track,
                                                         std::span<TimeToSampleEntry const> timing) const;
    Result<> parseTrack(std::string_view targetFormat);

    std::span<std::byte const> _fileData;
    std::vector<std::byte> _magicCookie;
    OptionalAtom _optAlacSampleEntry;
    std::vector<SampleEntry> _samples;
    std::optional<PresentationEdit> _optPresentationEdit;

    std::uint32_t _timescale = 0;
    std::uint64_t _duration = 0;
  };
} // namespace ao::media::mp4
