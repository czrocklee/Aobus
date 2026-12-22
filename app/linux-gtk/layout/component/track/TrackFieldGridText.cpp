// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/layout/component/track/TrackFieldGridText.h"

#include <ao/rt/TrackField.h>
#include <ao/rt/projection/TrackDetailSnapshot.h>
#include <ao/uimodel/library/track/TrackAuthoring.h>

#include <glib.h>
#include <glibmm/miscutils.h>

#include <string>
#include <string_view>

namespace ao::gtk::layout::track_field_grid
{
  std::string validUtf8Text(std::string_view text)
  {
    if (text.empty())
    {
      return {};
    }

    if (::g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr) != 0)
    {
      return std::string{text};
    }

    auto const validPtr =
      Glib::make_unique_ptr_gfree(::g_utf8_make_valid(text.data(), static_cast<gssize>(text.size())));

    if (!validPtr)
    {
      return {};
    }

    return std::string{validPtr.get()};
  }

  bool isProtectedFieldEditValue(rt::TrackField field,
                                 rt::TrackDetailSnapshot const& snap,
                                 std::string_view newValue,
                                 std::string_view mixedText,
                                 bool requireMixedField)
  {
    return uimodel::isProtectedInlineEditText(field, snap, newValue, mixedText, requireMixedField);
  }
} // namespace ao::gtk::layout::track_field_grid
