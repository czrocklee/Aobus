// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/testing/TrackViewTestSupport.h"

#include "library/testing/LibraryBinaryTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/PhysicalStoreTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/AudioCodec.h>
#include <ao/AudioScalars.h>
#include <ao/CoreIds.h>
#include <ao/library/LibraryUri.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackLayout.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::library::test
{
  TrackHotHeader makeMinimalTrackHotHeader()
  {
    auto header = TrackHotHeader{};
    header.tagBloom = 0;
    header.artistId = DictionaryId{1};
    header.albumId = DictionaryId{2};
    header.genreId = DictionaryId{3};
    header.albumArtistId = kInvalidDictionaryId;
    header.composerId = kInvalidDictionaryId;
    header.year = 2020;
    header.codec = AudioCodec::Unknown;
    header.bitDepth = BitDepth{16};
    header.titleLength = 0;
    return header;
  }

  std::vector<std::byte> makeMinimalHotTrackViewData()
  {
    return serializeHeader(makeMinimalTrackHotHeader());
  }

  std::vector<std::byte> makeHotTrackViewData(std::string_view title)
  {
    auto header = makeMinimalTrackHotHeader();
    header.titleLength = static_cast<std::uint16_t>(title.size());

    auto data = serializeHeader(header);
    appendString(data, title);
    return data;
  }

  std::vector<std::byte> makeColdTrackViewData(TrackColdHeader const& header,
                                               std::vector<std::pair<std::string, std::string>> const& customPairs,
                                               std::string_view uri)
  {
    auto serializedUri = std::string{uri};

    if (!LibraryUri::parse(uri))
    {
      serializedUri.assign(std::max<std::size_t>(uri.size(), 1), 'x');
    }

    auto builder = TrackBuilder::makeEmpty();
    builder.property().uri(serializedUri);
    builder.metadata().trackNumber(header.trackNumber);
    builder.metadata().trackTotal(header.trackTotal);
    builder.metadata().discNumber(header.discNumber);
    builder.metadata().discTotal(header.discTotal);
    builder.property().duration(header.duration);
    builder.property().bitrate(header.bitrate);
    builder.property().channels(header.channels);

    for (auto const& [key, value] : customPairs)
    {
      builder.customMetadata().add(key, value);
    }

    auto const temp = ao::test::TempDir{};
    auto library = makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto transaction = writeTransaction(library);
    auto res = physicalSerializeColdTrack(builder, transaction, library.resources());
    REQUIRE(res);

    auto data = std::move(*res);

    // TrackView is also responsible for safely inspecting legacy or corrupt
    // bytes. Build those parser fixtures through a valid writer record, then
    // replace only the raw URI field requested by the individual view test.
    if (serializedUri != uri)
    {
      auto storedHeader = TrackColdHeader{};
      std::memcpy(&storedHeader, data.data(), sizeof(storedHeader));
      storedHeader.uriLength = static_cast<std::uint16_t>(uri.size());
      data.resize((static_cast<std::size_t>(storedHeader.uriOffset) + uri.size() + 3U) & ~std::size_t{3U});
      std::fill(data.begin() + storedHeader.uriOffset, data.end(), std::byte{0});

      if (!uri.empty())
      {
        std::memcpy(data.data() + storedHeader.uriOffset, uri.data(), uri.size());
      }

      std::memcpy(data.data(), &storedHeader, sizeof(storedHeader));
    }

    return data;
  }

  TrackView makeColdTrackView(std::vector<std::byte> const& data)
  {
    return TrackView{std::span<std::byte const>{}, data};
  }
} // namespace ao::library::test
