// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "test/lint/scoped_main-group/WerrorReplay.h"

#include "detail/ReplayValue.h"

static_assert(ScopedReplayInputValue == 1);

#define REPLAY_ENTRY(value) static_assert(ScopedReplayInputValue == value);
#include "aobus-scoped-fixture/ReplayEntry.def"
#include "detail/ReplayEntry.def"
#undef REPLAY_ENTRY
