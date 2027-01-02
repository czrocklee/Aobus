// SPDX-License-Identifier: MIT

#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"

namespace ao::gtk::layout
{
  void registerContainerComponents(ComponentRegistry& registry, i18n::MessageCatalog const& textCatalog)
  {
    registerBoxComponent(registry);
    registerCenterBoxComponent(registry);
    registerSplitComponent(registry);
    registerCollapsibleSplitComponent(registry, textCatalog);
    registerResponsiveClassComponent(registry);
    registerScrollComponent(registry);
    registerSpacerComponent(registry);
    registerSeparatorComponent(registry);
    registerTabsComponent(registry);
  }
} // namespace ao::gtk::layout
