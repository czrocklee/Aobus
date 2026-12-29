// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

#include <cstddef>
#include <exception>
#include <source_location>
#include <string>
#include <utility>

namespace ao::library::detail
{
  Error oversizedResourceError(std::size_t byteLength, std::source_location loc = std::source_location::current());

  // Short-range control-flow exception internal to the library store/serialization
  // layer. Carries a recoverable Error raised with throwLibraryError across a
  // short implementation-only call chain. Catch it only at the nearest
  // ao::library-owned Result boundary that owns the complete operation. Runtime,
  // CLI, and frontend code must never name this type. Keep the catch narrow so a
  // non-domain fault (e.g. std::bad_alloc) is never laundered into a recoverable
  // code.
  class LibraryException final : public std::exception
  {
  public:
    explicit LibraryException(Error error)
      : _error{std::move(error)}
    {
    }

    char const* what() const noexcept override { return _error.message.c_str(); }
    Error const& error() const noexcept { return _error; }

  private:
    Error _error;
  };

  // Propagated errors keep their original location. New failures capture the
  // call site for both plain and formatted messages.
  [[noreturn]] void throwLibraryError(Error error);

  [[noreturn]] void throwLibraryError(Error::Code code,
                                      std::string message,
                                      std::source_location loc = std::source_location::current());

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  [[noreturn]] inline void throwLibraryError(Error::Code code, ErrorFormat<Args...> fmt, Args&&... args)
  {
    throwLibraryError(makeError(code, fmt, std::forward<Args>(args)...));
  }
} // namespace ao::library::detail
