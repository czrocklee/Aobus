// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/image/CoverArt.h"

#include "tui/test/support/CoverArtTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/utility/ByteView.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/terminal.hpp>
#include <stb_image.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    template<std::size_t Size>
    std::vector<std::byte> toBytes(std::array<std::uint8_t, Size> const& values)
    {
      auto result = std::vector<std::byte>{};
      result.reserve(values.size());

      for (auto const value : values)
      {
        result.push_back(static_cast<std::byte>(value));
      }

      return result;
    }

    std::vector<std::byte> onePixelRedBmp()
    {
      constexpr auto kBytes = std::to_array<std::uint8_t>({
        0x42, 0x4D, 0x3A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x00, 0x28,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x18, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x13, 0x0B, 0x00, 0x00, 0x13, 0x0B, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00,
      });
      return toBytes(kBytes);
    }

    std::vector<std::byte> onePixelRedGif()
    {
      constexpr auto kBytes = std::to_array<std::uint8_t>({
        0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 0x01, 0x00, 0x01, 0x00, 0x80, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x2C, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x02, 0x02, 0x44, 0x01, 0x00, 0x3B,
      });
      return toBytes(kBytes);
    }

    std::vector<std::byte> threePixelBmp()
    {
      constexpr auto kBytes = std::to_array<std::uint8_t>({
        0x42, 0x4D, 0x42, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00,
        0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x0C, 0x00, 0x00, 0x00, 0x13, 0x0B, 0x00, 0x00, 0x13, 0x0B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00,
      });
      return toBytes(kBytes);
    }

    std::vector<std::byte> transparentRedTga()
    {
      constexpr auto kBytes = std::to_array<std::uint8_t>({
        0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x01, 0x00, 0x01, 0x00, 0x20, 0x28, 0x00, 0x00, 0xFF, 0x00,
      });
      return toBytes(kBytes);
    }

    std::vector<std::byte> twoByTwoRedBlueBmp()
    {
      constexpr auto kBytes = std::to_array<std::uint8_t>({
        0x42, 0x4D, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x36, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
        0x00, 0x00, 0x13, 0x0B, 0x00, 0x00, 0x13, 0x0B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
      });
      return toBytes(kBytes);
    }

    std::uint32_t pngUint32(std::vector<std::byte> const& png, std::size_t const offset)
    {
      return (std::to_integer<std::uint32_t>(png[offset]) << 24U) |
             (std::to_integer<std::uint32_t>(png[offset + 1]) << 16U) |
             (std::to_integer<std::uint32_t>(png[offset + 2]) << 8U) | std::to_integer<std::uint32_t>(png[offset + 3]);
    }
  } // namespace

  TEST_CASE("CoverArt - automatic mode recognizes terminal names without local window variables")
  {
    using enum CoverArtDeliveryMode;

    for (auto const* term :
         {"xterm-kitty", "xterm-kitty-direct", "xterm-ghostty", "kitty", "kitty-direct", "ghostty", "wezterm"})
    {
      CAPTURE(term);
      CHECK(automaticCoverArtMode({.term = term}) == Kitty);
    }

    CHECK(automaticCoverArtMode({.term = "xterm-ghostty", .termProgram = "unknown"}) == Kitty);
    CHECK(automaticCoverArtMode({.termProgram = "ghostty"}) == Blocks);
    CHECK(automaticCoverArtMode({.term = "xterm-256color", .termProgram = "kitty"}) == Kitty);
    CHECK(automaticCoverArtMode({.term = "xterm", .termProgram = "WezTerm"}) == Kitty);
    CHECK(automaticCoverArtMode({.term = "xterm-256color"}) == Blocks);
    CHECK(automaticCoverArtMode({}) == Blocks);
  }

  TEST_CASE("CoverArt - a specific terminal or program takes precedence over inherited hints")
  {
    using enum CoverArtDeliveryMode;

    CHECK(automaticCoverArtMode({.term = "xterm-256color", .termProgram = "ghostty"}) == Blocks);
    CHECK(automaticCoverArtMode({.term = "alacritty", .termProgram = "WezTerm"}) == Blocks);
    CHECK(automaticCoverArtMode({.term = "alacritty", .hasKittyWindowId = true}) == Blocks);
    CHECK(automaticCoverArtMode({.term = "xterm-256color", .hasKittyWindowId = true}) == Kitty);
    CHECK(automaticCoverArtMode({.hasWezTermExecutable = true}) == Kitty);
    CHECK(automaticCoverArtMode({.termProgram = "vscode", .hasKittyWindowId = true}) == Blocks);
    CHECK(automaticCoverArtMode({.termProgram = "vscode", .hasWezTermExecutable = true}) == Blocks);
  }

  TEST_CASE("CoverArt - Vim terminals and multiplexers take precedence over graphics terminals")
  {
    using enum CoverArtDeliveryMode;

    CHECK(automaticCoverArtMode({.term = "xterm-ghostty", .inVimTerminal = true}) == Blocks);
    CHECK(automaticCoverArtMode({.term = "tmux-xterm-kitty", .hasKittyWindowId = true}) == Blocks);
    CHECK(automaticCoverArtMode({.term = "screen.xterm-kitty", .termProgram = "WezTerm"}) == Blocks);
    CHECK(automaticCoverArtMode({.term = "xterm-ghostty", .termProgram = "tmux"}) == Blocks);
    CHECK(automaticCoverArtMode({.term = "xterm-kitty", .inTmux = true}) == Blocks);
    CHECK(automaticCoverArtMode({.termProgram = "WezTerm", .inScreen = true}) == Blocks);
    CHECK(automaticCoverArtMode({.term = "xterm-ghostty", .inZellij = true}) == Blocks);
  }

  TEST_CASE("CoverArt - empty input produces no preview")
  {
    CHECK_FALSE(decodeCoverArtPreview({}, 4, 2).has_value());
  }

  TEST_CASE("CoverArt - decoded image is sampled into terminal cells")
  {
    auto const optPreview = decodeCoverArtPreview(support::onePixelRedPng(), 3, 2);

    REQUIRE(optPreview);
    REQUIRE(optPreview->size() == 2);
    REQUIRE((*optPreview)[0].size() == 3);

    auto const& first = (*optPreview)[0][0];
    CHECK(first.topRed > 200);
    CHECK(first.topGreen < 50);
    CHECK(first.topBlue < 50);
    CHECK(first.bottomRed > 200);
    CHECK(first.bottomGreen < 50);
    CHECK(first.bottomBlue < 50);
  }

  TEST_CASE("CoverArt - block artwork fills the shared cell geometry")
  {
    auto const optPreview = decodeCoverArtPreview(support::onePixelRedPng(),
                                                  static_cast<std::size_t>(kCoverArtDefaultColumns),
                                                  static_cast<std::size_t>(kCoverArtRows));

    REQUIRE(optPreview);
    CHECK(optPreview->size() == static_cast<std::size_t>(kCoverArtRows));
    CHECK(optPreview->front().size() == static_cast<std::size_t>(kCoverArtDefaultColumns));
    auto const restore = usePalette(ftxui::Terminal::Color::TrueColor);
    auto const painted =
      renderElement(renderCoverArtPreview(optPreview, false), kCoverArtDefaultColumns, kCoverArtRows);

    // A reserved box alone is not a painted cover: every half-block must carry
    // both the top and bottom red samples from the one-pixel source.
    for (std::int32_t row = 0; row < kCoverArtRows; ++row)
    {
      for (std::int32_t column = 0; column < kCoverArtDefaultColumns; ++column)
      {
        auto const& pixel = painted.screen.PixelAt(column, row);
        CHECK(pixel.character == "▀");
        CHECK(pixel.foreground_color == ftxui::Color::RGB(255, 0, 0));
        CHECK(pixel.background_color == ftxui::Color::RGB(255, 0, 0));
      }
    }

    CHECK(renderCoverArtPreview(std::nullopt, false) == nullptr);
    CHECK(renderCoverArtPreview(std::nullopt, true) == nullptr);
  }

  TEST_CASE("CoverArt - trailing bytes leave a decodable image")
  {
    CHECK(decodeCoverArtPreview(support::distinctPng(7), 3, 2).has_value());
  }

  TEST_CASE("CoverArt - embedded BMP and GIF images remain supported")
  {
    auto const checkRedPreview = [](std::vector<std::byte> const& bytes)
    {
      auto const optPreview = decodeCoverArtPreview(bytes, 1, 1);

      REQUIRE(optPreview);
      REQUIRE(optPreview->size() == 1);
      REQUIRE((*optPreview)[0].size() == 1);
      CHECK((*optPreview)[0][0].topRed > 200);
      CHECK((*optPreview)[0][0].topGreen < 50);
      CHECK((*optPreview)[0][0].topBlue < 50);
    };

    SECTION("BMP")
    {
      checkRedPreview(onePixelRedBmp());
    }

    SECTION("GIF")
    {
      checkRedPreview(onePixelRedGif());
    }
  }

  TEST_CASE("CoverArt - preview centers non-square images and composites transparency")
  {
    SECTION("center crop")
    {
      auto const optPreview = decodeCoverArtPreview(threePixelBmp(), 2, 2);

      REQUIRE(optPreview);
      REQUIRE(optPreview->size() == 2);
      REQUIRE((*optPreview)[0].size() == 2);
      // The BMP's BGR pixels are blue, red, green. A centered 1x1 crop
      // preserves the middle red pixel in both halves of every output cell.
      for (auto const& row : *optPreview)
      {
        for (auto const& cell : row)
        {
          CHECK(cell.topRed == 255);
          CHECK(cell.topGreen == 0);
          CHECK(cell.topBlue == 0);
          CHECK(cell.bottomRed == 255);
          CHECK(cell.bottomGreen == 0);
          CHECK(cell.bottomBlue == 0);
        }
      }
    }

    SECTION("transparent pixels")
    {
      auto const optPreview = decodeCoverArtPreview(transparentRedTga(), 1, 1);

      REQUIRE(optPreview);
      REQUIRE(optPreview->size() == 1);
      REQUIRE((*optPreview)[0].size() == 1);
      CHECK((*optPreview)[0][0].topRed == 18);
      CHECK((*optPreview)[0][0].topGreen == 18);
      CHECK((*optPreview)[0][0].topBlue == 18);
      CHECK((*optPreview)[0][0].bottomRed == 18);
      CHECK((*optPreview)[0][0].bottomGreen == 18);
      CHECK((*optPreview)[0][0].bottomBlue == 18);
      auto const painted = renderElement(renderCoverArtPreview(optPreview, true), 1, 1);
      CHECK(painted.screen.PixelAt(0, 0).character == " ");
    }
  }

  TEST_CASE("CoverArt - preview downsampling interpolates neighboring colors")
  {
    auto const optPreview = decodeCoverArtPreview(twoByTwoRedBlueBmp(), 1, 1);

    REQUIRE(optPreview);
    REQUIRE(optPreview->size() == 1);
    REQUIRE((*optPreview)[0].size() == 1);
    auto const& cell = (*optPreview)[0][0];
    CHECK(cell.topRed > 100);
    CHECK(cell.topGreen < 20);
    CHECK(cell.topBlue > 100);
    CHECK(cell.bottomRed > 100);
    CHECK(cell.bottomGreen < 20);
    CHECK(cell.bottomBlue > 100);
  }

  TEST_CASE("CoverArt - decoded image can be converted to PNG payload")
  {
    auto const optPng = decodeCoverArtPng(support::onePixelRedPng(), 8, 4);

    REQUIRE(optPng);
    REQUIRE(optPng->size() >= 24);
    CHECK((*optPng)[0] == std::byte{0x89});
    CHECK((*optPng)[1] == std::byte{0x50});
    CHECK((*optPng)[2] == std::byte{0x4E});
    CHECK((*optPng)[3] == std::byte{0x47});
    CHECK(pngUint32(*optPng, 16) == 8);
    CHECK(pngUint32(*optPng, 20) == 4);

    // Read the persisted PNG through the public raster decoder, not the
    // writer's header routine: both halves of every output cell remain red.
    auto const optDecoded = decodeCoverArtPreview(*optPng, 8, 4);
    REQUIRE(optDecoded);
    REQUIRE(optDecoded->size() == 4);

    for (auto const& row : *optDecoded)
    {
      REQUIRE(row.size() == 8);

      for (auto const& cell : row)
      {
        CHECK(cell.topRed == 255);
        CHECK(cell.topGreen == 0);
        CHECK(cell.topBlue == 0);
        CHECK(cell.bottomRed == 255);
        CHECK(cell.bottomGreen == 0);
        CHECK(cell.bottomBlue == 0);
      }
    }
  }

  TEST_CASE("CoverArt - dark blue stays distinct from black at every monochrome cell position")
  {
    auto const blue = CoverArtCell{.topBlue = 255, .bottomBlue = 255};
    auto const black = CoverArtCell{};
    auto const checker = CoverArtRows{
      {blue, black, black, blue, CoverArtCell{.topBlue = 255}},
      {black, blue, blue, black, CoverArtCell{.bottomBlue = 255}},
    };
    auto const painted = renderElement(renderCoverArtPreview(checker, true), 5, 2);
    CHECK(painted.text.starts_with("░  ░░"));
    CHECK(painted.text.ends_with(" ░░ ░"));
  }

  TEST_CASE("CoverArt - grayscale PNG preserves pixel positions and transparency across rows")
  {
    // Top-origin TGA in BGRA order: opaque red and blue above transparent red and half-opaque green.
    constexpr auto kTga = std::to_array<std::uint8_t>({
      0,    0, 2, 0,   0,   0,   0, 0, 0,   0, 0, 0,   2, 0, 2,   0, 32,
      0x28, 0, 0, 255, 255, 255, 0, 0, 255, 0, 0, 255, 0, 0, 255, 0, 128,
    });
    auto const optPng = decodeCoverArtPng(toBytes(kTga), 2, 2, true);
    REQUIRE(optPng);
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t channels = 0;
    auto const pixelsPtr = std::unique_ptr<stbi_uc, decltype(&::stbi_image_free)>{
      ::stbi_load_from_memory(utility::bytes::unsignedCharData(*optPng),
                              static_cast<std::int32_t>(optPng->size()),
                              &width,
                              &height,
                              &channels,
                              STBI_default),
      &::stbi_image_free,
    };
    REQUIRE(pixelsPtr != nullptr);
    REQUIRE(width == 2);
    REQUIRE(height == 2);
    REQUIRE(channels == STBI_grey_alpha);
    auto const pixels = std::span<stbi_uc const>{pixelsPtr.get(), 8U};
    CHECK(pixels[0] == 76);
    CHECK(pixels[1] == 255);
    CHECK(pixels[2] == 28);
    CHECK(pixels[3] == 255);
    CHECK(pixels[5] == 0);
    CHECK(pixels[6] == 149);
    CHECK(pixels[7] == 128);
  }

  TEST_CASE("CoverArt - malformed input and invalid dimensions are rejected")
  {
    auto const malformed = std::vector{std::byte{0x42}, std::byte{0x4D}};

    CHECK_FALSE(decodeCoverArtPreview(malformed, 1, 1));
    CHECK_FALSE(decodeCoverArtPreview(support::onePixelRedPng(), 0, 1));
    CHECK_FALSE(decodeCoverArtPng(malformed, 1, 1));
    CHECK_FALSE(decodeCoverArtPng(support::onePixelRedPng(), 0, 1));
    CHECK_FALSE(decodeCoverArtPng(support::onePixelRedPng(), 1, -1));
  }

  TEST_CASE("CoverArt - encoded dimensions and generated output are bounded")
  {
    auto const source = twoByTwoRedBlueBmp();

    SECTION("exact dimension and pixel limits are accepted")
    {
      auto const limits = CoverArtDecodeLimits{.maximumDimension = 2, .maximumPixels = 4};
      CHECK(decodeCoverArtPreview(source, 1, 1, limits));
    }

    SECTION("source dimensions are checked before full decode")
    {
      auto const limits = CoverArtDecodeLimits{.maximumDimension = 1};
      CHECK_FALSE(decodeCoverArtPreview(source, 1, 1, limits));
    }

    SECTION("source pixel count is bounded")
    {
      auto const limits = CoverArtDecodeLimits{.maximumPixels = 3};
      CHECK_FALSE(decodeCoverArtPng(source, 1, 1, false, limits));
    }

    SECTION("PNG callback output stops retaining bytes at the configured limit")
    {
      auto const limits = CoverArtDecodeLimits{.maximumGeneratedBytes = 8};
      CHECK_FALSE(decodeCoverArtPng(support::onePixelRedPng(), 8, 4, false, limits));
    }
  }

  TEST_CASE("CoverArt - Kitty escape advertises image dimensions")
  {
    auto const data = std::vector{std::byte{1}, std::byte{2}, std::byte{3}};
    auto const escape = kittyImageEscape(data, 24, 12);

    CHECK(kittyDeleteImageEscape(kKittyCoverArtImageId) == "\033_Ga=d,i=1,q=2;\033\\");
    CHECK(escape == "\033_Ga=T,i=1,f=100,t=d,c=24,r=12,q=2,m=0;AQID\033\\");
  }

  TEST_CASE("CoverArt - Kitty escape splits large payloads into continuation chunks")
  {
    auto const data = std::vector<std::byte>(4096, std::byte{0x42});

    auto const escape = kittyImageEscape(data, 24, 12, 99);

    auto const firstHeader = std::string{"\033_Ga=T,i=99,f=100,t=d,c=24,r=12,q=2,m=1;"};
    auto const lastHeader = std::string{"\033_Gm=0;"};
    REQUIRE(escape.starts_with(firstHeader));
    auto const firstEnd = escape.find("\033\\", firstHeader.size());
    REQUIRE(firstEnd != std::string::npos);
    CHECK(firstEnd - firstHeader.size() == 4096);
    auto const nextStart = firstEnd + 2;
    REQUIRE(escape.substr(nextStart).starts_with(lastHeader));
    auto const lastStart = nextStart + lastHeader.size();
    auto const lastEnd = escape.find("\033\\", lastStart);
    REQUIRE(lastEnd != std::string::npos);
    CHECK(lastEnd - lastStart == 1368);
    CHECK(lastEnd + 2 == escape.size());

    // 4096 literal 0x42 bytes encode as 1365 "QkJC" triples and "Qg==".
    // Joining both frames catches missing/repeated payload even if markers pass.
    auto expectedPayload = std::string{};
    expectedPayload.reserve(5464);

    for (std::int32_t triple = 0; triple < 1365; ++triple)
    {
      expectedPayload += "QkJC";
    }

    expectedPayload += "Qg==";
    CHECK(escape.substr(firstHeader.size(), firstEnd - firstHeader.size()) +
            escape.substr(lastStart, lastEnd - lastStart) ==
          expectedPayload);
  }

  TEST_CASE("CoverArt - cover columns adapt to cell aspect ratio")
  {
    CHECK(coverArtColumns(12, 0.50) == 24);
    CHECK(coverArtColumns(12, 0.60) == 20);
    CHECK(coverArtColumns(12, 0.62) == 19);
    CHECK(coverArtColumns(12, 0.625) == 19);
    CHECK(coverArtColumns(12, 0.40) == 30);
    CHECK(coverArtColumns(12, 0.30) == kMaximumCoverArtColumns);
    CHECK(coverArtColumns(12, 1.50) == kMinimumCoverArtColumns);
    CHECK(coverArtColumns(12, 0.05) == coverArtColumns(12, kDefaultCellAspectRatio));
    CHECK(coverArtColumns(12, 3.00) == coverArtColumns(12, kDefaultCellAspectRatio));
    CHECK(coverArtColumns(12, 0.0) == coverArtColumns(12, kDefaultCellAspectRatio));
    CHECK(coverArtColumns(0, 0.60) == kCoverArtDefaultColumns);
    CHECK(coverArtColumns(-1, 0.60) == kCoverArtDefaultColumns);
  }

  TEST_CASE("CoverArt - implausible cell geometry does not size artwork")
  {
    // Every platform query funnels through here, so this is where a terminal
    // reporting nonsense stops mattering.
    CHECK(acceptedCellAspectRatio(10.0, 20.0) == 0.50);
    CHECK(acceptedCellAspectRatio(6.0, 10.0) == 0.60);
    CHECK(acceptedCellAspectRatio(20.0, 10.0) == 2.00);

    // A terminal reporting no pixel geometry leaves a zero dimension behind.
    CHECK(acceptedCellAspectRatio(0.0, 20.0) == kDefaultCellAspectRatio);
    CHECK(acceptedCellAspectRatio(10.0, 0.0) == kDefaultCellAspectRatio);
    CHECK(acceptedCellAspectRatio(-10.0, 20.0) == kDefaultCellAspectRatio);

    // Ratios past the plausible range are rejected rather than clamped, so an
    // absurd report cannot masquerade as an extreme but usable font.
    CHECK(acceptedCellAspectRatio(1.0, 20.0) == kDefaultCellAspectRatio);
    CHECK(acceptedCellAspectRatio(60.0, 10.0) == kDefaultCellAspectRatio);
    CHECK(acceptedCellAspectRatio(kMinimumCellAspectRatio, 1.0) == kMinimumCellAspectRatio);
    CHECK(acceptedCellAspectRatio(kMaximumCellAspectRatio, 1.0) == kMaximumCellAspectRatio);
  }
} // namespace ao::tui::test
