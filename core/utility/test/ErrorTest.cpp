// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/Error.h>

#include <catch2/catch_test_macros.hpp>

#include <expected>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace ao::test
{
  TEST_CASE("Error - recoverable error infrastructure")
  {
    SECTION("makeError captures the caller even without a message")
    {
      auto const expectedLine = std::source_location::current().line() + 1;
      auto const error = makeError(Error::Code::NotFound);

      STATIC_REQUIRE(std::is_same_v<decltype(makeError(Error::Code::NotFound)), Error>);

      CHECK(error.code == Error::Code::NotFound);
      CHECK(error.message.empty());
      CHECK(error.location.line() == expectedLine);
      CHECK(std::string_view{error.location.file_name()}.ends_with("ErrorTest.cpp"));
    }

    SECTION("makeError preserves dynamic text without interpreting braces")
    {
      auto const text = std::string{"bad field {name}"};
      auto const origin = std::source_location::current();
      auto const error = makeError(Error::Code::InvalidInput, text, origin);

      CHECK(error.message == text);
      CHECK(error.location.line() == origin.line());
    }

    SECTION("makeFailure propagates an existing Error without replacing its origin")
    {
      auto const expectedLine = std::source_location::current().line() + 1;
      auto const error = makeError(Error::Code::NotFound, "Item {} not found", 42);
      auto const res = Result<int>{makeFailure(error)};

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotFound);
      CHECK(res.error().message == "Item 42 not found");
      CHECK(res.error().location.line() == expectedLine);
      CHECK(std::string_view{res.error().location.file_name()}.ends_with("ErrorTest.cpp"));
    }

    SECTION("makeFailure adds context without changing the original code or location")
    {
      auto const origin = std::source_location::current();
      auto const error = makeError(Error::Code::ResourceBusy, "busy {device}", origin);
      auto const res = Result<>{makeFailure(error, "device {:02}: {}", 7, error.message)};

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::ResourceBusy);
      CHECK(res.error().message == "device 07: busy {device}");
      CHECK(res.error().location.line() == origin.line());
      CHECK(res.error().location.column() == origin.column());
      CHECK(std::string_view{res.error().location.file_name()} == origin.file_name());
      CHECK(std::string_view{res.error().location.function_name()} == origin.function_name());
      CHECK(error.message == "busy {device}");
    }

    SECTION("makeFailure preserves the origin of a moved error")
    {
      auto const origin = std::source_location::current();
      auto error = makeError(Error::Code::Conflict, "stale revision", origin);
      auto const res = Result<>{makeFailure(std::move(error))};

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::Conflict);
      CHECK(res.error().message == "stale revision");
      CHECK(res.error().location.line() == origin.line());
    }

    SECTION("Reclassification can keep or replace the message without moving the failure site")
    {
      auto const origin = std::source_location::current();
      auto error = makeError(Error::Code::InvalidInput, "bad {field}", origin);

      auto const plainRes = Result<>{makeFailure(error, Error::Code::CorruptData, std::string{"invalid {record}"})};
      REQUIRE_FALSE(plainRes);
      CHECK(plainRes.error().code == Error::Code::CorruptData);
      CHECK(plainRes.error().message == "invalid {record}");
      CHECK(plainRes.error().location.line() == origin.line());

      auto const formattedRes =
        Result<>{makeFailure(error, Error::Code::FormatRejected, "line {:02}: {}", 3, error.message)};
      REQUIRE_FALSE(formattedRes);
      CHECK(formattedRes.error().code == Error::Code::FormatRejected);
      CHECK(formattedRes.error().message == "line 03: bad {field}");
      CHECK(formattedRes.error().location.line() == origin.line());
      CHECK(error.code == Error::Code::InvalidInput);

      auto const borrowedRes = Result<>{makeFailure(std::as_const(error), Error::Code::IoError)};
      REQUIRE_FALSE(borrowedRes);
      CHECK(borrowedRes.error().code == Error::Code::IoError);
      CHECK(borrowedRes.error().message == "bad {field}");
      CHECK(borrowedRes.error().location.line() == origin.line());
      CHECK(error.code == Error::Code::InvalidInput);
      CHECK(error.message == "bad {field}");

      auto const movedRes = Result<>{makeFailure(std::move(error), Error::Code::DecodeFailed)};
      REQUIRE_FALSE(movedRes);
      CHECK(movedRes.error().code == Error::Code::DecodeFailed);
      CHECK(movedRes.error().message == "bad {field}");
      CHECK(movedRes.error().location.line() == origin.line());
    }

    SECTION("Result<T> integration with makeFailure")
    {
      auto const fn = [] -> Result<int> { return makeFailure(Error::Code::InvalidState, "Bad state"); };

      auto const res = fn();
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidState);
      CHECK(res.error().message == "Bad state");
    }

    SECTION("Result<T> remains expected-compatible")
    {
      STATIC_REQUIRE(std::is_base_of_v<std::expected<int, Error>, Result<int>>);
      STATIC_REQUIRE_FALSE(std::is_same_v<std::expected<int, Error>, Result<int>>);
      STATIC_REQUIRE_FALSE(std::is_convertible_v<Error, Result<int>>);

      auto const fromBaseRes = Result<int>{std::expected<int, Error>{7}};
      REQUIRE(fromBaseRes);
      CHECK(*fromBaseRes == 7);

      STATIC_REQUIRE(std::is_same_v<decltype(makeFailure(Error::Code::InvalidInput)), std::unexpected<Error>>);
      auto const fromUnexpectedRes = Result<int>{makeFailure(Error::Code::InvalidInput)};
      REQUIRE_FALSE(fromUnexpectedRes);
      CHECK(fromUnexpectedRes.error().code == Error::Code::InvalidInput);
    }

    SECTION("Result<Error> treats a bare Error as a value and makeFailure as a failure")
    {
      STATIC_REQUIRE(std::is_convertible_v<Error, Result<Error>>);

      auto const successRes = Result<Error>{makeError(Error::Code::NotFound, "stored diagnostic")};
      REQUIRE(successRes);
      CHECK(successRes->code == Error::Code::NotFound);
      CHECK(successRes->message == "stored diagnostic");

      auto const failureRes = Result<Error>{makeFailure(Error::Code::IoError, "read failed")};
      REQUIRE_FALSE(failureRes);
      CHECK(failureRes.error().code == Error::Code::IoError);
      CHECK(failureRes.error().message == "read failed");
    }

    SECTION("Result<> supports void success and errors")
    {
      auto const successRes = Result<>{std::expected<void, Error>{}};
      CHECK(successRes);

      auto const origin = std::source_location::current();
      auto const failureRes = Result<>{makeFailure(Error::Code::IoError, origin, "{} gone", "disk")};
      REQUIRE_FALSE(failureRes);
      CHECK(failureRes.error().message == "disk gone");
      CHECK(failureRes.error().location.line() == origin.line());
    }

    SECTION("Error codes cover external data and storage failures")
    {
      auto const invalidInputRes = Result<>{makeFailure(Error::Code::InvalidInput, "Invalid user value")};
      auto const corruptDataRes = Result<>{makeFailure(Error::Code::CorruptData, "Corrupt file")};
      auto const conflictRes = Result<>{makeFailure(Error::Code::Conflict, "Record already exists")};
      auto const resourceBusyRes = Result<>{makeFailure(Error::Code::ResourceBusy, "Audio device is busy")};
      auto const tooLargeRes = Result<>{makeFailure(Error::Code::ValueTooLarge, "Serialized record is too large")};
      auto const resourceExhaustedRes = Result<>{makeFailure(Error::Code::ResourceExhausted, "Resource IDs exhausted")};

      REQUIRE_FALSE(invalidInputRes);
      REQUIRE_FALSE(corruptDataRes);
      REQUIRE_FALSE(conflictRes);
      REQUIRE_FALSE(resourceBusyRes);
      REQUIRE_FALSE(tooLargeRes);
      REQUIRE_FALSE(resourceExhaustedRes);

      CHECK(invalidInputRes.error().code == Error::Code::InvalidInput);
      CHECK(corruptDataRes.error().code == Error::Code::CorruptData);
      CHECK(conflictRes.error().code == Error::Code::Conflict);
      CHECK(resourceBusyRes.error().code == Error::Code::ResourceBusy);
      CHECK(tooLargeRes.error().code == Error::Code::ValueTooLarge);
      CHECK(resourceExhaustedRes.error().code == Error::Code::ResourceExhausted);
    }

    SECTION("makeFailure captures the caller's source location, not makeFailure's body")
    {
      auto const expectedLine = std::source_location::current().line() + 1;
      auto const res = Result<>{makeFailure(Error::Code::IoError, "disk gone")};

      REQUIRE_FALSE(res);
      auto const& loc = res.error().location;
      CHECK(loc.line() == expectedLine);
      CHECK(std::string_view{loc.file_name()}.ends_with("ErrorTest.cpp"));
      CHECK_FALSE(std::string_view{loc.function_name()}.contains("makeFailure"));
    }

    SECTION("makeFailure formats arguments and captures the caller's source location")
    {
      auto const field = std::string_view{"flags"};
      auto const expectedLine = std::source_location::current().line() + 1;
      auto const res = Result<>{makeFailure(Error::Code::InvalidInput, "Invalid {}: {:04x}", field, 42)};

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
      CHECK(res.error().message == "Invalid flags: 002a");
      CHECK(res.error().location.line() == expectedLine);
      CHECK(std::string_view{res.error().location.file_name()}.ends_with("ErrorTest.cpp"));
    }

    SECTION("makeError formats arguments at an explicit source location")
    {
      auto const origin = std::source_location::current();
      auto const error = makeError(Error::Code::IoError, origin, "{} failed ({})", "read", 42);

      CHECK(error.code == Error::Code::IoError);
      CHECK(error.message == "read failed (42)");
      CHECK(error.location.line() == origin.line());
      CHECK(std::string_view{error.location.file_name()} == origin.file_name());
    }

    SECTION("makeFailure preserves a literal message and explicit source location")
    {
      auto const location = std::source_location::current();
      auto const res = Result<>{makeFailure(Error::Code::InvalidState, "Bad state {details}", location)};

      REQUIRE_FALSE(res);
      CHECK(res.error().message == "Bad state {details}");
      CHECK(res.error().location.line() == location.line());
    }

    SECTION("A temporary source location is not a format argument")
    {
      auto const expectedLine = std::source_location::current().line() + 1;
      auto const failure = makeFailure(Error::Code::InvalidInput, "literal {x}", std::source_location::current());

      CHECK(failure.error().message == "literal {x}");
      CHECK(failure.error().location.line() == expectedLine);
    }

    SECTION("Direct aggregate Error captures its own construction site")
    {
      auto const expectedLine = std::source_location::current().line() + 1;
      auto const error = Error{.code = Error::Code::InvalidState, .message = "bad"};

      CHECK(error.location.line() == expectedLine);
      CHECK(std::string_view{error.location.file_name()}.ends_with("ErrorTest.cpp"));
    }
  }
} // namespace ao::test
