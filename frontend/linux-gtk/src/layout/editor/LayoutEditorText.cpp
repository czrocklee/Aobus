// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "linux-gtk/layout/editor/LayoutEditorText.h"

#include "linux-gtk/i18n/GtkText.h"
#include <ao/i18n/GtkMessageId.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/utility/UnicodeText.h>

#include <array>
#include <ranges>
#include <string>
#include <string_view>

namespace ao::gtk::layout::editor
{
  namespace
  {
    using i18n::GtkMessageId;
    using i18n::SharedMessageId;

    struct VocabularyEntry final
    {
      std::string_view source;
      i18n::MessageRef messageId;
    };

    constexpr auto kVocabulary = std::to_array<VocabularyEntry>({
      {.source = "Containers", .messageId = SharedMessageId::LayoutCategoryContainers},
      {.source = "Decorators", .messageId = SharedMessageId::LayoutCategoryDecorators},
      {.source = "Tracks", .messageId = SharedMessageId::LayoutCategoryTracks},
      {.source = "Playback", .messageId = SharedMessageId::LayoutCategoryPlayback},
      {.source = "Status", .messageId = SharedMessageId::LayoutCategoryStatus},
      {.source = "Generic", .messageId = SharedMessageId::LayoutCategoryGeneric},
      {.source = "Application", .messageId = SharedMessageId::LayoutCategoryApplication},
      {.source = "Library", .messageId = SharedMessageId::LayoutCategoryLibrary},
      {.source = "Layout", .messageId = SharedMessageId::LayoutCategoryLayout},
      {.source = "Box", .messageId = SharedMessageId::LayoutComponentBox},
      {.source = "Split Pane", .messageId = SharedMessageId::LayoutComponentSplitPane},
      {.source = "Label", .messageId = SharedMessageId::LayoutComponentLabel},
      {.source = "Action Button", .messageId = SharedMessageId::LayoutComponentActionButton},
      {.source = "Menu Button", .messageId = SharedMessageId::LayoutComponentMenuButton},
      {.source = "Menu Bar", .messageId = SharedMessageId::LayoutComponentMenuBar},
      {.source = "Track Table", .messageId = SharedMessageId::LayoutComponentTrackTable},
      {.source = "Quick Filter", .messageId = SharedMessageId::LayoutComponentQuickFilter},
      {.source = "Presentation Button", .messageId = SharedMessageId::LayoutComponentPresentationButton},
      {.source = "Cover Art", .messageId = SharedMessageId::LayoutComponentCoverArt},
      {.source = "Transport Button", .messageId = SharedMessageId::LayoutComponentTransportButton},
      {.source = "Soul Button", .messageId = SharedMessageId::LayoutComponentSoulButton},
      {.source = "Seek Slider", .messageId = SharedMessageId::LayoutComponentSeekSlider},
      {.source = "Time Label", .messageId = SharedMessageId::LayoutComponentTimeLabel},
      {.source = "Volume Control", .messageId = SharedMessageId::LayoutComponentVolumeControl},
      {.source = "Output Device Selector", .messageId = SharedMessageId::LayoutComponentOutputDeviceSelector},
      {.source = "Activity Status", .messageId = SharedMessageId::LayoutComponentActivityStatus},
      {.source = "Track Count", .messageId = SharedMessageId::LayoutComponentTrackCount},
      {.source = "Selection Info", .messageId = SharedMessageId::LayoutComponentSelectionInfo},
      {.source = "Status Message", .messageId = SharedMessageId::LayoutComponentStatusMessage},
      {.source = "Now Playing Status", .messageId = GtkMessageId::LayoutComponentNowPlayingStatus},
      {.source = "Playback Details", .messageId = GtkMessageId::LayoutComponentPlaybackDetails},
      {.source = "Library Tree", .messageId = GtkMessageId::LayoutComponentLibraryTree},
      {.source = "Playback Cover Art", .messageId = GtkMessageId::LayoutComponentPlaybackCoverArt},
      {.source = "Soul Play/Pause Button", .messageId = GtkMessageId::LayoutComponentSoulPlayPause},
      {.source = "Quality Indicator", .messageId = GtkMessageId::LayoutComponentQualityIndicator},
      {.source = "Audio Pipeline Panel", .messageId = GtkMessageId::LayoutComponentAudioPipelinePanel},
      {.source = "Current Title Label", .messageId = GtkMessageId::LayoutComponentCurrentTitleLabel},
      {.source = "Current Artist Label", .messageId = GtkMessageId::LayoutComponentCurrentArtistLabel},
      {.source = "Separator", .messageId = GtkMessageId::LayoutComponentSeparator},
      {.source = "Spacer", .messageId = GtkMessageId::LayoutComponentSpacer},
      {.source = "Scroll Window", .messageId = GtkMessageId::LayoutComponentScrollWindow},
      {.source = "Tabs", .messageId = GtkMessageId::LayoutComponentTabs},
      {.source = "Responsive Class", .messageId = GtkMessageId::LayoutComponentResponsiveClass},
      {.source = "Center Box", .messageId = GtkMessageId::LayoutComponentCenterBox},
      {.source = "Open Library Button", .messageId = GtkMessageId::LayoutComponentOpenLibraryButton},
      {.source = "Workspace with Detail", .messageId = GtkMessageId::LayoutComponentWorkspaceWithDetail},
      {.source = "Collapsible Split", .messageId = GtkMessageId::LayoutComponentCollapsibleSplit},
      {.source = "Detail Scope", .messageId = GtkMessageId::LayoutComponentDetailScope},
      {.source = "Field Grid", .messageId = GtkMessageId::LayoutComponentFieldGrid},
      {.source = "Tag Editor", .messageId = GtkMessageId::LayoutComponentTagEditor},
      {.source = "Selection Region", .messageId = GtkMessageId::LayoutComponentSelectionRegion},
      {.source = "Detail Undo Bar", .messageId = GtkMessageId::LayoutComponentDetailUndoBar},
      {.source = "Text", .messageId = SharedMessageId::LayoutPropertyText},
      {.source = "Orientation", .messageId = SharedMessageId::LayoutPropertyOrientation},
      {.source = "Spacing", .messageId = SharedMessageId::LayoutPropertySpacing},
      {.source = "Variant", .messageId = SharedMessageId::LayoutPropertyVariant},
      {.source = "Placeholder Style", .messageId = SharedMessageId::LayoutPropertyPlaceholderStyle},
      {.source = "Command", .messageId = SharedMessageId::LayoutPropertyCommand},
      {.source = "Stroke Width", .messageId = SharedMessageId::LayoutPropertyStrokeWidth},
      {.source = "Glyph Scale", .messageId = SharedMessageId::LayoutPropertyGlyphScale},
      {.source = "Mode", .messageId = SharedMessageId::LayoutPropertyMode},
      {.source = "Idle Behavior", .messageId = GtkMessageId::LayoutPropertyIdleBehavior},
      {.source = "Max Text Chars", .messageId = GtkMessageId::LayoutPropertyMaxTextChars},
      {.source = "Glyph", .messageId = GtkMessageId::LayoutPropertyGlyph},
      {.source = "Show Full Logo", .messageId = GtkMessageId::LayoutPropertyShowFullLogo},
      {.source = "Target Size", .messageId = GtkMessageId::LayoutPropertyTargetSize},
      {.source = "Force Square", .messageId = GtkMessageId::LayoutPropertyForceSquare},
      {.source = "Action", .messageId = GtkMessageId::LayoutPropertyAction},
      {.source = "Show Label", .messageId = GtkMessageId::LayoutPropertyShowLabel},
      {.source = "Size", .messageId = GtkMessageId::LayoutPropertySize},
      {.source = "Icon (Symbolic)", .messageId = GtkMessageId::LayoutPropertyIconSymbolic},
      {.source = "Style", .messageId = GtkMessageId::LayoutPropertyStyle},
      {.source = "Homogeneous", .messageId = GtkMessageId::LayoutPropertyHomogeneous},
      {.source = "H. Scroll Policy", .messageId = GtkMessageId::LayoutPropertyHorizontalScrollPolicy},
      {.source = "V. Scroll Policy", .messageId = GtkMessageId::LayoutPropertyVerticalScrollPolicy},
      {.source = "Min Content Width", .messageId = GtkMessageId::LayoutPropertyMinContentWidth},
      {.source = "Min Content Height", .messageId = GtkMessageId::LayoutPropertyMinContentHeight},
      {.source = "Propagate Nat. Width", .messageId = GtkMessageId::LayoutPropertyPropagateNaturalWidth},
      {.source = "Propagate Nat. Height", .messageId = GtkMessageId::LayoutPropertyPropagateNaturalHeight},
      {.source = "Tab Title", .messageId = GtkMessageId::LayoutPropertyTabTitle},
      {.source = "Tab Icon", .messageId = GtkMessageId::LayoutPropertyTabIcon},
      {.source = "Axis", .messageId = GtkMessageId::LayoutPropertyAxis},
      {.source = "Compact Max", .messageId = GtkMessageId::LayoutPropertyCompactMax},
      {.source = "Regular Max", .messageId = GtkMessageId::LayoutPropertyRegularMax},
      {.source = "Class Prefix", .messageId = GtkMessageId::LayoutPropertyClassPrefix},
      {.source = "Slot", .messageId = GtkMessageId::LayoutPropertySlot},
      {.source = "View Source", .messageId = GtkMessageId::LayoutPropertyViewSource},
      {.source = "Group Cover Placeholder", .messageId = GtkMessageId::LayoutPropertyGroupCoverPlaceholder},
      {.source = "Position", .messageId = GtkMessageId::LayoutPropertyPosition},
      {.source = "Initial Position (%)", .messageId = SharedMessageId::LayoutPropertyInitialPosition},
      {.source = "Resize Start", .messageId = GtkMessageId::LayoutPropertyResizeStart},
      {.source = "Shrink Start", .messageId = GtkMessageId::LayoutPropertyShrinkStart},
      {.source = "Resize End", .messageId = GtkMessageId::LayoutPropertyResizeEnd},
      {.source = "Shrink End", .messageId = GtkMessageId::LayoutPropertyShrinkEnd},
      {.source = "Collapse Side", .messageId = GtkMessageId::LayoutPropertyCollapseSide},
      {.source = "Initially Revealed", .messageId = GtkMessageId::LayoutPropertyInitiallyRevealed},
      {.source = "CSS Classes", .messageId = GtkMessageId::LayoutPropertyCssClasses},
      {.source = "Categories", .messageId = GtkMessageId::LayoutPropertyCategories},
      {.source = "Show When", .messageId = GtkMessageId::LayoutPropertyShowWhen},
      {.source = "Show Placeholder", .messageId = GtkMessageId::LayoutPropertyShowPlaceholder},
      {.source = "Expand Horizontal", .messageId = SharedMessageId::LayoutPropertyExpandHorizontal},
      {.source = "Expand Vertical", .messageId = SharedMessageId::LayoutPropertyExpandVertical},
      {.source = "Horizontal Align", .messageId = SharedMessageId::LayoutPropertyHorizontalAlign},
      {.source = "Vertical Align", .messageId = SharedMessageId::LayoutPropertyVerticalAlign},
      {.source = "Width Request", .messageId = SharedMessageId::LayoutPropertyWidthRequest},
      {.source = "Height Request", .messageId = SharedMessageId::LayoutPropertyHeightRequest},
      {.source = "ambient", .messageId = GtkMessageId::LayoutValueAmbient},
      {.source = "classicInline", .messageId = GtkMessageId::LayoutValueClassicInline},
      {.source = "hidden", .messageId = GtkMessageId::LayoutValueHidden},
      {.source = "reserve", .messageId = GtkMessageId::LayoutValueReserve},
      {.source = "small", .messageId = GtkMessageId::LayoutValueSmall},
      {.source = "normal", .messageId = GtkMessageId::LayoutValueNormal},
      {.source = "large", .messageId = GtkMessageId::LayoutValueLarge},
      {.source = "flat", .messageId = GtkMessageId::LayoutValueFlat},
      {.source = "raised", .messageId = GtkMessageId::LayoutValueRaised},
      {.source = "circular", .messageId = GtkMessageId::LayoutValueCircular},
      {.source = "suggested", .messageId = GtkMessageId::LayoutValueSuggested},
      {.source = "destructive", .messageId = GtkMessageId::LayoutValueDestructive},
      {.source = "monogram", .messageId = SharedMessageId::LayoutValueMonogram},
      {.source = "note", .messageId = SharedMessageId::LayoutValueNote},
      {.source = "vinyl", .messageId = SharedMessageId::LayoutValueVinyl},
      {.source = "equalizer", .messageId = SharedMessageId::LayoutValueEqualizer},
      {.source = "soul", .messageId = SharedMessageId::LayoutValueSoul},
      {.source = "sigil", .messageId = GtkMessageId::LayoutValueSigil},
      {.source = "seal", .messageId = GtkMessageId::LayoutValueSeal},
      {.source = "horizontal", .messageId = SharedMessageId::LayoutValueHorizontal},
      {.source = "vertical", .messageId = SharedMessageId::LayoutValueVertical},
      {.source = "jumpToAlbum", .messageId = GtkMessageId::LayoutValueJumpToAlbum},
      {.source = "inline", .messageId = GtkMessageId::LayoutValueInline},
      {.source = "compact", .messageId = SharedMessageId::LayoutValueCompact},
      {.source = "tooltip", .messageId = GtkMessageId::LayoutValueTooltip},
      {.source = "reveal", .messageId = GtkMessageId::LayoutValueReveal},
      {.source = "playPause", .messageId = SharedMessageId::PlaybackActionPlayPause},
      {.source = "filterByField", .messageId = GtkMessageId::LayoutValueFilterByField},
      {.source = "start", .messageId = SharedMessageId::LayoutValueStart},
      {.source = "end", .messageId = SharedMessageId::LayoutValueEnd},
      {.source = "automatic", .messageId = GtkMessageId::LayoutValueAutomatic},
      {.source = "always", .messageId = GtkMessageId::LayoutValueAlways},
      {.source = "never", .messageId = GtkMessageId::LayoutValueNever},
      {.source = "width", .messageId = GtkMessageId::LayoutValueWidth},
      {.source = "height", .messageId = GtkMessageId::LayoutValueHeight},
      {.source = "fill", .messageId = SharedMessageId::LayoutValueFill},
      {.source = "center", .messageId = SharedMessageId::LayoutValueCenter},
    });
  } // namespace

