// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/common/TextCell.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    /// One glyph to a reader, three to FTXUI: emoji, joiner, emoji.
    constexpr std::string_view kWomanTechnologist = "\U0001F469\u200D\U0001F4BB";
    /// Two regional indicators; half of one renders as a stray letter.
    constexpr std::string_view kJapanFlag = "\U0001F1EF\U0001F1F5";
  } // namespace

  TEST_CASE("TextCell - single-line controls share rejection and substitution byte boundaries")
  {
    CHECK(singleLineControlLength("\nrest") == 1);
    CHECK(singleLineControlLength("\x7f") == 1);
    CHECK(singleLineControlLength("\u0085") == 2);
    CHECK(singleLineControlLength("\u009f") == 2);
    CHECK(singleLineControlLength("\u00a0") == 0);
    CHECK(singleLineControlLength("\u2028rest") == 3);
    CHECK(singleLineControlLength("\u2029") == 3);
    CHECK(singleLineControlLength("曲") == 0);
    CHECK(singleLineControlLength("\xc2") == 0);
    CHECK(singleLineControlLength("\xc2!") == 0);
    CHECK(singleLineControlLength("") == 0);
  }

  TEST_CASE("TextCell - cellWidth measures terminal cells")
  {
    CHECK(cellWidth("abc") == 3);
    CHECK(cellWidth("雨") == 2);
  }

  TEST_CASE("TextCell - panelColumnsForContent adds border and clamps to terminal")
  {
    CHECK(panelColumnsForContent(10, 0) == 12);
    CHECK(panelColumnsForContent(10, 80) == 12);
    CHECK(panelColumnsForContent(10, 8) == 8);
  }

  TEST_CASE("TextCell - truncateToCellWidth respects terminal cell width")
  {
    CHECK(truncateToCellWidth("abcdef", 3) == "abc");
    CHECK(truncateToCellWidth("雨abc", 1).empty());
    CHECK(truncateToCellWidth("雨abc", 2) == "雨");
    CHECK(truncateToCellWidth("雨abc", 3) == "雨a");
  }

  TEST_CASE("TextCell - shortening handles empty and negative budgets")
  {
    CHECK(truncateToCellWidth("abc", 0).empty());
    CHECK(truncateToCellWidth("abc", -1).empty());
    CHECK(ellipsizeToCellWidth("abc", 0).empty());
    CHECK(ellipsizeToCellWidth("abc", -1).empty());
    CHECK(fitCellText("abc", 0).empty());
    CHECK(fitCellText("abc", -1).empty());
  }

  TEST_CASE("TextCell - a one-cell budget cannot hold a wide glyph")
  {
    CHECK(truncateToCellWidth("雨", 1).empty());
    CHECK(fitCellText("雨", 1) == " ");
    CHECK(ellipsizeToCellWidth("雨", 1) == "…");
    CHECK(cellWidth(ellipsizeToCellWidth("雨", 1)) == 1);
  }

  TEST_CASE("TextCell - ellipsizeToCellWidth reports dropped text")
  {
    CHECK(ellipsizeToCellWidth("abc", 3) == "abc");
    CHECK(ellipsizeToCellWidth("abc", 8) == "abc");
    CHECK(ellipsizeToCellWidth("abcdef", 3) == "ab…");
    CHECK(ellipsizeToCellWidth("abcdef", 0).empty());
  }

  TEST_CASE("TextCell - ellipsized text never splits a glyph")
  {
    CHECK(ellipsizeToCellWidth("雨雨雨", 6) == "雨雨雨");
    CHECK(ellipsizeToCellWidth("雨雨雨", 5) == "雨雨…");
    // A wide glyph cannot be halved to spend the odd cell, so the marker lands early.
    CHECK(ellipsizeToCellWidth("雨雨雨", 4) == "雨…");
    CHECK(cellWidth(ellipsizeToCellWidth("雨雨雨", 4)) <= 4);
    CHECK(ellipsizeToCellWidth("e\u0301abc", 2) == "e\u0301\u2026");
  }

  TEST_CASE("TextCell - shortening keeps emoji clusters whole")
  {
    // Cutting between FTXUI glyphs would emit a lone person or a dangling
    // joiner, so the cluster is kept or dropped whole.
    CHECK(truncateToCellWidth(kWomanTechnologist, 2).empty());
    CHECK(truncateToCellWidth(kWomanTechnologist, 4).empty());
    CHECK(truncateToCellWidth(kWomanTechnologist, 5) == kWomanTechnologist);
    CHECK(truncateToCellWidth(std::string{kWomanTechnologist} + "x", 6) == std::string{kWomanTechnologist} + "x");

    CHECK(truncateToCellWidth(kJapanFlag, 1).empty());
    CHECK(truncateToCellWidth(kJapanFlag, 2) == kJapanFlag);
    CHECK(truncateToCellWidth(std::string{kJapanFlag} + "x", 2) == kJapanFlag);

    // A skin tone decorates the emoji it follows and costs it no extra cells.
    CHECK(truncateToCellWidth("\U0001F44D\U0001F3FD", 1).empty());
    CHECK(truncateToCellWidth("\U0001F44D\U0001F3FD", 2) == "\U0001F44D\U0001F3FD");
  }

  TEST_CASE("TextCell - ellipsized emoji text stays well formed")
  {
    auto const shortened = ellipsizeToCellWidth(std::string{kWomanTechnologist} + "abc", 4);

    CHECK(shortened == "…");
    CHECK(ellipsizeToCellWidth(std::string{kWomanTechnologist} + "abc", 6) == std::string{kWomanTechnologist} + "…");
    CHECK(ellipsizeToCellWidth(std::string{kWomanTechnologist} + "abc", 5) == "…");
  }

  TEST_CASE("TextCell - fitCellTextEllipsized matches the ellipsize+fit combination")
  {
    auto const cases = std::vector<std::pair<std::string, std::int32_t>>{
      {"abc", -1},
      {"abc", 0},
      {"abc", 1},
      {"abc", 3},
      {"abc", 8},
      {"abcdef", 3},
      {"雨雨雨", 4},
      {"雨雨雨", 5},
      {"雨雨雨", 6},
      {"e\u0301abc", 2},
      {"\u0301a", 4},
      {"a\tb", 5},
      {"\u0085x", 4},
      {
        "a\x7F"
        "b",
        4,
      },
      {"", 5},
      {"x", 1},
      {std::string{kWomanTechnologist} + "abc", 4},
      {std::string{kWomanTechnologist} + "abc", 5},
      {std::string{kWomanTechnologist} + "abc", 6},
      {std::string{kJapanFlag} + "x", 2},
      {std::string{kJapanFlag} + "x", 3},
      // Inputs that already contain the ellipsis glyph, and truncation
      // boundaries landing right after a ZWJ or variation selector.
      {"…", 1},
      {"…", 2},
      {"……", 3},
      {"a\u200Dbcdef", 3},
      {"ab\uFE0Fcdef", 4},
    };

    for (auto const& [value, width] : cases)
    {
      for (auto const alignment : {CellAlignment::Left, CellAlignment::Right})
      {
        auto const combined = fitCellText(ellipsizeToCellWidth(value, width), width, alignment);
        auto const single = fitCellTextEllipsized(value, width, alignment);
        CHECK(single == combined);
        CHECK(cellWidth(single) <= std::max(width, 0));
      }
    }
  }

  TEST_CASE("TextCell - wrapping uses stable display clusters without changing its source")
  {
    using namespace std::string_view_literals;
    // NOLINTNEXTLINE(misc-include-cleaner) -- MSVC include-cleaner cannot map sv to the included <string_view>.
    constexpr auto kOriginal = "\u0301a\t中\r\n\u0085文\x7F字\U0001F469\u200D\U0001F4BB"sv;
    auto const source = std::string{kOriginal};

    CHECK(wrapCellText(source, 5) == std::vector<std::string>{"a中", "文字", std::string{kWomanTechnologist}});
    CHECK(wrapCellText(source, 5, {.lineBreaks = CellLineBreaks::Flatten, .maxLines = 3}) ==
          std::vector<std::string>{"a 中", "文字", std::string{kWomanTechnologist}});
    CHECK(wrapCellText(source, 5, {.lineBreaks = CellLineBreaks::Flatten, .maxLines = 2}) ==
          std::vector<std::string>{"a 中", "文字…"});
    CHECK(source == kOriginal);
  }

  TEST_CASE("TextCell - wrapping preserves LF and treats CRLF as one deliberate break")
  {
    CHECK(wrapCellText("Alpha\nOmega", 10) == std::vector<std::string>{"Alpha", "Omega"});
    CHECK(wrapCellText("Alpha\r\nOmega", 10) == std::vector<std::string>{"Alpha", "Omega"});
    CHECK(wrapCellText("Alpha\rOmega", 10) == std::vector<std::string>{"AlphaOmega"});
    CHECK(wrapCellText("Alpha\n\nOmega", 10) == std::vector<std::string>{"Alpha", "", "Omega"});
    CHECK(wrapCellText("A\n\u0301B", 4) == std::vector<std::string>{"A", "B"});
    CHECK(wrapCellText("A\r\n\u0301B", 4) == std::vector<std::string>{"A", "B"});
  }

  TEST_CASE("TextCell - capped wrapping keeps explicit breaks out of the final row")
  {
    CHECK(wrapCellText("A\nB", 10, {.maxLines = 1}) == std::vector<std::string>{"A…"});
    CHECK(wrapCellText("A\nB\nC", 10, {.maxLines = 2}) == std::vector<std::string>{"A", "B…"});
    CHECK(wrapCellText("A\n", 10, {.maxLines = 1}) == std::vector<std::string>{"A"});
  }

  TEST_CASE("TextCell - an oversized wrapped emoji is omitted as a whole cluster")
  {
    for (auto const emoji : {kWomanTechnologist, kJapanFlag})
    {
      auto const columns = cellWidth(emoji) - 1;
      CHECK(wrapCellText(emoji, columns) == std::vector<std::string>{"…"});
      CHECK(wrapCellText(std::string{emoji} + "\nTail", columns) == std::vector<std::string>{"…"});
      CHECK(wrapCellText(emoji, columns, {.lineBreaks = CellLineBreaks::Flatten, .maxLines = 2}) ==
            std::vector<std::string>{"…"});
    }
  }

  TEST_CASE("TextCell - literal rows retain spaces and the suffix after an oversized cluster")
  {
    CHECK(wrapLiteralCellText("a    b", 3) == std::vector<std::string>{"a  ", "  b"});
    CHECK(wrapLiteralCellText("雨  雨", 3) == std::vector<std::string>{"雨 ", " 雨"});
    CHECK(wrapLiteralCellText("A" + std::string{kWomanTechnologist} + "tail", 5) ==
          std::vector<std::string>{"A", std::string{kWomanTechnologist}, "tail"});
    CHECK(wrapLiteralCellText(kWomanTechnologist, 3) == std::vector<std::string>{"\U0001F469\u200D", "\U0001F4BB"});
    CHECK(wrapLiteralCellText("abc", 0).empty());
  }

  TEST_CASE("TextCell - fitCellText pads to fixed cell width")
  {
    CHECK(fitCellText("a", 3) == "a  ");
    CHECK(fitCellText("a", 3, CellAlignment::Right) == "  a");
    CHECK(fitCellText("abcdef", 3) == "abc");
    CHECK(fitCellText("雨", 4) == "雨  ");
    CHECK(fitCellText("雨", 4, CellAlignment::Right) == "  雨");
  }
} // namespace ao::tui::test
