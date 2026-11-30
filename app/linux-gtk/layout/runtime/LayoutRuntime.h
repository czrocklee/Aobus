// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#pragma once

#include "layout/runtime/LayoutComponent.h"

#include <memory>

namespace ao::rt
{
  class AppRuntime;
}
namespace ao::uimodel
{
  class LibraryEditing;
  class PreparedLayout;
}
namespace ao::gtk
{
  struct ShellLayoutCollaborators;
}

namespace ao::gtk::layout
{
  class ComponentRegistry;
  struct LayoutBuildContext;

  /// Build the prepared root with this traversal's component registry.
  std::unique_ptr<LayoutComponent> buildLayoutTree(LayoutBuildContext& ctx, uimodel::PreparedLayout const& layout);

  /// Register the built-in factories. Each captures only its own collaborators, not the aggregate.
  void registerStandardComponents(ComponentRegistry& registry,
                                  rt::AppRuntime& runtime,
                                  uimodel::LibraryEditing editing,
                                  ShellLayoutCollaborators const& collaborators);
} // namespace ao::gtk::layout
