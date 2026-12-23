// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/list/QueryExpressionBox.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include <ao/rt/AppRuntime.h>

#include <catch2/catch_test_macros.hpp>
#include <gtkmm/window.h>

namespace ao::gtk::test
{
  // Wiring smoke only. Completion routing (text change -> provider -> popup) is
  // covered by EntryCompletionControllerTest; the completer logic by
  // CompletionServiceTest.
  TEST_CASE("QueryExpressionBox - wires the query entry into the box")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};

    auto window = Gtk::Window{};
    auto box = QueryExpressionBox{fixture.runtime().completion(), ao::test::englishMessageCatalog()};
    window.set_child(box);
    drainGtkEvents();

    auto& entry = box.entry();
    CHECK(entry.get_parent() == &box);
    CHECK(entry.get_hexpand());
    CHECK(hasCssClass(entry, "ao-query-expression-entry"));
  }
} // namespace ao::gtk::test
