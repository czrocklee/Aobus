// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/common/AccessibleLabel.h"
#include "linux-gtk/common/UiWorkflow.h"
#include "linux-gtk/i18n/GtkText.h"
#include "linux-gtk/layout/component/ComponentRegistrations.h"
#include "linux-gtk/layout/component/track/TrackCreditsEditor.h"
#include "linux-gtk/layout/component/track/TrackDetailScope.h"
#include "linux-gtk/layout/component/track/TrackDetailUndo.h"
#include "linux-gtk/layout/component/track/TrackFieldGridCustomControls.h"
#include "linux-gtk/layout/component/track/TrackFieldGridOperationProbe.h"
#include "linux-gtk/layout/component/track/TrackFieldGridRows.h"
#include "linux-gtk/layout/component/track/TrackFieldGridText.h"
#include "linux-gtk/layout/component/track/TrackFieldGridWidgets.h"
#include "linux-gtk/layout/runtime/ComponentRegistry.h"
#include "linux-gtk/layout/runtime/LayoutBuildContext.h"
#include "linux-gtk/layout/runtime/LayoutComponent.h"
#include "linux-gtk/track/TrackFieldUi.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/LifetimeScope.h>
#include <ao/async/Runtime.h>
#include <ao/async/Subscription.h>
#include <ao/i18n/GtkMessageId.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/MetadataValueCompleter.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/projection/TrackDetailSnapshot.h>
#include <ao/uimodel/field/TrackFieldFormatter.h>
#include <ao/uimodel/layout/component/LayoutSchema.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/detail/TrackCustomMetadata.h>
#include <ao/uimodel/library/detail/TrackFieldGrid.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>
#include <ao/uimodel/library/track/TrackAuthoring.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <glibmm/main.h>
#include <gtkmm/box.h>
#include <gtkmm/enums.h>
#include <gtkmm/grid.h>
#include <gtkmm/label.h>
#include <gtkmm/sizegroup.h>
#include <gtkmm/widget.h>
#include <pangomm/layout.h>
#include <sigc++/adaptors/track_obj.h>
#include <sigc++/scoped_connection.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::gtk::layout
{
  using namespace uimodel;
  using i18n::GtkMessageId;
  using i18n::SharedMessageId;
  namespace
  {
    constexpr float kLabelOpacity = 0.6F;

    class ColumnWidthAnchor final : public Gtk::Widget
    {
    public:
      explicit ColumnWidthAnchor(std::string_view cssClass)
      {
        set_halign(Gtk::Align::FILL);
        set_hexpand(false);
        set_can_target(false);
        set_focusable(false);
        set_overflow(Gtk::Overflow::HIDDEN);
        set_size_request(0, -1);
        set_visible(true);
        add_css_class(std::string{cssClass});
      }

      void setWidgets(std::vector<Gtk::Widget*> widgets)
      {
        _widgets = std::move(widgets);
        queue_resize();
      }

    protected:
      Gtk::SizeRequestMode get_request_mode_vfunc() const override { return Gtk::SizeRequestMode::HEIGHT_FOR_WIDTH; }

      void measure_vfunc(Gtk::Orientation orientation,
                         int /*forSize*/,
                         int& minimum,
                         int& natural,
                         int& minimumBaseline,
                         int& naturalBaseline) const override
      {
        minimumBaseline = -1;
        naturalBaseline = -1;
        minimum = 0;
        natural = 0;

        if (orientation != Gtk::Orientation::HORIZONTAL)
        {
          return;
        }

        for (auto const* const widget : _widgets)
        {
          if (widget == nullptr)
          {
            continue;
          }

          std::int32_t labelMinimum = 0;
          std::int32_t labelNatural = 0;
          std::int32_t labelMinimumBaseline = -1;
          std::int32_t labelNaturalBaseline = -1;
          widget->measure(
            Gtk::Orientation::HORIZONTAL, -1, labelMinimum, labelNatural, labelMinimumBaseline, labelNaturalBaseline);
          natural = std::max(natural, labelNatural);
        }
      }

      void size_allocate_vfunc(int /*width*/, int /*height*/, int /*baseline*/) override {}

    private:
      std::vector<Gtk::Widget*> _widgets;
    };

    using namespace track_field_grid;

    class TrackFieldGridComponent final : public LayoutComponent
    {
    public:
      TrackFieldGridComponent(async::Runtime& asyncRuntime,
                              uimodel::LibraryEditing editing,
                              rt::CompletionService& completion,
                              rt::NotificationService& notifications,
                              i18n::MessageCatalog textCatalog,
                              LayoutBuildContext& ctx,
                              LayoutNode const& node)
        : _textCatalog{std::move(textCatalog)}
        , _editCoordinator{ctx.parentWindow}
        , _async{asyncRuntime}
        , _editing{editing}
        , _completion{completion}
        , _notifications{notifications}
        , _scope{ctx.detailScope}
        , _detailUndo{ctx.detailUndo}
        , _creditsEditor{asyncRuntime,
                         editing,
                         completion,
                         notifications,
                         _textCatalog,
                         ctx.detailScope,
                         ctx.detailUndo}
        , _metadataHeader{gtkText(_textCatalog, SharedMessageId::TrackMetadataHeading)}
        , _technicalHeader{gtkText(_textCatalog, SharedMessageId::TrackAudioPropertiesHeading)}
        , _showAllFieldsButton{gtkText(_textCatalog, SharedMessageId::TrackShowEmptyFields)}
        , _addMetadataButton{_textCatalog}
        , _compositePrimarySizeGroupPtr{Gtk::SizeGroup::create(Gtk::SizeGroup::Mode::HORIZONTAL)}
        , _compositeSecondarySizeGroupPtr{Gtk::SizeGroup::create(Gtk::SizeGroup::Mode::HORIZONTAL)}
      {
        _showAllFieldsButton.set_has_frame(false);
        _showAllFieldsButton.add_css_class("ao-detail-show-all-button");
        _showAllFieldsButton.add_css_class("ao-clickable");
        _showAllFieldsButton.set_halign(Gtk::Align::START);
        _showAllFieldsButton.set_size_request(0, -1);

        if (auto* const labelWidget = _showAllFieldsButton.get_child(); labelWidget != nullptr)
        {
          if (auto* const label = dynamic_cast<Gtk::Label*>(labelWidget); label != nullptr)
          {
            label->set_ellipsize(Pango::EllipsizeMode::END);
            label->set_size_request(0, -1);
          }
        }

        _showAllFieldsButton.signal_clicked().connect([this] { handleToggleShowEmptyMetadata(); });

        _metadataHeader.button.signal_clicked().connect([this] { handleToggleMetadata(); });
        _technicalHeader.button.signal_clicked().connect([this] { handleToggleTechnical(); });

        _metadataHeader.addCssClass("ao-track-detail-section-meta");
        _technicalHeader.addCssClass("ao-track-detail-section-tech");

        _metadataActionBox.set_hexpand(true);
        _metadataActionBox.add_css_class("ao-detail-field-action-row");
        _metadataActionSpacer.set_hexpand(true);
        _metadataActionSpacer.set_size_request(0, -1);
        _metadataActionBox.append(_showAllFieldsButton);
        _metadataActionBox.append(_metadataActionSpacer);
        _metadataActionBox.append(_addMetadataButton.button());

        updateHeaderStyles();

        _wrapper.setGrid(_grid);
        _wrapper.set_vexpand(true);
        _grid.set_hexpand(true);
        _grid.set_column_spacing(kGridColumnSpacing);
        _grid.set_row_spacing(4);
        _grid.set_valign(Gtk::Align::START);
        _grid.set_vexpand(true);
        _valueColumnWidthAnchor.set_hexpand(true);

        auto const requestedCategories =
          node.propertyOr<std::vector<std::string>>("categories", {"metadata", "technical"});
        auto const includesCategory = [&requestedCategories](std::string_view const category)
        {
          return std::ranges::any_of(
            requestedCategories, [category](std::string const& item) { return item == category; });
        };

        _metadataCategoryEnabled = includesCategory("metadata");

        auto const projection = uimodel::buildTrackFieldGridSchema(uimodel::TrackFieldGridSchemaOptions{
          .includeMetadata = _metadataCategoryEnabled,
          .includeTechnical = includesCategory("technical"),
        });

        for (auto const field : projection.metadataFields)
        {
          // Category previews belong to the scoped list editor, never scalar entries.
          if (rt::creditKindForTrackField(field))
          {
            continue;
          }

          _metadataRows.emplace_back(field);
          configureBuiltInRow(_metadataRows.back());
        }

        for (auto const fields : projection.compositeMetadataFields)
        {
          _compositeRows.emplace_back(fields.primaryField, fields.secondaryField);
          configureCompositeRow(_compositeRows.back());
        }

        for (auto const field : projection.technicalFields)
        {
          _technicalRows.emplace_back(field);
          configureBuiltInRow(_technicalRows.back(), true);
        }

        buildAddMetadataUi();
        buildGrid();

        if (_scope != nullptr)
        {
          _scopeConn = _scope->signalSnapshotChanged().connect([this](auto const& snap) { handleSnapshot(snap); });
          handleSnapshot(_scope->snapshot());
        }
      }

      ~TrackFieldGridComponent() override = default;

      TrackFieldGridComponent(TrackFieldGridComponent const&) = delete;
      TrackFieldGridComponent& operator=(TrackFieldGridComponent const&) = delete;
      TrackFieldGridComponent(TrackFieldGridComponent&&) = delete;
      TrackFieldGridComponent& operator=(TrackFieldGridComponent&&) = delete;

      Gtk::Widget& widget() override { return _wrapper; }

    private:
      static constexpr std::int32_t kGridColumnSpacing = 12;
      static constexpr std::int32_t kValueColWidth = 3;
      static constexpr std::int32_t kFieldRowHeight = 28;
      // Keep metadata values useful in narrow detail panes; the tooltip retains the complete key.
      static constexpr std::int32_t kKeyLabelMaxWidthChars = 12;

      void updateMetadataRowVisibility(BuiltInRow& row, rt::TrackDetailSnapshot const& snap) const
      {
        auto const text = uimodel::formatTrackFieldDisplayText(
          _textCatalog, row.field, snap, gtkText(_textCatalog, SharedMessageId::TrackMultipleValues), true);
        auto const show = shouldShowTrackFieldGridMetadataFieldRow(TrackFieldGridMetadataFieldVisibility{
          .metadataExpanded = _metadataExpanded,
          .showEmptyMetadata = _showEmptyMetadata,
          .editorEditing = row.valueEditor.isEditing(),
          .hasDisplayText = !text.empty(),
        });
        row.labelSlot.set_visible(show);
        row.valueSlot.set_visible(show);
      }

      void updateMetadataRowVisibility(CompositeBuiltInRow& row, rt::TrackDetailSnapshot const& snap) const
      {
        auto const primText = uimodel::formatTrackFieldDisplayText(
          _textCatalog, row.primaryField, snap, uimodel::kCompositeMixedTrackText, false);
        auto const secText = uimodel::formatTrackFieldDisplayText(
          _textCatalog, row.secondaryField, snap, uimodel::kCompositeMixedTrackText, false);
        auto const show = shouldShowCompositeMetadataRow(CompositeMetadataVisibility{
          .metadataExpanded = _metadataExpanded,
          .showEmptyMetadata = _showEmptyMetadata,
          .primaryEditorEditing = row.primaryEditor.isEditing(),
          .secondaryEditorEditing = row.secondaryEditor.isEditing(),
          .hasPrimaryDisplayText = !primText.empty(),
          .hasSecondaryDisplayText = !secText.empty(),
        });
        row.labelSlot.set_visible(show);
        row.valueSlot.set_visible(show);
      }

      void updateHeaderLabels(rt::TrackDetailSnapshot const& snap)
      {
        if (_metadataExpanded)
        {
          _metadataHeader.label.set_text(gtkText(_textCatalog, SharedMessageId::TrackMetadataHeading));
        }
        else
        {
          auto const titleText = validUtf8Text(
            uimodel::formatTrackFieldDisplayText(_textCatalog,
                                                 rt::TrackField::Title,
                                                 snap,
                                                 gtkText(_textCatalog, SharedMessageId::TrackMultipleValues),
                                                 true));
          auto const artistText = validUtf8Text(
            uimodel::formatTrackFieldDisplayText(_textCatalog,
                                                 rt::TrackField::Artist,
                                                 snap,
                                                 gtkText(_textCatalog, SharedMessageId::TrackMultipleValues),
                                                 true));

          _metadataHeader.label.set_text(titleText.empty() && artistText.empty()
                                           ? gtkText(_textCatalog, SharedMessageId::TrackMetadataHeading)
                                           : uimodel::formatMetadataHeader(titleText, artistText));
        }

        if (_technicalExpanded)
        {
          _technicalHeader.label.set_text(gtkText(_textCatalog, SharedMessageId::TrackAudioPropertiesHeading));
        }
        else
        {
          auto const codec =
            validUtf8Text(uimodel::formatTrackFieldDisplayText(_textCatalog, rt::TrackField::Codec, snap, "", false));
          auto const sampleRate = validUtf8Text(
            uimodel::formatTrackFieldDisplayText(_textCatalog, rt::TrackField::SampleRate, snap, "", false));
          auto const bitDepth = validUtf8Text(
            uimodel::formatTrackFieldDisplayText(_textCatalog, rt::TrackField::BitDepth, snap, "", false));

          _technicalHeader.label.set_text(codec.empty() && sampleRate.empty() && bitDepth.empty()
                                            ? gtkText(_textCatalog, SharedMessageId::TrackAudioPropertiesHeading)
                                            : uimodel::formatTechnicalHeader(codec, sampleRate, bitDepth));
        }
      }

      void updateMetadataVisibility()
      {
        _creditsEditor.updateVisibility(_metadataExpanded, _showEmptyMetadata);

        for (auto& row : _metadataRows)
        {
          row.labelSlot.set_visible(_metadataExpanded);
          row.valueSlot.set_visible(_metadataExpanded);
        }

        for (auto& row : _compositeRows)
        {
          row.labelSlot.set_visible(_metadataExpanded);
          row.valueSlot.set_visible(_metadataExpanded);
        }

        _metadataActionSlot.set_visible(_metadataExpanded);

        for (auto& row : _customRows)
        {
          row.labelSlot.set_visible(_metadataExpanded);
          row.valueSlot.set_visible(_metadataExpanded);
        }

        _metadataHeader.label.set_text(gtkText(_textCatalog, SharedMessageId::TrackMetadataHeading));
      }

      void updateMetadataVisibility(rt::TrackDetailSnapshot const& snap)
      {
        _creditsEditor.updateVisibility(_metadataExpanded, _showEmptyMetadata);

        for (auto& row : _metadataRows)
        {
          updateMetadataRowVisibility(row, snap);
        }

        for (auto& row : _compositeRows)
        {
          updateMetadataRowVisibility(row, snap);
        }

        _metadataActionSlot.set_visible(_metadataExpanded);

        for (std::uint32_t i = 0U; i < snap.customMetadata.size() && i < _customRows.size(); ++i)
        {
          updateCustomRow(_customRows[i], snap.customMetadata[i]);
        }

        updateHeaderLabels(snap);
      }

      void handleToggleShowEmptyMetadata()
      {
        _showEmptyMetadata = !_showEmptyMetadata;
        _showAllFieldsButton.set_label(
          gtkText(_textCatalog,
                  _showEmptyMetadata ? SharedMessageId::TrackHideEmptyFields : SharedMessageId::TrackShowEmptyFields));

        if (_scope != nullptr)
        {
          updateMetadataVisibility(_scope->snapshot());
        }
        else
        {
          updateMetadataVisibility();
        }
      }

      void handleToggleMetadata()
      {
        _metadataExpanded = !_metadataExpanded;
        _metadataHeader.setExpanded(_metadataExpanded);
        updateHeaderStyles();

        if (_scope != nullptr)
        {
          updateMetadataVisibility(_scope->snapshot());
        }
        else
        {
          updateMetadataVisibility();
        }
      }

      void handleToggleTechnical()
      {
        _technicalExpanded = !_technicalExpanded;
        _technicalHeader.setExpanded(_technicalExpanded);
        updateHeaderStyles();

        if (_scope != nullptr)
        {
          updateHeaderLabels(_scope->snapshot());
        }

        for (auto& row : _technicalRows)
        {
          row.labelSlot.set_visible(_technicalExpanded);
          row.valueSlot.set_visible(_technicalExpanded);
        }
      }

      void updateHeaderStyles()
      {
        auto const toggleClass = [](auto& header, bool const expanded)
        {
          if (expanded)
          {
            header.button.remove_css_class("is-collapsed");
          }
          else
          {
            header.button.add_css_class("is-collapsed");
          }
        };

        toggleClass(_metadataHeader, _metadataExpanded);
        toggleClass(_technicalHeader, _technicalExpanded);
      }

      void handleSnapshot(rt::TrackDetailSnapshot const& snap)
      {
        if (_optEditSnapshot && _optEditSnapshot->trackIds != snap.trackIds)
        {
          invalidateEditSession();
        }

        for (auto& row : _metadataRows)
        {
          updateBuiltInRow(row, snap);
        }

        for (auto& row : _technicalRows)
        {
          updateBuiltInRow(row, snap);
        }

        for (auto& row : _compositeRows)
        {
          updateCompositeRow(row, snap);
        }

        updateCustomRows(snap);
        updateMetadataVisibility(snap);
      }

      bool matchesSelection(std::vector<TrackId> const& trackIds) const
      {
        return _scope != nullptr && _scope->snapshot().trackIds == trackIds;
      }

      // Enter or focus-leave may reach the editor after a new selection reaches the grid but before its retirement
      // idle.
      bool canCommitEdit() const
      {
        return !_editRetirement.connected() && _optEditSnapshot && matchesSelection(_optEditSnapshot->trackIds) &&
               _optEditSession && _optEditSession->isCurrent();
      }

      void configureBuiltInRow(BuiltInRow& row, bool isTechnical = false)
      {
        auto const* def = rt::trackFieldDefinition(row.field);
        configureKeyLabel(
          row.label, std::string{def != nullptr ? uimodel::trackFieldLabel(_textCatalog, def->field) : ""});

        row.label.set_opacity(kLabelOpacity);
        row.label.add_css_class("ao-property-label");

        configureValueBox(row.valueBox);
        configureValueEditor(row.valueEditor);
        row.valueEditor.add_css_class("ao-property-value");

        if (isTechnical)
        {
          row.label.add_css_class("ao-detail-field-technical");
          row.valueEditor.add_css_class("ao-detail-field-technical-value");
        }

        if (row.editable)
        {
          _editCoordinator.registerEditor(row.valueEditor, [this] { beginEditSession(); });

          if (rt::supportsTrackFieldValueCompletion(row.field))
          {
            row.valueEditor.setCompletionProvider(
              _textCatalog, rt::MetadataValueCompleter{_completion, row.field}.asProvider());
          }

          row.valueEditor.add_css_class("ao-property-editable");
          row.valueEditor.signalCommitted().connect(
            [this, field = row.field]
            {
              if (canCommitEdit())
              {
                handleBuiltInEdited(field);
              }
              else
              {
                restoreFieldEditor(field);
              }

              clearEditSession();
            });
          row.valueEditor.signalCanceled().connect(
            [this, field = row.field]
            {
              clearEditSession();

              restoreFieldEditor(field);
            });
        }
      }

      void configureCompositeRow(CompositeBuiltInRow& row)
      {
        auto const* def = rt::trackFieldDefinition(row.primaryField);
        configureKeyLabel(
          row.label, std::string{def != nullptr ? uimodel::trackFieldLabel(_textCatalog, def->field) : ""});

        row.label.set_opacity(kLabelOpacity);
        row.label.add_css_class("ao-property-label");

        configureValueBox(row.valueBox);
        row.separatorLabel.set_opacity(kLabelOpacity);

        configureValueEditor(row.primaryEditor);
        row.primaryEditor.add_css_class("ao-property-value");
        row.primaryEditor.removeMaxWidthConstraint();
        row.primaryEditor.set_hexpand(false);
        row.primaryEditor.set_halign(Gtk::Align::START);
        _compositePrimarySizeGroupPtr->add_widget(row.primaryEditor);

        configureValueEditor(row.secondaryEditor);
        row.secondaryEditor.add_css_class("ao-property-value");
        row.secondaryEditor.removeMaxWidthConstraint();
        row.secondaryEditor.set_hexpand(false);
        row.secondaryEditor.set_halign(Gtk::Align::START);
        _compositeSecondarySizeGroupPtr->add_widget(row.secondaryEditor);

        auto const bindEditor = [this](DetailFieldEditor& editor, bool isEditable, rt::TrackField field)
        {
          if (isEditable)
          {
            _editCoordinator.registerEditor(editor, [this] { beginEditSession(); });

            if (rt::supportsTrackFieldValueCompletion(field))
            {
              editor.setCompletionProvider(_textCatalog, rt::MetadataValueCompleter{_completion, field}.asProvider());
            }

            editor.add_css_class("ao-property-editable");
            editor.signalCommitted().connect(
              [this, field]
              {
                if (canCommitEdit())
                {
                  handleCompositeEdited(field);
                }
                else
                {
                  restoreFieldEditor(field);
                }

                clearEditSession();
              });
            editor.signalCanceled().connect(
              [this, field]
              {
                clearEditSession();

                restoreFieldEditor(field);
              });
          }
        };

        bindEditor(row.primaryEditor, row.primaryEditableFlag, row.primaryField);
        bindEditor(row.secondaryEditor, row.secondaryEditableFlag, row.secondaryField);
      }

      void updateBuiltInRow(BuiltInRow& row, rt::TrackDetailSnapshot const& snap)
      {
        if (row.valueEditor.isEditing())
        {
          return;
        }

        auto const displayText = validUtf8Text(uimodel::formatTrackFieldDisplayText(
          _textCatalog, row.field, snap, gtkText(_textCatalog, SharedMessageId::TrackMultipleValues), true));
        row.valueEditor.setText(displayText);
        row.valueEditor.set_tooltip_text(displayText);
      }

      void updateCompositeRow(CompositeBuiltInRow& row, rt::TrackDetailSnapshot const& snap)
      {
        auto const updateField = [this](
                                   DetailFieldEditor& editor, rt::TrackField field, rt::TrackDetailSnapshot const& snap)
        {
          if (editor.isEditing())
          {
            return;
          }

          auto const displayText = validUtf8Text(
            uimodel::formatTrackFieldDisplayText(_textCatalog, field, snap, uimodel::kCompositeMixedTrackText, false));
          editor.setText(displayText);
          editor.set_tooltip_text(displayText);
        };

        updateField(row.primaryEditor, row.primaryField, snap);
        updateField(row.secondaryEditor, row.secondaryField, snap);
      }

      bool tryApplyFieldEdit(rt::TrackField field,
                             std::string_view newValue,
                             rt::TrackDetailSnapshot const& snap,
                             std::string_view mixedText,
                             bool showTechnicalUnknown)
      {
        auto const* uiDef = trackFieldUiDefinition(field);

        if (uiDef == nullptr || uiDef->parseInlineEdit == nullptr || !uimodel::canWriteTrackFieldPatch(field) ||
            !_optEditSession)
        {
          return false;
        }

        auto const oldText = validUtf8Text(
          uimodel::formatTrackFieldDisplayText(_textCatalog, field, snap, mixedText, showTechnicalUnknown));
        auto const newText = std::string{newValue};

        if (newText == oldText)
        {
          return true;
        }

        auto const editValueRes = uiDef->parseInlineEdit(newText);

        if (!editValueRes)
        {
          APP_LOG_ERROR("Failed to parse edit value for {}: {}", rt::trackFieldId(field), editValueRes.error().message);
          _notifications.post(rt::NotificationSeverity::Error,
                              field == rt::TrackField::RecordingDate
                                ? gtkText(_textCatalog, SharedMessageId::TrackRecordingDateInvalid)
                                : editValueRes.error().message,
                              rt::NotificationLifetime::history());
          return false;
        }

        auto patch = rt::MetadataPatch{};

        if (!uimodel::tryWriteTrackFieldPatch(patch, field, *editValueRes))
        {
          return false;
        }

        auto trackIds = snap.trackIds;
        spawnUiTask(_async,
                    _tasks,
                    *this,
                    "metadata update",
                    _optEditSession->submitMetadataAsync(std::move(patch)),
                    [field, newText, oldText, trackIds = std::move(trackIds)](
                      TrackFieldGridComponent* owner, Result<uimodel::TrackMetadataSubmitResult> replyRes)
                    {
                      if (owner->tryReportMetadataSubmissionFailure(replyRes, "Metadata update"))
                      {
                        if (owner->matchesSelection(trackIds))
                        {
                          owner->restoreFieldEditor(field);
                        }

                        return;
                      }

                      if (owner->matchesSelection(trackIds))
                      {
                        owner->setFieldEditorText(
                          field, replyRes->status == rt::AuthoringStatus::Applied ? newText : oldText);
                      }
                    });
        return true;
      }

      void handleBuiltInEdited(rt::TrackField field)
      {
        auto* row = findMetadataRow(field);

        if (row == nullptr || !row->editable || row->valueEditor.isEditing() || !_optEditSnapshot || !_optEditSession)
        {
          return;
        }

        auto const& snap = *_optEditSnapshot;

        if (snap.trackIds.empty())
        {
          return;
        }

        auto const newValue = row->valueEditor.text().raw();

        if (isProtectedFieldEditValue(
              field, snap, newValue, gtkText(_textCatalog, SharedMessageId::TrackMultipleValues), false))
        {
          return;
        }

        if (!tryApplyFieldEdit(
              field, newValue, snap, gtkText(_textCatalog, SharedMessageId::TrackMultipleValues), true))
        {
          updateBuiltInRow(*row, snap);
        }
      }

      void handleCompositeEdited(rt::TrackField field)
      {
        auto* row = findCompositeBuiltInRow(field);

        if (row == nullptr || !_optEditSnapshot || !_optEditSession)
        {
          return;
        }

        bool const isPrimary = (row->primaryField == field);
        bool const editable = isPrimary ? row->primaryEditableFlag : row->secondaryEditableFlag;
        auto const& editor = isPrimary ? row->primaryEditor : row->secondaryEditor;

        if (!editable || editor.isEditing())
        {
          return;
        }

        auto const& snap = *_optEditSnapshot;
        auto const newValue = editor.text().raw();

        if (isProtectedFieldEditValue(field, snap, newValue, uimodel::kCompositeMixedTrackText, true))
        {
          return;
        }

        if (!tryApplyFieldEdit(field, newValue, snap, uimodel::kCompositeMixedTrackText, false))
        {
          updateCompositeRow(*row, snap);
        }
      }

      void updateCustomRows(rt::TrackDetailSnapshot const& snap)
      {
        bool const selectedTracksChanged = _customSectionHasSelectedTracks != !snap.trackIds.empty();
        bool keysChanged = (snap.customMetadata.size() != _customRows.size());

        if (!keysChanged)
        {
          for (std::uint32_t i = 0U; i < snap.customMetadata.size(); ++i)
          {
            if (snap.customMetadata[i].key != _customRows[i].key)
            {
              keysChanged = true;
              break;
            }
          }
        }

        if (keysChanged || selectedTracksChanged)
        {
          for (auto& row : _customRows)
          {
            _editCoordinator.forgetEditor(row.editor);
          }

          _customRows.clear();

          for (auto const& item : snap.customMetadata)
          {
            _customRows.emplace_back(item.key, kGridColumnSpacing);
            configureCustomRow(_customRows.back());
          }

          buildGrid();
        }

        for (std::uint32_t i = 0U; i < snap.customMetadata.size(); ++i)
        {
          updateCustomRow(_customRows[i], snap.customMetadata[i]);
        }
      }

      void configureCustomRow(CustomRow& row)
      {
        configureKeyLabel(row.label, validUtf8Text(row.key));
        row.label.set_opacity(kLabelOpacity);
        row.label.add_css_class("ao-property-label");

        configureValueBox(row.valueBox);
        configureValueEditor(row.editor);
        row.editor.add_css_class("ao-property-value");
        row.editor.add_css_class("ao-property-editable");
        _editCoordinator.registerEditor(row.editor, [this] { beginEditSession(); });
        row.editor.signalCommitted().connect(
          [this, key = row.key]
          {
            if (canCommitEdit())
            {
              handleCustomEdited(key);
            }
            else
            {
              restoreCustomEditor(key);
            }

            clearEditSession();
          });
        row.editor.signalCanceled().connect(
          [this, key = row.key]
          {
            clearEditSession();
            restoreCustomEditor(key);
          });

        row.deleteButton.set_icon_name("user-trash-symbolic");
        row.deleteButton.set_halign(Gtk::Align::END);
        row.deleteButton.set_hexpand(false);
        row.deleteButton.set_has_frame(false);
        row.deleteButton.add_css_class("ao-icon-button");
        row.deleteButton.add_css_class("ao-detail-field-delete");
        setTooltipAndAccessibleLabel(row.deleteButton, gtkText(_textCatalog, SharedMessageId::CustomMetadataDelete));
        row.deleteButton.signal_clicked().connect([this, key = row.key] { handleCustomDeleted(key); });

        row.partialIcon.set_from_icon_name("dialog-warning-symbolic");
        row.partialIcon.set_opacity(kLabelOpacity);
        row.partialIcon.set_tooltip_text(gtkText(_textCatalog, SharedMessageId::TrackMissingOnSome));
      }

      void restoreCustomEditor(std::string const& key)
      {
        if (auto* row = findCustomRow(key); row != nullptr && _scope != nullptr)
        {
          auto const& items = _scope->snapshot().customMetadata;

          if (auto const it = std::ranges::find(items, key, &rt::CustomMetadataItem::key); it != items.end())
          {
            updateCustomRow(*row, *it);
          }
        }
      }

      void updateCustomRow(CustomRow& row, rt::CustomMetadataItem const& item)
      {
        auto const displayText = validUtf8Text(uimodel::formatTrackCustomMetadataDisplayText(
          item, gtkText(_textCatalog, SharedMessageId::TrackMultipleValues)));
        auto const show = shouldShowTrackFieldGridMetadataFieldRow(TrackFieldGridMetadataFieldVisibility{
          .metadataExpanded = _metadataExpanded,
          .showEmptyMetadata = _showEmptyMetadata,
          .editorEditing = row.editor.isEditing(),
          .hasDisplayText = !displayText.empty(),
        });
        row.labelSlot.set_visible(show);
        row.valueSlot.set_visible(show);

        if (row.editor.isEditing())
        {
          return;
        }

        row.editor.setText(displayText);
        row.editor.set_tooltip_text(displayText);
        row.partialIcon.set_visible(!item.presentOnAll);
      }

      void submitCustomMetadataValue(uimodel::TrackAuthoringSession& session,
                                     std::string key,
                                     std::string_view const value,
                                     std::vector<TrackId> trackIds,
                                     bool const clearInputs)
      {
        auto submission = session.submitMetadataAsync(uimodel::makeCustomMetadataUpdatePatch(key, value));
        spawnUiTask(_async,
                    _tasks,
                    *this,
                    clearInputs ? "custom metadata add" : "custom metadata update",
                    std::move(submission),
                    [key = std::move(key), trackIds = std::move(trackIds), clearInputs](
                      TrackFieldGridComponent* owner, Result<uimodel::TrackMetadataSubmitResult> replyRes)
                    {
                      auto const operation = clearInputs ? std::string_view{"Custom metadata add"}
                                                         : std::string_view{"Custom metadata update"};

                      if (owner->tryReportMetadataSubmissionFailure(replyRes, operation))
                      {
                        return;
                      }

                      if (replyRes->status == rt::AuthoringStatus::Applied && owner->_detailUndo != nullptr)
                      {
                        owner->_detailUndo->clearIfAffectsCustomMetadata(key, trackIds);
                      }

                      if (clearInputs && owner->matchesSelection(trackIds))
                      {
                        owner->_addMetadataButton.clearInputs();
                      }
                    });
      }

      void handleCustomEdited(std::string key)
      {
        auto const* row = findCustomRow(key);

        if (row == nullptr || row->editor.isEditing() || !_optEditSnapshot || !_optEditSession)
        {
          return;
        }

        auto const& snap = *_optEditSnapshot;
        auto const newValue = row->editor.text().raw();

        if (uimodel::isProtectedTrackCustomMetadataEditText(
              newValue, gtkText(_textCatalog, SharedMessageId::TrackMultipleValues)))
        {
          return;
        }

        submitCustomMetadataValue(*_optEditSession, std::move(key), newValue, snap.trackIds, false);
      }

      void handleCustomDeleted(std::string key)
      {
        if (_scope == nullptr)
        {
          return;
        }

        auto const snap = _scope->snapshot();
        auto preparedRes = [&] -> Result<std::pair<uimodel::TrackAuthoringSession, std::optional<std::string>>>
        {
          auto const snapshot = _editing.library().snapshot();
          auto sessionRes = uimodel::TrackAuthoringSession::begin(_editing, snap.trackIds, snapshot);

          if (!sessionRes)
          {
            return std::unexpected{sessionRes.error()};
          }

          // Bind and read the undo PRE in one snapshot, never the possibly
          // lagging projection. Common present empty values remain eligible;
          // mixed or missing values allow deletion without an undo opportunity.
          auto optCommonValue = std::optional<std::string>{};
          bool eligible = true;

          for (auto const trackId : sessionRes->targetIds())
          {
            auto optValue = snapshot.trackCustomMetadataValue(trackId, key);

            if (!optValue || (optCommonValue && *optCommonValue != *optValue))
            {
              eligible = false;
              break;
            }

            if (!optCommonValue)
            {
              optCommonValue = std::move(*optValue);
            }
          }

          if (!sessionRes->isCurrent())
          {
            return makeError(Error::Code::InvalidState, gtkText(_textCatalog, GtkMessageId::TrackEditStale));
          }

          return std::pair{std::move(*sessionRes), eligible ? std::move(optCommonValue) : std::nullopt};
        }();

        if (!preparedRes)
        {
          APP_LOG_ERROR("Custom metadata delete could not start: {}", preparedRes.error().message);
          _notifications.post(
            rt::NotificationSeverity::Error, preparedRes.error().message, rt::NotificationLifetime::history());
          return;
        }

        // Only owning values escape preparation; its snapshot is released before submission.
        auto [session, optPrevValue] = std::move(*preparedRes);

        auto submission = session.submitMetadataAsync(uimodel::makeCustomMetadataDeletePatch(key));
        auto trackIds = snap.trackIds;
        spawnUiTask(_async,
                    _tasks,
                    *this,
                    "custom metadata delete",
                    std::move(submission),
                    [key = std::move(key), optPrevValue, session = std::move(session), trackIds = std::move(trackIds)](
                      TrackFieldGridComponent* owner, Result<uimodel::TrackMetadataSubmitResult> replyRes) mutable
                    {
                      if (owner->tryReportMetadataSubmissionFailure(replyRes, "Custom metadata delete"))
                      {
                        return;
                      }

                      if (replyRes->status == rt::AuthoringStatus::Applied && optPrevValue &&
                          owner->matchesSelection(trackIds) && owner->_detailUndo != nullptr)
                      {
                        owner->_detailUndo->presentCustomMetadataDeletedUndo(
                          std::move(key), *optPrevValue, std::move(session));
                      }
                    });
      }

      void handleCustomAdded(std::string key, std::string value)
      {
        if (_scope == nullptr)
        {
          return;
        }

        auto const& snap = _scope->snapshot();

        if (uimodel::validateCustomMetadataAddition(snap, key) != uimodel::CustomMetadataAddValidation::Accepted)
        {
          _addMetadataButton.markKeyError();
          return;
        }

        _addMetadataButton.popdown();

        auto sessionRes = uimodel::TrackAuthoringSession::begin(_editing, snap.trackIds);

        if (!sessionRes)
        {
          APP_LOG_ERROR("Custom metadata add could not start: {}", sessionRes.error().message);
          _notifications.post(
            rt::NotificationSeverity::Error, sessionRes.error().message, rt::NotificationLifetime::history());
          return;
        }

        submitCustomMetadataValue(*sessionRes, std::move(key), value, snap.trackIds, true);
      }

      bool tryReportMetadataSubmissionFailure(Result<uimodel::TrackMetadataSubmitResult> const& res,
                                              std::string_view operation)
      {
        auto message = std::string{};

        if (!res)
        {
          message = res.error().message;
        }
        else
        {
          switch (res->status)
          {
            case rt::AuthoringStatus::Applied:
            case rt::AuthoringStatus::NoOp: return false;
            case rt::AuthoringStatus::Busy:
              _notifications.post(rt::NotificationSeverity::Warning,
                                  gtkText(_textCatalog, SharedMessageId::LibraryBusyTryAgain),
                                  rt::NotificationLifetime::transient());
              return true;
            case rt::AuthoringStatus::Stale: message = gtkText(_textCatalog, GtkMessageId::TrackEditStale); break;
            case rt::AuthoringStatus::Unavailable:
              message = gtkText(_textCatalog, SharedMessageId::LibraryEditingUnavailable);
              break;
          }
        }

        APP_LOG_ERROR("{} failed: {}", operation, message);
        _notifications.post(rt::NotificationSeverity::Error, message, rt::NotificationLifetime::history());
        return true;
      }

      void setFieldEditorText(rt::TrackField const field, std::string const& text)
      {
        if (auto* const row = findMetadataRow(field); row != nullptr)
        {
          row->valueEditor.setText(text);
          return;
        }

        if (auto* const row = findCompositeBuiltInRow(field); row != nullptr)
        {
          (row->primaryField == field ? row->primaryEditor : row->secondaryEditor).setText(text);
        }
      }

      void restoreFieldEditor(rt::TrackField const field)
      {
        if (_scope == nullptr)
        {
          return;
        }

        auto const& snapshot = _scope->snapshot();

        if (auto* const row = findMetadataRow(field); row != nullptr)
        {
          updateBuiltInRow(*row, snapshot);
          updateMetadataRowVisibility(*row, snapshot);
          return;
        }

        if (auto* const row = findCompositeBuiltInRow(field); row != nullptr)
        {
          updateCompositeRow(*row, snapshot);
          updateMetadataRowVisibility(*row, snapshot);
        }
      }

      void buildGrid()
      {
        _addMetadataButton.popdown();
        clearGrid();
        std::int32_t rowIndex = 0;

        refreshColumnWidthAnchors();
        _grid.attach(_keyColumnWidthAnchor, 0, 0, 1, 1);
        _grid.attach(_valueColumnWidthAnchor, 1, 0, kValueColWidth, 1);

        auto const sectionAvailability = TrackFieldGridSectionAvailability{
          .metadataCategoryEnabled = _metadataCategoryEnabled,
          .hasMetadataFields = !_metadataRows.empty() || !_compositeRows.empty(),
          .hasSelectedTracks = (_scope != nullptr && !_scope->snapshot().trackIds.empty()),
          .hasTechnicalFields = !_technicalRows.empty(),
        };
        _customSectionHasSelectedTracks = shouldRenderCustomMetadataArea(sectionAvailability);

        if (shouldRenderMetadataSection(sectionAvailability))
        {
          _metadataHeader.setExpanded(_metadataExpanded);
          _grid.attach(_metadataHeader.button, 0, rowIndex++, 1 + kValueColWidth, 1);

          attachBuiltInGroup(_metadataRows, rowIndex, _metadataExpanded);

          for (auto& row : _compositeRows)
          {
            attachCompositeRow(row, rowIndex++);
            row.labelSlot.set_visible(_metadataExpanded);
            row.valueSlot.set_visible(_metadataExpanded);
          }

          // Its position precedes the variable custom-key area. Keep the live
          // credits surface parented across those topology rebuilds.
          if (_creditsEditor.get_parent() == nullptr)
          {
            _grid.attach(_creditsEditor, 0, rowIndex, 1 + kValueColWidth, 1);
          }

          ++rowIndex;
          _creditsEditor.updateVisibility(_metadataExpanded, _showEmptyMetadata);

          for (auto& row : _customRows)
          {
            _grid.attach(row.labelSlot, 0, rowIndex, 1, 1);
            _grid.attach(row.valueSlot, 1, rowIndex, kValueColWidth, 1);
            row.labelSlot.set_visible(_metadataExpanded);
            row.valueSlot.set_visible(_metadataExpanded);
            rowIndex++;
          }

          _showAllFieldsButton.set_visible(sectionAvailability.hasMetadataFields);
          _addMetadataButton.button().set_visible(shouldRenderCustomMetadataArea(sectionAvailability));
          _grid.attach(_metadataActionSlot, 0, rowIndex++, 1 + kValueColWidth, 1);
          _metadataActionSlot.set_visible(_metadataExpanded);
        }

        if (shouldRenderTechnicalSection(sectionAvailability))
        {
          _technicalHeader.setExpanded(_technicalExpanded);
          _grid.attach(_technicalHeader.button, 0, rowIndex++, 1 + kValueColWidth, 1);
          attachBuiltInGroup(_technicalRows, rowIndex, _technicalExpanded);
        }
      }

      void clearGrid()
      {
        for (auto* child = _grid.get_first_child(); child != nullptr;)
        {
          auto* next = child->get_next_sibling();

          if (child != &_creditsEditor)
          {
            _grid.remove(*child);
          }

          child = next;
        }
      }

      void attachBuiltInRow(BuiltInRow& row, std::int32_t const rowNum)
      {
        _grid.attach(row.labelSlot, 0, rowNum, 1, 1);
        _grid.attach(row.valueSlot, 1, rowNum, kValueColWidth, 1);
      }

      void attachCompositeRow(CompositeBuiltInRow& row, std::int32_t const rowNum)
      {
        _grid.attach(row.labelSlot, 0, rowNum, 1, 1);
        _grid.attach(row.valueSlot, 1, rowNum, kValueColWidth, 1);
      }

      void attachBuiltInGroup(std::deque<BuiltInRow>& rows, std::int32_t& rowIndex, bool const expanded)
      {
        for (auto& row : rows)
        {
          attachBuiltInRow(row, rowIndex++);
          row.labelSlot.set_visible(expanded);
          row.valueSlot.set_visible(expanded);
        }
      }

      void refreshColumnWidthAnchors()
      {
        auto keyWidgets = std::vector<Gtk::Widget*>{};
        auto valueWidgets = std::vector<Gtk::Widget*>{};
        auto const rowCount = _metadataRows.size() + _compositeRows.size() + _technicalRows.size() + _customRows.size();
        keyWidgets.reserve(rowCount);
        valueWidgets.reserve(rowCount + 1);

        for (auto& row : _metadataRows)
        {
          keyWidgets.push_back(&row.label);
          valueWidgets.push_back(&row.valueBox);
        }

        for (auto& row : _compositeRows)
        {
          keyWidgets.push_back(&row.label);
          valueWidgets.push_back(&row.valueBox);
        }

        for (auto& row : _technicalRows)
        {
          keyWidgets.push_back(&row.label);
          valueWidgets.push_back(&row.valueBox);
        }

        for (auto& row : _customRows)
        {
          keyWidgets.push_back(&row.label);
          valueWidgets.push_back(&row.valueBox);
        }

        _keyColumnWidthAnchor.setWidgets(std::move(keyWidgets));
        _valueColumnWidthAnchor.setWidgets(std::move(valueWidgets));
      }

      void configureValueBox(Gtk::Widget& box)
      {
        box.set_halign(Gtk::Align::FILL);
        box.set_hexpand(true);
        box.set_overflow(Gtk::Overflow::HIDDEN);
        box.set_size_request(0, -1);
      }

      void configureKeyLabel(Gtk::Label& label, std::string const& text)
      {
        label.set_text(text);
        label.set_halign(Gtk::Align::END);
        label.set_xalign(1.0F);
        label.set_hexpand(false);
        label.set_overflow(Gtk::Overflow::HIDDEN);
        label.set_size_request(0, -1);
        label.set_max_width_chars(kKeyLabelMaxWidthChars);
        label.set_ellipsize(Pango::EllipsizeMode::END);
        label.set_wrap(false);
        label.set_tooltip_text(text);
      }

      void configureValueEditor(DetailFieldEditor& editor)
      {
        editor.setEditActionText(gtkText(_textCatalog, SharedMessageId::EditValue));
        editor.set_halign(Gtk::Align::FILL);
        editor.set_hexpand(true);
        editor.set_overflow(Gtk::Overflow::HIDDEN);
        editor.set_size_request(0, -1);
      }

      void beginEditSession()
      {
        clearEditSession();

        if (_scope == nullptr)
        {
          return;
        }

        auto snapshot = _scope->snapshot();

        if (snapshot.trackIds.empty())
        {
          return;
        }

        auto sessionRes = uimodel::TrackAuthoringSession::begin(_editing, snapshot.trackIds);

        if (!sessionRes)
        {
          APP_LOG_ERROR("Metadata edit could not start: {}", sessionRes.error().message);
          _notifications.post(
            rt::NotificationSeverity::Error, sessionRes.error().message, rt::NotificationLifetime::history());
          return;
        }

        _optEditSnapshot.emplace(std::move(snapshot));
        _optEditSession.emplace(std::move(*sessionRes));
        _editSessionInvalidatedSubscription = _optEditSession->onInvalidated([this] { invalidateEditSession(); });
      }

      void invalidateEditSession()
      {
        // Revoke commit immediately, but let observer delivery unwind before closing the editor.
        // A switch back to the original tracks cannot revive this draft: only finishing the edit clears its idle.
        if (!_editRetirement.connected())
        {
          _editRetirement = Glib::signal_idle().connect(sigc::track_object(
            [this]
            {
              _editCoordinator.cancelActive();
              return false;
            },
            _wrapper));
        }
      }

      void clearEditSession()
      {
        _editRetirement.disconnect();
        _editSessionInvalidatedSubscription = {};
        _optEditSession.reset();
        _optEditSnapshot.reset();
      }

      void buildAddMetadataUi()
      {
        _addMetadataButton.signalAddRequested().connect([this](std::string key, std::string value)
                                                        { handleCustomAdded(std::move(key), std::move(value)); });
      }

      BuiltInRow* findMetadataRow(rt::TrackField field)
      {
        auto const it = std::ranges::find(_metadataRows, field, &BuiltInRow::field);
        return it == _metadataRows.end() ? nullptr : &*it;
      }

      CompositeBuiltInRow* findCompositeBuiltInRow(rt::TrackField field)
      {
        for (auto& row : _compositeRows)
        {
          if (row.primaryField == field || row.secondaryField == field)
          {
            return &row;
          }
        }

        return nullptr;
      }

      CustomRow* findCustomRow(std::string const& key)
      {
        for (auto& row : _customRows)
        {
          if (row.key == key)
          {
            return &row;
          }
        }

        return nullptr;
      }

      Gtk::Grid _grid;
      i18n::MessageCatalog _textCatalog;
      DetailEditCoordinator _editCoordinator;
      async::Runtime& _async;
      uimodel::LibraryEditing _editing;
      rt::CompletionService& _completion;
      rt::NotificationService& _notifications;
      TrackDetailScope* _scope;
      TrackDetailUndoController* _detailUndo;
      std::optional<uimodel::TrackAuthoringSession> _optEditSession;
      async::Subscription _editSessionInvalidatedSubscription;
      sigc::scoped_connection _editRetirement;
      std::optional<rt::TrackDetailSnapshot> _optEditSnapshot;
      std::deque<BuiltInRow> _metadataRows;
      std::deque<CompositeBuiltInRow> _compositeRows;
      std::deque<BuiltInRow> _technicalRows;
      std::deque<CustomRow> _customRows;
      TrackCreditsEditor _creditsEditor;

      bool _metadataExpanded = true;
      bool _technicalExpanded = false;
      bool _metadataCategoryEnabled = true;
      bool _customSectionHasSelectedTracks = false;

      SectionHeaderRow _metadataHeader;
      SectionHeaderRow _technicalHeader;

      Gtk::Button _showAllFieldsButton;
      Gtk::Label _metadataActionSpacer;
      AddCustomMetadataButton _addMetadataButton;
      Gtk::Box _metadataActionBox{Gtk::Orientation::HORIZONTAL, 4};
      FixedHeightWidgetSlot _metadataActionSlot{_metadataActionBox, false, false, kFieldRowHeight};
      bool _showEmptyMetadata = false;

      Glib::RefPtr<Gtk::SizeGroup> _compositePrimarySizeGroupPtr;
      Glib::RefPtr<Gtk::SizeGroup> _compositeSecondarySizeGroupPtr;

      ColumnWidthAnchor _keyColumnWidthAnchor{"ao-key-column-width-anchor"};
      ColumnWidthAnchor _valueColumnWidthAnchor{"ao-value-column-width-anchor"};

      sigc::scoped_connection _scopeConn;

      ConstrainedGridBox _wrapper;
      async::LifetimeScope _tasks;

      friend class detail::TrackFieldGridOperationProbe;
    };
  } // namespace

  namespace detail
  {
    bool TrackFieldGridOperationProbe::hasPendingSubmissions(LayoutComponent const& component)
    {
      auto const* fieldGrid = dynamic_cast<TrackFieldGridComponent const*>(&component);
      AO_EXPECTS(fieldGrid != nullptr, "Submission observation requires a track.fieldGrid component");
      AO_EXPECTS(fieldGrid->_async.callbackExecutor().isCurrent(), "Submission observation requires the GTK owner");
      return !fieldGrid->_tasks.empty();
    }
  } // namespace detail

  void registerTrackFieldGridComponent(ComponentRegistry& registry,
                                       async::Runtime& asyncRuntime,
                                       uimodel::LibraryEditing editing,
                                       rt::CompletionService& completion,
                                       rt::NotificationService& notifications,
                                       i18n::MessageCatalog const& textCatalog)
  {
    registry.registerComponent(
      {
        .id = "track.fieldGrid",
        .displayName = "Field Grid",
        .category = ComponentCategory::Track,
        .properties = {{.name = "categories", .kind = PropertyKind::StringList, .label = "Categories"}},
        .minChildren = 0,
        .optMaxChildren = 0,
      },
      [&asyncRuntime, editing, &completion, &notifications, textCatalog](
        LayoutBuildContext& ctx, LayoutNode const& node)
      {
        return std::make_unique<TrackFieldGridComponent>(
          asyncRuntime, editing, completion, notifications, textCatalog, ctx, node);
      });
  }
} // namespace ao::gtk::layout
