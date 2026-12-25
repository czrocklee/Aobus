// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/image/CoverArt.h"

#include <ao/utility/Base64.h>
#include <ao/utility/ByteView.h>

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>

// stb implementation lives in this translation unit (its only consumer).
// Embedded cover art is not limited to PNG and JPEG, so retain stb's complete
// set of supported image decoders here.
#ifndef STBI_MAX_DIMENSIONS
#error "CoverArt.cpp requires its source-scoped STBI_MAX_DIMENSIONS definition"
#endif
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-align"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#include <stb_image.h>
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include <stb_image_resize2.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

static_assert(STBI_MAX_DIMENSIONS == ao::tui::kMaximumCoverArtDimension);

namespace ao::tui
{
  namespace
  {
    constexpr int kDecodedChannels = 4; // stb decodes to RGBA below
    constexpr std::size_t kKittyPayloadChunkSize = 4096;
    constexpr std::int32_t kBlockBackground = 18;

    struct Pixel final
    {
      std::uint8_t red = 0;
      std::uint8_t green = 0;
      std::uint8_t blue = 0;
    };

    struct StbiDeleter final
    {
      void operator()(unsigned char* pixels) const noexcept { ::stbi_image_free(pixels); }
    };

    using StbiPixelsPtr = std::unique_ptr<unsigned char, StbiDeleter>;

    struct DecodedImage final
    {
      StbiPixelsPtr pixelsPtr{};
      std::int32_t width = 0;
      std::int32_t height = 0;
    };

    struct PngOutput final
    {
      std::vector<std::byte> bytes;
      std::size_t maximumBytes = 0;
      bool exceeded = false;
    };

    stbi_uc const* asStbiBytes(std::span<std::byte const> const encodedBytes) noexcept
    {
      return utility::bytes::unsignedCharData(encodedBytes);
    }

    bool isWithinDimensionLimits(std::int32_t const width,
                                 std::int32_t const height,
                                 CoverArtDecodeLimits const& limits)
    {
      if (width <= 0 || height <= 0 || limits.maximumDimension <= 0 || width > limits.maximumDimension ||
          height > limits.maximumDimension)
      {
        return false;
      }

      auto const pixelCount = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
      return pixelCount <= limits.maximumPixels;
    }

    std::optional<DecodedImage> decodeImage(std::span<std::byte const> const bytes, CoverArtDecodeLimits const& limits)
    {
      if (bytes.empty() || bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
      {
        return std::nullopt;
      }

      int width = 0;
      int height = 0;
      int sourceChannels = 0;

      if (::stbi_info_from_memory(
            asStbiBytes(bytes), static_cast<std::int32_t>(bytes.size()), &width, &height, &sourceChannels) == 0 ||
          !isWithinDimensionLimits(width, height, limits))
      {
        return std::nullopt;
      }

      auto pixelsPtr = StbiPixelsPtr{::stbi_load_from_memory(asStbiBytes(bytes),
                                                             static_cast<std::int32_t>(bytes.size()),
                                                             &width,
                                                             &height,
                                                             &sourceChannels,
                                                             kDecodedChannels)};

      if (pixelsPtr == nullptr || !isWithinDimensionLimits(width, height, limits))
      {
        return std::nullopt;
      }

      return DecodedImage{.pixelsPtr = std::move(pixelsPtr), .width = width, .height = height};
    }

    Pixel compositePixel(unsigned char const* pixel)
    {
      auto red = pixel[0];
      auto green = pixel[1];
      auto blue = pixel[2];
      auto const alpha = static_cast<std::int32_t>(pixel[3]);
      constexpr int kOpaqueAlpha = 255;

      if (alpha < kOpaqueAlpha)
      {
        red = static_cast<unsigned char>(
          ((static_cast<std::int32_t>(red) * alpha) + (kBlockBackground * (kOpaqueAlpha - alpha))) / kOpaqueAlpha);
        green = static_cast<unsigned char>(
          ((static_cast<std::int32_t>(green) * alpha) + (kBlockBackground * (kOpaqueAlpha - alpha))) / kOpaqueAlpha);
        blue = static_cast<unsigned char>(
          ((static_cast<std::int32_t>(blue) * alpha) + (kBlockBackground * (kOpaqueAlpha - alpha))) / kOpaqueAlpha);
      }

      return Pixel{.red = red, .green = green, .blue = blue};
    }

    std::uint8_t luma(std::uint8_t const red, std::uint8_t const green, std::uint8_t const blue)
    {
      // Fixed-point BT.601 weights sum to 256 so neutral samples stay unchanged.
      constexpr std::uint32_t kRed = 77;
      constexpr std::uint32_t kGreen = 150;
      constexpr std::uint32_t kBlue = 29;
      return static_cast<std::uint8_t>(((kRed * red) + (kGreen * green) + (kBlue * blue)) >> 8U);
    }

    std::string_view cellShade(CoverArtCell const& cell)
    {
      auto const top = luma(cell.topRed, cell.topGreen, cell.topBlue);
      auto const bottom = luma(cell.bottomRed, cell.bottomGreen, cell.bottomBlue);
      constexpr std::int32_t kHalfRange = 128;

      if (std::abs(top - bottom) >= kHalfRange)
      {
        return top > bottom ? "▀" : "▄";
      }

      constexpr auto kShades = std::to_array<std::string_view>({" ", "░", "▒", "▓", "█"});
      constexpr std::size_t kShadeStep = 256 / (kShades.size() - 1);
      auto const mean = (static_cast<std::size_t>(top) + bottom) / 2;

      auto const shade = (mean + (kShadeStep / 2)) / kShadeStep;
      // Rounding alone loses blue on black. Keep a visible sample above the transparency matte.
      return kShades[shade == 0 && std::max(top, bottom) > kBlockBackground ? 1 : shade];
    }

    ftxui::Decorator cellColor(CoverArtCell const& cell)
    {
      return ftxui::color(ftxui::Color::RGB(cell.topRed, cell.topGreen, cell.topBlue)) |
             ftxui::bgcolor(ftxui::Color::RGB(cell.bottomRed, cell.bottomGreen, cell.bottomBlue));
    }
  } // namespace

