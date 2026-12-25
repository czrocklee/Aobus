// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/playback/QualityPanel.h"

#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/shell/ShellInteractionModel.h"
#include <ao/audio/QualityAnalyzer.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/playback/output/PlaybackOutputText.h>
#include <ao/uimodel/playback/quality/AudioQualityFormatter.h>
#include <ao/uimodel/playback/soul/AobusSoulViewModel.h>

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>

#ifdef RGB
#undef RGB
#endif

namespace ao::tui
{
  QualityIndicatorStyle qualityIndicatorStyle(uimodel::AudioQualityCategory const category)
  {
    using uimodel::AudioQualityCategory;

    switch (category)
    {
      case AudioQualityCategory::Medal: return {.symbol = "*", .color = uimodel::kAobusSoulRadiant};
      case AudioQualityCategory::Positive: return {.symbol = "+", .color = uimodel::kAobusSoulFlowing};
      case AudioQualityCategory::Diagnostic: return {.symbol = "~", .color = uimodel::kAobusSoulTurbulent};
      case AudioQualityCategory::Warning: return {.symbol = "!", .color = uimodel::kAobusSoulTurbulent};
      case AudioQualityCategory::Clipped: return {.symbol = "X", .color = uimodel::kAobusSoulBurning};
      case AudioQualityCategory::Informational: return {.symbol = "i", .color = uimodel::kAobusSoulVeiled};
      case AudioQualityCategory::Unknown: break;
    }

    return {.symbol = "?", .color = uimodel::kAobusSoulVeiled};
  }

  namespace
  {
    ftxui::Element qualityIndicator(uimodel::AudioQualityCategory const category)
    {
      auto const [symbol, color] = qualityIndicatorStyle(category);

      if (style::isMonochrome())
      {
        return ftxui::text(symbol);
      }

      return ftxui::text("●") | ftxui::color(ftxui::Color::RGB(color.red, color.green, color.blue));
    }

    std::string qualityNodeLine(uimodel::AudioQualityFormatter const& formatter,
                                audio::NodeQualityAssessment const& assessment)
    {
      auto nodeLine = formatter.nodeTypeLabel(assessment.nodeType);

      if (!assessment.nodeName.empty())
      {
        nodeLine.append(" ");
        nodeLine.append(assessment.nodeName);
      }

      if (assessment.optFormat)
      {
        nodeLine.append(" (");
        nodeLine.append(formatter.formatLabel(*assessment.optFormat));
        nodeLine.push_back(')');
      }

      return nodeLine;
    }
  } // namespace

  QualityPanelView qualityPanel(i18n::MessageCatalog const& textCatalog,
                                rt::PlaybackTransportSnapshot const& state,
                                KeymapPlan const& keymapPlan,
                                std::int32_t const terminalColumns)
  {
    using namespace ftxui;

    auto const title = overlayLabel(textCatalog, Overlay::QualityPanel);
    auto const deviceName = uimodel::selectedOutputDeviceName(textCatalog, state.output).value_or(std::string{});
    auto const footer = overlayHint(textCatalog, keymapPlan, Overlay::QualityPanel);
    auto const titleColumns = cellWidth(title) + (deviceName.empty() ? 0 : cellWidth(" ─ ") + cellWidth(deviceName));
    auto contentColumns = std::max(titleColumns, cellWidth(footer));
    auto rows = Elements{};

    if (state.quality.assessments.empty())
    {
      auto const empty = i18n::requiredText(textCatalog, i18n::SharedMessageId::PlaybackNoAudioPipeline);
      contentColumns = std::max(contentColumns, cellWidth(empty));
      rows.push_back(text(empty));
    }

    auto const formatter = uimodel::AudioQualityFormatter{textCatalog};

    for (auto const& assessment : state.quality.assessments)
    {
      auto const nodeLine = qualityNodeLine(formatter, assessment);
      contentColumns = std::max(contentColumns, cellWidth(nodeLine));
      rows.push_back(text(nodeLine));

      for (auto const& finding : assessment.findings)
      {
        auto const findingText = formatter.findingLabel(finding);

        if (findingText.empty())
        {
          continue;
        }

        contentColumns = std::max(contentColumns, cellWidth("  ● ") + cellWidth(findingText));
        rows.push_back(hbox({
          text("  "),
          qualityIndicator(uimodel::audioFindingCategory(finding)),
          text(" " + findingText),
        }));
      }
    }

    auto const presentation = formatter.presentation(state.quality);

    if (!presentation.headline.empty())
    {
      contentColumns = std::max(contentColumns, cellWidth("● ") + cellWidth(presentation.headline));
      rows.push_back(separator());
      rows.push_back(hbox({
        qualityIndicator(presentation.category),
        paragraph(" " + presentation.headline),
      }));
    }

    if (!presentation.channelNote.empty())
    {
      contentColumns = std::max(contentColumns, cellWidth(presentation.channelNote));
      rows.push_back(paragraph(presentation.channelNote));
    }

    rows.push_back(separator());
    rows.push_back(style::panelFooterHint(footer));

    auto const columns = style::popupPanelColumnsForContent(contentColumns, terminalColumns);
    return {
      .elementPtr = style::popupPanel(title, vbox(std::move(rows)), style::PanelOptions{.rightTitle = deviceName}) |
                    size(WIDTH, EQUAL, columns),
      .columns = columns,
    };
  }
} // namespace ao::tui
