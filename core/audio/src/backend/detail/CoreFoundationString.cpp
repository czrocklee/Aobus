// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/backend/detail/CoreFoundationString.h"

#include "audio/backend/detail/CoreFoundationOwnership.h"
#include <ao/Error.h>

#include <CoreFoundation/CFBase.h>
#include <CoreFoundation/CFString.h>
#include <MacTypes.h>

#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace ao::audio::backend::detail
{
  Result<CoreFoundationPtr<::CFStringRef>> coreFoundationString(std::string_view const utf8)
  {
    if (utf8.size() > static_cast<std::size_t>(std::numeric_limits<::CFIndex>::max()))
    {
      return makeFailure(Error::Code::ValueTooLarge, "UTF-8 text is too large for Core Foundation");
    }

    auto const bytes = std::vector<::UInt8>{utf8.begin(), utf8.end()};
    auto const length = static_cast<::CFIndex>(utf8.size());
    auto const* value =
      ::CFStringCreateWithBytes(::kCFAllocatorDefault, bytes.data(), length, ::kCFStringEncodingUTF8, 0U);

    if (value == nullptr)
    {
      return makeFailure(Error::Code::InvalidInput, "Core Foundation rejected invalid UTF-8 text");
    }

    return CoreFoundationPtr<::CFStringRef>{value};
  }

  Result<std::string> utf8String(::CFStringRef const value)
  {
    if (value == nullptr)
    {
      return makeFailure(Error::Code::InvalidInput, "Cannot convert a null Core Foundation string");
    }

    auto const length = ::CFStringGetLength(value);
    ::CFIndex byteCount = 0;
    auto const convertedCharacters =
      ::CFStringGetBytes(value, ::CFRangeMake(0, length), ::kCFStringEncodingUTF8, 0, 0U, nullptr, 0, &byteCount);

    if (convertedCharacters != length || byteCount < 0)
    {
      return makeFailure(Error::Code::InvalidInput, "Core Foundation string cannot be represented as UTF-8");
    }

    if (byteCount == 0)
    {
      return std::string{};
    }

    auto text = std::string{};
    text.resize_and_overwrite(
      static_cast<std::size_t>(byteCount),
      [value, length, byteCount](char* const buffer, std::size_t) noexcept
      {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast) -- Core Foundation takes an unsigned-byte buffer.
        auto* const utf8Bytes = reinterpret_cast<::UInt8*>(buffer);
        ::CFIndex bytesWritten = 0;
        auto const writtenCharacters = ::CFStringGetBytes(
          value, ::CFRangeMake(0, length), ::kCFStringEncodingUTF8, 0, 0U, utf8Bytes, byteCount, &bytesWritten);
        return writtenCharacters == length && bytesWritten == byteCount ? static_cast<std::size_t>(bytesWritten) : 0U;
      });

    if (text.empty())
    {
      return makeFailure(Error::Code::InvalidInput, "Core Foundation string cannot be represented as UTF-8");
    }

    return text;
  }
} // namespace ao::audio::backend::detail
