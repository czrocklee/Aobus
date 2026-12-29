// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <format>
#include <source_location>
#include <string_view>

namespace ao::query::detail
{
  void throwQueryError(std::string_view, std::source_location = std::source_location::current());
}

void parse(void (^report)(int));

void checkQuery()
{
  parse(^(int offset) {
    ao::query::detail::throwQueryError(std::format("at {}", offset)); // POSITIVE | format arguments
    ao::query::detail::throwQueryError("expected {}");                // NEGATIVE
  });
}
