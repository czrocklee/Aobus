// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <stop_token>
#include <utility>

namespace ao::audio
{
  // A polling receipt for one preparation, not a cancellation handle or a prepared commitment.
  class LookaheadAdmission final
  {
  public:
    LookaheadAdmission() = default;

    bool isPending() const noexcept { return _stopToken.stop_possible() && !_stopToken.stop_requested(); }

  private:
    friend class Player;

    explicit LookaheadAdmission(std::stop_token stopToken)
      : _stopToken{std::move(stopToken)}
    {
    }

    std::stop_token _stopToken;
  };
} // namespace ao::audio
