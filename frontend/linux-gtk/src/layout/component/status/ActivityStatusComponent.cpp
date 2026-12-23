// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include "linux-gtk/status/ActivityStatusWidget.h"
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutNode.h>

#include <gtkmm/widget.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>

namespace ao::gtk::layout
{
  using namespace uimodel;
  namespace
  {
    ActivityStatusWidgetVariant parseVariant(std::string const& value)
    {
      if (value == "classicInline")
      {
        return ActivityStatusWidgetVariant::ClassicInline;
      }

      return ActivityStatusWidgetVariant::Ambient;
    }

    ActivityStatusWidgetIdleBehavior parseIdleBehavior(std::string const& value,
                                                       ActivityStatusWidgetVariant const variant)
    {
      if (value == "reserve")
      {
        return ActivityStatusWidgetIdleBehavior::Reserve;
      }

      if (value == "hidden")
      {
        return ActivityStatusWidgetIdleBehavior::Hidden;
      }

      return variant == ActivityStatusWidgetVariant::ClassicInline ? ActivityStatusWidgetIdleBehavior::Reserve
                                                                   : ActivityStatusWidgetIdleBehavior::Hidden;
    }

    constexpr std::int32_t kMaxTextCharsMin = 8;
    constexpr std::int32_t kMaxTextCharsMax = 120;

    ActivityStatusWidgetOptions optionsFromNode(LayoutNode const& node)
    {
      auto const variant = parseVariant(node.propertyOr<std::string>("variant", "ambient"));
      auto const rawMaxTextChars = node.propertyOr<std::int64_t>("maxTextChars", kDefaultMaxTextChars);
      return ActivityStatusWidgetOptions{
        .variant = variant,
        .idleBehavior = parseIdleBehavior(node.propertyOr<std::string>("idleBehavior", ""), variant),
        .maxTextChars = static_cast<std::int32_t>(
          std::clamp(rawMaxTextChars, std::int64_t{kMaxTextCharsMin}, std::int64_t{kMaxTextCharsMax})),
      };
    }

    class ActivityStatusComponent final : public LayoutComponent
    {
    public:
      ActivityStatusComponent(rt::NotificationService& notifications,
                              rt::LibraryJobs const& libraryJobs,
                              i18n::MessageCatalog const& textCatalog,
                              LayoutNode const& node)
        : _widget{ActivityStatusWidgetDependencies{
            .notifications = notifications,
            .textCatalog = textCatalog,
            .libraryJobs = &libraryJobs,
            .options = optionsFromNode(node),
          }}
      {
      }

      Gtk::Widget& widget() override { return _widget.widget(); }

    private:
      ActivityStatusWidget _widget;
    };
  } // namespace

  void registerActivityStatusComponent(ComponentRegistry& registry,
                                       rt::NotificationService& notifications,
                                       rt::LibraryJobs const& libraryJobs,
                                       i18n::MessageCatalog const& textCatalog)
  {
    registry.registerSharedComponent(
      "status.activity",
      {
        .properties =
          {
            {
              .name = "variant",
              .kind = PropertyKind::Enum,
              .label = "Variant",
              .defaultValue = LayoutValue{"ambient"},
              .enumValues = {"ambient", "classicInline"},
            },
            {
              .name = "idleBehavior",
              .kind = PropertyKind::Enum,
              .label = "Idle Behavior",
              .defaultValue = LayoutValue{""},
              .enumValues = {"", "hidden", "reserve"},
            },
            {
              .name = "maxTextChars",
              .kind = PropertyKind::Int,
              .label = "Max Text Chars",
              .defaultValue = LayoutValue{kDefaultMaxTextChars},
            },
          },
      },
      [&notifications, &libraryJobs, textCatalog](LayoutBuildContext const& /*ctx*/, LayoutNode const& node)
      { return std::make_unique<ActivityStatusComponent>(notifications, libraryJobs, textCatalog, node); });
  }
} // namespace ao::gtk::layout
