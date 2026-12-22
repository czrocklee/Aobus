// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

#include <optional>
#include <variant>

namespace ao::rt
{
  /// Results are definitive by default. Only pending queries need a readiness notification.
  /// Alias failure ends the wait without establishing a miss. Retrying requires invalidation.
  class CompletionStatus final
  {
  public:
    constexpr CompletionStatus() noexcept = default;

    static constexpr CompletionStatus pending() noexcept { return CompletionStatus{Pending{}}; }
    static constexpr CompletionStatus aliasFailed(Error::Code code) noexcept { return CompletionStatus{code}; }

    constexpr bool isPending() const noexcept { return std::holds_alternative<Pending>(_state); }
    constexpr bool isDefinitive() const noexcept { return std::holds_alternative<std::monostate>(_state); }

    constexpr std::optional<Error::Code> aliasError() const noexcept
    {
      if (auto const* const code = std::get_if<Error::Code>(&_state); code != nullptr)
      {
        return *code;
      }

      return std::nullopt;
    }

  private:
    struct Pending final
    {};

    using State = std::variant<std::monostate, Pending, Error::Code>;

    constexpr explicit CompletionStatus(State state) noexcept
      : _state{state}
    {
    }

    State _state{};
  };
} // namespace ao::rt
