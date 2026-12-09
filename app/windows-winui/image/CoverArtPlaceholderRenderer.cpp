// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "image/CoverArtPlaceholderRenderer.h"

#include <ao/uimodel/presentation/CoverArtPlaceholder.h>

#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Shapes.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace ao::winui
{
  namespace
  {
    constexpr double kRegularMonogramScale = 0.58;
    constexpr double kCompactMonogramScale = 0.46;
    constexpr std::uint8_t kOpaqueAlpha = 255;
    constexpr std::uint8_t kVinylLabelAlpha = 245;
    constexpr std::uint8_t kFallbackAccentRed = 0x06;
    constexpr std::uint8_t kFallbackAccentGreen = 0xB6;
    constexpr std::uint8_t kFallbackAccentBlue = 0xD4;
    constexpr std::uint8_t kVinylLabelRed = 42;
    constexpr std::uint8_t kVinylLabelGreen = 49;
    constexpr std::uint8_t kVinylLabelBlue = 60;
    constexpr std::uint16_t kNeutralMixWeight = 7;
    constexpr std::uint16_t kAccentMixWeight = 3;
    constexpr std::uint16_t kTotalMixWeight = 10;
    constexpr std::size_t kRgbHexLength = 7;
    constexpr std::size_t kRedHexOffset = 1;
    constexpr std::size_t kGreenHexOffset = 3;
    constexpr std::size_t kBlueHexOffset = 5;
    constexpr std::uint8_t kHexadecimalLetterOffset = 10;
    constexpr double kDefaultCoverSide = 48.0;
    constexpr double kMinimumMonogramFontSize = 10.0;
    constexpr double kNoteMargin = 4.0;
    constexpr double kSoulOpacity = 0.22;
    constexpr double kVinylViewBoxSide = 256.0;
    constexpr double kVinylAccentDiameter = 228.0;
    constexpr double kMinimumVinylAccentDiameter = 12.0;
    constexpr double kVinylAccentStroke = 1.5;
    constexpr double kMinimumVinylAccentStroke = 1.0;
    constexpr double kVinylAccentOpacity = 0.36;
    constexpr double kMinimumVinylLabelDiameter = 8.0;
    constexpr double kVinylLabelDiameterDivisor = 3.0;
    constexpr double kMinimumSpindleRadius = 0.75;
    constexpr double kSpindleRadius = 3.0;

    winrt::Windows::UI::Color color(uimodel::CoverArtPlaceholderRgb const value) noexcept
    {
      return {.A = kOpaqueAlpha, .R = value.red, .G = value.green, .B = value.blue};
    }

    std::uint8_t hexChannel(std::string_view const value, std::size_t const offset) noexcept
    {
      auto const nibble = [](char const character) noexcept -> std::uint8_t
      {
        if (character >= '0' && character <= '9')
        {
          return static_cast<std::uint8_t>(character - '0');
        }

        if (character >= 'A' && character <= 'F')
        {
          return static_cast<std::uint8_t>(character - 'A' + kHexadecimalLetterOffset);
        }

        if (character >= 'a' && character <= 'f')
        {
          return static_cast<std::uint8_t>(character - 'a' + kHexadecimalLetterOffset);
        }

        return 0;
      };
      return static_cast<std::uint8_t>((nibble(value[offset]) << 4U) | nibble(value[offset + 1]));
    }

    winrt::Windows::UI::Color themeColor(std::string_view const value) noexcept
    {
      if (value.size() != kRgbHexLength || value.front() != '#')
      {
        return {
          .A = kOpaqueAlpha,
          .R = kFallbackAccentRed,
          .G = kFallbackAccentGreen,
          .B = kFallbackAccentBlue,
        };
      }

      return {
        .A = kOpaqueAlpha,
        .R = hexChannel(value, kRedHexOffset),
        .G = hexChannel(value, kGreenHexOffset),
        .B = hexChannel(value, kBlueHexOffset),
      };
    }

    winrt::Windows::UI::Color mutedLabelColor(winrt::Windows::UI::Color const accent) noexcept
    {
      constexpr auto kMixChannel = [](std::uint8_t const neutral, std::uint8_t const value) noexcept
      {
        return static_cast<std::uint8_t>(((static_cast<std::uint16_t>(neutral) * kNeutralMixWeight) +
                                          (static_cast<std::uint16_t>(value) * kAccentMixWeight)) /
                                         kTotalMixWeight);
      };
      return {
        .A = kVinylLabelAlpha,
        .R = kMixChannel(kVinylLabelRed, accent.R),
        .G = kMixChannel(kVinylLabelGreen, accent.G),
        .B = kMixChannel(kVinylLabelBlue, accent.B),
      };
    }

    double squareSide(winrt::Microsoft::UI::Xaml::FrameworkElement const& element) noexcept
    {
      auto const sideFrom = [](double const width, double const height) noexcept
      {
        return std::isfinite(width) && width > 0.0 && std::isfinite(height) && height > 0.0 ? std::min(width, height)
                                                                                            : 0.0;
      };

      auto current = element;

      while (current)
      {
        if (auto const actual = sideFrom(current.ActualWidth(), current.ActualHeight()); actual > 0.0)
        {
          return actual;
        }

        if (auto const declared = sideFrom(current.Width(), current.Height()); declared > 0.0)
        {
          return declared;
        }

        current = winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetParent(current)
                    .try_as<winrt::Microsoft::UI::Xaml::FrameworkElement>();
      }

      return kDefaultCoverSide;
    }

    std::wstring_view assetPath(uimodel::CoverArtPlaceholderStyle const style) noexcept
    {
      using Style = uimodel::CoverArtPlaceholderStyle;

      switch (style)
      {
        case Style::Note: return L"ms-appx:///Assets/NoCover/note.svg";
        case Style::Vinyl: return L"ms-appx:///Assets/NoCover/vinyl.svg";
        case Style::Equalizer: return L"ms-appx:///Assets/NoCover/equalizer.svg";
        case Style::Soul: return L"ms-appx:///Assets/Brand/SoulMark.svg";
        case Style::Monogram: return {};
      }

      return L"ms-appx:///Assets/NoCover/note.svg";
    }
  } // namespace

  void renderCoverArtPlaceholder(winrt::Microsoft::UI::Xaml::Controls::Grid const& root,
                                 uimodel::CoverArtPlaceholderPresentation const& presentation,
                                 std::string_view const themeAccent)
  {
    using namespace winrt;
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;
    using namespace Microsoft::UI::Xaml::Media;

    root.Background(nullptr);
    root.Children().Clear();
    auto const logicalSize = squareSide(root);

    if (presentation.style == uimodel::CoverArtPlaceholderStyle::Monogram)
    {
      auto const text = TextBlock{};
      text.Text(to_hstring(presentation.monogram));
      auto const scale = presentation.monogramSize == uimodel::CoverArtPlaceholderMonogramSize::Compact
                           ? kCompactMonogramScale
                           : kRegularMonogramScale;
      text.FontSize(std::max(kMinimumMonogramFontSize, logicalSize * scale));
      text.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
      text.Foreground(SolidColorBrush{color(presentation.monogramColor)});
      text.HorizontalAlignment(HorizontalAlignment::Center);
      text.VerticalAlignment(VerticalAlignment::Center);
      root.Children().Append(text);
      return;
    }

    auto const image = Image{};
    image.Source(Microsoft::UI::Xaml::Media::Imaging::BitmapImage{
      winrt::Windows::Foundation::Uri{hstring{assetPath(presentation.style)}}});
    image.Stretch(Stretch::Uniform);
    image.Margin(presentation.style == uimodel::CoverArtPlaceholderStyle::Note
                   ? Thickness{
                       .Left = kNoteMargin,
                       .Top = kNoteMargin,
                       .Right = kNoteMargin,
                       .Bottom = kNoteMargin,
                     }
                   : Thickness{});
    image.Opacity(presentation.style == uimodel::CoverArtPlaceholderStyle::Soul ? kSoulOpacity : 1.0);
    root.Children().Append(image);

    if (presentation.style != uimodel::CoverArtPlaceholderStyle::Vinyl)
    {
      return;
    }

    auto const accentSize =
      std::max(kMinimumVinylAccentDiameter, logicalSize * kVinylAccentDiameter / kVinylViewBoxSide);
    auto const accent = Shapes::Ellipse{};
    accent.Width(accentSize);
    accent.Height(accentSize);
    accent.Stroke(SolidColorBrush{themeColor(themeAccent)});
    accent.StrokeThickness(std::max(kMinimumVinylAccentStroke, logicalSize * kVinylAccentStroke / kVinylViewBoxSide));
    accent.Opacity(kVinylAccentOpacity);
    accent.HorizontalAlignment(HorizontalAlignment::Center);
    accent.VerticalAlignment(VerticalAlignment::Center);
    root.Children().Append(accent);

    auto const labelSize = std::max(kMinimumVinylLabelDiameter, logicalSize / kVinylLabelDiameterDivisor);
    auto const labelRadius = labelSize / 2.0;
    auto const spindleRadius = std::max(kMinimumSpindleRadius, logicalSize * kSpindleRadius / kVinylViewBoxSide);
    auto const labelGeometry = GeometryGroup{};
    labelGeometry.FillRule(FillRule::EvenOdd);
    auto const outerLabel = EllipseGeometry{};
    outerLabel.Center({static_cast<float>(labelRadius), static_cast<float>(labelRadius)});
    outerLabel.RadiusX(labelRadius);
    outerLabel.RadiusY(labelRadius);
    labelGeometry.Children().Append(outerLabel);
    auto const spindleHole = EllipseGeometry{};
    spindleHole.Center({static_cast<float>(labelRadius), static_cast<float>(labelRadius)});
    spindleHole.RadiusX(spindleRadius);
    spindleHole.RadiusY(spindleRadius);
    labelGeometry.Children().Append(spindleHole);

    auto const label = Shapes::Path{};
    label.Data(labelGeometry);
    label.Fill(SolidColorBrush{mutedLabelColor(themeColor(themeAccent))});
    label.Width(labelSize);
    label.Height(labelSize);
    label.Stretch(Stretch::None);
    label.HorizontalAlignment(HorizontalAlignment::Center);
    label.VerticalAlignment(VerticalAlignment::Center);
    root.Children().Append(label);
  }
} // namespace ao::winui
