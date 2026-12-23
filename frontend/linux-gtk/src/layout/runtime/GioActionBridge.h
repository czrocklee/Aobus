// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "linux-gtk/common/ActionMapRegistration.h"
#include "linux-gtk/layout/runtime/ActionRegistry.h"
#include <ao/uimodel/layout/component/LayoutSchema.h>

#include <giomm/actionmap.h>
#include <giomm/simpleaction.h>
#include <glibmm/refptr.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace ao::gtk::layout
{
  class ActionContextProvider
  {
  public:
    ActionContextProvider() = default;
    virtual ~ActionContextProvider() = default;
    ActionContextProvider(ActionContextProvider const&) = delete;
    ActionContextProvider& operator=(ActionContextProvider const&) = delete;
    ActionContextProvider(ActionContextProvider&&) = delete;
    ActionContextProvider& operator=(ActionContextProvider&&) = delete;

    virtual ActionActivationContext actionContext(std::string_view componentId = "") = 0;

    virtual bool canProvideSafeAnchor([[maybe_unused]] uimodel::ActionSchema const& actionSchema) const
    {
      return false;
    }
  };

  class [[nodiscard]] GioActionBridgeSession final
  {
  public:
    GioActionBridgeSession(ActionRegistry const& registry,
                           Gio::ActionMap& actionMap,
                           ActionContextProvider& contextProvider,
                           std::size_t expectedActionCount);
    ~GioActionBridgeSession() = default;

    GioActionBridgeSession(GioActionBridgeSession const&) = delete;
    GioActionBridgeSession& operator=(GioActionBridgeSession const&) = delete;
    GioActionBridgeSession(GioActionBridgeSession&& other) noexcept;
    GioActionBridgeSession& operator=(GioActionBridgeSession&&) = delete;

    void refreshStates();

  private:
    friend class GioActionBridge;

    struct ExportedAction final
    {
      std::string id;
      Glib::RefPtr<Gio::SimpleAction> actionPtr;
    };

    void addExportedAction(std::string id, Glib::RefPtr<Gio::SimpleAction> actionPtr);

    ActionRegistry const& _registry;
    ActionContextProvider& _contextProvider;
    ActionMapRegistration _registration;
    std::vector<ExportedAction> _exportedActions;
  };

  class GioActionBridge final
  {
  public:
    /**
     * @brief Exports layout actions into a Gio::ActionMap (e.g. Gtk::Application or Gtk::Window).
     *
     * Actions that require an anchor or present a menu are exported only when
     * the context provider can supply the required safe context.
     *
     * @return A session that owns the exported actions and activation connections. It must retire before the
     * action map, registry, and context provider.
     */
    static GioActionBridgeSession exportActions(ActionRegistry const& registry,
                                                Gio::ActionMap& actionMap,
                                                ActionContextProvider& contextProvider);
  };
} // namespace ao::gtk::layout
