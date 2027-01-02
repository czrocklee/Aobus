// SPDX-License-Identifier: MIT

#pragma once

#include <ao/audio/Device.h>

namespace ao::rt
{
  class AppRuntime;
}

namespace ao::winui::test
{
  /// A discard route for real UI availability without an audio endpoint or playback.
  audio::Device silentAudioDevice();
  void registerSilentAudioProvider(rt::AppRuntime& runtime);
  void addSilentAudioOutput(rt::AppRuntime& runtime);
} // namespace ao::winui::test
