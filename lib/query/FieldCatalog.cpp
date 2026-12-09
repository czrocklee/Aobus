// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/query/FieldCatalog.h>

#include <ao/query/Expression.h>
#include <ao/query/FieldIds.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <string_view>

namespace ao::query
{
  namespace
  {
    constexpr auto kNoAliases = std::array<std::string_view, 0>{};

    constexpr auto kTitleAliases = std::to_array<std::string_view>({"t"});
    constexpr auto kArtistAliases = std::to_array<std::string_view>({"a"});
    constexpr auto kAlbumAliases = std::to_array<std::string_view>({"al"});
    constexpr auto kAlbumArtistAliases = std::to_array<std::string_view>({"aa"});
    constexpr auto kComposerAliases = std::to_array<std::string_view>({"c"});
    constexpr auto kWorkAliases = std::to_array<std::string_view>({"w"});
    constexpr auto kMovementAliases = std::to_array<std::string_view>({"m"});
    constexpr auto kGenreAliases = std::to_array<std::string_view>({"g"});
    constexpr auto kYearAliases = std::to_array<std::string_view>({"y"});
    constexpr auto kTrackNumberAliases = std::to_array<std::string_view>({"tn"});
    constexpr auto kTrackTotalAliases = std::to_array<std::string_view>({"tt"});
    constexpr auto kDiscNumberAliases = std::to_array<std::string_view>({"dn"});
    constexpr auto kDiscTotalAliases = std::to_array<std::string_view>({"td"});
    constexpr auto kMovementNumberAliases = std::to_array<std::string_view>({"mn"});
    constexpr auto kMovementTotalAliases = std::to_array<std::string_view>({"mt"});
    constexpr auto kCoverArtAliases = std::to_array<std::string_view>({"ca"});

    constexpr auto kDurationAliases = std::to_array<std::string_view>({"l"});
    constexpr auto kBitrateAliases = std::to_array<std::string_view>({"br"});
    constexpr auto kSampleRateAliases = std::to_array<std::string_view>({"sr"});
    constexpr auto kBitDepthAliases = std::to_array<std::string_view>({"bd"});

