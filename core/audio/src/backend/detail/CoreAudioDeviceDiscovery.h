// SPDX-License-Identifier: MIT

#pragma once

#include <ao/Error.h>
#include <ao/audio/Device.h>

#include <CoreAudio/AudioHardwareBase.h>

#include <string_view>
#include <vector>

namespace ao::audio::backend::detail
{
  std::vector<Device> orderCoreAudioDevices(std::vector<Device> devices, std::string_view defaultDeviceUid);

  std::vector<Device> enumerateCoreAudioOutputDevices();

  Result<::AudioObjectID> coreAudioOutputDeviceId(std::string_view deviceUid);
} // namespace ao::audio::backend::detail
