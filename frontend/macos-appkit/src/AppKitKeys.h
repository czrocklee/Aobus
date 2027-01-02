// SPDX-License-Identifier: MIT

#pragma once

#include <ao/CoreIds.h>
#include <ao/rt/NotificationIds.h>

#import <Foundation/Foundation.h>

namespace ao::appkit
{
  // Clang-tidy 23 misdiagnoses the parenthesized @(id.raw()) boxing form as
  // redundant parentheses, so native keys use the NSNumber constructors.
  inline NSNumber* idKey(ListId id)
  {
    return [NSNumber numberWithUnsignedInt:id.raw()];
  }

  inline NSNumber* idKey(TrackId id)
  {
    return [NSNumber numberWithUnsignedInt:id.raw()];
  }

  inline NSNumber* idKey(rt::NotificationId id)
  {
    return [NSNumber numberWithUnsignedLongLong:id.raw()];
  }
} // namespace ao::appkit
