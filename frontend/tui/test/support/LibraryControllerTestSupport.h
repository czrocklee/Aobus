// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "library/testing/TrackTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/rt/AppRuntime.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>

#include <memory>
#include <string>
#include <string_view>

namespace ao::tui
{
  class LibraryController;

  namespace test
  {
    struct LibraryControllerFixture final
    {
      ao::test::TempDir tempDir{};
      std::unique_ptr<rt::AppRuntimeOwner> runtimeOwnerPtr;
      uimodel::TrackPresentationCatalog presentationCatalog;
      uimodel::ListPresentations listPresentations;
      uimodel::TrackColumnLayouts columnLayouts;

      LibraryControllerFixture();

      rt::AppRuntime& runtime() const noexcept;
      LibraryController makeController();
      TrackId addTrack(std::string_view title) const;
      TrackId addTrack(library::test::TrackSpec const& spec) const;
      ListId addList(std::string name) const;
    };
  } // namespace test
} // namespace ao::tui
