// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/test/support/LibraryControllerTestSupport.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/library/LibraryController.h"
#include <ao/CoreIds.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>

#include <string>
#include <string_view>
#include <utility>

namespace ao::tui::test
{
  LibraryControllerFixture::LibraryControllerFixture()
    : runtimeOwnerPtr{rt::test::makeStateOnlyRuntime(tempDir)}
    , presentationCatalog{runtime().workspace(), ao::test::englishMessageCatalog()}
    , listPresentations{presentationCatalog, runtime().library().changes()}
    , columnLayouts{runtime().library().changes()}
  {
  }

  rt::AppRuntime& LibraryControllerFixture::runtime() const noexcept
  {
    return runtimeOwnerPtr->runtime();
  }

  LibraryController LibraryControllerFixture::makeController()
  {
    return LibraryController{runtime().library(),
                             runtime().views(),
                             runtime().workspace(),
                             ao::test::englishMessageCatalog(),
                             listPresentations,
                             columnLayouts};
  }

  TrackId LibraryControllerFixture::addTrack(std::string_view title) const
  {
    return rt::test::addRuntimeTrack(*runtimeOwnerPtr, library::test::TrackSpec{.title = std::string{title}});
  }

  TrackId LibraryControllerFixture::addTrack(library::test::TrackSpec const& spec) const
  {
    return rt::test::addRuntimeTrack(*runtimeOwnerPtr, spec);
  }

  ListId LibraryControllerFixture::addList(std::string name) const
  {
    return ao::test::requireValue(rt::test::runRuntimeTask(
      runtime(), runtimeOwnerPtr->libraryCommands().createListAsync(rt::ListDraft{.name = std::move(name)})));
  }
} // namespace ao::tui::test
