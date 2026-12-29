// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

#include <exception>
#include <source_location>
#include <string_view>
#include <utility>

namespace ao::query::detail
{
  // Private transport for recoverable compiler errors, caught at the
  // compileQuery/compileFormat Result boundary. Other exceptions are not
  // translated to user-input failures.
  class QueryException final : public std::exception
  {
  public:
    explicit QueryException(Error error)
      : _error{std::move(error)}
    {
    }

    char const* what() const noexcept override { return _error.message.c_str(); }
    Error const& error() const noexcept { return _error; }

  private:
    Error _error;
  };

  // Propagating an existing error preserves its code and location. New query
  // errors use FormatRejected at the call site.
  [[noreturn]] void throwQueryError(Error error);

  [[noreturn]] void throwQueryError(std::string_view what, std::source_location loc = std::source_location::current());

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  [[noreturn]] inline void throwQueryError(ErrorFormat<Args...> fmt, Args&&... args)
  {
    throwQueryError(makeError(Error::Code::FormatRejected, fmt, std::forward<Args>(args)...));
  }
} // namespace ao::query::detail
