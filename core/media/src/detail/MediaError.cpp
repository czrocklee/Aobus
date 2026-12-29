// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "media/detail/MediaError.h"

#include <ao/Contract.h>
#include <ao/Error.h>

#include <source_location>
#include <string>
#include <utility>

namespace ao::media::detail
{
  [[noreturn]] void throwMediaError(std::string message, std::source_location const loc)
  {
    AO_EXCEPTION_CARRIER(PrivateErrorTransport);
    throw MediaException{makeError(Error::Code::FormatRejected, std::move(message), loc)};
  }
} // namespace ao::media::detail
