// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/Output.h"

#include <ao/utility/UnicodeText.h>

#include <string>

namespace ao::cli
{
  void CliIo::emitGeneratedDocument(std::string const& text)
  {
    // A native path may contain non-UTF-8 bytes. Setting failbit here would suppress
    // the final flush of earlier JSON Lines, and throwing would mask command errors.
    if (auto const res = utility::validateUtf8(text, 24); !res)
    {
      optEncodingError = "cannot encode structured output: " + res.error().message;
      return;
    }

    out << text;

    if (text.empty() || text.back() != '\n')
    {
      out << '\n';
    }
  }
} // namespace ao::cli
