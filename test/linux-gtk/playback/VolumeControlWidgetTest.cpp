// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/playback/VolumeControlWidget.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include <ao/rt/playback/PlaybackService.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <glib-object.h>
#include <gtkmm/button.h>
#include <gtkmm/eventcontrollerscroll.h>
#include <gtkmm/image.h>
#include <gtkmm/window.h>

namespace ao::gtk::test
{
  TEST_CASE("VolumeControlWidget - renders model state into the button")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};

    auto& playback = fixture.runtime().playback();
    rt::test::addReadyAudioProvider(fixture.runtime());
    drainGtkEvents();
    playback.commands().setVolume(0.5F);

    auto control = VolumeControlWidget{playback, ao::test::englishMessageCatalog()};
    auto* btn = dynamic_cast<Gtk::Button*>(&control.widget());
    REQUIRE(btn != nullptr);
    auto* icon = dynamic_cast<Gtk::Image*>(btn->get_child());
    REQUIRE(icon != nullptr);

    auto window = Gtk::Window{};
    window.set_child(*btn);
    window.set_default_size(100, 20);
    window.present();

    drainGtkEvents();

    CHECK(btn->get_visible());
    CHECK(btn->get_tooltip_text() == "Volume: 50%");
    CHECK(hasAccessibleLabel(*btn, "Volume: 50%"));
    CHECK(icon->get_icon_name() == "audio-volume-medium-symbolic");

    playback.commands().setMuted(true);
    drainGtkEvents();

    CHECK(icon->get_icon_name() == "audio-volume-muted-symbolic");
    CHECK(btn->get_tooltip_text() == "Volume: 50% (Muted)");
    CHECK(hasAccessibleLabel(*btn, "Volume: 50% (Muted)"));

    playback.commands().setMuted(false);
    playback.commands().setVolume(0.25F);
    drainGtkEvents();

    CHECK(icon->get_icon_name() == "audio-volume-low-symbolic");
    CHECK(btn->get_tooltip_text() == "Volume: 25%");
    CHECK(hasAccessibleLabel(*btn, "Volume: 25%"));

    playback.commands().setVolume(1.0F);
    drainGtkEvents();

    CHECK(icon->get_icon_name() == "audio-volume-high-symbolic");
    CHECK(btn->get_tooltip_text() == "Volume: 100%");
    CHECK(hasAccessibleLabel(*btn, "Volume: 100%"));
  }

  TEST_CASE("VolumeControlWidget - vertical scroll adjusts volume by one scale step")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& playback = fixture.runtime().playback();
    rt::test::addReadyAudioProvider(fixture.runtime());
    playback.commands().setVolume(0.5F);

    auto control = VolumeControlWidget{playback, ao::test::englishMessageCatalog()};
    auto window = Gtk::Window{};
    window.set_child(control.widget());
    window.present();
    drainGtkEvents();

    auto const scrollPtr = findController<Gtk::EventControllerScroll>(control.widget());
    REQUIRE(scrollPtr != nullptr);
    gboolean handled = FALSE;
    ::g_signal_emit_by_name(scrollPtr->gobj(), "scroll", 0.0, 2.0, &handled);
    CHECK(handled);
    CHECK(playback.snapshot().transport.volume.level == Catch::Approx{0.48F});

    playback.commands().setMuted(true);
    ::g_signal_emit_by_name(scrollPtr->gobj(), "scroll", 0.0, -0.5, &handled);
    CHECK(playback.snapshot().transport.volume.level == Catch::Approx{0.50F});
    CHECK_FALSE(playback.snapshot().transport.volume.muted);

    ::g_signal_emit_by_name(scrollPtr->gobj(), "scroll", 0.0, 0.0, &handled);
    CHECK(playback.snapshot().transport.volume.level == Catch::Approx{0.52F});
  }

  TEST_CASE("VolumeControlWidget - exposes localized volume state")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& playback = fixture.runtime().playback();
    rt::test::addReadyAudioProvider(fixture.runtime());
    playback.commands().setVolume(0.5F);
    auto const catalog = ao::test::messageCatalog("de-DE");

    auto control = VolumeControlWidget{playback, catalog};
    auto* const button = dynamic_cast<Gtk::Button*>(&control.widget());
    REQUIRE(button != nullptr);
    CHECK(button->get_tooltip_text() == "Lautstärke: 50%");
    CHECK(hasAccessibleLabel(*button, "Lautstärke: 50%"));
  }
} // namespace ao::gtk::test
