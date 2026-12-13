// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "MainLoopWait.h"
#include "MainLoopWaitMacos.h"
#include "SystemMedia.h"
#include <ao/systemmedia/macos/MediaPlayerAdapter.h>

#include <memory>
#include <optional>
#include <utility>

namespace ao::tui
{
  namespace
  {
    class MacosSystemMedia final : public SystemMedia
    {
    public:
      explicit MacosSystemMedia(Services const& services)
        : _optAdapter{std::in_place, services.playback, services.actions, services.resourceBytes, services.executor}
      {
      }

      void retire() override { _optAdapter.reset(); }

    private:
      std::optional<systemmedia::MediaPlayerAdapter> _optAdapter;
    };
  } // namespace

  std::unique_ptr<MainLoopWait> createSystemMediaMainLoopWait(std::unique_ptr<MainLoopWait> waitPtr)
  {
    return createMainRunLoopWait(std::move(waitPtr));
  }

  std::unique_ptr<SystemMedia> startSystemMedia(SystemMedia::Services const& services)
  {
    return std::make_unique<MacosSystemMedia>(services);
  }
} // namespace ao::tui
