// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/detail/DecoderError.h"

#include "audio/AacDecoderSession.h"
#include "audio/AlacDecoderSession.h"
#include "audio/FlacDecoderSession.h"
#include "audio/Mp3DecoderSession.h"
#include "audio/OpusDecoderSession.h"
#include "audio/PcmSource.h"
#include "audio/WavDecoderSession.h"
#include <ao/Error.h>
#include <ao/audio/DecoderSession.h>
#include <ao/audio/SampleEncoding.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <optional>
#include <source_location>
#include <string_view>
#include <type_traits>
#include <utility>

namespace ao::audio::test
{
  template<typename T>
  concept OpensAudioFile = requires(T& value, std::filesystem::path const& path) { value.open(path); };

  template<typename T>
  concept ClosesAudioFile = requires(T& value) { value.close(); };

  // The decoder boundary promises never to throw to its caller: failures travel
  // as Result. These static assertions pin that contract at compile time, so an
  // override that silently drops noexcept fails the build rather than the boundary.
  // Arguments come from declval so the operand measures only the call's exception
  // specification, not (potentially throwing) argument construction.
  static_assert(!OpensAudioFile<DecoderSession>);
  static_assert(!ClosesAudioFile<DecoderSession>);
  static_assert(!std::is_constructible_v<AacDecoderSession, std::optional<SampleEncoding>>);
  static_assert(!std::is_constructible_v<AlacDecoderSession, std::optional<SampleEncoding>>);
  static_assert(!std::is_constructible_v<FlacDecoderSession, std::optional<SampleEncoding>>);
  static_assert(!std::is_constructible_v<Mp3DecoderSession, std::optional<SampleEncoding>>);
  static_assert(!std::is_constructible_v<OpusDecoderSession, std::optional<SampleEncoding>>);
  static_assert(!std::is_constructible_v<WavDecoderSession, std::optional<SampleEncoding>>);
  static_assert(!ClosesAudioFile<AacDecoderSession>);
  static_assert(!ClosesAudioFile<AlacDecoderSession>);
  static_assert(!ClosesAudioFile<FlacDecoderSession>);
  static_assert(!ClosesAudioFile<Mp3DecoderSession>);
  static_assert(!ClosesAudioFile<OpusDecoderSession>);
  static_assert(!ClosesAudioFile<WavDecoderSession>);
  static_assert(noexcept(std::declval<DecoderSession&>().seek(std::declval<std::chrono::milliseconds>())));
  static_assert(noexcept(std::declval<DecoderSession&>().flush()));
  static_assert(noexcept(std::declval<DecoderSession&>().readNextBlock()));
  static_assert(noexcept(std::declval<DecoderSession const&>().streamInfo()));
  static_assert(noexcept(std::declval<PcmSource&>().seek(std::declval<std::chrono::milliseconds>())));

  TEST_CASE("throwDecoderError - preserves the original error's source location")
  {
    auto const origin = std::source_location::current();
    auto const error = Error{.code = Error::Code::DecodeFailed, .message = "propagated failure", .location = origin};

    try
    {
      detail::throwDecoderError(error);
    }
    catch (detail::DecoderException const& ex)
    {
      CHECK(ex.error().code == Error::Code::DecodeFailed);
      CHECK(std::string_view{ex.error().message} == "propagated failure");
      // The re-thrown error keeps the inner diagnostic site, not the throw site.
      CHECK(ex.error().location.line() == origin.line());
      CHECK(std::string_view{ex.error().location.function_name()} == std::string_view{origin.function_name()});
    }
  }

  TEST_CASE("throwDecoderError - captures the call site")
  {
    auto const here = std::source_location::current();

    try
    {
      detail::throwDecoderError(Error::Code::NotSupported, "fresh failure");
    }
    catch (detail::DecoderException const& ex)
    {
      CHECK(ex.error().code == Error::Code::NotSupported);
      CHECK(std::string_view{ex.error().message} == "fresh failure");
      // The fresh error's default location resolves at the call site (this test
      // function and file), not inside the throwDecoderError helper.
      CHECK(std::string_view{ex.error().location.function_name()} == std::string_view{here.function_name()});
      CHECK(std::string_view{ex.error().location.file_name()} == std::string_view{here.file_name()});
      CHECK(ex.error().location.line() > here.line());
    }
  }

  TEST_CASE("throwDecoderError - exposes the formatted failure at the call site")
  {
    auto here = std::source_location{};
    bool caught = false;

    try
    {
      here = std::source_location::current();
      detail::throwDecoderError(Error::Code::SeekFailed, "cannot seek to frame {}", 42);
    }
    catch (detail::DecoderException const& ex)
    {
      caught = true;
      CHECK(ex.error().code == Error::Code::SeekFailed);
      CHECK(std::string_view{ex.what()} == "cannot seek to frame 42");
      CHECK(std::string_view{ex.error().location.function_name()} == here.function_name());
      CHECK(std::string_view{ex.error().location.file_name()} == here.file_name());
      CHECK(ex.error().location.line() == here.line() + 1U);
    }

    REQUIRE(caught);
  }

  TEST_CASE("throwDecoderError - reports a deferred failure at the supplied location")
  {
    auto const origin = std::source_location::current();
    bool caught = false;

    try
    {
      detail::throwDecoderError(Error::Code::DecodeFailed, origin, "expected frame {}, got {}", 4, 6);
    }
    catch (detail::DecoderException const& ex)
    {
      caught = true;
      CHECK(ex.error().code == Error::Code::DecodeFailed);
      CHECK(ex.error().message == "expected frame 4, got 6");
      CHECK(ex.error().location.line() == origin.line());
      CHECK(std::string_view{ex.error().location.file_name()} == origin.file_name());
    }

    REQUIRE(caught);
  }
} // namespace ao::audio::test
