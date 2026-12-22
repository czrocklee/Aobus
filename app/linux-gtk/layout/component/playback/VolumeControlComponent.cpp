// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include "linux-gtk/playback/VolumeControlWidget.h"
#include <ao/rt/playback/PlaybackService.h>
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutNode.h>

#include <gtkmm/enums.h>
#include <gtkmm/widget.h>

#include <memory>
#include <string>

namespace ao::gtk::layout
{
  using namespace uimodel;
  namespace
  {
    class VolumeControlComponent final : public LayoutComponent
    {
    public:
      VolumeControlComponent(rt::PlaybackService& playback,
                             i18n::MessageCatalog const& textCatalog,
                             LayoutNode const& node)
        : _control{playback, textCatalog}
      {
        auto const orient = node.propertyOr<std::string>(kOrientationProp, "horizontal");

        if (orient == "vertical")
        {
          _control.setOrientation(Gtk::Orientation::VERTICAL);
        }
      }

      Gtk::Widget& widget() override { return _control.widget(); }

    private:
      VolumeControlWidget _control;
    };
  } // namespace

  void registerVolumeControlComponent(ComponentRegistry& registry,
                                      rt::PlaybackService& playback,
                                      i18n::MessageCatalog const& textCatalog)
  {
    // Keep the GTK orientation extension admissible in documents. The modern
    // control preserves its vertical popover scale for either authored value.
    registry.registerSharedComponent("playback.volumeControl",
                                     {
                                       .properties =
                                         {
                                           {
                                             .name = std::string{kOrientationProp},
                                             .kind = PropertyKind::Enum,
                                             .label = "Orientation",
                                             .defaultValue = LayoutValue{"horizontal"},
                                             .enumValues = {"horizontal", "vertical"},
                                           },
                                         },
                                     },
                                     [&playback, textCatalog](LayoutBuildContext const& /*ctx*/, LayoutNode const& node)
                                     { return std::make_unique<VolumeControlComponent>(playback, textCatalog, node); });
  }
} // namespace ao::gtk::layout
