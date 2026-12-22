// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "exported/./Value.h" // POSITIVE | declared include path 'exported/Value.h'

struct BeforeInclude
{};

#include "vector" // NEGATIVE

#include <exported/Value.h> // NEGATIVE