  CoverArtDeliveryMode automaticCoverArtMode(CoverArtEnvironment const& environment) noexcept
  {
    using enum CoverArtDeliveryMode;
    auto const& term = environment.term;
    auto const& program = environment.termProgram;

    if (environment.inVimTerminal || environment.inTmux || environment.inScreen || environment.inZellij ||
        term.starts_with("tmux") || term.starts_with("screen") || program == "tmux")
    {
      return Blocks;
    }

    constexpr auto kGraphicsTerms =
      std::to_array<std::string_view>({"xterm-ghostty", "ghostty", "kitty", "kitty-direct", "wezterm"});

    if (term.contains("xterm-kitty") || std::ranges::contains(kGraphicsTerms, term))
    {
      return Kitty;
    }

    if (!term.empty() && !term.starts_with("xterm"))
    {
      return Blocks;
    }

    if (!program.empty())
    {
      return program == "kitty" || program == "WezTerm" ? Kitty : Blocks;
    }

    return environment.hasKittyWindowId || environment.hasWezTermExecutable ? Kitty : Blocks;
  }

  std::optional<CoverArtRows> decodeCoverArtPreview(std::span<std::byte const> const bytes,
                                                    std::size_t const columns,
                                                    std::size_t const rows,
                                                    CoverArtDecodeLimits const limits)
  {
    if (columns == 0 || rows == 0 ||
        columns > static_cast<std::size_t>(std::numeric_limits<int>::max() / kDecodedChannels) ||
        rows > static_cast<std::size_t>(std::numeric_limits<int>::max() / 2))
    {
      return std::nullopt;
    }

    auto const optImage = decodeImage(bytes, limits);

    if (!optImage)
    {
      return std::nullopt;
    }

    auto const cropSide = std::min(optImage->width, optImage->height);

    if (cropSide <= 0)
    {
      return std::nullopt;
    }

    auto const cropX = (optImage->width - cropSide) / 2;
    auto const cropY = (optImage->height - cropSide) / 2;
    auto const sampleHeight = rows * 2;
    auto const inputStride = static_cast<std::ptrdiff_t>(optImage->width) * kDecodedChannels;
    auto const* cropStart = optImage->pixelsPtr.get() + (static_cast<std::ptrdiff_t>(cropY) * inputStride) +
                            (static_cast<std::ptrdiff_t>(cropX) * kDecodedChannels);

    if (columns > std::numeric_limits<std::size_t>::max() / sampleHeight / kDecodedChannels)
    {
      return std::nullopt;
    }

    auto scaled = std::vector<unsigned char>(columns * sampleHeight * kDecodedChannels);

    if (::stbir_resize_uint8_srgb(cropStart,
                                  cropSide,
                                  cropSide,
                                  static_cast<std::int32_t>(inputStride),
                                  scaled.data(),
                                  static_cast<std::int32_t>(columns),
                                  static_cast<std::int32_t>(sampleHeight),
                                  static_cast<std::int32_t>(columns * kDecodedChannels),
                                  STBIR_RGBA) == nullptr)
    {
      return std::nullopt;
    }

    auto preview = CoverArtRows{};
    preview.reserve(rows);

    for (std::size_t row = 0; row < rows; ++row)
    {
      auto previewRow = std::vector<CoverArtCell>{};
      previewRow.reserve(columns);

      for (std::size_t col = 0; col < columns; ++col)
      {
        auto const topOffset = (((row * 2) * columns) + col) * kDecodedChannels;
        auto const bottomOffset = ((((row * 2) + 1) * columns) + col) * kDecodedChannels;
        auto const top = compositePixel(scaled.data() + topOffset);
        auto const bottom = compositePixel(scaled.data() + bottomOffset);

        previewRow.push_back(CoverArtCell{
          .topRed = top.red,
          .topGreen = top.green,
          .topBlue = top.blue,
          .bottomRed = bottom.red,
          .bottomGreen = bottom.green,
          .bottomBlue = bottom.blue,
        });
      }

      preview.push_back(std::move(previewRow));
    }

    return preview;
  }