    constexpr auto kMetadataDescriptors = std::to_array<QueryVariableDescriptor>({
      {
        .type = VariableType::Metadata,
        .field = Field::Title,
        .canonicalName = "title",
        .aliases = std::span{kTitleAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::ArtistId,
        .canonicalName = "artist",
        .aliases = std::span{kArtistAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::AlbumId,
        .canonicalName = "album",
        .aliases = std::span{kAlbumAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::AlbumArtistId,
        .canonicalName = "albumArtist",
        .aliases = std::span{kAlbumArtistAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::ComposerId,
        .canonicalName = "composer",
        .aliases = std::span{kComposerAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::Conductor,
        .canonicalName = "conductor",
        .aliases = std::span{kNoAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::Ensemble,
        .canonicalName = "ensemble",
        .aliases = std::span{kNoAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::WorkId,
        .canonicalName = "work",
        .aliases = std::span{kWorkAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::MovementId,
        .canonicalName = "movement",
        .aliases = std::span{kMovementAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::Soloist,
        .canonicalName = "soloist",
        .aliases = std::span{kNoAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::RecordingDate,
        .canonicalName = "recordingDate",
        .aliases = std::span{kNoAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::Performer,
        .canonicalName = "performer",
        .aliases = std::span{kNoAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::Credit,
        .canonicalName = "credit",
        .aliases = std::span{kNoAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::GenreId,
        .canonicalName = "genre",
        .aliases = std::span{kGenreAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::Year,
        .canonicalName = "year",
        .aliases = std::span{kYearAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::TrackNumber,
        .canonicalName = "trackNumber",
        .aliases = std::span{kTrackNumberAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::TrackTotal,
        .canonicalName = "trackTotal",
        .aliases = std::span{kTrackTotalAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::DiscNumber,
        .canonicalName = "discNumber",
        .aliases = std::span{kDiscNumberAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::DiscTotal,
        .canonicalName = "discTotal",
        .aliases = std::span{kDiscTotalAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::MovementNumber,
        .canonicalName = "movementNumber",
        .aliases = std::span{kMovementNumberAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::MovementTotal,
        .canonicalName = "movementTotal",
        .aliases = std::span{kMovementTotalAliases},
      },
      {
        .type = VariableType::Metadata,
        .field = Field::CoverArtId,
        .canonicalName = "coverArt",
        .aliases = std::span{kCoverArtAliases},
      },
    });

    constexpr auto kPropertyDescriptors = std::to_array<QueryVariableDescriptor>({
      {
        .type = VariableType::Property,
        .field = Field::Duration,
        .canonicalName = "duration",
        .aliases = std::span{kDurationAliases},
      },
      {
        .type = VariableType::Property,
        .field = Field::Bitrate,
        .canonicalName = "bitrate",
        .aliases = std::span{kBitrateAliases},
      },
      {
        .type = VariableType::Property,
        .field = Field::SampleRate,
        .canonicalName = "sampleRate",
        .aliases = std::span{kSampleRateAliases},
      },
      {
        .type = VariableType::Property,
        .field = Field::Channels,
        .canonicalName = "channels",
        .aliases = std::span{kNoAliases},
      },
      {
        .type = VariableType::Property,
        .field = Field::BitDepth,
        .canonicalName = "bitDepth",
        .aliases = std::span{kBitDepthAliases},
      },
      {
        .type = VariableType::Property,
        .field = Field::Codec,
        .canonicalName = "codec",
        .aliases = std::span{kNoAliases},
      },
    });

    constexpr bool hasUniqueCanonicalNames(std::span<QueryVariableDescriptor const> descriptors)
    {
      for (std::size_t index = 0; index < descriptors.size(); ++index)
      {
        if (std::ranges::contains(descriptors.subspan(index + 1),
                                  descriptors[index].canonicalName,
                                  &QueryVariableDescriptor::canonicalName))
        {
          return false;
        }
      }

      return true;
    }

    // Completion emits each canonical spelling at most once within its sigil's catalog.
    static_assert(hasUniqueCanonicalNames(kMetadataDescriptors));
    static_assert(hasUniqueCanonicalNames(kPropertyDescriptors));

    // TagBloom also encodes a literal operand in query bytecode; no public name may resolve to it.
    static_assert(!std::ranges::contains(kMetadataDescriptors, Field::TagBloom, &QueryVariableDescriptor::field));
    static_assert(!std::ranges::contains(kPropertyDescriptors, Field::TagBloom, &QueryVariableDescriptor::field));

    constexpr auto kEmptyDescriptors = std::array<QueryVariableDescriptor, 0>{};

    bool matchesCatalogName(QueryVariableDescriptor const& descriptor, std::string_view name)
    {
      return descriptor.canonicalName == name ||
             std::ranges::any_of(descriptor.aliases, [name](std::string_view alias) { return alias == name; });
    }
  } // namespace

  std::span<QueryVariableDescriptor const> queryVariableDescriptors(VariableType type)
  {
    switch (type)
    {
      case VariableType::Metadata: return std::span{kMetadataDescriptors};
      case VariableType::Property: return std::span{kPropertyDescriptors};
      case VariableType::Tag:
      case VariableType::Custom: return std::span{kEmptyDescriptors};
    }

    return std::span{kEmptyDescriptors};
  }

  QueryVariableDescriptor const* findQueryVariableDescriptor(VariableType type, std::string_view name)
  {
    auto const descriptors = queryVariableDescriptors(type);
    auto const iter = std::ranges::find_if(
      descriptors, [name](QueryVariableDescriptor const& descriptor) { return matchesCatalogName(descriptor, name); });

    if (iter == descriptors.end())
    {
      return nullptr;
    }

    return &*iter;
  }

  QueryVariableDescriptor const* findQueryVariableDescriptor(Field field)
  {
    for (auto const type : {VariableType::Metadata, VariableType::Property})
    {
      auto const descriptors = queryVariableDescriptors(type);
      auto const iter = std::ranges::find(descriptors, field, &QueryVariableDescriptor::field);

      if (iter != descriptors.end())
      {
        return &*iter;
      }
    }

    return nullptr;
  }
} // namespace ao::query
