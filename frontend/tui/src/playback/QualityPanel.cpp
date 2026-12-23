// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/playback/QualityPanel.h"

#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/shell/ShellInteractionModel.h"
#include <ao/audio/QualityAnalyzer.h>
#include <ao/i18n/MessageCatalog.h>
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
  uimodel::AobusSoulRgb qualityIndicatorColor(uimodel::AudioQualityCategory const category)
  {
    switch (category)
    {
      case uimodel::AudioQualityCategory::Medal: return uimodel::kAobusSoulRadiant;
      case uimodel::AudioQualityCategory::Positive: return uimodel::kAobusSoulFlowing;
      case uimodel::AudioQualityCategory::Diagnostic:
      case uimodel::AudioQualityCategory::Warning: return uimodel::kAobusSoulTurbulent;
      case uimodel::AudioQualityCategory::Clipped: return uimodel::kAobusSoulBurning;
      case uimodel::AudioQualityCategory::Informational:
      case uimodel::AudioQualityCategory::Unknown: return uimodel::kAobusSoulVeiled;
    }

    return uimodel::kAobusSoulVeiled;
  }

  namespace
  {
    ftxui::Element qualityDot(uimodel::AudioQualityCategory const category)
    {
      auto const color = qualityIndicatorColor(category);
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
      auto const empty = i18n::requiredText(textCatalog, i18n::MessageId::TuiPlaybackNoAudioPipeline);
      contentColumns = std::max(contentColumns, cellWidth(empty));
      rows.push_back(text(empty) | dim);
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
          qualityDot(uimodel::audioFindingCategory(finding)),
          text(" " + findingText) | dim,
        }));
      }
    }

    auto const presentation = formatter.presentation(state.quality);

    if (!presentation.headline.empty())
    {
      contentColumns = std::max(contentColumns, cellWidth("● ") + cellWidth(presentation.headline));
      rows.push_back(separator());
      rows.push_back(hbox({
        qualityDot(presentation.category),
        paragraph(" " + presentation.headline),
      }));
    }

    if (!presentation.channelNote.empty())
    {
      contentColumns = std::max(contentColumns, cellWidth(presentation.channelNote));
      rows.push_back(paragraph(presentation.channelNote) | dim);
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
