// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

extern "C"
{
#include <alsa/asoundlib.h>
}

#include <cstdint>
#include <optional>

namespace ao::audio::backend::detail::test
{
  // Record and refuse playback opens during the scripted scan.
  bool tryRecordScriptedScanPcmOpen(char const* name);

  // Dispatch from the control wraps shared by this native test executable.
  std::optional<::snd_ctl_type_t> readScriptedScanControlType(::snd_ctl_t const* ctl);
  bool tryReadScriptedScanCardInfo(::snd_ctl_t const* ctl, ::snd_ctl_card_info_t const* info);
  std::optional<std::int32_t> readScriptedScanCardNumber(::snd_ctl_card_info_t const* info);
} // namespace ao::audio::backend::detail::test
