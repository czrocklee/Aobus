// SPDX-License-Identifier: MIT

#include "tui/test/support/KeymapTestSupport.h"

#include "tui/input/Keymap.h"
#include <ao/uimodel/input/KeymapModel.h>

namespace ao::tui::test
{
  KeymapPlan const& defaultKeymapPlan()
  {
    static auto const kPlan = KeymapPlan{uimodel::KeymapModel{defaultKeymap()}};
    return kPlan;
  }
} // namespace ao::tui::test
