// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "runtime/test/source/ListOrderSourceTestSupport.h"

#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/library/ListBuilder.h>

#include <cstddef>
#include <vector>

namespace ao::rt::test
{
  std::vector<std::byte> ListViewOwner::buildPayload(std::vector<TrackId> const& ids)
  {
    auto builder = library::ListBuilder::makeEmpty();

    for (auto const id : ids)
    {
      builder.orderTrackIds().add(id);
    }

    return ao::test::requireValue(builder.serialize());
  }
} // namespace ao::rt::test
