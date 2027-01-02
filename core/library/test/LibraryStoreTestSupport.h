// SPDX-License-Identifier: MIT

#pragma once

#include "testing/TestFixtureSupport.h"
#include <ao/library/MusicLibrary.h>

namespace ao::library::test
{
  struct LibraryStoreFixture final
  {
    ao::test::TempDir temp;
    MusicLibrary library;

    LibraryStoreFixture();
  };
} // namespace ao::library::test
