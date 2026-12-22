// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/library/presentation/ListPresentationPreferenceYamlSchema.h>

#include "uimodel/library/presentation/RetainKnownLists.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/utility/StrongTypeFormatter.h>
#include <ao/utility/Uuid.h>
#include <ao/yaml/Serialization.h>

#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::uimodel
{
  namespace
  {
    Result<> writePreference(ryml::NodeRef node, StoredListPresentationPreference const& preference)
    {
      auto writer = yaml::MapWriter{node};
      writer.scalar("listId", preference.listId).scalar("presentationId", preference.presentationId);
      return {};
    }

    Result<StoredListPresentationPreference> readPreference(ryml::ConstNodeRef node, std::string_view context)
    {
      constexpr auto kKeys = std::to_array<std::string_view>({"listId", "presentationId"});

      auto preference = StoredListPresentationPreference{};
      auto reader = yaml::MapReader{node, kKeys, context};
      reader.requiredScalar("listId", preference.listId).requiredScalar("presentationId", preference.presentationId);
      return std::move(reader).finish(std::move(preference));
    }

    Result<> writeDocument(ryml::NodeRef node, ListPresentationPreferenceDocument const& document)
    {
      auto writer = yaml::MapWriter{node};
      writer.scalar("version", document.version)
        .scalar("libraryId", utility::formatUuid(document.libraryId))
        .sequence("preferences", document.preferences, writePreference);
      return std::move(writer).finish();
    }

    Result<ListPresentationPreferenceDocument> readDocument(ryml::ConstNodeRef node)
    {
      constexpr auto kContext = std::string_view{"list presentation preferences"};

      if (auto const res = yaml::requireMap(node, kContext); !res)
      {
        return std::unexpected{res.error()};
      }

      auto versionRes = yaml::requireScalar<std::uint32_t>(node, "version", kContext);

      if (!versionRes)
      {
        return std::unexpected{versionRes.error()};
      }

      if (*versionRes != kListPresentationPreferenceVersion)
      {
        return makeError(
          Error::Code::NotSupported, std::format("Unsupported list presentation preference version {}", *versionRes));
      }

      constexpr auto kKeys = std::to_array<std::string_view>({"version", "libraryId", "preferences"});

      auto document = ListPresentationPreferenceDocument{.version = *versionRes};
      auto reader = yaml::MapReader{node, kKeys, kContext};
      reader.requiredValue("libraryId", document.libraryId, yaml::uuidScalar)
        .requiredSequence("preferences", document.preferences, readPreference);
      return std::move(reader).finish(std::move(document));
    }
  } // namespace

  Result<ListPresentationPreferenceDocument> toListPresentationPreferenceDocument(
    ListPresentations::Snapshot const& state,
    utility::UuidBytes const& libraryId)
  {
    auto document = ListPresentationPreferenceDocument{.libraryId = libraryId};
    document.preferences.reserve(state.size());

    for (auto const& [listId, presentationId] : state)
    {
      AO_EXPECTS(listId != kInvalidListId, "Cannot persist a presentation preference for the invalid list id");

      document.preferences.push_back(StoredListPresentationPreference{
        .listId = listId.raw(),
        .presentationId = rt::trackPresetKey(presentationId),
      });
    }

    return document;
  }

  Result<ListPresentations::Snapshot> listPresentationPreferenceStateFromDocument(
    ListPresentationPreferenceDocument const& document)
  {
    if (document.version != kListPresentationPreferenceVersion)
    {
      return makeError(Error::Code::NotSupported,
                       std::format("Unsupported list presentation preference version {}", document.version));
    }

    auto state = ListPresentations::Snapshot{};

    for (auto const& preference : document.preferences)
    {
      auto const listId = ListId{preference.listId};

      if (listId == kInvalidListId)
      {
        return makeError(Error::Code::FormatRejected, "List presentation preference uses the invalid list id");
      }

      auto const optId = rt::parseTrackPresetId(preference.presentationId);

      if (!optId)
      {
        return makeError(Error::Code::FormatRejected, "List presentation preference uses an invalid presentationId");
      }

      if (!state.emplace(listId, *optId).second)
      {
        return makeError(Error::Code::FormatRejected,
                         std::format("List presentation preferences repeat list id {}", preference.listId));
      }
    }

    return state;
  }

  Result<> ListPresentationPreferenceYamlSchema::serialize(ryml::NodeRef node,
                                                           ListPresentations::Snapshot const& state) const
  {
    auto documentRes = toListPresentationPreferenceDocument(state, _libraryId);

    if (!documentRes)
    {
      return std::unexpected{documentRes.error()};
    }

    return writeDocument(node, *documentRes);
  }

  Result<ListPresentations::Snapshot> ListPresentationPreferenceYamlSchema::deserialize(
    ryml::ConstNodeRef node,
    ListPresentations::Snapshot const& /*seed*/) const
  {
    auto documentRes = readDocument(node);

    if (!documentRes)
    {
      return std::unexpected{documentRes.error()};
    }

    auto stateRes = listPresentationPreferenceStateFromDocument(*documentRes);

    if (stateRes && documentRes->libraryId != _libraryId)
    {
      retainVirtualLists(*stateRes);
    }

    return stateRes;
  }
} // namespace ao::uimodel
