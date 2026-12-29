// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "async/testing/ExecutorTestSupport.h"
#include "runtime/playback/PlaybackTransport.h"
#include <ao/Error.h>
#include <ao/audio/RenderTarget.h>
#include <ao/rt/playback/PlaybackSnapshot.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <span>
#include <tuple>
#include <utility>

namespace ao::async
{
  class Executor;
  class Runtime;
}

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  class NotificationService;
}

namespace ao::rt::test
{
  PlaybackTransport makePlaybackTransport(async::Executor& executor,
                                          library::MusicLibrary const& library,
                                          NotificationService& notifications);

  PlaybackTransport makePlaybackTransport(async::Runtime& runtime,
                                          library::MusicLibrary const& library,
                                          NotificationService& notifications);

  template<typename ExecutorT, typename PositionRevisionFn>
  bool tryWaitForPlaybackSettlement(ExecutorT& executor,
                                    PlaybackPositionRevision const previousRevision,
                                    PositionRevisionFn positionRevision,
                                    std::chrono::milliseconds const timeout = std::chrono::seconds{10})
  {
    return executor.tryDrainUntil([&] { return positionRevision() != previousRevision; }, timeout);
  }

  template<typename ExecutorT, typename AdmissionFn, typename PositionRevisionFn>
  Result<> admitPlaybackAndWait(ExecutorT& executor,
                                AdmissionFn admit,
                                PositionRevisionFn positionRevision,
                                std::chrono::milliseconds const timeout = std::chrono::seconds{10})
  {
    auto const previousRevision = positionRevision();

    if (auto admittedRes = admit(); !admittedRes)
    {
      return admittedRes;
    }

    if (!tryWaitForPlaybackSettlement(executor, previousRevision, std::move(positionRevision), timeout))
    {
      return makeFailure(Error::Code::InvalidState, "Timed out waiting for playback settlement");
    }

    return {};
  }

  bool tryDriveRenderUntilTaskQueued(audio::RenderTarget& renderTarget,
                                     QueuedExecutor const& executor,
                                     std::span<std::byte> output,
                                     std::chrono::milliseconds timeout = std::chrono::seconds{10});

  template<typename Predicate>
  bool tryDriveRenderUntil(audio::RenderTarget& renderTarget,
                           QueuedExecutor& executor,
                           std::span<std::byte> output,
                           Predicate predicate,
                           std::chrono::milliseconds timeout = std::chrono::seconds{10})
  {
    auto const deadline = std::chrono::steady_clock::now() + timeout;

    while (!predicate())
    {
      executor.drain();

      if (predicate())
      {
        return true;
      }

      renderTarget.renderPcm(output);
      auto const now = std::chrono::steady_clock::now();

      if (now >= deadline)
      {
        return predicate();
      }

      auto const remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
      auto const pollInterval = std::min(remaining, std::chrono::milliseconds{1});
      std::ignore = executor.tryWaitUntilQueued(pollInterval);
    }

    return true;
  }
} // namespace ao::rt::test
