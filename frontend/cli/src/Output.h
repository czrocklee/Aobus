// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/yaml/Reflect.h>

#include <cstdint>
#include <optional>
#include <ostream>
#include <string>

namespace ao::cli
{
  enum class OutputFormat : std::uint8_t
  {
    Plain,
    Yaml,
    Json,
  };

  struct CliIo final
  {
    std::ostream& out;
    std::ostream& err;
    OutputFormat format = OutputFormat::Plain;
    std::optional<std::string> optEncodingError{};

    // Boost.PFR member-name reflection requires DTO types with external linkage
    // on MSVC; do not pass function-local or anonymous-namespace aggregates.
    template<typename T>
    void emitDocument(T const& dto)
    {
      if (format == OutputFormat::Yaml)
      {
        emitGeneratedDocument(yaml::toYamlString(dto));
      }
      else if (format == OutputFormat::Json)
      {
        emitGeneratedDocument(yaml::toJsonString(dto));
      }
    }

  private:
    void emitGeneratedDocument(std::string const& text);
  };
} // namespace ao::cli
