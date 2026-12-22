// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/library/presentation/TrackColumnLayoutYamlSchema.h>

#include "uimodel/library/presentation/RetainKnownLists.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/TrackField.h>
#include <ao/uimodel/library/presentation/TrackColumnDefaults.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/utility/StrongTypeFormatter.h>
#include <ao/utility/Uuid.h>
#include <ao/yaml/RymlAdapter.h>
#include <ao/yaml/Serialization.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::uimodel
{
  namespace
  {
    std::string_view visibilityToken(TrackColumnVisibility visibility) noexcept
    {
      switch (visibility)
      {
        case TrackColumnVisibility::Default: return "default";
        case TrackColumnVisibility::Show: return "show";
        case TrackColumnVisibility::Hide: return "hide";
      }

      return {};
    }

    std::optional<TrackColumnVisibility> visibilityFromToken(std::string_view token) noexcept
    {
      constexpr auto kChoices =
        std::array{TrackColumnVisibility::Default, TrackColumnVisibility::Show, TrackColumnVisibility::Hide};

      for (auto const visibility : kChoices)
      {
        if (token == visibilityToken(visibility))
        {
          return visibility;
        }
      }

      return std::nullopt;
    }

    Result<> writeColumn(ryml::NodeRef node, StoredTrackColumn const& column)
    {
      auto writer = yaml::MapWriter{node};
      writer.scalar("field", column.field);

      if (column.optWidth && column.optWeight)
      {
        writer.scalar("width", *column.optWidth).scalar("weight", *column.optWeight);
      }

      writer.scalar("visibility", column.visibility);
      return std::move(writer).finish();
    }

    Result<StoredTrackColumn> readColumn(ryml::ConstNodeRef node, std::string_view context)
    {
      if (auto const res = yaml::requireMap(node, context); !res)
      {
        return std::unexpected{res.error()};
      }

      constexpr auto kKeys = std::to_array<std::string_view>({"field", "width", "weight", "visibility"});
      constexpr auto kBooleanKeys = std::to_array<std::string_view>({"field", "width", "weight", "visible"});
      // Select by key presence, not by whether either value parses. MapReader
      // rejects both keys together and duplicate keys in either spelling.
      auto const hasBooleanKey = yaml::findChild(node, "visible").readable();
      auto column = StoredTrackColumn{};
      auto reader = yaml::MapReader{node, hasBooleanKey ? kBooleanKeys : kKeys, context};
      reader.requiredScalar("field", column.field);

      // The earlier boolean form always carried dimensions. The current form
      // may omit the pair, but a partial or malformed pair is not an override.
      if (hasBooleanKey || yaml::findChild(node, "width").readable() || yaml::findChild(node, "weight").readable())
      {
        reader.requiredScalar("width", column.optWidth.emplace()).requiredScalar("weight", column.optWeight.emplace());
      }

      if (hasBooleanKey)
      {
        bool visible = false;
        reader.requiredScalar("visible", visible);
        // Earlier writers could not distinguish geometry from an explicit show.
        column.visibility = visibilityToken(visible ? TrackColumnVisibility::Default : TrackColumnVisibility::Hide);
      }
      else
      {
        reader.requiredScalar("visibility", column.visibility);
      }

      return std::move(reader).finish(std::move(column));
    }

    Result<> writeLayout(ryml::NodeRef node, StoredTrackColumnLayout const& layout)
    {
      auto writer = yaml::MapWriter{node};
      writer.scalar("listId", layout.listId).sequence("columns", layout.columns, writeColumn);
      return std::move(writer).finish();
    }

    Result<StoredTrackColumnLayout> readLayout(ryml::ConstNodeRef node, std::string_view context)
    {
      constexpr auto kKeys = std::to_array<std::string_view>({"listId", "columns"});

      auto layout = StoredTrackColumnLayout{};
      auto reader = yaml::MapReader{node, kKeys, context};
      reader.requiredScalar("listId", layout.listId).requiredSequence("columns", layout.columns, readColumn);
      return std::move(reader).finish(std::move(layout));
    }

    Result<> writeDocument(ryml::NodeRef node, TrackColumnLayoutDocument const& document)
    {
      auto writer = yaml::MapWriter{node};
      writer.scalar("version", document.version)
        .scalar("libraryId", utility::formatUuid(document.libraryId))
        .sequence("layouts", document.layouts, writeLayout);
      return std::move(writer).finish();
    }

    Result<TrackColumnLayoutDocument> readDocument(ryml::ConstNodeRef node)
    {
      constexpr auto kContext = std::string_view{"track column layout"};

      if (auto const res = yaml::requireMap(node, kContext); !res)
      {
        return std::unexpected{res.error()};
      }

      auto versionRes = yaml::requireScalar<std::uint32_t>(node, "version", kContext);

      if (!versionRes)
      {
        return std::unexpected{versionRes.error()};
      }

      if (*versionRes != kTrackColumnLayoutVersion)
      {
        return makeError(
          Error::Code::NotSupported, std::format("Unsupported track column layout version {}", *versionRes));
      }

      constexpr auto kKeys = std::to_array<std::string_view>({"version", "libraryId", "layouts"});

      auto document = TrackColumnLayoutDocument{};
      auto reader = yaml::MapReader{node, kKeys, kContext};
      reader.requiredValue("libraryId", document.libraryId, yaml::uuidScalar)
        .requiredSequence("layouts", document.layouts, readLayout);
      return std::move(reader).finish(std::move(document));
    }

    bool matchesColumnSizingPolicy(TrackColumnState const& column)
    {
      auto const fixed = column.width > 0 && column.weight == -1.0;
      auto const flexible = column.width == -1 && column.weight > 0.0 && std::isfinite(column.weight);
      return trackColumnDefaults(column.field).sizing == TrackColumnSizing::Fixed ? fixed : flexible;
    }

    Result<> validateColumn(TrackColumnState const& column, bool const hasGeometry, Error::Code code)
    {
      if (rt::trackFieldId(column.field).empty())
      {
        return makeError(code, "Track column contains an unknown field");
      }

      if (hasGeometry && !matchesColumnSizingPolicy(column))
      {
        return makeError(code, "Track column width and weight do not match the field sizing policy");
      }

      if (!hasGeometry && column.visibility == TrackColumnVisibility::Default)
      {
        return makeError(code, "Track columns without geometry require an explicit visibility choice");
      }

      return {};
    }
  } // namespace

  Result<TrackColumnLayoutDocument> toTrackColumnLayoutDocument(TrackColumnLayouts::Snapshot const& state,
                                                                utility::UuidBytes const& libraryId)
  {
    auto document = TrackColumnLayoutDocument{.libraryId = libraryId};
    document.layouts.reserve(state.size());

    for (auto const& [listId, columns] : state)
    {
      AO_EXPECTS(listId != kInvalidListId, "Cannot persist a track column layout for the invalid list id");

      auto stored = StoredTrackColumnLayout{.listId = listId.raw()};
      stored.columns.reserve(columns.size());

      for (auto const& column : columns)
      {
        auto const hasPosition = column.hasPosition();

        if (auto const validRes = validateColumn(column, hasPosition, Error::Code::InvalidState); !validRes)
        {
          return std::unexpected{validRes.error()};
        }

        auto const visibility = visibilityToken(column.visibility);

        if (visibility.empty())
        {
          return makeError(Error::Code::InvalidState, "Track column contains an unknown visibility choice");
        }

        auto const field = rt::trackFieldId(column.field);

        AO_EXPECTS(!std::ranges::contains(stored.columns, field, &StoredTrackColumn::field),
                   "Cannot persist duplicate track column");

        stored.columns.push_back(StoredTrackColumn{
          .field = std::string{field},
          .optWidth = hasPosition ? std::optional<std::int32_t>{column.width} : std::nullopt,
          .optWeight = hasPosition ? std::optional<double>{column.weight} : std::nullopt,
          .visibility = std::string{visibility},
        });
      }

      document.layouts.push_back(std::move(stored));
    }

    return document;
  }

  Result<TrackColumnLayouts::Snapshot> trackColumnLayoutsFromDocument(TrackColumnLayoutDocument const& document)
  {
    if (document.version != kTrackColumnLayoutVersion)
    {
      return makeError(
        Error::Code::NotSupported, std::format("Unsupported track column layout version {}", document.version));
    }

    auto state = TrackColumnLayouts::Snapshot{};

    for (auto const& stored : document.layouts)
    {
      auto const listId = ListId{stored.listId};

      if (listId == kInvalidListId)
      {
        return makeError(Error::Code::FormatRejected, "Track column layout uses the invalid list id");
      }

      if (state.contains(listId))
      {
        return makeError(
          Error::Code::FormatRejected, std::format("Track column layout repeats list id {}", stored.listId));
      }

      auto columns = std::vector<TrackColumnState>{};
      columns.reserve(stored.columns.size());

      for (auto const& column : stored.columns)
      {
        auto const optField = rt::trackFieldFromId(column.field);

        if (!optField)
        {
          return makeError(Error::Code::FormatRejected, std::format("Unknown track column field '{}'", column.field));
        }

        if (std::ranges::contains(columns, *optField, &TrackColumnState::field))
        {
          return makeError(Error::Code::FormatRejected, std::format("Duplicate track column field '{}'", column.field));
        }

        auto const optVisibility = visibilityFromToken(column.visibility);

        if (!optVisibility)
        {
          return makeError(
            Error::Code::FormatRejected,
            std::format("Unknown track column visibility '{}'", yaml::boundedErrorContext(column.visibility)));
        }

        if (column.optWidth.has_value() != column.optWeight.has_value())
        {
          return makeError(Error::Code::FormatRejected, "Track column width and weight must be supplied together");
        }

        auto const columnState = TrackColumnState{
          .field = *optField,
          .width = column.optWidth.value_or(-1),
          .weight = column.optWeight.value_or(-1.0),
          .visibility = *optVisibility,
        };

        if (auto const validRes = validateColumn(columnState, column.optWidth.has_value(), Error::Code::FormatRejected);
            !validRes)
        {
          return std::unexpected{validRes.error()};
        }

        columns.push_back(columnState);
      }

      state.emplace(listId, std::move(columns));
    }

    return state;
  }

  Result<> TrackColumnLayoutYamlSchema::serialize(ryml::NodeRef node, TrackColumnLayouts::Snapshot const& state) const
  {
    auto documentRes = toTrackColumnLayoutDocument(state, _libraryId);

    if (!documentRes)
    {
      return std::unexpected{documentRes.error()};
    }

    return writeDocument(node, *documentRes);
  }

  Result<TrackColumnLayouts::Snapshot> TrackColumnLayoutYamlSchema::deserialize(
    ryml::ConstNodeRef node,
    TrackColumnLayouts::Snapshot const& /*seed*/) const
  {
    auto documentRes = readDocument(node);

    if (!documentRes)
    {
      return std::unexpected{documentRes.error()};
    }

    auto stateRes = trackColumnLayoutsFromDocument(*documentRes);

    if (stateRes && documentRes->libraryId != _libraryId)
    {
      retainVirtualLists(*stateRes);
    }

    return stateRes;
  }
} // namespace ao::uimodel
