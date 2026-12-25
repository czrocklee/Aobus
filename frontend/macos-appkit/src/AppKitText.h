// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/i18n/MessageRef.h>

#import <Foundation/Foundation.h>

#include <initializer_list>
#include <string>
#include <string_view>

namespace ao::i18n
{
  struct MessageArgument;
  class MessageCatalog;
}

namespace ao::appkit
{
  NSString* nativeText(std::string_view text);
  // Stops at the first NUL and returns an empty string on conversion failure.
  // Do not use for lossless round trips or exact comparisons of editor text.
  std::string utf8(NSString* text);
  NSString* catalogText(i18n::MessageCatalog const& catalog, i18n::MessageRef message);
  NSString* catalogFormat(i18n::MessageCatalog const& catalog,
                          i18n::MessageRef message,
                          std::initializer_list<i18n::MessageArgument> arguments);
} // namespace ao::appkit
