// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/pixel.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>
#include <gsl-lite/gsl-lite.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ao::tui
{
  class KeymapPlan;
  struct StatusBarViewState;
} // namespace ao::tui

namespace ao::tui::test
{
  struct RenderedElement final
  {
    ftxui::Screen screen;
    std::string text{};
  };

  std::string stripAnsi(std::string_view text);

  RenderedElement renderElement(ftxui::Element elementPtr, std::int32_t width, std::int32_t height);

  RenderedElement renderElementFit(ftxui::Element elementPtr, std::int32_t width = 120);

  RenderedElement renderElement(ftxui::Element elementPtr, std::int32_t width = 120);

  std::string renderText(ftxui::Element elementPtr, std::int32_t width = 120);

  /**
   * @brief Renders @p panePtr where the shell puts it: beside a flexible
   *        workspace, which is what makes its declared width its real one.
   */
  RenderedElement renderBesideWorkspace(ftxui::Element panePtr,
                                        ftxui::Box& paneBox,
                                        std::int32_t terminalColumns = 120,
                                        std::int32_t terminalRows = 40);

  ftxui::Element statusBar(StatusBarViewState const& state, KeymapPlan const& keymapPlan);

  ftxui::Element statusBar(StatusBarViewState const& state);

  std::int32_t boxColumns(ftxui::Box const& box);

  std::int32_t boxRows(ftxui::Box const& box);

  std::optional<std::int32_t> textColumn(std::string_view rendered, std::string_view text);

  std::int32_t lineIndexContaining(std::string_view text, std::string_view needle);

  // Finds whole UTF-8 glyphs in terminal cells, including wide-glyph continuation cells.
  std::optional<ftxui::Box> findTextCells(ftxui::Screen const& screen, std::string_view needle);

  inline auto usePalette(ftxui::Terminal::Color const palette)
  {
    auto const previous = ftxui::Terminal::ColorSupport();
    ftxui::Terminal::SetColorSupport(palette);
    return gsl_lite::finally([previous] { ftxui::Terminal::SetColorSupport(previous); });
  }

  void checkSecondaryText(ftxui::Pixel const& pixel);

  void checkInteractiveSurface(ftxui::Pixel const& pixel, bool active = true);

  void checkMarkedSurface(ftxui::Pixel const& pixel);

  void checkDefaultSurface(ftxui::Pixel const& pixel);
} // namespace ao::tui::test