  std::optional<std::vector<std::byte>> decodeCoverArtPng(std::span<std::byte const> const bytes,
                                                          std::int32_t const pixelWidth,
                                                          std::int32_t const pixelHeight,
                                                          bool const monochrome,
                                                          CoverArtDecodeLimits const limits)
  {
    if (pixelWidth <= 0 || pixelHeight <= 0 || pixelWidth > std::numeric_limits<int>::max() / kDecodedChannels)
    {
      return std::nullopt;
    }

    auto const optImage = decodeImage(bytes, limits);

    if (!optImage)
    {
      return std::nullopt;
    }

    auto const cropSide = std::min(optImage->width, optImage->height);

    if (cropSide <= 0)
    {
      return std::nullopt;
    }

    auto const cropX = (optImage->width - cropSide) / 2;
    auto const cropY = (optImage->height - cropSide) / 2;
    auto const inputStride = static_cast<std::ptrdiff_t>(optImage->width) * kDecodedChannels;
    auto const* cropStart = optImage->pixelsPtr.get() + (static_cast<std::ptrdiff_t>(cropY) * inputStride) +
                            (static_cast<std::ptrdiff_t>(cropX) * kDecodedChannels);

    auto const scaledWidth = static_cast<std::size_t>(pixelWidth);
    auto const scaledHeight = static_cast<std::size_t>(pixelHeight);

    if (scaledWidth > std::numeric_limits<std::size_t>::max() / scaledHeight / kDecodedChannels)
    {
      return std::nullopt;
    }

    auto scaled = std::vector<unsigned char>(scaledWidth * scaledHeight * kDecodedChannels);

    if (::stbir_resize_uint8_srgb(cropStart,
                                  cropSide,
                                  cropSide,
                                  static_cast<std::int32_t>(inputStride),
                                  scaled.data(),
                                  pixelWidth,
                                  pixelHeight,
                                  pixelWidth * kDecodedChannels,
                                  STBIR_RGBA) == nullptr)
    {
      return std::nullopt;
    }

    if (monochrome)
    {
      // Pack gray and alpha into the same buffer, behind the unread RGBA pixels.
      for (std::size_t offset = 0; offset < scaled.size(); offset += kDecodedChannels)
      {
        scaled[offset / 2] = luma(scaled[offset], scaled[offset + 1], scaled[offset + 2]);
        scaled[(offset / 2) + 1] = scaled[offset + 3];
      }
    }

    auto png = PngOutput{
      .bytes = {},
      .maximumBytes = limits.maximumGeneratedBytes,
      .exceeded = false,
    };
    // stb owns this callback signature and requires its exact C `int` size.
    // NOLINTNEXTLINE(aobus-modernize-use-sized-integer-types)
    auto const appendChunk = [](void* context, void* data, int size)
    {
      auto* out = static_cast<PngOutput*>(context);
      auto const chunk = std::span{static_cast<std::byte const*>(data), static_cast<std::size_t>(size)};

      if (out->exceeded || chunk.size() > out->maximumBytes - std::min(out->bytes.size(), out->maximumBytes))
      {
        out->exceeded = true;
        return;
      }

      out->bytes.insert(out->bytes.end(), chunk.begin(), chunk.end());
    };

    auto const channels = monochrome ? STBI_grey_alpha : STBI_rgb_alpha;

    if (::stbi_write_png_to_func(
          appendChunk, &png, pixelWidth, pixelHeight, channels, scaled.data(), pixelWidth * channels) == 0 ||
        png.exceeded)
    {
      return std::nullopt;
    }

    return std::move(png.bytes);
  }

