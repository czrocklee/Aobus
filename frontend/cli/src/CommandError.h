// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/utility/StrongTypeFormatter.h>

#include <exception>
#include <format>
#include <source_location>
#include <string_view>
#include <utility>

namespace ao::cli
{
  class CommandError final : public std::exception
  {
  public:
    explicit CommandError(Error error)
      : _error{std::move(error)}
    {
    }

    char const* what() const noexcept override { return _error.message.c_str(); }
    Error const& error() const noexcept { return _error; }
    Error::Code code() const noexcept { return _error.code; }

  private:
    Error _error;
  };

  [[noreturn]] void throwCommandError(Error error);

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  [[noreturn]] inline void throwCommandError(Error const& error, std::format_string<Args...> fmt, Args&&... args)
  {
    throwCommandError(makeError(error.code, error.location, fmt, std::forward<Args>(args)...));
  }

  [[noreturn]] void throwCommandError(Error::Code code,
                                      std::string_view message,
                                      std::source_location loc = std::source_location::current());

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  [[noreturn]] inline void throwCommandError(Error::Code code, ErrorFormat<Args...> fmt, Args&&... args)
  {
    throwCommandError(makeError(code, fmt, std::forward<Args>(args)...));
  }
} // namespace ao::cli
