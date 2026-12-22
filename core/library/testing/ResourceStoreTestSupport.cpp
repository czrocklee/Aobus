// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/testing/ResourceStoreTestSupport.h"

#include "library/PhysicalStoreAccess.h"
#include <ao/library/ResourceStore.h>
#include <ao/library/WriteTransaction.h>

namespace ao::library::test
{
  ResourceStore::Writer physicalWriter(ResourceStore const& store, WriteTransaction& transaction)
  {
    return detail::PhysicalStoreAccess::writer(store, transaction);
  }
} // namespace ao::library::test
