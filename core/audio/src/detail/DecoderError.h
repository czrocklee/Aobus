// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

#include <exception>
#include <format>
#include <source_location>
#include <string>
#include <utility>

namespace ao::audio::detail
{
  // Catch only this leaf type at the decoder's Result boundary. Unrelated
  // exceptions such as std::bad_alloc must not become recoverable decode errors.
  class DecoderException final : public std::exception
  {
  public:
    explicit DecoderException(Error error)
      : _error{std::move(error)}
    {
    }

    char const* what() const noexcept override { return _error.message.c_str(); }
    Error const& error() const noexcept { return _error; }

  private:
    Error _error;
  };

  // Preserve the original location when propagating an error from an inner Result.
  [[noreturn]] void throwDecoderError(Error error);

  [[noreturn]] void throwDecoderError(Error::Code code,
                                      std::string message,
                                      std::source_location loc = std::source_location::current());

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  [[noreturn]] inline void throwDecoderError(Error::Code code, ErrorFormat<Args...> fmt, Args&&... args)
  {
    throwDecoderError(makeError(code, fmt, std::forward<Args>(args)...));
  }

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  [[noreturn]] inline void throwDecoderError(Error::Code code,
                                             std::source_location loc,
                                             std::format_string<Args...> fmt,
                                             Args&&... args)
  {
    throwDecoderError(makeError(code, loc, fmt, std::forward<Args>(args)...));
  }
} // namespace ao::audio::detail
