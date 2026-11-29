// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "playback/MainWindowPlayback.h"

#include "platform/SmtcBridge.h"
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>

#include <winrt/Microsoft.UI.Dispatching.h>

#include <memory>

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

  void MainWindowPlayback::bindSystemMediaControls(HWND window,
                                                   rt::PlaybackService& playback,
                                                   uimodel::PlaybackActions& actions,
                                                   rt::ResourceByteMemoryCache& resourceBytes,
                                                   async::Runtime& asyncRuntime)
  {
    _smtcPtr = std::make_unique<SmtcBridge>(window,
                                            winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread(),
                                            playback,
                                            actions,
                                            resourceBytes,
                                            asyncRuntime);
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
