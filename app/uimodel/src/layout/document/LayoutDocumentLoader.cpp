// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/layout/document/LayoutDocumentLoader.h>

#include <ao/Error.h>
#include <ao/uimodel/layout/document/LayoutDialect.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/uimodel/layout/document/LayoutValidation.h>
#include <ao/uimodel/layout/document/LayoutYaml.h>
#include <ao/yaml/RymlAdapter.h>

#include <ryml.hpp>

#include <string>
#include <string_view>
#include <utility>

namespace ao::uimodel
{
  Result<PreparedLayout> prepareShellDocument(std::string_view const yaml,
                                              std::string_view const sourceName,
                                              LayoutSchema const& schema,
                                              LayoutDialect const& dialect)
  {
    constexpr auto kLimits = LayoutDocumentLimits{};

    if (yaml.size() > kLimits.maxFileBytes)
    {
      return makeFailure(Error::Code::ValueTooLarge,
                         "{} layout document '{}' is {} bytes, over the {} byte limit",
                         dialect.name,
                         sourceName,
                         yaml.size(),
                         kLimits.maxFileBytes);
    }

    auto errorState = yaml::ErrorCallbackState{std::string{sourceName}};
    auto tree = ryml::Tree{yaml::callbacks()};

    if (auto const parsedRes = yaml::parseInArena(tree, yaml, errorState); !parsedRes)
    {
      return makeFailure(parsedRes.error(),
                         "Failed to parse {} layout document '{}': {}",
                         dialect.name,
                         sourceName,
                         parsedRes.error().message);
    }

    auto deserializedRes = LayoutDocumentYamlSchema{}.deserialize(tree.rootref(), LayoutDocument{});

    if (!deserializedRes)
    {
      // Keep the schema's code: an unsupported version is a different defect
      // from a malformed node, even though both reject the whole candidate.
      return makeFailure(deserializedRes.error(),
                         "Failed to read {} layout document '{}': {}",
                         dialect.name,
                         sourceName,
                         deserializedRes.error().message);
    }

    auto const document = std::move(*deserializedRes);

    auto preparedRes = prepareLayout(document, kLimits);

    if (!preparedRes)
    {
      return makeFailure(preparedRes.error());
    }

    if (auto validatedRes = requireValidLayout(*preparedRes, schema, dialect); !validatedRes)
    {
      return makeFailure(
        validatedRes.error(), "{} layout document '{}': {}", dialect.name, sourceName, validatedRes.error().message);
    }

    return preparedRes;
  }
} // namespace ao::uimodel
