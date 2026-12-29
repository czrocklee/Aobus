// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/detail/LibraryError.h"

#include <ao/Contract.h>
#include <ao/Error.h>

#include <cstddef>
#include <source_location>
#include <string>
#include <utility>

namespace ao::library::detail
{
  Error oversizedResourceError(std::size_t const byteLength, std::source_location const loc)
  {
    return makeError(
      Error::Code::ValueTooLarge, loc, "Resource content of {} bytes exceeds the stored length field", byteLength);
  }

  [[noreturn]] void throwLibraryError(Error error)
  {
    AO_EXCEPTION_CARRIER(PrivateErrorTransport);
    throw LibraryException{std::move(error)};
  }

  [[noreturn]] void throwLibraryError(Error::Code const code, std::string message, std::source_location const loc)
  {
    throwLibraryError(makeError(code, std::move(message), loc));
  }
} // namespace ao::library::detail
