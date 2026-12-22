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

enum class Entry
{
#define ENTRY(name) name,
#include "exported/Entries.def" // NEGATIVE
#undef ENTRY
};

#define ENTRY(name) constexpr auto k##name = Entry::name;
#include "exported/./Entries.def" // POSITIVE | declared include path 'exported/Entries.def'
#undef ENTRY

#include <array> // POSITIVE | after a C++ declaration
