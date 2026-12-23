// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/MainLoopWait.h"
#include "tui/platform/SystemMedia.h"
#include "tui/platform/SystemMediaHostWindows.h"
#include <ao/Error.h>
#include <ao/rt/Log.h>
#include <ao/systemmedia/windows/SmtcBridge.h>
#include <ao/utility/ScopedRegistration.h>

#include <roapi.h>

#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <utility>

namespace ao::tui
{
  namespace
  {
    struct [[nodiscard]] SmtcSession final
    {
      // Members are destroyed in reverse declaration order: the bridge retires
      // SMTC first, then the host destroys the anchor window, and the apartment
      // uninitializes last.
      utility::ScopedRegistration apartment;
      std::optional<SystemMediaHost> optHost;
      std::unique_ptr<systemmedia::SmtcBridge> bridgePtr;
    };

    Result<std::unique_ptr<SmtcSession>> openSmtcSession(SystemMedia::Services const& services)
    {
      auto sessionPtr = std::make_unique<SmtcSession>();

      // A multithreaded apartment never waits for this thread to pump messages
      // between turns: SMTC raises button events on pool threads, and the bridge
      // hands them to the executor.
      if (auto const code = ::RoInitialize(RO_INIT_MULTITHREADED); FAILED(code))
      {
        return makeError(
          Error::Code::InitFailed,
          std::format("Windows media apartment initialization failed (0x{:08X})", static_cast<std::uint32_t>(code)));
      }

      sessionPtr->apartment = utility::ScopedRegistration{[] { ::RoUninitialize(); }};
      auto* const window = sessionPtr->optHost.emplace().window();

      if (window == nullptr)
      {
        return makeError(Error::Code::InitFailed, "Windows media host did not create a window");
      }

      auto bridgeRes = systemmedia::SmtcBridge::create(
        window, services.playback, services.actions, services.resourceBytes, services.runtime);

      if (!bridgeRes)
      {
        return std::unexpected{std::move(bridgeRes.error())};
      }

      sessionPtr->bridgePtr = std::move(*bridgeRes);
      return sessionPtr;
    }

    class WindowsSystemMedia final : public SystemMedia
    {
    public:
      explicit WindowsSystemMedia(std::unique_ptr<SmtcSession> sessionPtr)
        : _sessionPtr{std::move(sessionPtr)}
      {
      }

      void retire() override { _sessionPtr.reset(); }

    private:
      std::unique_ptr<SmtcSession> _sessionPtr;
    };
  } // namespace

  std::unique_ptr<MainLoopWait> createSystemMediaMainLoopWait(std::unique_ptr<MainLoopWait> waitPtr)
  {
    return waitPtr;
  }

  std::unique_ptr<SystemMedia> startSystemMedia(SystemMedia::Services const& services)
  {
    auto sessionRes = openSmtcSession(services);

    if (!sessionRes)
    {
      APP_LOG_WARN("TUI: system media controls unavailable: {}", sessionRes.error().message);
      return nullptr;
    }

    return std::make_unique<WindowsSystemMedia>(std::move(*sessionRes));
  }
} // namespace ao::tui
