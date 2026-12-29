// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/CreditAdmission.h"

#include <ao/Error.h>
#include <ao/library/Credits.h>
#include <ao/utility/String.h>

#include <cstddef>

namespace ao::library::detail
{
  CreditView trimCredit(CreditView const entry)
  {
    return {.name = utility::trim(entry.name), .kind = entry.kind, .role = utility::trim(entry.role)};
  }

  Result<CreditView> admitCreditShape(CreditView const entry, std::size_t const index)
  {
    auto const trimmed = trimCredit(entry);

    if (!isValidCreditKind(trimmed.kind) || trimmed.name.empty())
    {
      return makeFailure(Error::Code::InvalidInput, "Credit entry {} has an invalid kind or blank name", index);
    }

    return trimmed;
  }
} // namespace ao::library::detail
