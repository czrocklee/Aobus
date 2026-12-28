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
  /// Preserve line breaks and quote lines with malformed UTF-8 or a NUL that would truncate GTK text.
  std::string diagnosticText(std::string_view text);
  std::string presetDiagnostic(i18n::MessageCatalog const& textCatalog,
                               std::string_view presetId,
                               std::string_view detail);

  /** Resolves built-in schema entry vocabulary while preserving unknown extension text. */
  std::string layoutEditorVocabularyText(i18n::MessageCatalog const& textCatalog, std::string_view sourceText);
} // namespace ao::gtk::layout::editor
