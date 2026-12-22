// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "exported/./Value.h"        // POSITIVE | declared include path 'exported/Value.h'
#include "exported/Detail.h"         // POSITIVE | declared include path 'api/Detail.h'
#include "exported/Value.h"          // NEGATIVE
#include "local/../exported/Value.h" // POSITIVE | declared include path 'exported/Value.h'
#include "local/Value.h"             // NEGATIVE

#include <exported/Value.h> // POSITIVE | should use quotes

#define VIA_MACRO "exported/./Value.h"
#include VIA_MACRO // NEGATIVE
#include "vector"  // POSITIVE | angle brackets
