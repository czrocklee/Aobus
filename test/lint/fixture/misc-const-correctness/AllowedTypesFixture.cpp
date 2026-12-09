// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <memory>
#include <stop_token>

// Auto-typed locals and lambdas are analyzed, while locals declared as
// std::unique_ptr or std::stop_source are exempt (AllowedTypes).

int readAutoValue()
{
  // POSITIVE
  auto value = 1;
  return value;
}

int callLambda()
{
  // POSITIVE
  auto make = [] { return 1; };
  return make();
}

int readDirectOwner()
{
  // NEGATIVE
  std::unique_ptr<int> owner = std::make_unique<int>(1);
  return *owner;
}

bool requestDirectStop()
{
  // NEGATIVE
  std::stop_source source;
  source.request_stop();
  return source.stop_requested();
}
