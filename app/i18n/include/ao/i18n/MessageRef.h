// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <cstdint>
#include <utility>

namespace ao::i18n
{
  enum class SharedMessageId : std::uint16_t;
  enum class GtkMessageId : std::uint16_t;
  enum class TuiMessageId : std::uint16_t;
  enum class AppKitMessageId : std::uint16_t;
  enum class WinUiMessageId : std::uint16_t;

  class MessageRef final
  {
  public:
    enum class Domain : std::uint8_t
    {
      Shared,
      Gtk,
      Tui,
      AppKit,
      WinUi,
    };

    constexpr explicit(false) MessageRef(SharedMessageId id) noexcept
      : _domain{Domain::Shared}, _index{std::to_underlying(id)}
    {
    }

    constexpr explicit(false) MessageRef(GtkMessageId id) noexcept
      : _domain{Domain::Gtk}, _index{std::to_underlying(id)}
    {
    }

    constexpr explicit(false) MessageRef(TuiMessageId id) noexcept
      : _domain{Domain::Tui}, _index{std::to_underlying(id)}
    {
    }

    constexpr explicit(false) MessageRef(AppKitMessageId id) noexcept
      : _domain{Domain::AppKit}, _index{std::to_underlying(id)}
    {
    }

    constexpr explicit(false) MessageRef(WinUiMessageId id) noexcept
      : _domain{Domain::WinUi}, _index{std::to_underlying(id)}
    {
    }

    constexpr Domain domain() const noexcept { return _domain; }

    constexpr std::uint16_t localIndex() const noexcept { return _index; }

    bool operator==(MessageRef const&) const = default;

  private:
    Domain _domain;
    std::uint16_t _index;
  };
} // namespace ao::i18n
