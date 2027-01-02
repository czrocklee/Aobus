// SPDX-License-Identifier: MIT

#pragma once

#include <ao/library/ResourceStore.h>

namespace ao::library
{
  class WriteTransaction;
}

namespace ao::library::test
{
  ResourceStore::Writer physicalWriter(ResourceStore const& store, WriteTransaction& transaction);
} // namespace ao::library::test
