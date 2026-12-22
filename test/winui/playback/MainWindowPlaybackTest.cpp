// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "playback/MainWindowPlayback.h"

#include "async/testing/ExecutorTestSupport.h"
#include "runtime/testing/PlaybackUiTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/audio/Transport.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>

#include <catch2/catch_test_macros.hpp>

namespace ao::winui::test
{
  TEST_CASE("MainWindowPlayback - routes transport commands without SMTC only while bound")
  {
    auto fixture = rt::test::PlaybackUiFixture{};
    fixture.makePlaybackReady();
    auto const trackId = fixture.addPlayableTrack("Frame transport track");
    auto& runtime = fixture.runtime();
    auto& playback = runtime.playback();
    auto actions =
      uimodel::PlaybackActions{playback, [&runtime] { return runtime.playSelectionInFocusedView().has_value(); }};
    actions.bindFocusedSelection(runtime.workspace(), runtime.views());
    REQUIRE(runtime.views().setSelection(fixture.viewId(), {trackId}));

    auto windowPlayback = MainWindowPlayback{};
    windowPlayback.bindCommands(actions);

    auto const beforePlay = playback.snapshot().transport.positionRevision;
    windowPlayback.playPause();
    REQUIRE(fixture.tryWaitForPlayback(trackId, beforePlay));
    REQUIRE(playback.snapshot().transport.transport == audio::Transport::Playing);

    windowPlayback.playPause();
    fixture.executor().drain();
    auto const paused = playback.snapshot();
    REQUIRE(paused.transport.transport == audio::Transport::Paused);
    CHECK(paused.transport.nowPlaying.trackId == trackId);

    // Keep the actions alive and actionable: a stale binding would resume or stop this subject.
    windowPlayback.unbind();
    REQUIRE(actions.isEnabled(uimodel::PlaybackCommand::PlayPause));
    windowPlayback.playPause();
    fixture.executor().drain();
    REQUIRE(playback.snapshot() == paused);

    REQUIRE(actions.isEnabled(uimodel::PlaybackCommand::Stop));
    windowPlayback.stop();
    fixture.executor().drain();
    REQUIRE(playback.snapshot() == paused);

    windowPlayback.bindCommands(actions);
    windowPlayback.stop();
    fixture.executor().drain();
    auto const& stopped = playback.snapshot().transport;
    CHECK(stopped.transport == audio::Transport::Idle);
    CHECK(stopped.nowPlaying.trackId == kInvalidTrackId);
  }
} // namespace ao::winui::test
