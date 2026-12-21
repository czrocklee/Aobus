// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/MainLoopWait.h"
#include "tui/platform/SystemMedia.h"
#include <ao/CoreIds.h>
#include <ao/systemmedia/linux/MprisArtUrlCache.h>
#include <ao/systemmedia/linux/MprisBridge.h>

#include <memory>
#include <utility>

namespace ao::tui
{
  namespace
  {
    class LinuxSystemMedia final : public SystemMedia
    {
    public:
      explicit LinuxSystemMedia(Services const& services)
        : _artCache{services.resourceBytes, services.runtime}
        , _bridge{
            services.executor,
            services.playback,
            services.actions,
            systemmedia::MprisBridge::Callbacks{
              .quit = services.requestGracefulExit,
              .requestArtUrl = [this](ResourceId const resourceId, systemmedia::MprisBridge::OnArtUrlReady onReady)
              { return _artCache.requestUrl(resourceId, std::move(onReady)); },
            },
            systemmedia::MprisBridgeOptions{
              .busName = "org.mpris.MediaPlayer2.aobus.tui",
              .identity = "Aobus TUI",
              .desktopEntry = "",
              .uniqueInstance = true,
            }}
      {
        _bridge.start();
      }

      void retire() override { _bridge.retire(); }

    private:
      // The bridge borrows the cache, so it is declared last and destroyed first.
      systemmedia::MprisArtUrlCache _artCache;
      systemmedia::MprisBridge _bridge;
    };
  } // namespace

  std::unique_ptr<MainLoopWait> createSystemMediaMainLoopWait(std::unique_ptr<MainLoopWait> waitPtr)
  {
    return waitPtr;
  }

  std::unique_ptr<SystemMedia> startSystemMedia(SystemMedia::Services const& services)
  {
    return std::make_unique<LinuxSystemMedia>(services);
  }
} // namespace ao::tui
