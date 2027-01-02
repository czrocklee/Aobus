// SPDX-License-Identifier: MIT

#pragma once

#include <ao/audio/Quality.h>
#include <ao/uimodel/playback/quality/AudioQualityFormatter.h>

#include <gtkmm/widget.h>

namespace ao::gtk
{
  char const* qualityCssClass(uimodel::AudioQualityCategory category) noexcept;
  char const* qualityCssClass(audio::Quality quality) noexcept;
  void clearQualityCssClasses(Gtk::Widget& widget);
} // namespace ao::gtk
