// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "playback/MainWindowPlayback.h"

#include <ao/Error.h>
#include <ao/systemmedia/windows/SmtcBridge.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>

#include <expected>
#include <utility>

namespace ao::winui
{
  MainWindowPlayback::MainWindowPlayback() = default;
  MainWindowPlayback::~MainWindowPlayback()
  {
    unbind();
  }

  void MainWindowPlayback::bindCommands(uimodel::PlaybackActions& actions) noexcept
  {
    _actions = &actions;
  }

  Result<> MainWindowPlayback::bindSystemMediaControls(HWND window,
                                                       rt::PlaybackService& playback,
                                                       uimodel::PlaybackActions& actions,
                                                       rt::ResourceByteMemoryCache& resourceBytes,
                                                       async::Runtime& asyncRuntime)
  {
    auto bridgeRes = systemmedia::SmtcBridge::create(window, playback, actions, resourceBytes, asyncRuntime);

    if (!bridgeRes)
    {
      return std::unexpected{std::move(bridgeRes.error())};
    }

    _smtcPtr = std::move(*bridgeRes);
    return {};
  }

  void MainWindowPlayback::unbind() noexcept
  {
    _smtcPtr.reset();
    _actions = nullptr;
  }

  void MainWindowPlayback::playPause()
  {
    if (_actions != nullptr)
    {
      _actions->tryExecute(uimodel::PlaybackCommand::PlayPause);
    }
  }

  void MainWindowPlayback::stop()
  {
    if (_actions != nullptr)
    {
      _actions->tryExecute(uimodel::PlaybackCommand::Stop);
    }
  }
} // namespace ao::winui
