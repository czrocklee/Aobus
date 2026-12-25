// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/test/support/RenderTestSupport.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/common/TextCell.h"
#include "tui/input/Keymap.h"
#include "tui/status/StatusBar.h"
#include "tui/test/support/KeymapTestSupport.h"

#include <catch2/catch_test_macros.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/pixel.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ao::tui::test
{
  std::string stripAnsi(std::string_view const text)
  {
    auto result = std::string{};
    result.reserve(text.size());

    for (std::size_t index = 0; index < text.size(); ++index)
    {
      if (text[index] != '\x1B')
      {
        result.push_back(text[index]);
        continue;
      }

      ++index;

      while (index < text.size() && std::isalpha(static_cast<unsigned char>(text[index])) == 0 && text[index] != '\\')
      {
        ++index;
      }
    }

    return result;
  }

  RenderedElement renderElement(ftxui::Element elementPtr, std::int32_t const width, std::int32_t const height)
  {
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(width), ftxui::Dimension::Fixed(height));
    ftxui::Render(screen, elementPtr);
    auto text = stripAnsi(screen.ToString());
    return RenderedElement{.screen = std::move(screen), .text = std::move(text)};
  }

  RenderedElement renderElementFit(ftxui::Element elementPtr, std::int32_t const width)
  {
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(width), ftxui::Dimension::Fit(elementPtr));
    ftxui::Render(screen, elementPtr);
    auto text = stripAnsi(screen.ToString());
    return RenderedElement{.screen = std::move(screen), .text = std::move(text)};
  }

  RenderedElement renderElement(ftxui::Element elementPtr, std::int32_t const width)
  {
    return renderElementFit(std::move(elementPtr), width);
  }

  std::string renderText(ftxui::Element elementPtr, std::int32_t const width)
  {
    return renderElementFit(std::move(elementPtr), width).text;
  }

  RenderedElement renderBesideWorkspace(ftxui::Element panePtr,
                                        ftxui::Box& paneBox,
                                        std::int32_t const terminalColumns,
                                        std::int32_t const terminalRows)
  {
    return renderElement(ftxui::hbox({ftxui::filler() | ftxui::flex, std::move(panePtr) | ftxui::reflect(paneBox)}),
                         terminalColumns,
                         terminalRows);
  }

  ftxui::Element statusBar(StatusBarViewState const& state, KeymapPlan const& keymapPlan)
  {
    return ao::tui::statusBar(ao::test::englishMessageCatalog(), state, keymapPlan);
  }

  ftxui::Element statusBar(StatusBarViewState const& state)
  {
    return statusBar(state, defaultKeymapPlan());
  }

  std::int32_t boxColumns(ftxui::Box const& box)
  {
    return box.x_max - box.x_min + 1;
  }

  std::int32_t boxRows(ftxui::Box const& box)
  {
    return box.y_max - box.y_min + 1;
  }

  std::optional<std::int32_t> textColumn(std::string_view const rendered, std::string_view const text)
  {
    auto const position = rendered.find(text);

    if (position == std::string_view::npos)
    {
      return std::nullopt;
    }

    auto const previousNewline = rendered.rfind('\n', position);
    auto const lineStart = previousNewline == std::string_view::npos ? 0 : previousNewline + 1;
    return cellWidth(rendered.substr(lineStart, position - lineStart));
  }

  std::int32_t lineIndexContaining(std::string_view const text, std::string_view const needle)
  {
    auto const position = text.find(needle);

    if (position == std::string_view::npos)
    {
      return -1;
    }

    return static_cast<std::int32_t>(std::ranges::count(text.substr(0, position), '\n'));
  }

  std::optional<ftxui::Box> findTextCells(ftxui::Screen const& screen, std::string_view const needle)
  {
    if (needle.empty())
    {
      return std::nullopt;
    }

    for (std::int32_t row = 0; row < screen.dimy(); ++row)
    {
      for (std::int32_t column = 0; column < screen.dimx(); ++column)
      {
        if (screen.PixelAt(column, row).character.empty())
        {
          continue;
        }

        std::size_t matched = 0;

        for (auto endColumn = column; endColumn < screen.dimx(); ++endColumn)
        {
          auto const& glyph = screen.PixelAt(endColumn, row).character;

          if (!needle.substr(matched).starts_with(glyph))
          {
            break;
          }

          matched += glyph.size();

          if (matched == needle.size())
          {
            return ftxui::Box{.x_min = column, .x_max = endColumn, .y_min = row, .y_max = row};
          }
        }
      }
    }

    return std::nullopt;
  }

  void checkSecondaryText(ftxui::Pixel const& pixel)
  {
    checkDefaultSurface(pixel);
    CHECK_FALSE(pixel.dim);
    CHECK_FALSE(pixel.inverted);
  }

  void checkInteractiveSurface(ftxui::Pixel const& pixel, bool const active)
  {
    if (!active)
    {
      checkDefaultSurface(pixel);
      return;
    }

    CHECK(pixel.bold);
    CHECK_FALSE(pixel.italic);

    if (ftxui::Terminal::ColorSupport() == ftxui::Terminal::Color::Palette1)
    {
      CHECK(pixel.foreground_color == ftxui::Color::Default);
      CHECK(pixel.background_color == ftxui::Color::Default);
      CHECK(pixel.underlined);
    }
    else
    {
      CHECK(pixel.foreground_color == ftxui::Color::Black);
      CHECK(pixel.background_color == ftxui::Color::Yellow);
      CHECK_FALSE(pixel.underlined);
    }
  }

  void checkMarkedSurface(ftxui::Pixel const& pixel)
  {
    CHECK(pixel.inverted);
    checkDefaultSurface(pixel);
  }

  void checkDefaultSurface(ftxui::Pixel const& pixel)
  {
    CHECK_FALSE(pixel.italic);
    CHECK_FALSE(pixel.underlined);
    CHECK(pixel.foreground_color == ftxui::Color::Default);
    CHECK(pixel.background_color == ftxui::Color::Default);
  }
} // namespace ao::tui::test
