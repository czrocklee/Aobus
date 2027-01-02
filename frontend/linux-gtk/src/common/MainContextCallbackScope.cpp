// SPDX-License-Identifier: MIT

#include "linux-gtk/common/MainContextCallbackScope.h"

#include <utility>

namespace ao::gtk
{
  void MainContextCallbackScope::close()
  {
    if (!_statePtr)
    {
      return;
    }

    _statePtr.reset();

    if (auto const closeCallback = std::move(_closeCallback); closeCallback)
    {
      closeCallback();
    }
  }
} // namespace ao::gtk
