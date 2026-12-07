// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <span>
#include <string_view>

namespace ao::audio::test
{
  struct AudioFatalProbeExpectation final
  {
    std::string_view scenario;
    std::string_view category;
    std::string_view context;
  };

  std::span<AudioFatalProbeExpectation const> audioFatalProbeExpectations() noexcept;

  // CallbackFence open-precondition children: single-threaded public fence API, available on every host.
  std::span<AudioFatalProbeExpectation const> callbackFenceFatalProbeExpectations() noexcept;

#ifdef __APPLE__
  // Apple-only. The all-host runner iterates audioFatalProbeExpectations() only; CoreAudioBackendFatalProbeTest
  // drives this span through the same ao_audio_fatal_probe child entry.
  std::span<AudioFatalProbeExpectation const> coreAudioFatalProbeExpectations() noexcept;

  // Separate from the native reentry expectations: these children call CoreAudioRenderAdmission::open() only.
  std::span<AudioFatalProbeExpectation const> coreAudioRenderAdmissionFatalProbeExpectations() noexcept;

  // Device-free: the child overrides both constructor-injected operations, so no SDK call or device lookup happens.
  std::span<AudioFatalProbeExpectation const> coreAudioUnitRunFatalProbeExpectations() noexcept;

  // Device-free: each child leaves exactly one constructor-injected operation empty; the other keeps its SDK default
  // and is never invoked.
  std::span<AudioFatalProbeExpectation const> coreAudioUnitRunConstructorFatalProbeExpectations() noexcept;

  // Device-free: each child passes one empty unit operation to the four-argument constructor, which must abort
  // before Impl creates its control thread.
  std::span<AudioFatalProbeExpectation const> coreAudioBackendConstructorFatalProbeExpectations() noexcept;
#endif
} // namespace ao::audio::test
