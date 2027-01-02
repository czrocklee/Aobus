// SPDX-License-Identifier: MIT

#pragma once

#include <ao/CoreIds.h>
#include <ao/PictureType.h>

namespace ao::library
{
  struct CoverArt
  {
    ResourceId resourceId{};
    PictureType type = PictureType::FrontCover;
  };
} // namespace ao::library
