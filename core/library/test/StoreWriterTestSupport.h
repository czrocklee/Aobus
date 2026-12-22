// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "library/PhysicalStoreAccess.h"
#include <ao/library/LibraryWrite.h>
#include <ao/library/ResourceStore.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/WriteTransaction.h>

namespace ao::library::test
{
  template<typename Store>
  auto physicalWriter(Store const& store, WriteTransaction& transaction)
  {
    return detail::PhysicalStoreAccess::writer(store, transaction);
  }

  template<typename Store>
  auto physicalWriter(Store const& store, LibraryWrite& write)
  {
    return detail::PhysicalStoreAccess::writer(store, write);
  }

  inline auto physicalPrepareTrack(TrackBuilder const& builder,
                                   WriteTransaction& transaction,
                                   ResourceStore const& resources)
  {
    return detail::PhysicalStoreAccess::prepareTrack(builder, transaction, resources);
  }

  inline auto physicalPrepareHotTrack(TrackBuilder const& builder, WriteTransaction& transaction)
  {
    return detail::PhysicalStoreAccess::prepareHotTrack(builder, transaction);
  }

  inline auto physicalPrepareColdTrack(TrackBuilder const& builder,
                                       WriteTransaction& transaction,
                                       ResourceStore const& resources)
  {
    return detail::PhysicalStoreAccess::prepareColdTrack(builder, transaction, resources);
  }
} // namespace ao::library::test
