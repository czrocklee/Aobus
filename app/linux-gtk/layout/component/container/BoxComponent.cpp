// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutNode.h>

#include <gtkmm/box.h>
#include <gtkmm/enums.h>
#include <gtkmm/widget.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ao::gtk::layout
{
  using namespace uimodel;
  namespace
  {
    class BoxComponent final : public LayoutComponent
    {
    public:
      BoxComponent(LayoutBuildContext& ctx, LayoutNode const& node)
      {
        auto orientation = Gtk::Orientation::VERTICAL;

        if (node.propertyOr<std::string>(kOrientationProp, "") == "horizontal")
        {
          orientation = Gtk::Orientation::HORIZONTAL;
        }

        _box.set_orientation(orientation);
        _box.set_spacing(static_cast<std::int32_t>(node.propertyOr<std::int64_t>(kSpacingProp, 0)));
        _box.set_homogeneous(node.propertyOr<bool>("homogeneous", false));

        for (auto const& childNode : node.children)
        {
          auto childPtr = ctx.registry.create(ctx, childNode);
          _box.append(childPtr->widget());
          _children.push_back(std::move(childPtr));
        }
      }

      Gtk::Widget& widget() override { return _box; }

    private:
      Gtk::Box _box;
      std::vector<std::unique_ptr<LayoutComponent>> _children;
    };

    std::unique_ptr<LayoutComponent> createBox(LayoutBuildContext& ctx, LayoutNode const& node)
    {
      return std::make_unique<BoxComponent>(ctx, node);
    }
  } // namespace

  void registerBoxComponent(ComponentRegistry& registry)
  {
    registry.registerSharedComponent("box",
                                     {
                                       .properties =
                                         {
                                           {
                                             .name = "homogeneous",
                                             .kind = PropertyKind::Bool,
                                             .label = "Homogeneous",
                                             .defaultValue = LayoutValue{false},
                                           },
                                         },
                                     },
                                     createBox);
  }
} // namespace ao::gtk::layout
