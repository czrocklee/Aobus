// SPDX-License-Identifier: MIT

#include "library/test/LibraryStoreTestSupport.h"

#include "library/testing/MusicLibraryTestSupport.h"

namespace ao::library::test
{
  LibraryStoreFixture::LibraryStoreFixture()
    : temp{}, library{makeTestMusicLibrary(temp.path(), temp.path() / "db")}
  {
  }
} // namespace ao::library::test