  std::string kittyDeleteImageEscape(std::uint32_t const imageId)
  {
    return std::format("\033_Ga=d,i={},q=2;\033\\", imageId);
  }

  std::string kittyImageEscape(std::span<std::byte const> pngBytes,
                               std::int32_t const columns,
                               std::int32_t const rows,
                               std::uint32_t const imageId)
  {
    if (pngBytes.empty() || columns <= 0 || rows <= 0)
    {
      return {};
    }

    auto const encoded = utility::base64Encode(pngBytes);
    auto output = std::string{};
    std::size_t offset = 0;
    bool first = true;

    while (offset < encoded.size())
    {
      auto const chunkSize = std::min(kKittyPayloadChunkSize, encoded.size() - offset);

      if (auto const hasMore = offset + chunkSize < encoded.size(); first)
      {
        output.append(
          std::format("\033_Ga=T,i={},f=100,t=d,c={},r={},q=2,m={};", imageId, columns, rows, hasMore ? 1 : 0));
        first = false;
      }
      else
      {
        output.append(std::format("\033_Gm={};", hasMore ? 1 : 0));
      }

      output.append(encoded, offset, chunkSize);
      output.append("\033\\");
      offset += chunkSize;
    }

    return output;
  }

  double acceptedCellAspectRatio(double const cellWidth, double const cellHeight) noexcept
  {
    if (cellWidth <= 0.0 || cellHeight <= 0.0)
    {
      return kDefaultCellAspectRatio;
    }

    auto const ratio = cellWidth / cellHeight;

    // A ratio far outside a plausible cell shape is a terminal reporting
    // nonsense rather than an unusual font, so it does not get to size artwork.
    return ratio >= kMinimumCellAspectRatio && ratio <= kMaximumCellAspectRatio ? ratio : kDefaultCellAspectRatio;
  }

  std::int32_t coverArtColumns(std::int32_t const rows, double const cellAspectRatio) noexcept
  {
    if (rows <= 0)
    {
      return kCoverArtDefaultColumns;
    }

    auto const ratio = (cellAspectRatio >= kMinimumCellAspectRatio && cellAspectRatio <= kMaximumCellAspectRatio)
                         ? cellAspectRatio
                         : kDefaultCellAspectRatio;

    auto const rawCols = static_cast<double>(rows) / ratio;
    return std::clamp(static_cast<std::int32_t>(std::round(rawCols)), kMinimumCoverArtColumns, kMaximumCoverArtColumns);
  }

  ftxui::Element renderCoverArtPreview(std::optional<CoverArtRows> const& optPreview, bool const monochrome)
  {
    using namespace ftxui;

    if (!optPreview || optPreview->empty())
    {
      return {};
    }

    auto const columns = static_cast<std::int32_t>(optPreview->front().size());
    auto const rows = static_cast<std::int32_t>(optPreview->size());

    auto lines = Elements{};
    lines.reserve(optPreview->size());

    for (auto const& row : *optPreview)
    {
      auto cells = Elements{};
      cells.reserve(row.size());

      for (auto const& cell : row)
      {
        cells.push_back(monochrome ? text(cellShade(cell)) : text("▀") | cellColor(cell));
      }

      lines.push_back(hbox(std::move(cells)));
    }

    return vbox(std::move(lines)) | size(WIDTH, EQUAL, columns) | size(HEIGHT, EQUAL, rows);
  }
} // namespace ao::tui
