// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <cstdint>
#include <expected>
#include <format>
#include <source_location>
#include <string>
#include <type_traits>
#include <utility>

namespace ao
{
  struct Error final
  {
    enum class Code : std::uint8_t
    {
      Generic,
      NotFound,
      DeviceNotFound,
      InvalidInput,
      CorruptData,
      FormatRejected,
      InitFailed,
      IoError,
      DecodeFailed,
      SeekFailed,
      NotSupported,
      InvalidState,
      Conflict,
      ResourceBusy,
      ValueTooLarge,
      ResourceExhausted,
      StorageFull,
    };

    Code code = Code::Generic;
    std::string message{};
    // Cold-path diagnostic only: where the failure was constructed. Captured for
    // logging, never shown to users and never part of the recoverable contract
    // (code + message). The default member initializer resolves to the site of a
    // direct aggregate `Error{...}`; makeError and makeFailure pass the caller's location in.
    std::source_location location = std::source_location::current();
  };

  template<typename T = void>
  class [[nodiscard]] Result : public std::expected<T, Error>
  {
  public:
    using Base = std::expected<T, Error>;

    using Base::Base;

    Result() = default;
    Result(Result const&) = default;
    Result(Result&&) = default;
    Result& operator=(Result const&) = default;
    Result& operator=(Result&&) = default;
    ~Result() = default;

    // Monadic operations (transform, and_then) yield std::expected; it
    // converts back into Result implicitly, like std::expected's own
    // converting constructors.
    Result(Base const& value) // NOLINT(cppcoreguidelines-explicit-constructor,misc-explicit-constructor)
      : Base{value}
    {
    }

    Result(Base&& value) // NOLINT(cppcoreguidelines-explicit-constructor,misc-explicit-constructor)
      : Base{std::move(value)}
    {
    }
  };

  namespace detail
  {
    template<typename... Args>
    struct FormatWithLocation final
    {
      std::format_string<Args...> format;
      std::source_location location;

      // The implicit conversion captures the caller before the variadic helper is entered.
      template<typename T>
        requires std::is_constructible_v<std::format_string<Args...>, T const&>
      // NOLINTNEXTLINE(cppcoreguidelines-explicit-constructor,misc-explicit-constructor)
      consteval FormatWithLocation(T const& formatString,
                                   std::source_location sourceLocation = std::source_location::current())
        : format{formatString}, location{sourceLocation}
      {
      }
    };
  } // namespace detail

  template<typename... Args>
  using ErrorFormat = detail::FormatWithLocation<std::type_identity_t<Args>...>;

  // With no format arguments, braces are literal. An explicit location follows
  // a plain message but precedes a checked format string and its arguments.
  inline Error makeError(Error::Code code,
                         std::string message = {},
                         std::source_location location = std::source_location::current())
  {
    return {.code = code, .message = std::move(message), .location = location};
  }

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  inline Error makeError(Error::Code code,
                         std::source_location location,
                         std::format_string<Args...> fmt,
                         Args&&... args)
  {
    return makeError(code, std::format(fmt, std::forward<Args>(args)...), location);
  }

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  inline Error makeError(Error::Code code, ErrorFormat<Args...> fmt, Args&&... args)
  {
    return makeError(code, fmt.location, fmt.format, std::forward<Args>(args)...);
  }

  inline std::unexpected<Error> makeFailure(Error error)
  {
    return std::unexpected{std::move(error)};
  }

  inline std::unexpected<Error> makeFailure(Error::Code code,
                                            std::string message = {},
                                            std::source_location location = std::source_location::current())
  {
    return makeFailure(makeError(code, std::move(message), location));
  }

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  inline std::unexpected<Error> makeFailure(Error::Code code,
                                            std::source_location location,
                                            std::format_string<Args...> fmt,
                                            Args&&... args)
  {
    return makeFailure(makeError(code, location, fmt, std::forward<Args>(args)...));
  }

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  inline std::unexpected<Error> makeFailure(Error::Code code, ErrorFormat<Args...> fmt, Args&&... args)
  {
    return makeFailure(makeError(code, fmt, std::forward<Args>(args)...));
  }

  inline std::unexpected<Error> makeFailure(Error error, Error::Code code)
  {
    return makeFailure(code, std::move(error.message), error.location);
  }

  inline std::unexpected<Error> makeFailure(Error const& error, Error::Code code, std::string message)
  {
    return makeFailure(code, std::move(message), error.location);
  }

  template<typename... Args>
    requires(sizeof...(Args) > 0)
  inline std::unexpected<Error> makeFailure(Error const& error,
                                            Error::Code code,
                                            std::format_string<Args...> fmt,
                                            Args&&... args)
  {
    return makeFailure(code, error.location, fmt, std::forward<Args>(args)...);
  }

  // Adding context must keep the original failure's code and diagnostic site.
  template<typename... Args>
    requires(sizeof...(Args) > 0)
  inline std::unexpected<Error> makeFailure(Error const& error, std::format_string<Args...> fmt, Args&&... args)
  {
    return makeFailure(error, error.code, fmt, std::forward<Args>(args)...);
  }
} // namespace ao
