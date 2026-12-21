// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/MainLoopWaitMacos.h"

#include "tui/platform/MainLoopWait.h"
#include <ao/Contract.h>

#include <CoreFoundation/CFBase.h>
#include <CoreFoundation/CFRunLoop.h>

#include <memory>
#include <tuple>
#include <utility>

namespace ao::tui
{
  namespace
  {
    class MainRunLoopWait final : public MainLoopWait
    {
    public:
      explicit MainRunLoopWait(std::unique_ptr<MainLoopWait> waitPtr)
        : _innerPtr{std::move(waitPtr)}
      {
        AO_EXPECTS(_innerPtr != nullptr, "the main run-loop wait needs an inner wait");
        AO_EXPECTS(::CFRunLoopGetCurrent() == ::CFRunLoopGetMain(), "the main run loop is serviced on the main thread");
      }

      void wake() noexcept override { _innerPtr->wake(); }

      Outcome waitUntil(Clock::time_point const earliestTime, Clock::time_point const deadline) override
      {
        auto const outcome = _innerPtr->waitUntil(earliestTime, deadline);

        @autoreleasepool
        {
          // The main dispatch queue's port keeps the default mode non-empty, so a
          // zero-second run still makes one pass and drains queued main-queue work.
          std::ignore = ::CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, Boolean{0});
        }

        return outcome;
      }

    private:
      std::unique_ptr<MainLoopWait> _innerPtr;
    };
  } // namespace

  std::unique_ptr<MainLoopWait> createMainRunLoopWait(std::unique_ptr<MainLoopWait> waitPtr)
  {
    return std::make_unique<MainRunLoopWait>(std::move(waitPtr));
  }
} // namespace ao::tui
