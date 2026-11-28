// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tag/TagEditor.h"

#include "test/MessageCatalogTestSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/linux-gtk/GtkApplicationTestSupport.h"
#include "test/linux-gtk/GtkRuntimeTestSupport.h"
#include "test/linux-gtk/GtkWidgetTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ordering/TextOrderingPolicy.h>
#include <ao/utility/Raii.h>

#include <catch2/catch_test_macros.hpp>
#include <glib-object.h>
#include <gtk/gtk.h>
#include <gtkmm/button.h>
#include <gtkmm/entry.h>
#include <gtkmm/enums.h>
#include <gtkmm/label.h>
#include <gtkmm/widget.h>
#include <gtkmm/window.h>
#include <sigc++/scoped_connection.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::gtk::test
{
  namespace
  {
    // Counts the editor's direct chip children carrying the given CSS class. Chips are direct
    // children of the editor (the flow is hand-rolled, not a GtkFlowBox), so no cell wrapper.
    std::int32_t countChipsByClass(Gtk::Widget& container, std::string_view const className)
    {
      std::int32_t count = 0;

      for (auto* child = container.get_first_child(); child != nullptr; child = child->get_next_sibling())
      {
        if (child->has_css_class(Glib::ustring{std::string{className}}))
        {
          ++count;
        }
      }

      return count;
    }

    bool tryEmitWindowOutsideClick(Gtk::Window& window, double const x = 1.0, double const y = 1.0)
    {
      return tryEmitGesturePressed(window, 1, x, y);
    }

    // Returns the first suggested chip among the editor's direct children, if present.
    Gtk::Widget* firstSuggestedChip(Gtk::Widget& container)
    {
      for (auto* child = container.get_first_child(); child != nullptr; child = child->get_next_sibling())
      {
        if (child->has_css_class("ao-tag-chip-suggested"))
        {
          return child;
        }
      }

      return nullptr;
    }

    // Returns the current chip whose label matches `text`, searching the editor's direct children.
    Gtk::Widget* currentChipWithLabel(Gtk::Widget& container, std::string_view const text)
    {
      for (auto* child = container.get_first_child(); child != nullptr; child = child->get_next_sibling())
      {
        if (!child->has_css_class("ao-tag-chip-current"))
        {
          continue;
        }

        auto* const label = findWidgetByClass<Gtk::Label>(*child, "ao-tag-chip-label");

        if (label != nullptr && label->get_text().raw() == text)
        {
          return child;
        }
      }

      return nullptr;
    }

    class TestTextOrderingPolicy final : public rt::TextOrderingPolicy
    {
    public:
      Result<> makeSortKeyInto(std::string& output, std::string_view const text) const override
      {
        output = text == "ä" || text == "ABC" || text == "ＡＢＣ" ? "a" : std::string{text};
        return {};
      }
    };
  } // namespace

  TEST_CASE("TagEditor - locale adapter orders only equal-frequency tag suggestions")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    auto const selectedTrackId = addRuntimeTrack(fixture.owner(), library::test::TrackSpec{});
    auto policy = TestTextOrderingPolicy{};

    SECTION("Equal frequencies use locale keys")
    {
      addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"z"}});
      addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"ä"}});
      auto editor = TagEditor{ao::test::englishMessageCatalog(), &policy};
      editor.setup(runtime.library(), {selectedTrackId});

      CHECK(directChildLabelTextsByClass(editor, "ao-tag-chip-suggested") == std::vector<std::string>{"ä", "z"});
    }

    SECTION("Frequency rank remains primary")
    {
      addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"z"}});
      addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"z"}});
      addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"ä"}});
      auto editor = TagEditor{ao::test::englishMessageCatalog(), &policy};
      editor.setup(runtime.library(), {selectedTrackId});

      CHECK(directChildLabelTextsByClass(editor, "ao-tag-chip-suggested") == std::vector<std::string>{"z", "ä"});
    }

    SECTION("Equal locale keys use raw NFC bytes")
    {
      addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"ＡＢＣ"}});
      addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"ABC"}});
      auto editor = TagEditor{ao::test::englishMessageCatalog(), &policy};
      editor.setup(runtime.library(), {selectedTrackId});

      CHECK(directChildLabelTextsByClass(editor, "ao-tag-chip-suggested") == std::vector<std::string>{"ABC", "ＡＢＣ"});
    }
  }

  TEST_CASE("TagEditor - caps the ranked tag window before excluding current tags")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    auto const selectedTrackId = addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"Chosen"}});
    // The empty name ranks inside the cap but must not consume a suggestion slot.
    auto tags = std::vector<std::string>{"", "ä"};

    for (std::size_t index = 0; index < 49; ++index)
    {
      tags.push_back(std::format("tag{:02}", index));
    }

    addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = std::move(tags)});
    auto const checkWindow = [&](rt::TextOrderingPolicy const* policy,
                                 std::string_view const expectedFirst,
                                 std::string_view const expectedLast)
    {
      auto editor = TagEditor{ao::test::englishMessageCatalog(), policy};
      editor.setup(runtime.library(), {selectedTrackId});

      CHECK(directChildLabelTextsByClass(editor, "ao-tag-chip-current") == std::vector<std::string>{"Chosen"});
      auto const suggestions = directChildLabelTextsByClass(editor, "ao-tag-chip-suggested");
      REQUIRE(suggestions.size() == 49);
      CHECK(suggestions.front() == expectedFirst);
      CHECK(suggestions.back() == expectedLast);
    };

    SECTION("Without a locale policy, the cap takes the snapshot prefix")
    {
      checkWindow(nullptr, "tag00", "tag48");
    }

    SECTION("Locale rank can move a tag into the capped window")
    {
      auto const policy = TestTextOrderingPolicy{};
      checkWindow(&policy, "ä", "tag47");
    }
  }

  TEST_CASE("TagEditor - lays out tag chips across widths and themes")
  {
    constexpr auto kLongTag = "AnExtremelyLongTagNameForNarrowLayouts";
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();

    auto const trackId =
      addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"Rock", "90s", std::string{kLongTag}}});
    addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"Jazz"}});
    auto const emptyTrackId = addRuntimeTrack(fixture.owner(), library::test::TrackSpec{});

    auto editor = TagEditor{ao::test::englishMessageCatalog()};
    auto window = Gtk::Window{};
    window.set_child(editor);

    editor.setup(runtime.library(), {trackId});
    drainGtkEvents();

    SECTION("Minimum width stays compressible for detail pane resize")
    {
      std::int32_t minWidth = 0;
      std::int32_t natWidth = 0;
      std::int32_t minBaseline = -1;
      std::int32_t natBaseline = -1;
      editor.measure(Gtk::Orientation::HORIZONTAL, -1, minWidth, natWidth, minBaseline, natBaseline);

      CHECK(minWidth == 0);
      CHECK(natWidth > 66);

      std::int32_t minHeight = 0;
      std::int32_t natHeight = 0;
      editor.measure(Gtk::Orientation::VERTICAL, 66, minHeight, natHeight, minBaseline, natBaseline);
      editor.size_allocate(Gtk::Allocation{0, 0, 66, natHeight}, -1);

      CHECK(editor.get_width() == 66);
      CHECK(editor.get_overflow() == Gtk::Overflow::HIDDEN);
    }

    SECTION("Overall minimum height remains a lower bound after tags load")
    {
      auto measureMinimumHeight = [&](std::int32_t const width)
      {
        std::int32_t minimum = 0;
        std::int32_t natural = 0;
        std::int32_t minimumBaseline = -1;
        std::int32_t naturalBaseline = -1;
        editor.measure(Gtk::Orientation::VERTICAL, width, minimum, natural, minimumBaseline, naturalBaseline);
        return minimum;
      };

      auto const overallMinimum = measureMinimumHeight(-1);
      auto const narrowMinimum = measureMinimumHeight(262);
      auto const widerMinimum = measureMinimumHeight(300);
      CHECK(overallMinimum == 0);
      CHECK(overallMinimum <= narrowMinimum);
      CHECK(overallMinimum <= widerMinimum);
      CHECK(narrowMinimum > overallMinimum);
      CHECK(widerMinimum > overallMinimum);
    }

    SECTION("Current and suggested tags share the single flow")
    {
      CHECK(countChipsByClass(editor, "ao-tag-chip-current") == 3);
      CHECK(countChipsByClass(editor, "ao-tag-chip-suggested") == 1); // Jazz

      // The inline add trigger lives in the same flow as a trailing button.
      auto* const addButton = findWidgetByClass<Gtk::Button>(editor, "ao-tag-add-trigger");
      REQUIRE(addButton != nullptr);
      CHECK(addButton->get_label() == "Add…");
    }

    SECTION("Open add entry leaves the remaining suggested chip at its natural width")
    {
      // Regression: under GtkFlowBox the inline entry shared a grid column with a chip and inflated
      // it, so the lone suggested chip left after the current tags hide ballooned to the entry's
      // width. The custom flow layout sizes every child independently — the chip keeps its own
      // natural width.
      auto* const addButton = findWidgetByClass<Gtk::Button>(editor, "ao-tag-add-trigger");
      REQUIRE(addButton != nullptr);
      emitClicked(*addButton);
      drainGtkEvents();

      auto* const chip = firstSuggestedChip(editor); // only Jazz remains visible
      REQUIRE(chip != nullptr);

      std::int32_t chipMinW = 0;
      std::int32_t chipNatW = 0;
      std::int32_t b1 = -1;
      std::int32_t b2 = -1;
      chip->measure(Gtk::Orientation::HORIZONTAL, -1, chipMinW, chipNatW, b1, b2);

      std::int32_t edMinH = 0;
      std::int32_t edNatH = 0;
      editor.measure(Gtk::Orientation::VERTICAL, 280, edMinH, edNatH, b1, b2);
      editor.size_allocate(Gtk::Allocation{0, 0, 280, edNatH}, -1);

      // The chip stays at (or below) its own natural width; it is never inflated to share the
      // entry's width the way a GtkFlowBox grid column would. The old bug ballooned it to ~198.
      constexpr std::int32_t kSlack = 2;
      CHECK(chip->get_width() <= chipNatW + kSlack);
    }

    SECTION("Suggested chips in a wrapped flow each keep their own natural width")
    {
      // Reproduces the all-suggestions layout (a track with no current tags). Under GtkFlowBox a
      // narrow chip that shared a grid column with a wide chip in another row inherited the wide
      // width; the custom flow sizes every child independently, regardless of row.
      editor.setup(runtime.library(), {emptyTrackId});
      drainGtkEvents();

      CHECK(countChipsByClass(editor, "ao-tag-chip-current") == 0);
      CHECK(countChipsByClass(editor, "ao-tag-chip-suggested") >= 3);

      std::int32_t edMinH = 0;
      std::int32_t edNatH = 0;
      std::int32_t b1 = -1;
      std::int32_t b2 = -1;
      constexpr std::int32_t kPaneWidth = 180; // narrow enough to wrap onto several rows
      editor.measure(Gtk::Orientation::VERTICAL, kPaneWidth, edMinH, edNatH, b1, b2);
      editor.size_allocate(Gtk::Allocation{0, 0, kPaneWidth, edNatH}, -1);

      std::int32_t checked = 0;

      for (auto* child = editor.get_first_child(); child != nullptr; child = child->get_next_sibling())
      {
        if (!child->has_css_class("ao-tag-chip-suggested"))
        {
          continue;
        }

        std::int32_t cMin = 0;
        std::int32_t cNat = 0;
        child->measure(Gtk::Orientation::HORIZONTAL, -1, cMin, cNat, b1, b2);

        // No chip may be inflated past its own natural width by a column-sharing neighbour.
        CHECK(child->get_width() <= cNat + 2);
        ++checked;
      }

      CHECK(checked >= 3);
    }

    SECTION("Modern theme spaces chips further apart than classic")
    {
      // The inter-chip flow gap is theme-aware (dense classic vs. airy modern). The theme class
      // lives on the toplevel window and is read via the editor's root, so toggling it on the window
      // must widen the single-row natural width by the current gap delta on every seam.
      // This fixture changes root classes without loading per-theme CSS, so chip widths stay fixed.
      auto countVisibleChildren = [&]
      {
        std::int32_t n = 0;

        for (auto* c = editor.get_first_child(); c != nullptr; c = c->get_next_sibling())
        {
          if (c->get_visible())
          {
            ++n;
          }
        }

        return n;
      };

      std::int32_t minW = 0;
      std::int32_t classicNat = 0;
      std::int32_t b1 = -1;
      std::int32_t b2 = -1;
      editor.measure(Gtk::Orientation::HORIZONTAL, -1, minW, classicNat, b1, b2);

      auto const seams = countVisibleChildren() - 1;
      CHECK(seams >= 1);

      window.add_css_class("ao-theme-modern");
      editor.queue_resize(); // invalidate the cached measurement so the new gap is recomputed
      drainGtkEvents();

      std::int32_t modernNat = 0;
      editor.measure(Gtk::Orientation::HORIZONTAL, -1, minW, modernNat, b1, b2);

      // Preserve the original Classic 4 -> Modern 8 geometry witness at every seam.
      constexpr std::int32_t kGapDelta = 4;
      CHECK(modernNat == classicNat + (seams * kGapDelta));

      window.remove_css_class("ao-theme-modern");
    }

    window.unset_child();
  }

  TEST_CASE("TagEditor - empty and literal tags retain distinct identities when removed and restored")
  {
    constexpr auto kEmptyLabel = R"(#"")";
    constexpr auto kLiteralTag = kEmptyLabel; // This stored name looks like the empty tag's label.
    constexpr auto kLiteralLabel = R"(#"#\"\"")";
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const& reads = fixture.runtime().library();
    auto const tagged = addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"", kLiteralTag}});
    auto const untagged = addRuntimeTrack(fixture.owner(), library::test::TrackSpec{});
    auto editor = TagEditor{ao::test::englishMessageCatalog()};
    editor.setup(reads, {tagged});

    REQUIRE(currentChipWithLabel(editor, kEmptyLabel) != nullptr);
    REQUIRE(currentChipWithLabel(editor, kLiteralLabel) != nullptr);
    auto added = std::vector<std::string>{};
    auto removed = std::vector<std::string>{};
    auto connection = sigc::scoped_connection{editor.signalTagsChanged().connect(
      [&](std::span<std::string const> additions, std::span<std::string const> removals)
      {
        added.assign(additions.begin(), additions.end());
        removed.assign(removals.begin(), removals.end());
      })};

    auto const removeAndRestore = [&](std::string const& tag, std::string_view label, std::string_view otherLabel)
    {
      auto* const chip = currentChipWithLabel(editor, label);
      REQUIRE(chip != nullptr);
      auto* const remove = findWidgetByClass<Gtk::Button>(*chip, "ao-tag-chip-remove");
      REQUIRE(remove != nullptr);
      bool removeSawChip = false;
      auto removeConnection = sigc::scoped_connection{
        remove->signal_clicked().connect([&] { removeSawChip = currentChipWithLabel(editor, label) != nullptr; })};
      emitClicked(*remove);
      CHECK(removeSawChip);
      CHECK(added.empty());
      CHECK(removed == std::vector<std::string>{tag});
      drainGtkEvents();
      CHECK(currentChipWithLabel(editor, label) == nullptr);
      CHECK(currentChipWithLabel(editor, otherLabel) != nullptr);
      REQUIRE(directChildLabelTextsByClass(editor, "ao-tag-chip-suggested") ==
              std::vector<std::string>{std::string{label}});

      auto* const restore = findWidgetByClass<Gtk::Button>(editor, "ao-tag-chip-suggested");
      REQUIRE(restore != nullptr);
      bool restoreSawChip = false;
      auto restoreConnection = sigc::scoped_connection{
        restore->signal_clicked().connect([&] { restoreSawChip = firstSuggestedChip(editor) != nullptr; })};
      emitClicked(*restore);
      CHECK(restoreSawChip);
      CHECK(added == std::vector<std::string>{tag});
      CHECK(removed.empty());
      drainGtkEvents();
      CHECK(currentChipWithLabel(editor, label) != nullptr);
      CHECK(currentChipWithLabel(editor, otherLabel) != nullptr);
      CHECK(firstSuggestedChip(editor) == nullptr);
    };

    SECTION("The empty chip emits an empty stored name")
    {
      removeAndRestore("", kEmptyLabel, kLiteralLabel);
    }

    SECTION("The escaped chip emits the literal stored name")
    {
      removeAndRestore(kLiteralTag, kLiteralLabel, kEmptyLabel);
    }

    editor.setup(reads, {untagged});
    CHECK(directChildLabelTextsByClass(editor, "ao-tag-chip-suggested") == std::vector<std::string>{kLiteralLabel});
  }

  TEST_CASE("TagEditor - reentrant selection refresh does not retire a dispatching chip")
  {
    constexpr auto kPriorTag = "Rock";
    constexpr auto kRemovedTag = "AnExtremelyLongTagNameForReentrantSelectionRefresh";
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const& reads = fixture.runtime().library();
    auto const first =
      addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {kPriorTag, kRemovedTag, "Jazz"}});
    auto const replacement = addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"Blues"}});
    auto editor = TagEditor{ao::test::englishMessageCatalog()};
    editor.setup(reads, {first});

    auto const tryClickRemove = [&](std::string_view const label)
    {
      auto* const chip = currentChipWithLabel(editor, label);
      auto* const remove = chip == nullptr ? nullptr : findWidgetByClass<Gtk::Button>(*chip, "ao-tag-chip-remove");

      if (remove == nullptr)
      {
        return false;
      }

      // Keep the chip and its member button alive even if a regression detaches it during dispatch.
      auto const retainedChipPtr = utility::makeUniquePtr<::g_object_unref>(g_object_ref(chip->gobj()));
      emitClicked(*remove);
      return true;
    };

    bool refreshOnNextEdit = false;
    bool staleClickAttempted = false;
    auto refreshConnection = sigc::scoped_connection{editor.signalTagsChanged().connect(
      [&](std::span<std::string const>, std::span<std::string const>)
      {
        if (!refreshOnNextEdit)
        {
          return;
        }

        refreshOnNextEdit = false;
        auto* const dispatchingChip = currentChipWithLabel(editor, kRemovedTag);
        editor.setup(reads, {replacement});
        drainGtkEvents();
        bool const stillAttached =
          dispatchingChip != nullptr && currentChipWithLabel(editor, kRemovedTag) == dispatchingChip;
        CHECK(stillAttached);

        // Old chips are still mounted for dispatch safety but can no longer edit the selection.
        if (stillAttached)
        {
          staleClickAttempted = tryClickRemove("Jazz");
        }
      })};
    auto removals = std::vector<std::vector<std::string>>{};
    auto observerConnection = sigc::scoped_connection{editor.signalTagsChanged().connect(
      [&](std::span<std::string const> adds, std::span<std::string const> removes)
      {
        CHECK(adds.empty());
        removals.emplace_back(removes.begin(), removes.end());
      })};

    REQUIRE(tryClickRemove(kPriorTag));
    REQUIRE(removals == std::vector<std::vector<std::string>>{{kPriorTag}});
    REQUIRE(currentChipWithLabel(editor, kPriorTag) != nullptr);

    // The first edit has queued an idle; the second edit's listener pumps the main context.
    refreshOnNextEdit = true;
    REQUIRE(tryClickRemove(kRemovedTag));
    CHECK(staleClickAttempted);
    CHECK(removals == std::vector<std::vector<std::string>>{{kPriorTag}, {kPriorTag, kRemovedTag}});
    drainGtkEvents();
    CHECK(directChildLabelTextsByClass(editor, "ao-tag-chip-current") == std::vector<std::string>{"Blues"});
  }

  TEST_CASE("TagEditor - applies the latest selection requested during chip filtering")
  {
    constexpr auto kDraftTag = "Draft";
    constexpr auto kLastTag = R"(#"")";
    constexpr auto kLastLabel = R"(#"#\"\"")";
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const& reads = fixture.runtime().library();
    auto const original = addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"Rock"}});
    auto const intermediate = addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"Blues"}});
    auto const latest = addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {kLastTag}});
    auto editor = TagEditor{ao::test::englishMessageCatalog()};
    auto host = GtkWindowFixture{};
    host.mount(editor);
    editor.setup(reads, {original});

    auto* const add = findWidgetByClass<Gtk::Button>(editor, "ao-tag-add-trigger");
    auto* const entry = findWidgetByClass<Gtk::Entry>(editor, "ao-tags-entry");
    REQUIRE(add != nullptr);
    REQUIRE(entry != nullptr);
    emitClicked(*add);
    REQUIRE(entry->get_visible());
    entry->set_text(kDraftTag);
    emitActivate(*entry);
    REQUIRE(currentChipWithLabel(editor, kDraftTag) == nullptr);

    struct HideObserver final
    {
      TagEditor& editor;
      rt::Library const& reads;
      TrackId intermediate;
      TrackId latest;
      std::string_view draftTag;
      bool refreshed = false;
    };
    auto observer = HideObserver{editor, reads, intermediate, latest, kDraftTag};
    // The draft chip is created and hidden within one idle, so there is no existing widget to
    // connect to. Scope the public hide hook to that exact chip and one event drain.
    auto const hideSignal = ::g_signal_lookup("hide", GTK_TYPE_WIDGET);
    REQUIRE(hideSignal != 0);
    auto const onHide = +[](::GSignalInvocationHint*, guint, ::GValue const* values, gpointer data) -> gboolean
    {
      auto& state = *static_cast<HideObserver*>(data);
      auto* const emitter = GTK_WIDGET(::g_value_get_object(values));

      if (!state.refreshed && ::gtk_widget_get_parent(emitter) == state.editor.gobj())
      {
        auto const* const draft = currentChipWithLabel(state.editor, state.draftTag);

        if (draft != nullptr && GTK_WIDGET(draft->gobj()) == emitter)
        {
          state.refreshed = true;
          state.editor.setup(state.reads, {state.intermediate});
          state.editor.setup(state.reads, {state.latest});
          return FALSE; // Revoke this one-shot hook once the requests have been made.
        }
      }

      return TRUE;
    };
    auto const hook = ::g_signal_add_emission_hook(hideSignal, 0, onHide, &observer, nullptr);
    REQUIRE(hook != 0);
    drainGtkEvents();

    if (!observer.refreshed)
    {
      ::g_signal_remove_emission_hook(hideSignal, hook);
    }

    REQUIRE(observer.refreshed);
    REQUIRE(entry->get_visible());
    REQUIRE(tryEmitWindowOutsideClick(host.window()));
    drainGtkEvents();
    REQUIRE_FALSE(entry->get_visible());
    REQUIRE(directChildLabelTextsByClass(editor, "ao-tag-chip-current") == std::vector<std::string>{kLastLabel});

    auto* const chip = currentChipWithLabel(editor, kLastLabel);
    REQUIRE(chip != nullptr);
    REQUIRE(chip->get_visible());
    auto* const remove = findWidgetByClass<Gtk::Button>(*chip, "ao-tag-chip-remove");
    REQUIRE(remove != nullptr);
    auto removals = std::vector<std::vector<std::string>>{};
    auto connection = sigc::scoped_connection{editor.signalTagsChanged().connect(
      [&](std::span<std::string const> adds, std::span<std::string const> removes)
      {
        CHECK(adds.empty());
        removals.emplace_back(removes.begin(), removes.end());
      })};
    emitClicked(*remove);
    CHECK(removals == std::vector<std::vector<std::string>>{{kLastTag}});
    drainGtkEvents();
    CHECK(currentChipWithLabel(editor, kLastLabel) == nullptr);
  }

  TEST_CASE("TagEditor - destruction cancels a pending chip rebuild and revokes the retained chip")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const& reads = fixture.runtime().library();
    auto const selected = addRuntimeTrack(fixture.owner(), library::test::TrackSpec{});
    addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"Jazz"}});
    auto editorPtr = std::make_unique<TagEditor>(ao::test::englishMessageCatalog());
    editorPtr->setup(reads, {selected});

    auto* const chip = findWidgetByClass<Gtk::Button>(*editorPtr, "ao-tag-chip-suggested");
    REQUIRE(chip != nullptr);
    auto const retainedChipPtr = utility::makeUniquePtr<::g_object_unref>(g_object_ref(chip->gobj()));
    auto* const retainedWidget = GTK_WIDGET(retainedChipPtr.get());
    std::size_t emissions = 0;
    auto connection = sigc::scoped_connection{editorPtr->signalTagsChanged().connect(
      [&](std::span<std::string const>, std::span<std::string const>) { ++emissions; })};

    emitClicked(*chip);
    CHECK(emissions == 1);
    CHECK(::gtk_widget_get_parent(retainedWidget) == editorPtr->gobj());

    editorPtr.reset();
    CHECK(::gtk_widget_get_parent(retainedWidget) == nullptr);
    ::g_signal_emit_by_name(retainedChipPtr.get(), "clicked");
    drainGtkEvents();
    CHECK(emissions == 1);
  }

  TEST_CASE("TagEditor - routes tag draft interactions")
  {
    constexpr auto kLongTag = "AnExtremelyLongTagNameForNarrowLayouts";
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();

    auto const trackId =
      addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"Rock", "90s", std::string{kLongTag}}});
    addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.tags = {"Jazz"}});

    auto editor = TagEditor{ao::test::englishMessageCatalog()};
    auto window = Gtk::Window{};
    window.set_child(editor);

    editor.setup(runtime.library(), {trackId});
    drainGtkEvents();

    using TagChange = std::pair<std::vector<std::string>, std::vector<std::string>>;
    auto tagChanges = std::vector<TagChange>{};
    auto tagChangesConnection = sigc::scoped_connection{editor.signalTagsChanged().connect(
      [&tagChanges](std::span<std::string const> adds, std::span<std::string const> removes)
      {
        tagChanges.emplace_back(
          std::vector<std::string>{adds.begin(), adds.end()}, std::vector<std::string>{removes.begin(), removes.end()});
      })};

    SECTION("Clicking a suggested tag promotes it to a current chip")
    {
      auto* suggested = findWidgetByClass<Gtk::Button>(editor, "ao-tag-chip-suggested");
      REQUIRE(suggested != nullptr);

      emitClicked(*suggested);
      drainGtkEvents();

      CHECK(countChipsByClass(editor, "ao-tag-chip-current") == 4);
      CHECK(countChipsByClass(editor, "ao-tag-chip-suggested") == 0);
      REQUIRE(tagChanges.size() == 1);
      CHECK((tagChanges[0] == TagChange{{"Jazz"}, {}}));
    }

    SECTION("Rapid chip clicks accumulate distinct edits before the next render")
    {
      auto* const rock = currentChipWithLabel(editor, "Rock");
      auto* const nineties = currentChipWithLabel(editor, "90s");
      REQUIRE(rock != nullptr);
      REQUIRE(nineties != nullptr);
      auto* const removeRock = findWidgetByClass<Gtk::Button>(*rock, "ao-tag-chip-remove");
      auto* const removeNineties = findWidgetByClass<Gtk::Button>(*nineties, "ao-tag-chip-remove");
      REQUIRE(removeRock != nullptr);
      REQUIRE(removeNineties != nullptr);

      emitClicked(*removeRock);
      REQUIRE(currentChipWithLabel(editor, "Rock") == rock);
      emitClicked(*removeRock);
      emitClicked(*removeNineties);

      REQUIRE(tagChanges.size() == 2);
      CHECK((tagChanges[0] == TagChange{{}, {"Rock"}}));
      CHECK((tagChanges[1] == TagChange{{}, {"Rock", "90s"}}));
      drainGtkEvents();
      CHECK(directChildLabelTextsByClass(editor, "ao-tag-chip-current") == std::vector<std::string>{kLongTag});
    }

    SECTION("Add trigger expands inline and submits tag names")
    {
      auto* const addButton = findWidgetByClass<Gtk::Button>(editor, "ao-tag-add-trigger");
      auto* const entry = findWidgetByClass<Gtk::Entry>(editor, "ao-tags-entry");
      REQUIRE(addButton != nullptr);
      REQUIRE(entry != nullptr);
      CHECK_FALSE(entry->get_visible());

      emitClicked(*addButton);
      drainGtkEvents();
      CHECK(entry->get_visible());

      entry->set_text("Funk");
      emitActivate(*entry);
      drainGtkEvents();

      CHECK(countChipsByClass(editor, "ao-tag-chip-current") == 4);
      CHECK(entry->get_text().empty()); // cleared for rapid successive adds
      CHECK(entry->get_visible());      // stays open
      REQUIRE(tagChanges.size() == 1);
      CHECK((tagChanges[0] == TagChange{{"Funk"}, {}}));

      std::int32_t position = 0;
      entry->insert_text("123 Mix", -1, position);
      CHECK(entry->get_text() == "123 Mix");

      emitActivate(*entry);
      drainGtkEvents();

      CHECK(countChipsByClass(editor, "ao-tag-chip-current") == 5);
      CHECK(currentChipWithLabel(editor, "123 Mix") != nullptr);
      CHECK(entry->get_text().empty());
      CHECK(entry->get_visible());
      REQUIRE(tagChanges.size() == 2);
      CHECK((tagChanges[1] == TagChange{{"Funk", "123 Mix"}, {}}));
    }

    SECTION("Clicking outside the open entry dismisses it without committing")
    {
      auto* const addButton = findWidgetByClass<Gtk::Button>(editor, "ao-tag-add-trigger");
      auto* const entry = findWidgetByClass<Gtk::Entry>(editor, "ao-tags-entry");
      REQUIRE(addButton != nullptr);
      REQUIRE(entry != nullptr);

      emitClicked(*addButton);
      drainGtkEvents();
      REQUIRE(entry->get_visible());

      entry->set_text("Funk"); // pending text must be discarded, never committed on an outside click
      drainGtkEvents();

      // Direct GestureClick emission proves the installed outside-press binding,
      // not native GDK delivery or gesture arbitration.
      REQUIRE(tryEmitWindowOutsideClick(window));
      drainGtkEvents();

      CHECK_FALSE(entry->get_visible());
      CHECK(addButton->get_visible());
      CHECK(countChipsByClass(editor, "ao-tag-chip-current") == 3); // nothing added
      CHECK(tagChanges.empty());
    }

    SECTION("Opening the add entry hides current tags and dismissing restores them")
    {
      auto* const addButton = findWidgetByClass<Gtk::Button>(editor, "ao-tag-add-trigger");
      REQUIRE(addButton != nullptr);

      auto* const rockChip = currentChipWithLabel(editor, "Rock");
      REQUIRE(rockChip != nullptr);
      CHECK(rockChip->get_visible()); // shown in the default browse view

      emitClicked(*addButton);
      drainGtkEvents();
      CHECK_FALSE(rockChip->get_visible()); // hidden while adding/searching

      REQUIRE(tryEmitWindowOutsideClick(window));
      drainGtkEvents();
      CHECK(rockChip->get_visible()); // restored once the entry is dismissed
    }

    SECTION("Typing in the add entry filters the suggested chips")
    {
      auto* const addButton = findWidgetByClass<Gtk::Button>(editor, "ao-tag-add-trigger");
      auto* const entry = findWidgetByClass<Gtk::Entry>(editor, "ao-tags-entry");
      REQUIRE(addButton != nullptr);
      REQUIRE(entry != nullptr);

      emitClicked(*addButton);
      drainGtkEvents();

      auto* const jazz = firstSuggestedChip(editor); // only Jazz is suggested
      REQUIRE(jazz != nullptr);

      entry->set_text("xyz"); // matches nothing
      drainGtkEvents();
      CHECK_FALSE(jazz->get_visible());

      entry->set_text("ja"); // matches Jazz
      drainGtkEvents();
      CHECK(jazz->get_visible());
    }

    SECTION("Long current tag keeps a usable remove button when narrow")
    {
      auto* const longChip = currentChipWithLabel(editor, kLongTag);
      REQUIRE(longChip != nullptr);

      auto* const removeButton = findWidgetByClass<Gtk::Button>(*longChip, "ao-tag-chip-remove");
      REQUIRE(removeButton != nullptr);

      std::int32_t minWidth = 0;
      std::int32_t natWidth = 0;
      std::int32_t minHeight = 0;
      std::int32_t natHeight = 0;
      std::int32_t minBaseline = -1;
      std::int32_t natBaseline = -1;
      longChip->measure(Gtk::Orientation::HORIZONTAL, -1, minWidth, natWidth, minBaseline, natBaseline);
      longChip->measure(Gtk::Orientation::VERTICAL, minWidth, minHeight, natHeight, minBaseline, natBaseline);
      longChip->size_allocate(Gtk::Allocation{0, 0, minWidth, natHeight}, -1);

      CHECK(minWidth >= 20);
      CHECK(natWidth > minWidth);
      CHECK(removeButton->get_width() >= 20);

      emitClicked(*removeButton);
      drainGtkEvents();

      CHECK(countChipsByClass(editor, "ao-tag-chip-current") == 2);
      REQUIRE(tagChanges.size() == 1);
      CHECK((tagChanges[0] == TagChange{{}, {kLongTag}}));
    }

    window.unset_child();
  }
} // namespace ao::gtk::test