  std::string diagnosticText(std::string_view const text)
  {
    auto result = std::string{};
    result.reserve(text.size());

    for (auto const [index, part] : text | std::views::split('\n') | std::views::enumerate)
    {
      if (index != 0)
      {
        result += '\n';
      }

      if (auto const line = std::string_view{part}; !line.contains('\0') && utility::validateUtf8(line))
      {
        result += line;
      }
      else
      {
        result += utility::quoteDiagnosticText(line);
      }
    }

    return result;
  }

  std::string presetDiagnostic(i18n::MessageCatalog const& textCatalog,
                               std::string_view const presetId,
                               std::string_view const detail)
  {
    return i18n::requiredFormat(textCatalog,
                                SharedMessageId::LayoutValidationPreset,
                                {{"preset", diagnosticText(presetId)}, {"detail", diagnosticText(detail)}});
  }

  std::string layoutEditorVocabularyText(i18n::MessageCatalog const& textCatalog, std::string_view const sourceText)
  {
    if (sourceText.empty())
    {
      return gtkText(textCatalog, SharedMessageId::LayoutNone);
    }

    for (auto const& entry : kVocabulary)
    {
      if (entry.source == sourceText)
      {
        return gtkText(textCatalog, entry.messageId);
      }
    }

    return std::string{sourceText};
  }
} // namespace ao::gtk::layout::editor
