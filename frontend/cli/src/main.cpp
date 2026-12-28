// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/Run.h"

#if defined(_MSC_VER) && defined(AOBUS_USE_MIMALLOC)
// Linking mimalloc alone does not replace MSVC's global C++ allocation
// operators. Define the forwarding operators in an executable TU so /OPT:REF
// cannot discard the mimalloc reference.
#include <mimalloc-new-delete.h> // NOLINT(misc-include-cleaner) -- installs global allocation operators
#endif

#ifndef _WIN32
#include "frontend/cli/src/OutputInitPosix.h"
#endif

#include <iostream>

using namespace ao;

int main(int argc, char const* argv[])
{
#ifndef _WIN32
  if (!cli::tryInitializeOutput())
  {
    return 1;
  }
#endif

  return cli::run(argc, argv, std::cout, std::cerr);
}
