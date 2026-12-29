// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/detail/LibraryError.h"

#include <ao/Error.h>

#include <catch2/catch_test_macros.hpp>

#include <source_location>
#include <string_view>

namespace ao::library::test
{
  TEST_CASE("throwLibraryError - preserves the original error's source location")
  {
    auto const origin = std::source_location::current();
    auto const error = Error{.code = Error::Code::IoError, .message = "propagated failure", .location = origin};

    try
    {
      detail::throwLibraryError(error);
    }
    catch (detail::LibraryException const& ex)
    {
      CHECK(ex.error().code == Error::Code::IoError);
      CHECK(std::string_view{ex.what()} == "propagated failure");
      CHECK(std::string_view{ex.error().message} == "propagated failure");
      CHECK(ex.error().location.line() == origin.line());
      CHECK(std::string_view{ex.error().location.function_name()} == std::string_view{origin.function_name()});
    }
  }

  TEST_CASE("throwLibraryError - captures the call site")
  {
    auto const here = std::source_location::current();

    try
    {
      detail::throwLibraryError(Error::Code::ValueTooLarge, "fresh failure");
    }
    catch (detail::LibraryException const& ex)
    {
      CHECK(ex.error().code == Error::Code::ValueTooLarge);
      CHECK(std::string_view{ex.error().message} == "fresh failure");
      CHECK(std::string_view{ex.error().location.function_name()} == std::string_view{here.function_name()});
      CHECK(std::string_view{ex.error().location.file_name()} == std::string_view{here.file_name()});
      CHECK(ex.error().location.line() > here.line());
    }
  }

  TEST_CASE("throwLibraryError - formats the message and captures the call site")
  {
    auto here = std::source_location{};
    bool caught = false;

    try
    {
      here = std::source_location::current();
      detail::throwLibraryError(Error::Code::CorruptData, "expected {}, found {}", 7, 9);
    }
    catch (detail::LibraryException const& ex)
    {
      caught = true;
      CHECK(ex.error().code == Error::Code::CorruptData);
      CHECK(std::string_view{ex.error().message} == "expected 7, found 9");
      CHECK(std::string_view{ex.error().location.function_name()} == std::string_view{here.function_name()});
      CHECK(std::string_view{ex.error().location.file_name()} == std::string_view{here.file_name()});
      CHECK(ex.error().location.line() == here.line() + 1U);
    }

    REQUIRE(caught);
  }
} // namespace ao::library::test
