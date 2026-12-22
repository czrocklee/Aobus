// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/backend/detail/PipeWireRuntime.h"

extern "C"
{
#include <dbus/dbus.h>
#include <pipewire/pipewire.h>
#include <spa/utils/hook.h>
}

#include <cstdint>
#include <cstring>
#include <mutex>
#include <tuple>

namespace ao::audio::backend::detail
{
  namespace
  {
    struct PipeWireRuntimeState final
    {
      std::mutex mutex;
      std::uint32_t refCount = 0;
    };

    PipeWireRuntimeState& pipeWireRuntimeState()
    {
      static PipeWireRuntimeState state;
      return state;
    }
  } // namespace

  void SpaHookGuard::reset() noexcept
  {
    if (_hook.link.next != nullptr)
    {
      ::spa_hook_remove(&_hook);
    }

    std::memset(&_hook, 0, sizeof(_hook));
  }

  PwThreadLoopGuard::PwThreadLoopGuard(::pw_thread_loop* loop) noexcept
    : _loop{loop}
  {
    if (_loop != nullptr)
    {
      ::pw_thread_loop_lock(_loop);
    }
  }

  PwThreadLoopGuard::~PwThreadLoopGuard() noexcept
  {
    if (_loop != nullptr)
    {
      ::pw_thread_loop_unlock(_loop);
    }
  }

  PipeWireEnvironmentGuard::PipeWireEnvironmentGuard()
  {
    auto& state = pipeWireRuntimeState();
    auto const lock = std::scoped_lock{state.mutex};

    if (state.refCount == 0)
    {
      // Keep libdbus linked even with --as-needed: unloading PipeWire's RTKit and SPA
      // modules can otherwise orphan its globals (https://gitlab.freedesktop.org/dbus/dbus/-/issues/495).
      // If initialization fails, later libdbus operations that need a global lock retry it.
      std::ignore = ::dbus_threads_init_default();
      ::pw_init(nullptr, nullptr);
    }

    ++state.refCount;
  }

  PipeWireEnvironmentGuard::~PipeWireEnvironmentGuard() noexcept
  {
    auto& state = pipeWireRuntimeState();
    auto const lock = std::scoped_lock{state.mutex};
    --state.refCount;

    if (state.refCount == 0)
    {
      ::pw_deinit();
    }
  }
} // namespace ao::audio::backend::detail
