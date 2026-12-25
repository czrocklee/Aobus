// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <string>
#include <string_view>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::gtk::layout::editor
{
  /** Resolves built-in schema entry vocabulary while preserving unknown extension text. */
  std::string layoutEditorVocabularyText(i18n::MessageCatalog const& textCatalog, std::string_view sourceText);
} // namespace ao::gtk::layout::editor
