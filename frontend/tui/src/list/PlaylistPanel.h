// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/common/MouseBindings.h"
#include <ao/CoreIds.h>
#include <ao/uimodel/library/track/ListMembershipChoices.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::tui
{
  enum class PlaylistPage : std::uint8_t
  {
    Choose,
    Confirm,
    Retry,
    Failed,
    Added,
    Saving,
  };

  enum class PlaylistRequest : std::uint8_t
  {
    None,
    Cancel,
    Choose,
    Create,
    Submit,
    Open,
  };

  struct PlaylistPanel final
  {
    PlaylistPage page = PlaylistPage::Choose;
    bool removing = false;
    bool shared = false;
    bool created = false;
    bool canOpen = false;
    std::size_t trackCount = 0;
    std::string selectionLabel{};
    std::string message{};
    std::vector<uimodel::ListMembershipChoice> choices{};
    std::size_t selected = 0;
    uimodel::WritableTagListTarget target{};

    struct TagPages final
    {
      std::int32_t terminalColumns = 0;
      std::int32_t terminalRows = 0;
      std::int32_t widest = 0;
      std::vector<std::string> lines{};
      std::size_t index = 0;
      std::size_t count = 1;
    };

    mutable TagPages tagPages{};
    mutable ftxui::Box bodyBox = kEmptyMouseBox;
    mutable std::int32_t requiredColumns = 0;
    mutable std::int32_t requiredRows = 0;
    mutable bool mouseReady = false;
    mutable MouseBindings bindings{};
    mutable ftxui::Box choiceBox = kEmptyMouseBox;
    mutable std::vector<ftxui::Box> choiceRows{};
    mutable std::vector<ListId> listsWithoutTagPreview{};
    mutable std::size_t firstVisible = 0;

    void show(PlaylistPage pageIn);
    PlaylistRequest handle(ftxui::Event const& event);
    ftxui::Element render(i18n::MessageCatalog const& catalog,
                          std::int32_t terminalColumns,
                          std::int32_t terminalRows) const;
  };
} // namespace ao::tui
