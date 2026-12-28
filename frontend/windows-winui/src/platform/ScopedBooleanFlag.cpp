// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "platform/ScopedBooleanFlag.h"

#include <utility>

namespace ao::winui
{
  ScopedBooleanFlag::ScopedBooleanFlag(bool& value) noexcept
    : _value{value}, _previous{std::exchange(value, true)}
  {
  }

  ScopedBooleanFlag::~ScopedBooleanFlag()
  {
    _value = _previous;
  }
} // namespace ao::winui
