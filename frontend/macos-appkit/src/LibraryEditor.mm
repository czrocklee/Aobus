// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "macos-appkit/LibraryEditor.h"

#include "macos-appkit/AppKitText.h"
#include "macos-appkit/ArtworkView.h"
#include "macos-appkit/EntryCompletionAdapter.h"
#include "macos-appkit/NativeCallback.h"
#include "macos-appkit/TrackCreditsEditor.h"
#include <ao/Contract.h>
#include <ao/i18n/AppKitMessageId.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/Log.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/MetadataValueCompleter.h>
#include <ao/rt/completion/QueryExpressionCompleter.h>
#include <ao/uimodel/field/TagText.h>
#include <ao/uimodel/library/property/TrackPropertiesFormSpec.h>

#import <AppKit/AppKit.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
  NSPasteboardType const kTagNamesPasteboardType = @"org.aobus.tag-names";
  constexpr CGFloat kPropertiesHeight = 760;
  constexpr CGFloat kListHeight = 470;
  constexpr CGFloat kDeletionHeight = 420;
  constexpr CGFloat kMinimumHeight = 500;
  constexpr CGFloat kMinimumWidth = 580;
  constexpr CGFloat kInset = 24;
  constexpr CGFloat kCoverSize = 64;
  constexpr CGFloat kTitleSize = 20;
  constexpr CGFloat kBodySize = 13;
  constexpr CGFloat kCaptionSize = 11;
  constexpr CGFloat kContentGap = 12;
  constexpr CGFloat kGroupGap = 16;
  constexpr CGFloat kRowInset = 16;
  constexpr CGFloat kSectionRowGap = 6;
  constexpr CGFloat kSectionBottomInset = 10;
  constexpr CGFloat kFieldColumnGap = 10;
  constexpr CGFloat kLabelWidth = 124;
  constexpr CGFloat kActionWidth = 28;
  constexpr CGFloat kCornerRadius = 12;
  // Credits follows the five ordinary Track Properties sections.
  constexpr NSUInteger kCreditsSectionIndex = 5;
  // The List form rows are Name, Description, then the query Expression.
  constexpr NSUInteger kListExpressionFieldIndex = 2;

  using ao::appkit::nativeCallback;
  using ao::appkit::nativeText;
  using ao::appkit::utf8;
  using ao::i18n::AppKitMessageId;
  using ao::i18n::MessageRef;
  using ao::i18n::SharedMessageId;
  using ao::rt::TrackField;

  NSTextField* textLabel(NSString* text, CGFloat size, BOOL secondary = NO)
  {
    auto* const label = [NSTextField wrappingLabelWithString:text];
    label.font = [NSFont systemFontOfSize:size];
    label.textColor = secondary != NO ? NSColor.secondaryLabelColor : NSColor.labelColor;
    return label;
  }

  NSArray<NSString*>* tagTokenValues(std::vector<std::string> const& tags)
  {
    auto* const values = [NSMutableArray<NSString*> array];

    for (auto const& tag : tags)
    {
      if (!tag.empty())
      {
        [values addObject:nativeText(tag)];
      }
    }

    return values;
  }

  NSUInteger propertySection(TrackField field)
  {
    switch (field)
    {
      case TrackField::Title:
      case TrackField::Artist:
      case TrackField::Album:
      case TrackField::AlbumArtist: return 0;
      case TrackField::Genre:
      case TrackField::Year: return 1;
      case TrackField::DiscNumber:
      case TrackField::DiscTotal:
      case TrackField::TrackNumber:
      case TrackField::TrackTotal: return 2;
      case TrackField::Composer:
      case TrackField::Conductor:
      case TrackField::Ensemble:
      case TrackField::Work:
      case TrackField::Movement:
      case TrackField::Soloist:
      case TrackField::MovementNumber:
      case TrackField::MovementTotal:
      // Recording date is performance metadata, not technical file information.
      case TrackField::RecordingDate: return 3;
      default: return 4;
    }
  }
} // namespace

@interface AobusEditorSurface : NSView
@property (nonatomic) BOOL grouped;
@property (nonatomic) BOOL backdrop;
@end

@implementation AobusEditorSurface
- (BOOL)isFlipped
{
  return YES;
}
- (void)drawRect:(NSRect) [[maybe_unused]] dirtyRect
{
  if (self.grouped != NO)
  {
    [NSColor.controlBackgroundColor setFill];
    [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:kCornerRadius yRadius:kCornerRadius] fill];
  }
  else if (self.backdrop != NO)
  {
    [NSColor.windowBackgroundColor setFill];
    ::NSRectFill(self.bounds);
  }
}
@end

@interface AobusLibraryEditor ()<NSMenuItemValidation>
- (void)restoreField:(NSMenuItem*)sender;
- (void)toggleEmptyTag:(NSButton*)sender;
- (BOOL)canToggleEmptyTag;
- (void)refreshEmptyTagButton;
- (NSString*)text:(MessageRef)message;
- (void)buildProperties;
- (void)buildList;
- (void)refreshCreditsSummary;
- (void)editCredits:(NSButton*)sender;
- (void)creditsChanged;
- (void)layoutForm;
- (void)layoutDocument;
- (void)addSection:(NSString*)title expanded:(BOOL)expanded;
- (void)addField:(NSTextField*)field label:(NSString*)label section:(NSUInteger)section editable:(BOOL)editable;
- (ao::appkit::EntryCompletionAdapter*)completionControllerForField:(NSControl*)field;
- (void)dismissCompletionControllers;
- (void)detachCompletionControllers;
@end

@implementation AobusLibraryEditor {
  ao::appkit::LibraryEditorModel* _model;
  __weak NSWindow* _parent;
  NSPanel* _panel;
  AobusEditorSurface* _content;
  NSScrollView* _scroll;
  AobusEditorSurface* _document;
  NSStackView* _documentStack;
  NSTextField* _message;
  NSTextField* _expressionError;
  NSButton* _save;
  NSButton* _cancel;
  NSMutableArray<NSTextField*>* _fields;
  NSMutableArray<NSButton*>* _fieldButtons;
  NSMutableArray<AobusEditorSurface*>* _groups;
  NSMutableArray<NSStackView*>* _groupStacks;
  NSMutableArray<NSButton*>* _headings;
  NSMutableArray<NSMutableArray<NSView*>*>* _rows;
  NSMutableArray<NSTextField*>* _errors;
  NSTokenField* _tags;
  NSButton* _emptyTagButton;
  NSImage* _artwork;
  BOOL _modern;
  BOOL _renderedPreview;
  BOOL _confirmingDiscard;
  NSAlert* _discardAlert;
  void (^_closeCompletion)(BOOL closed);
  BOOL _finishAfterConfirmation;
  BOOL _trackingFieldMenu;
  BOOL _renderedStale;
  AobusTrackCreditsEditor* _creditsEditor;
  CGFloat _creditsLayoutHeight;
  NSStackView* _creditsSummary;
  NSMutableArray<NSButton*>* _creditButtons;
  NSMutableArray<NSButton*>* _creditPreviewButtons;
  std::string _displayedError;
  ao::rt::CompletionService* _completionService;
  std::vector<std::unique_ptr<ao::appkit::EntryCompletionAdapter>> _completionControllers;
}
- (instancetype)initWithModel:(ao::appkit::LibraryEditorModel&)model
                       parent:(NSWindow*)parent
                       modern:(BOOL)modern
                      artwork:(NSImage*)artwork
                   completion:(ao::rt::CompletionService&)completion
{
  self = [super init];

  if (self != nil)
  {
    _model = &model;
    _parent = parent;
    _modern = modern;
    _artwork = artwork;
    _completionService = &completion;
  }

  return self;
}

- (NSString*)text:(MessageRef)message
{
  return ao::appkit::catalogText(_model->catalog(), message);
}

- (NSWindow*)window
{
  return _panel;
}

- (void)present
{
  nativeCallback(
    [&]
    {
      auto const& state = _model->state();
      CGFloat height = kListHeight;

      if (state.kind == ao::appkit::LibraryEditorKind::Properties)
      {
        height = std::clamp(_parent.frame.size.height - kInset, kMinimumHeight, kPropertiesHeight);
      }
      else if (state.kind == ao::appkit::LibraryEditorKind::DeleteList)
      {
        height = kDeletionHeight;
      }

      auto const width = std::clamp(_parent.contentView.bounds.size.width * 0.68, 620.0, 760.0);
      _panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, width, height)
                                          styleMask:NSWindowStyleMaskTitled
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
      _panel.minSize = NSMakeSize(kMinimumWidth, kMinimumHeight);
      // Let the application delegate negotiate dirty and busy editor shutdown.
      _panel.preventsApplicationTerminationWhenModal = NO;
      _content = [[AobusEditorSurface alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
      _content.backdrop = YES;
      _panel.contentView = _content;
      _panel.autorecalculatesKeyViewLoop = YES;
      _panel.title = nativeText(state.title);
      [self detachCompletionControllers];
      _fields = [NSMutableArray array];
      _fieldButtons = [NSMutableArray array];
      _creditPreviewButtons = [NSMutableArray array];
      _groups = [NSMutableArray array];
      _groupStacks = [NSMutableArray array];
      _headings = [NSMutableArray array];
      _rows = [NSMutableArray array];
      _errors = [NSMutableArray array];

      auto* const cover = [[AobusArtworkView alloc] initWithFrame:NSZeroRect];
      cover.imageScaling = NSImageScaleProportionallyUpOrDown;
      cover.image = _artwork;
      cover.accessibilityElement = YES;
      cover.accessibilityLabel = [self text:SharedMessageId::CoverArtTitle];
      cover.accessibilityValue =
        [self text:cover.image == nil ? SharedMessageId::CoverArtNone : SharedMessageId::ArtworkAvailable];
      cover.translatesAutoresizingMaskIntoConstraints = NO;
      [_content addSubview:cover];
      auto* const title = textLabel(nativeText(state.title), kTitleSize);
      title.font = [NSFont systemFontOfSize:kTitleSize weight:NSFontWeightSemibold];
      title.lineBreakMode = NSLineBreakByTruncatingTail;
      title.maximumNumberOfLines = 1;
      title.translatesAutoresizingMaskIntoConstraints = NO;
      [_content addSubview:title];
      NSString* summary = [self text:SharedMessageId::CollectionHint];

      if (state.kind == ao::appkit::LibraryEditorKind::Properties)
      {
        auto const count = _model->propertyTargetCount();
        title.stringValue =
          count == 1 ? [self text:SharedMessageId::TrackDetailsTitle]
                     : ao::appkit::catalogFormat(_model->catalog(), SharedMessageId::EditTracks, {{"count", count}});
        auto const album =
          std::ranges::find(state.fields, TrackField::Album, [](auto const& field) { return field.spec.field; });

        if (count == 1)
        {
          auto const track =
            std::ranges::find(state.fields, TrackField::Title, [](auto const& field) { return field.spec.field; });

          if (track != state.fields.end() && !track->text.empty())
          {
            title.stringValue = nativeText(track->text);
            title.toolTip = title.stringValue;
          }
        }

        summary = album != state.fields.end() && !album->mixed && !album->text.empty()
                    ? nativeText(album->text)
                    : [self text:SharedMessageId::SelectedMusic];
      }
      else
      {
        auto* const symbol = [NSImage imageWithSystemSymbolName:@"music.note.list"
                                       accessibilityDescription:[self text:SharedMessageId::SavedList]];
        cover.image = symbol;
        cover.imageScaling = NSImageScaleNone;

        if (state.kind == ao::appkit::LibraryEditorKind::DeleteList)
        {
          title.stringValue = [self text:SharedMessageId::DeleteListQuestion];
          summary = [self text:SharedMessageId::DeleteListHint];
        }
        else if (state.kind == ao::appkit::LibraryEditorKind::Membership)
        {
          summary = ao::appkit::catalogFormat(
            _model->catalog(), SharedMessageId::UpdatingTracks, {{"count", state.membershipTargetCount}});
        }
      }

      auto* const subtitle = textLabel(summary, kBodySize, YES);
      subtitle.maximumNumberOfLines = 2;
      subtitle.translatesAutoresizingMaskIntoConstraints = NO;
      [_content addSubview:subtitle];
      _scroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
      _scroll.drawsBackground = NO;
      _scroll.hasVerticalScroller = YES;
      _scroll.autohidesScrollers = YES;
      _scroll.translatesAutoresizingMaskIntoConstraints = NO;
      [_content addSubview:_scroll];
      _document = [[AobusEditorSurface alloc] initWithFrame:NSMakeRect(0, 0, width - (2 * kInset), 0)];
      _scroll.documentView = _document;
      _documentStack = [[NSStackView alloc] initWithFrame:NSZeroRect];
      _documentStack.orientation = NSUserInterfaceLayoutOrientationVertical;
      _documentStack.alignment = NSLayoutAttributeLeading;
      _documentStack.spacing = kGroupGap;
      _documentStack.translatesAutoresizingMaskIntoConstraints = NO;
      [_document addSubview:_documentStack];
      [NSLayoutConstraint activateConstraints:@[
        [_documentStack.leadingAnchor constraintEqualToAnchor:_document.leadingAnchor],
        [_documentStack.trailingAnchor constraintEqualToAnchor:_document.trailingAnchor],
        [_documentStack.topAnchor constraintEqualToAnchor:_document.topAnchor]
      ]];

      if (state.kind == ao::appkit::LibraryEditorKind::Properties)
      {
        [self buildProperties];
      }
      else if (state.kind == ao::appkit::LibraryEditorKind::List)
      {
        [self buildList];
      }

      auto* const separator = [[NSBox alloc] initWithFrame:NSZeroRect];
      separator.boxType = NSBoxSeparator;
      separator.translatesAutoresizingMaskIntoConstraints = NO;
      [_content addSubview:separator];
      _message = textLabel(@"", kCaptionSize, YES);
      _message.identifier = @"editor-status";
      _message.translatesAutoresizingMaskIntoConstraints = NO;
      [_content addSubview:_message];
      _cancel = [NSButton buttonWithTitle:[self text:SharedMessageId::CommonCancel]
                                   target:self
                                   action:@selector(cancel:)];
      _cancel.bezelStyle = NSBezelStyleRounded;
      _cancel.controlSize = _modern != NO ? NSControlSizeLarge : NSControlSizeRegular;
      _cancel.keyEquivalent = @"\033";
      _save = [NSButton buttonWithTitle:state.kind == ao::appkit::LibraryEditorKind::DeleteList
                                          ? [self text:SharedMessageId::DeleteList]
                                          : [self text:SharedMessageId::SaveChanges]
                                 target:self
                                 action:@selector(save:)];
      _save.bezelStyle = NSBezelStyleRounded;
      _save.controlSize = _modern != NO ? NSControlSizeLarge : NSControlSizeRegular;
      _save.hasDestructiveAction = static_cast<BOOL>(state.kind == ao::appkit::LibraryEditorKind::DeleteList);
      _save.keyEquivalent = _save.hasDestructiveAction != 0 ? @"" : @"\r";
      _save.identifier = @"save";
      auto* const buttons = [NSStackView stackViewWithViews:@[_cancel, _save]];
      buttons.orientation = NSUserInterfaceLayoutOrientationHorizontal;
      buttons.alignment = NSLayoutAttributeCenterY;
      buttons.spacing = kContentGap;
      buttons.translatesAutoresizingMaskIntoConstraints = NO;
      [_content addSubview:buttons];
      [NSLayoutConstraint activateConstraints:@[
        [cover.leadingAnchor constraintEqualToAnchor:_content.leadingAnchor constant:kInset],
        [cover.topAnchor constraintEqualToAnchor:_content.topAnchor constant:kInset],
        [cover.widthAnchor constraintEqualToConstant:kCoverSize],
        [cover.heightAnchor constraintEqualToAnchor:cover.widthAnchor],
        [title.leadingAnchor constraintEqualToAnchor:cover.trailingAnchor constant:kContentGap],
        [title.trailingAnchor constraintEqualToAnchor:_content.trailingAnchor constant:-kInset],
        [title.topAnchor constraintEqualToAnchor:cover.topAnchor constant:4],
        [subtitle.leadingAnchor constraintEqualToAnchor:title.leadingAnchor],
        [subtitle.trailingAnchor constraintEqualToAnchor:title.trailingAnchor],
        [subtitle.topAnchor constraintEqualToAnchor:title.bottomAnchor constant:4],
        [_scroll.leadingAnchor constraintEqualToAnchor:_content.leadingAnchor constant:kInset],
        [_scroll.trailingAnchor constraintEqualToAnchor:_content.trailingAnchor constant:-kInset],
        [_scroll.topAnchor constraintEqualToAnchor:cover.bottomAnchor constant:kContentGap],
        [_scroll.bottomAnchor constraintEqualToAnchor:separator.topAnchor constant:-kContentGap],
        [separator.leadingAnchor constraintEqualToAnchor:_content.leadingAnchor constant:kInset],
        [separator.trailingAnchor constraintEqualToAnchor:_content.trailingAnchor constant:-kInset],
        [separator.bottomAnchor constraintEqualToAnchor:_message.topAnchor constant:-8],
        [_message.leadingAnchor constraintEqualToAnchor:_content.leadingAnchor constant:kInset],
        [_message.trailingAnchor constraintEqualToAnchor:_content.trailingAnchor constant:-kInset],
        [_message.bottomAnchor constraintEqualToAnchor:buttons.topAnchor constant:-8],
        [buttons.trailingAnchor constraintEqualToAnchor:_content.trailingAnchor constant:-kInset],
        [buttons.bottomAnchor constraintEqualToAnchor:_content.bottomAnchor constant:-kInset]
      ]];
      [self refresh];
      [self layoutForm];
      [_parent beginSheet:_panel completionHandler:nil];

      if (_fields.count > 0)
      {
        [_panel makeFirstResponder:_fields.firstObject];
      }
    });
}

- (void)addSection:(NSString*)title expanded:(BOOL)expanded
{
  auto* const group = [[AobusEditorSurface alloc] initWithFrame:NSZeroRect];
  group.grouped = _modern;
  auto* const stack = [[NSStackView alloc] initWithFrame:NSZeroRect];
  stack.orientation = NSUserInterfaceLayoutOrientationVertical;
  stack.alignment = NSLayoutAttributeLeading;
  stack.spacing = kSectionRowGap;
  stack.edgeInsets = NSEdgeInsetsMake(8, kRowInset, kSectionBottomInset, kRowInset);
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  [group addSubview:stack];
  [NSLayoutConstraint activateConstraints:@[
    [stack.leadingAnchor constraintEqualToAnchor:group.leadingAnchor],
    [stack.trailingAnchor constraintEqualToAnchor:group.trailingAnchor],
    [stack.topAnchor constraintEqualToAnchor:group.topAnchor],
    [stack.bottomAnchor constraintEqualToAnchor:group.bottomAnchor]
  ]];
  [_documentStack addView:group inGravity:NSStackViewGravityLeading];
  [group.widthAnchor constraintEqualToAnchor:_documentStack.widthAnchor].active = YES;
  [_groups addObject:group];
  [_groupStacks addObject:stack];
  auto* const heading = [NSButton buttonWithTitle:title target:self action:@selector(toggleSection:)];
  [heading setButtonType:NSButtonTypePushOnPushOff];
  heading.bordered = NO;
  heading.alignment = NSTextAlignmentLeft;
  heading.font = [NSFont systemFontOfSize:kBodySize weight:NSFontWeightSemibold];
  heading.imagePosition = NSImageLeft;
  heading.tag = static_cast<NSInteger>(_headings.count);
  heading.state = expanded != NO ? NSControlStateValueOn : NSControlStateValueOff;
  heading.identifier = nativeText(std::format("section-{}", _headings.count));
  heading.controlSize = _modern != NO ? NSControlSizeLarge : NSControlSizeRegular;
  [stack addView:heading inGravity:NSStackViewGravityLeading];
  [_headings addObject:heading];
  [_rows addObject:[NSMutableArray array]];
}

- (void)addField:(NSTextField*)field label:(NSString*)label section:(NSUInteger)section editable:(BOOL)editable
{
  auto* const row = [[NSStackView alloc] initWithFrame:NSZeroRect];
  row.orientation = NSUserInterfaceLayoutOrientationVertical;
  row.alignment = NSLayoutAttributeLeading;
  row.spacing = 4;
  auto* const line = [[NSStackView alloc] initWithFrame:NSZeroRect];
  line.orientation = NSUserInterfaceLayoutOrientationHorizontal;
  line.alignment = NSLayoutAttributeCenterY;
  line.distribution = NSStackViewDistributionFill;
  line.spacing = kFieldColumnGap;
  auto* const name = textLabel(label, kBodySize, YES);
  name.identifier = @"label";
  name.alignment = NSTextAlignmentRight;
  [name.widthAnchor constraintEqualToConstant:kLabelWidth].active = YES;
  [line addArrangedSubview:name];
  field.font = [NSFont systemFontOfSize:kBodySize];
  field.editable = editable;
  field.selectable = YES;
  field.bezeled = editable;
  field.bezelStyle = NSTextFieldRoundedBezel;
  field.drawsBackground = field.bezeled;
  field.focusRingType = NSFocusRingTypeExterior;
  field.accessibilityLabel = label;
  field.controlSize = _modern != NO ? NSControlSizeLarge : NSControlSizeRegular;
  [field setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                  forOrientation:NSLayoutConstraintOrientationHorizontal];
  [field setContentHuggingPriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
  [line addArrangedSubview:field];
  [row addView:line inGravity:NSStackViewGravityLeading];
  [_groupStacks[section] addView:row inGravity:NSStackViewGravityLeading];
  [row.widthAnchor constraintEqualToAnchor:_groupStacks[section].widthAnchor constant:-2 * kRowInset].active = YES;
  [line.widthAnchor constraintEqualToAnchor:row.widthAnchor].active = YES;
  [_rows[section] addObject:row];

  if (_model->state().kind == ao::appkit::LibraryEditorKind::Properties && field != _tags && field.tag >= 0)
  {
    auto* const error = textLabel(@"", kCaptionSize);
    error.textColor = NSColor.systemRedColor;
    error.identifier = @"field-error";
    error.hidden = YES;
    error.maximumNumberOfLines = 2;
    [row addView:error inGravity:NSStackViewGravityLeading];
    [error.widthAnchor constraintEqualToAnchor:row.widthAnchor].active = YES;
    [_errors addObject:error];

    if (auto const optKind = ao::rt::creditKindForTrackField(_model->state().fields.at(field.tag).spec.field); optKind)
    {
      auto* const action = [NSButton buttonWithTitle:[self text:SharedMessageId::TrackCreditsReplace]
                                              target:self
                                              action:@selector(editCredits:)];
      action.tag = static_cast<NSInteger>(*optKind);
      action.identifier = nativeText(std::format("credit-preview-edit-{}", static_cast<std::size_t>(*optKind)));
      [line addArrangedSubview:action];
      // Preview controls live with the fields, not the regenerated Credits summary.
      [_creditPreviewButtons addObject:action];
    }

    if (editable != NO)
    {
      auto* const image = [NSImage imageWithSystemSymbolName:@"ellipsis"
                                    accessibilityDescription:[self text:AppKitMessageId::FieldActions]];
      auto* const action = image != nil ? [NSButton buttonWithImage:image target:self action:@selector(fieldActions:)]
                                        : [NSButton buttonWithTitle:@"…" target:self action:@selector(fieldActions:)];
      action.bordered = NO;
      action.tag = field.tag;
      action.toolTip =
        ao::appkit::catalogFormat(_model->catalog(), AppKitMessageId::FieldActionsFor, {{"field", utf8(label)}});
      action.accessibilityLabel = action.toolTip;
      action.identifier = @"field-actions";
      auto const count = _model->propertyTargetCount();
      auto* const clearTitle = count > 1 ? ao::appkit::catalogFormat(_model->catalog(),
                                                                     SharedMessageId::TrackClearFieldForTracks,
                                                                     {{"field", utf8(label)}, {"count", count}})
                                         : [self text:SharedMessageId::ClearSelectedField];
      // Only the field-actions gesture tracks this menu; NSView.menu would also install a context menu.
      auto* const menu = [[NSMenu alloc] initWithTitle:action.toolTip];
      action.cell.representedObject = menu;
      auto* const item = [menu addItemWithTitle:clearTitle action:@selector(clearField:) keyEquivalent:@""];
      item.target = self;
      item.tag = field.tag;

      if (count > 1)
      {
        auto* const restore = [menu addItemWithTitle:[self text:SharedMessageId::RestoreFieldValue]
                                              action:@selector(restoreField:)
                                       keyEquivalent:@""];
        restore.target = self;
        restore.tag = field.tag;
      }

      [action.widthAnchor constraintEqualToConstant:kActionWidth].active = YES;
      [line addArrangedSubview:action];
      [_fieldButtons addObject:action];
    }
  }
}

- (void)buildProperties
{
  [self addSection:[self text:AppKitMessageId::BasicInformation] expanded:YES];
  [self addSection:[self text:AppKitMessageId::ClassificationTags] expanded:YES];
  [self addSection:[self text:AppKitMessageId::TrackDisc] expanded:static_cast<BOOL>(_modern == NO)];
  [self addSection:[self text:AppKitMessageId::WorkPerformance] expanded:static_cast<BOOL>(_modern == NO)];
  [self addSection:[self text:AppKitMessageId::FileInformation] expanded:NO];
  auto const& state = _model->state();

  for (std::size_t index = 0; index < state.fields.size(); ++index)
  {
    auto const& value = state.fields[index];
    auto* const field = [NSTextField textFieldWithString:nativeText(value.text)];
    field.tag = static_cast<NSInteger>(index);
    field.identifier = nativeText(ao::rt::trackFieldId(value.spec.field));
    field.delegate = self;
    auto controllerPtr = std::unique_ptr<ao::appkit::EntryCompletionAdapter>{};

    // Completion covers editable dictionary-backed text fields only.
    if (value.spec.editorKind == ao::uimodel::TrackPropertiesFormEditorKind::Text &&
        ao::rt::supportsTrackFieldValueCompletion(value.spec.field))
    {
      controllerPtr = std::make_unique<ao::appkit::EntryCompletionAdapter>(
        field, _model->catalog(), ao::rt::MetadataValueCompleter{*_completionService, value.spec.field}.asProvider());
    }

    _completionControllers.push_back(std::move(controllerPtr));
    [_fields addObject:field];
    [self
      addField:field
         label:nativeText(value.spec.label)
       section:propertySection(value.spec.field)
      editable:static_cast<BOOL>(value.spec.editorKind != ao::uimodel::TrackPropertiesFormEditorKind::ReadonlyText)];
  }

  for (auto const& row : _model->segmentRows())
  {
    auto* const field = [NSTextField textFieldWithString:nativeText(row.text)];
    field.tag = -1;
    [self addField:field label:nativeText(row.label) section:4 editable:NO];
  }

  [self addSection:[self text:SharedMessageId::TrackCreditsHeading] expanded:YES];
  _creditButtons = [NSMutableArray array];
  _creditsSummary = [[NSStackView alloc] initWithFrame:NSZeroRect];
  _creditsSummary.orientation = NSUserInterfaceLayoutOrientationVertical;
  _creditsSummary.alignment = NSLayoutAttributeLeading;
  _creditsSummary.spacing = kSectionRowGap;
  [_groupStacks[kCreditsSectionIndex] addArrangedSubview:_creditsSummary];
  [_creditsSummary.widthAnchor constraintEqualToAnchor:_groupStacks[kCreditsSectionIndex].widthAnchor
                                              constant:-2 * kRowInset]
    .active = YES;
  [_rows[kCreditsSectionIndex] addObject:_creditsSummary];
  [self refreshCreditsSummary];

  _tags = [[NSTokenField alloc] initWithFrame:NSZeroRect];
  _tags.delegate = self;
  _tags.objectValue = tagTokenValues(state.tags);
  _tags.identifier = @"shared-tags";
  _tags.placeholderString = [self text:SharedMessageId::AddSharedTags];
  [self addField:_tags label:[self text:SharedMessageId::SharedTags] section:1 editable:YES];

  if (std::ranges::contains(state.tags, std::string{}))
  {
    // The empty tag is not a token: bulk edits of the token text must not change its membership.
    _emptyTagButton = [NSButton checkboxWithTitle:nativeText(ao::uimodel::formatTagName(""))
                                           target:self
                                           action:@selector(toggleEmptyTag:)];
    _emptyTagButton.identifier = @"empty-tag-action";
    _emptyTagButton.controlSize = _modern != NO ? NSControlSizeLarge : NSControlSizeRegular;
    _emptyTagButton.translatesAutoresizingMaskIntoConstraints = NO;
    auto* const row = [[NSView alloc] initWithFrame:NSZeroRect];
    [row addSubview:_emptyTagButton];
    [_groupStacks[1] addView:row inGravity:NSStackViewGravityLeading];
    [NSLayoutConstraint activateConstraints:@[
      [row.widthAnchor constraintEqualToAnchor:_groupStacks[1].widthAnchor constant:-2 * kRowInset],
      [_emptyTagButton.leadingAnchor constraintEqualToAnchor:row.leadingAnchor constant:kLabelWidth + kFieldColumnGap],
      [_emptyTagButton.trailingAnchor constraintLessThanOrEqualToAnchor:row.trailingAnchor],
      [_emptyTagButton.topAnchor constraintEqualToAnchor:row.topAnchor],
      [_emptyTagButton.bottomAnchor constraintEqualToAnchor:row.bottomAnchor]
    ]];
    [_rows[1] addObject:row];
  }
}

- (void)refreshCreditsSummary
{
  for (NSUInteger index = 0; index < _creditButtons.count; ++index)
  {
    auto* const button = _creditButtons[index];
    button.target = nil;
    button.action = nullptr;
    button.enabled = NO;
  }

  {
    auto* const subviews = static_cast<NSArray<NSView*>*>([_creditsSummary.arrangedSubviews copy]);

    for (NSUInteger index = 0; index < subviews.count; ++index)
    {
      auto* const view = subviews[index];
      [_creditsSummary removeArrangedSubview:view];
      [view removeFromSuperview];
    }
  }

  [_creditButtons removeAllObjects];
  auto const sections = _model->creditSections();

  for (std::size_t index = 0; index <= ao::library::kCreditKindCount; ++index)
  {
    auto const all = index == ao::library::kCreditKindCount;

    // The editor has no show-empty mode, so an empty optional kind stays in the all-kind editor.
    if (!all && !ao::uimodel::shouldShowTrackCreditKind(
                  static_cast<ao::library::CreditKind>(index), sections[index], /*showEmpty=*/false))
    {
      continue;
    }

    auto* const button =
      [NSButton buttonWithTitle:all ? [self text:SharedMessageId::TrackCreditsAllKinds]
                                    : nativeText(ao::uimodel::trackCreditKindLabel(
                                        _model->catalog(), static_cast<ao::library::CreditKind>(index)))
                         target:self
                         action:@selector(editCredits:)];
    button.tag = static_cast<NSInteger>(index);
    button.identifier = nativeText(all ? "credits-edit-all" : std::format("credits-edit-{}", index));
    button.bezelStyle = NSBezelStyleRounded;
    [_creditsSummary addArrangedSubview:button];
    [_creditButtons addObject:button];
  }

  for (auto const& row : ao::uimodel::formatTrackCreditDisplayRows(_model->catalog(), sections))
  {
    auto* const label =
      textLabel(ao::appkit::catalogFormat(
                  _model->catalog(),
                  SharedMessageId::TrackCreditKindSummary,
                  {
                    {"kind", row.kindLabel},
                    {"summary", ao::uimodel::formatTrackCreditNameRole(_model->catalog(), row.name, row.role)},
                  }),
                kBodySize);
    [_creditsSummary addArrangedSubview:label];
    [label.widthAnchor constraintEqualToAnchor:_creditsSummary.widthAnchor].active = YES;
  }
}

- (void)editCredits:(NSButton*)sender
{
  nativeCallback(
    [&]
    {
      if (_confirmingDiscard != NO || _trackingFieldMenu != NO || _panel == nil || sender == nil ||
          ([_creditButtons indexOfObjectIdenticalTo:sender] == NSNotFound &&
           [_creditPreviewButtons indexOfObjectIdenticalTo:sender] == NSNotFound))
      {
        return;
      }

      auto const scope = std::cmp_equal(sender.tag, ao::library::kCreditKindCount)
                           ? ao::uimodel::allTrackCreditKinds()
                           : ao::uimodel::trackCreditScope(static_cast<ao::library::CreditKind>(sender.tag));

      if (auto const res = _model->beginCreditsEdit(scope); !res)
      {
        return;
      }

      [_panel makeFirstResponder:sender];
      [self dismissCompletionControllers];
      __weak AobusLibraryEditor* weakSelf = self;
      _creditsEditor = [[AobusTrackCreditsEditor alloc] initWithModel:*_model
                                                           completion:*_completionService
                                                              changed:^{
                                                                if (auto* const owner = weakSelf; owner != nil)
                                                                {
                                                                  [owner creditsChanged];
                                                                }
                                                              }];
      [_groupStacks[kCreditsSectionIndex] addArrangedSubview:_creditsEditor.view];
      [_creditsEditor.view.widthAnchor constraintEqualToAnchor:_creditsSummary.widthAnchor].active = YES;
      [_rows[kCreditsSectionIndex] addObject:_creditsEditor.view];
      _headings[kCreditsSectionIndex].state = NSControlStateValueOn;
      [self refresh];
      [self layoutForm];
      [_creditsEditor.view scrollRectToVisible:_creditsEditor.view.bounds];
    });
}

- (void)creditsChanged
{
  if (_model->creditsEditor().isEditing())
  {
    // The child owns validation rendering; unchanged geometry must not relayout unrelated sections.
    // Independent model invalidation still uses refresh for stale and modal admission.
    if (_creditsEditor != nil)
    {
      // Same-height structural edits still need new descendant frames before focus and scrolling.
      [_creditsEditor.view layoutSubtreeIfNeeded];

      if (_creditsLayoutHeight != _creditsEditor.view.fittingSize.height)
      {
        [self layoutDocument];
      }
    }

    return;
  }

  if (_creditsEditor != nil)
  {
    [_creditsEditor detach];
    [_rows[kCreditsSectionIndex] removeObjectIdenticalTo:_creditsEditor.view];
    [_groupStacks[kCreditsSectionIndex] removeArrangedSubview:_creditsEditor.view];
    [_creditsEditor.view removeFromSuperview];
    _creditsEditor = nil;
    [self refreshCreditsSummary];
  }

  [self refresh];
  [self layoutForm];
}

- (void)buildList
{
  [self addSection:[self text:SharedMessageId::ListDetails] expanded:YES];
  auto const& list = _model->state().list;
  auto* const names = @[
    [self text:SharedMessageId::ListFieldName],
    [self text:SharedMessageId::ListFieldDescription],
    [self text:SharedMessageId::ListFieldExpression]
  ];
  auto* const identifiers = @[@"Name", @"Description", @"Expression"];
  auto* const placeholders = @[
    [self text:SharedMessageId::ListFieldNamePlaceholder],
    [self text:SharedMessageId::ListFieldDescriptionPlaceholder],
    @"#favorites"
  ];
  auto* const values = @[nativeText(list.name), nativeText(list.description), nativeText(list.expression)];

  for (NSUInteger index = 0; index < names.count; ++index)
  {
    auto* const field = [NSTextField textFieldWithString:values[index]];
    field.identifier = identifiers[index];
    field.delegate = self;
    field.placeholderString = placeholders[index];
    auto controllerPtr = std::unique_ptr<ao::appkit::EntryCompletionAdapter>{};

    if (index == kListExpressionFieldIndex)
    {
      auto completer = ao::rt::QueryExpressionCompleter{*_completionService};
      controllerPtr = std::make_unique<ao::appkit::EntryCompletionAdapter>(
        field,
        _model->catalog(),
        [completer](std::string_view text, std::size_t cursor) mutable { return completer.complete(text, cursor); });
    }

    _completionControllers.push_back(std::move(controllerPtr));
    [_fields addObject:field];
    [self addField:field label:names[index] section:0 editable:YES];

    if (index == kListExpressionFieldIndex)
    {
      _expressionError = textLabel(@"", kCaptionSize);
      _expressionError.textColor = NSColor.systemRedColor;
      _expressionError.identifier = @"field-error";
      _expressionError.hidden = YES;
      _expressionError.maximumNumberOfLines = 2;
      [static_cast<NSStackView*>(field.superview.superview) addView:_expressionError
                                                          inGravity:NSStackViewGravityLeading];
    }
  }

  auto* const hint = textLabel([self text:SharedMessageId::ListExpressionHint], kCaptionSize, YES);
  hint.identifier = @"hint";
  [_groupStacks[0] addView:hint inGravity:NSStackViewGravityLeading];
  [_rows[0] addObject:hint];
}

- (void)layoutForm
{
  for (NSUInteger section = 0; section < _groups.count; ++section)
  {
    auto* const heading = _headings[section];
    auto const expanded = heading.state == NSControlStateValueOn;
    heading.image = [NSImage imageWithSystemSymbolName:expanded ? @"chevron.down" : @"chevron.right"
                              accessibilityDescription:expanded ? [self text:AppKitMessageId::CollapseSection]
                                                                : [self text:AppKitMessageId::ExpandSection]];

    for (NSUInteger rowIndex = 0; rowIndex < _rows[section].count; ++rowIndex)
    {
      NSView* const row = _rows[section][rowIndex];
      row.hidden = static_cast<BOOL>(!expanded);

      if ([row isKindOfClass:NSStackView.class] != NO)
      {
        if (auto* const stack = static_cast<NSStackView*>(row); stack.arrangedSubviews.count > 0)
        {
          stack.arrangedSubviews.firstObject.hidden = static_cast<BOOL>(!expanded);
        }
      }
    }
  }

  [_content layoutSubtreeIfNeeded];
  [self layoutDocument];
}

- (void)layoutDocument
{
  auto const width = std::max(1.0, _scroll.contentSize.width);
  auto const frame = NSMakeRect(0, 0, width, std::max(_scroll.contentSize.height, _documentStack.fittingSize.height));

  if (::NSEqualRects(_document.frame, frame) == NO)
  {
    _document.frame = frame;
  }

  [_document layoutSubtreeIfNeeded];
  auto const fittedFrame =
    NSMakeRect(0, 0, width, std::max(_scroll.contentSize.height, _documentStack.fittingSize.height));

  if (::NSEqualRects(_document.frame, fittedFrame) == NO)
  {
    _document.frame = fittedFrame;
  }

  [_scroll tile];
  [_scroll reflectScrolledClipView:_scroll.contentView];
  _creditsLayoutHeight = _creditsEditor != nil ? _creditsEditor.view.fittingSize.height : 0.0;
}

- (void)refresh
{
  auto const& state = _model->state();

  if (state.busy || state.stale)
  {
    [self dismissCompletionControllers];
  }

  auto const restoreStale = state.stale && _renderedStale == NO;

  if (_discardAlert != nil)
  {
    _discardAlert.buttons[0].title =
      state.stale ? [self text:AppKitMessageId::KeepOpen] : [self text:SharedMessageId::CommonKeepEditing];
  }

  if (restoreStale)
  {
    _renderedStale = YES;
    // Keep the native token candidate when stale admission rejects its final commit.
    [_panel makeFirstResponder:_cancel];
  }

  // A failed write may show both its diagnostic and a separate reopen instruction.
  _message.maximumNumberOfLines = state.stale ? 4 : 2;
  _message.stringValue = state.optInvalidField || state.listExpressionError ? @"" : nativeText(state.error);
  _message.textColor = NSColor.systemRedColor;

  if (state.error.empty())
  {
    _message.stringValue =
      state.kind == ao::appkit::LibraryEditorKind::Properties ? [self text:SharedMessageId::EditsStorageHint] : @"";
    _message.textColor = NSColor.secondaryLabelColor;
  }

  if (state.kind == ao::appkit::LibraryEditorKind::DeleteList && state.error.empty())
  {
    _message.stringValue = [self text:SharedMessageId::DeletionKeepsMedia];
  }

  if (state.busy)
  {
    _message.stringValue = [self text:SharedMessageId::CommonSaving];
    _message.textColor = NSColor.secondaryLabelColor;
  }

  _message.toolTip = _message.stringValue;
  _save.enabled =
    static_cast<BOOL>(!state.busy && !state.stale && !state.completed &&
                      (state.dirty || state.kind == ao::appkit::LibraryEditorKind::List || state.optDeletion) &&
                      !_model->creditsEditor().isEditing());
  _save.hidden = static_cast<BOOL>(state.kind == ao::appkit::LibraryEditorKind::Membership);
  [_creditsEditor refreshWithBlocked:static_cast<BOOL>(_confirmingDiscard != NO || _trackingFieldMenu != NO)];
  _save.keyEquivalent = _model->creditsEditor().isEditing() || _save.hasDestructiveAction != NO ? @"" : @"\r";
  _cancel.keyEquivalent = _model->creditsEditor().isEditing() ? @"" : @"\033";

  for (auto const& buttons : std::array<NSMutableArray<NSButton*>*, 2>{_creditButtons, _creditPreviewButtons})
  {
    for (NSUInteger index = 0; index < buttons.count; ++index)
    {
      buttons[index].enabled =
        static_cast<BOOL>(!state.busy && !state.stale && !state.completed && !_model->creditsEditor().isEditing());
    }
  }

  _cancel.enabled = static_cast<BOOL>(!state.busy);
  _tags.enabled = static_cast<BOOL>(!state.busy);
  _tags.editable = static_cast<BOOL>(!state.busy && !state.stale);
  [self refreshEmptyTagButton];
  NSView* invalidRow = nil;
  NSTextField* invalidField = nil;

  for (NSUInteger index = 0; index < _fields.count; ++index)
  {
    auto* const field = _fields[index];
    field.enabled = static_cast<BOOL>(!state.busy);
    field.accessibilityHelp = nil;

    if (state.kind == ao::appkit::LibraryEditorKind::Properties)
    {
      auto const& value = state.fields.at(index);
      field.editable =
        static_cast<BOOL>(!state.busy && !state.stale &&
                          value.spec.editorKind != ao::uimodel::TrackPropertiesFormEditorKind::ReadonlyText);

      if (restoreStale)
      {
        field.stringValue = nativeText(value.text);
      }

      if (auto const optKind = ao::rt::creditKindForTrackField(value.spec.field); optKind)
      {
        auto const sections = _model->creditSections();
        field.stringValue = nativeText(ao::uimodel::formatTrackCreditSectionSummary(
          _model->catalog(), sections[static_cast<std::size_t>(*optKind)]));
      }

      field.placeholderString = @"—";

      if (!value.changed && _model->propertyTargetCount() > 1)
      {
        // A withdrawn batch input preserves the captured value(s), even while its editor is empty.
        field.placeholderString =
          value.mixed ? [self text:SharedMessageId::TrackMultipleValues] : nativeText(value.text);
      }

      if (value.changed && value.text.empty())
      {
        field.placeholderString = [self text:SharedMessageId::WillClear];
      }

      auto const invalid = state.optInvalidField == value.spec.field;
      _errors[index].hidden = static_cast<BOOL>(!invalid);
      _errors[index].stringValue = invalid ? nativeText(state.error) : @"";
      field.textColor = invalid ? NSColor.systemRedColor : NSColor.labelColor;

      if (invalid)
      {
        invalidRow = field.superview.superview;
        invalidField = field;
        field.accessibilityHelp = nativeText(state.error);
        _headings[propertySection(value.spec.field)].state = NSControlStateValueOn;
      }
    }
  }

  if (state.kind == ao::appkit::LibraryEditorKind::List)
  {
    auto* const values =
      @[nativeText(state.list.name), nativeText(state.list.description), nativeText(state.list.expression)];

    for (NSUInteger index = 0; index < _fields.count; ++index)
    {
      _fields[index].editable = static_cast<BOOL>(!state.busy && !state.stale);

      if (restoreStale)
      {
        _fields[index].stringValue = values[index];
      }
    }

    _expressionError.hidden = static_cast<BOOL>(!state.listExpressionError);
    _expressionError.stringValue = state.listExpressionError ? nativeText(state.error) : @"";
    _expressionError.toolTip = _expressionError.stringValue;

    if (state.listExpressionError)
    {
      invalidRow = _fields[2].superview.superview;
      invalidField = _fields[2];
      invalidField.accessibilityHelp = nativeText(state.error);
      _headings[0].state = NSControlStateValueOn;
    }
  }

  for (NSUInteger buttonIndex = 0; buttonIndex < _fieldButtons.count; ++buttonIndex)
  {
    auto* const button = _fieldButtons[buttonIndex];
    button.enabled = static_cast<BOOL>(!state.busy && !state.stale && !_model->creditsEditor().isEditing());
  }

  if (state.error != _displayedError)
  {
    _displayedError = state.error;
    [self layoutForm];

    if (invalidRow != nil && invalidField != nil)
    {
      [invalidRow scrollRectToVisible:invalidRow.bounds];
      [_panel makeFirstResponder:invalidField];
      ::NSAccessibilityPostNotificationWithUserInfo(invalidField, NSAccessibilityAnnouncementRequestedNotification, @{
        NSAccessibilityAnnouncementKey: nativeText(state.error),
        NSAccessibilityPriorityKey: [NSNumber numberWithInteger:NSAccessibilityPriorityHigh]
      });
    }
  }

  if (state.optDeletion && _renderedPreview == NO)
  {
    _renderedPreview = YES;
    [self addSection:ao::appkit::catalogFormat(_model->catalog(),
                                               SharedMessageId::DeletingLists,
                                               {{"count", state.optDeletion->deletedLists.size()}})
            expanded:YES];

    for (auto const& list : state.optDeletion->deletedLists)
    {
      auto* const field = [NSTextField labelWithString:nativeText(list.name)];
      [self addField:field label:[self text:SharedMessageId::ListLabel] section:_groups.count - 1 editable:NO];
    }

    [self layoutForm];
  }

  if (_closeCompletion != nil && !state.busy && _confirmingDiscard == NO && _trackingFieldMenu == NO)
  {
    [self requestCloseWithCompletion:nil];
  }
}

- (NSString*)tokenField:(NSTokenField*) [[maybe_unused]] field displayStringForRepresentedObject:(id)object
{
  NSString* const token = object;
  NSString* label = token;

  if ([token hasPrefix:@"#\""] != NO)
  {
    nativeCallback(
      [&]
      {
        if (auto const* bytes = token.UTF8String; bytes != nullptr)
        {
          label =
            nativeText(ao::uimodel::formatTagName({bytes, [token lengthOfBytesUsingEncoding:NSUTF8StringEncoding]}));
        }
      });
  }

  return label;
}

- (NSString*)tokenField:(NSTokenField*) [[maybe_unused]] field editingStringForRepresentedObject:(id)object
{
  return object;
}

- (BOOL)tokenField:(NSTokenField*) [[maybe_unused]] field
  writeRepresentedObjects:(NSArray<NSString*>*)names
             toPasteboard:(NSPasteboard*)pasteboard
{
  // AppKit's default string uses display labels, which need not be tag names.
  [pasteboard declareTypes:@[NSPasteboardTypeString, kTagNamesPasteboardType] owner:nil];

  if ([pasteboard setString:[names componentsJoinedByString:@","] forType:NSPasteboardTypeString] == NO)
  {
    return NO;
  }

  return [pasteboard setPropertyList:names forType:kTagNamesPasteboardType];
}

- (NSArray<NSString*>*)tokenField:(NSTokenField*)field readFromPasteboard:(NSPasteboard*)pasteboard
{
  id const names = [pasteboard propertyListForType:kTagNamesPasteboardType];

  if (names != nil)
  {
    // Returning an empty array lets AppKit insert the public text instead of the selected tokens.
    if ([names isKindOfClass:NSArray.class] == NO || [names count] == 0)
    {
      return nil;
    }

    for (NSUInteger index = 0; index < [names count]; ++index)
    {
      if (id const name = [names objectAtIndex:index]; [name isKindOfClass:NSString.class] == NO || [name length] == 0)
      {
        return nil;
      }
    }

    return names;
  }

  // Match ordinary token-field paste: split and trim external text, but never decode it as a query.
  NSString* const text = [pasteboard stringForType:NSPasteboardTypeString];
  auto* const tokens = [NSMutableArray<NSString*> array];

  auto* const parts = [text componentsSeparatedByCharactersInSet:field.tokenizingCharacterSet];

  for (NSUInteger index = 0; index < parts.count; ++index)
  {
    NSString* const name =
      [parts[index] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];

    if (name.length != 0)
    {
      [tokens addObject:name];
    }
  }

  return tokens;
}

- (void)controlTextDidChange:(NSNotification*)notification
{
  nativeCallback(
    [&]
    {
      if (_panel == nil)
      {
        return;
      }

      if (notification.object == _tags)
      {
        _model->markTagInputPending();
      }
      else if (_model->state().kind == ao::appkit::LibraryEditorKind::Properties)
      {
        NSTextField* const field = notification.object;
        _model->editField(static_cast<std::size_t>(field.tag), utf8(field.stringValue));
      }
      else if (_model->state().kind == ao::appkit::LibraryEditorKind::List)
      {
        _model->editList(utf8(_fields[0].stringValue), utf8(_fields[1].stringValue), utf8(_fields[2].stringValue));
      }

      [self refresh];

      if (auto* const controller = [self completionControllerForField:notification.object]; controller != nullptr)
      {
        controller->update();
      }
    });
}

- (BOOL)control:(NSControl*)control textView:(NSTextView*) [[maybe_unused]] textView doCommandBySelector:(SEL)command
{
  BOOL consumed = NO;
  nativeCallback(
    [&]
    {
      if (auto* const controller = [self completionControllerForField:control]; controller != nullptr)
      {
        consumed = static_cast<BOOL>(controller->tryHandleCommand(command));
      }
    });
  return consumed;
}

- (void)controlTextDidEndEditing:(NSNotification*)notification
{
  if (_panel == nil)
  {
    return;
  }

  nativeCallback(
    [&]
    {
      if (auto* const controller = [self completionControllerForField:notification.object]; controller != nullptr)
      {
        controller->dismiss();
      }

      if (auto const& state = _model->state();
          state.kind == ao::appkit::LibraryEditorKind::Properties && !state.busy && !state.stale && !state.completed)
      {
        // Completion can return the same field editor; never refill an erased input because its placeholder
        // already shows the baseline. Reset nonempty no-ops, but leave readonly previews alone.
        if (auto const index = [_fields indexOfObjectIdenticalTo:notification.object];
            index != NSNotFound && _fields[index].editable && !state.fields.at(index).changed &&
            _fields[index].stringValue.length != 0)
        {
          auto* const field = _fields[index];
          auto* const baseline = nativeText(state.fields.at(index).text);

          if (![field.stringValue isEqualToString:baseline])
          {
            field.stringValue = baseline;
          }
        }
      }
    });

  if (notification.object == _tags)
  {
    nativeCallback(
      [&]
      {
        auto* const panel = _panel;

        if (auto const& state = _model->state(); panel == nil ||
                                                 state.kind != ao::appkit::LibraryEditorKind::Properties ||
                                                 state.busy || state.stale || state.completed)
        {
          return;
        }

        NSArray* const values = _tags.objectValue;
        auto tags = std::vector<std::string>{};

        for (NSUInteger index = 0; index < values.count; ++index)
        {
          NSString* const token = values[index];
          auto const* bytes = token.UTF8String;

          if (bytes == nullptr)
          {
            _model->markTagInputPending(std::string{
              ao::i18n::requiredText(_model->catalog(), SharedMessageId::TrackPropertiesTextNormalizationFailed)});

            if (_panel == panel && _model->state().kind == ao::appkit::LibraryEditorKind::Properties)
            {
              [self refresh];
            }

            return;
          }

          tags.emplace_back(bytes, [token lengthOfBytesUsingEncoding:NSUTF8StringEncoding]);
        }

        auto const accepted = _model->tryEditTags(std::move(tags));

        if (_panel != panel || _model->state().kind != ao::appkit::LibraryEditorKind::Properties)
        {
          return;
        }

        if (accepted)
        {
          _tags.objectValue = tagTokenValues(_model->state().tags);
        }

        [self refresh];
      });
  }
}

- (BOOL)canToggleEmptyTag
{
  auto const& state = _model->state();
  return static_cast<BOOL>(_confirmingDiscard == NO && _trackingFieldMenu == NO &&
                           state.kind == ao::appkit::LibraryEditorKind::Properties && !state.busy && !state.stale &&
                           !state.completed && !_model->creditsEditor().isEditing());
}

- (void)refreshEmptyTagButton
{
  if (_panel != nil && _emptyTagButton != nil)
  {
    auto const hasEmptyTag = std::ranges::contains(_model->state().tags, std::string{});
    _emptyTagButton.enabled = [self canToggleEmptyTag];
    _emptyTagButton.state = hasEmptyTag ? NSControlStateValueOn : NSControlStateValueOff;
  }
}

- (void)toggleEmptyTag:(NSButton*)sender
{
  nativeCallback(
    [&]
    {
      auto* const panel = _panel;

      if (panel == nil || sender == nil || sender != _emptyTagButton)
      {
        return;
      }

      if (!sender.enabled || ![self canToggleEmptyTag])
      {
        // AppKit can change the checkbox state before sending its action.
        [self refreshEmptyTagButton];
        return;
      }

      // Settle any token edit before staging or undoing the independent removal.
      auto const ended = [panel makeFirstResponder:nil];

      if (_panel != panel || sender != _emptyTagButton)
      {
        return;
      }

      if (ended == NO || !sender.enabled || ![self canToggleEmptyTag])
      {
        [self refreshEmptyTagButton];
        return;
      }

      _model->toggleEmptyTag();

      if (_panel == panel && sender == _emptyTagButton)
      {
        [self refresh];
      }
    });
}

- (BOOL)requestClose
{
  [self requestCloseWithCompletion:nil];
  return static_cast<BOOL>(_panel == nil);
}

- (void)requestCloseWithCompletion:(void (^)(BOOL closed))completion
{
  if (_panel == nil)
  {
    if (completion != nil)
    {
      completion(YES);
    }

    return;
  }

  if (completion != nil)
  {
    AO_EXPECTS(_closeCompletion == nil, "Only one lifecycle close request may own the editor completion");
    _closeCompletion = [completion copy];
  }

  if (_model->state().busy || _confirmingDiscard != NO || _trackingFieldMenu != NO)
  {
    return;
  }

  if (_model->state().dirty || _model->creditsEditor().hasDraftChanges())
  {
    auto* const alert = [[NSAlert alloc] init];
    alert.messageText = [self text:SharedMessageId::DiscardQuestion];
    alert.informativeText = [self text:SharedMessageId::DiscardHint];
    [alert addButtonWithTitle:_model->state().stale ? [self text:AppKitMessageId::KeepOpen]
                                                    : [self text:SharedMessageId::CommonKeepEditing]];
    [alert addButtonWithTitle:[self text:SharedMessageId::CommonDiscardChanges]];
    alert.buttons[1].hasDestructiveAction = YES;
    // Let the application join this close decision when Quit arrives later.
    alert.window.preventsApplicationTerminationWhenModal = NO;
    _confirmingDiscard = YES;
    [self refreshEmptyTagButton];
    [_creditsEditor refreshWithBlocked:YES];
    _discardAlert = alert;
    // The sheet keeps its editor alive until the nested close transaction settles.
    // Its attached parent prevents the LibrarySession from being released first.
    [alert beginSheetModalForWindow:_panel
                  completionHandler:^(NSModalResponse response) {
                    nativeCallback(
                      [&]
                      {
                        auto* const owner = self;
                        auto const finishRequested = owner->_finishAfterConfirmation;
                        owner->_confirmingDiscard = NO;
                        owner->_discardAlert = nil;
                        owner->_finishAfterConfirmation = NO;

                        if (response == NSAlertSecondButtonReturn || finishRequested != NO)
                        {
                          AO_INVARIANT(owner->_panel != nil && !owner->_model->state().busy,
                                       "Discard confirmation must settle with an idle editor");
                          [owner finish];
                        }
                        else
                        {
                          auto const completed = owner->_closeCompletion;
                          owner->_closeCompletion = nil;
                          [owner refresh];

                          if (completed != nil)
                          {
                            completed(NO);
                          }
                        }
                      });
                  }];
    return;
  }

  [self finish];
}

- (void)finish
{
  if (_panel == nil)
  {
    return;
  }

  if (_confirmingDiscard != NO)
  {
    if (_finishAfterConfirmation == NO)
    {
      _finishAfterConfirmation = YES;
      [_panel endSheet:_discardAlert.window returnCode:NSAlertSecondButtonReturn];
    }

    return;
  }

  auto* const panel = _panel;
  _panel = nil;

  // Revoke entrypoints before child teardown or endSheet can deliver focus callbacks.
  for (auto const& buttons : std::array<NSMutableArray<NSButton*>*, 2>{_creditButtons, _creditPreviewButtons})
  {
    for (NSUInteger index = 0; index < buttons.count; ++index)
    {
      auto* const button = buttons[index];
      button.target = nil;
      button.action = nullptr;
      button.enabled = NO;
    }

    [buttons removeAllObjects];
  }

  _emptyTagButton.target = nil;
  _emptyTagButton.action = nullptr;
  _emptyTagButton.enabled = NO;
  _emptyTagButton = nil;

  // Detach the borrowed-field controllers before the panel tears its fields down.
  [_creditsEditor detach];
  _creditsEditor = nil;
  [self detachCompletionControllers];
  [_parent endSheet:panel];
  _model->cancel();
  auto const completed = _closeCompletion;
  _closeCompletion = nil;

  if (completed != nil)
  {
    completed(YES);
  }
}

- (void)clearField:(NSMenuItem*)sender
{
  nativeCallback(
    [&]
    {
      if (_panel == nil || _confirmingDiscard != NO || _model->state().busy || _model->state().stale ||
          _model->state().completed || _model->creditsEditor().isEditing())
      {
        return;
      }

      auto* const field = _fields[static_cast<NSUInteger>(sender.tag)];

      if (!field.editable || ![_panel makeFirstResponder:nil])
      {
        return;
      }

      field.stringValue = @"";
      _model->clearField(static_cast<std::size_t>(sender.tag));
      [self refresh];
    });
}

- (BOOL)validateMenuItem:(NSMenuItem*)item
{
  if (item.action == @selector(restoreField:))
  {
    return static_cast<BOOL>(_panel != nil && _confirmingDiscard == NO &&
                             _model->canRestoreField(static_cast<std::size_t>(item.tag)));
  }

  return YES;
}

- (void)restoreField:(NSMenuItem*)sender
{
  nativeCallback(
    [&]
    {
      if (sender.action != @selector(restoreField:) || ![self validateMenuItem:sender])
      {
        return;
      }

      auto const index = static_cast<std::size_t>(sender.tag);
      auto* const field = _fields[index];

      // End this row's active input first; its field editor must not later replay the superseded text.
      if ((field.currentEditor != nil && ![_panel makeFirstResponder:nil]) || _panel == nil)
      {
        return;
      }

      _model->restoreField(index);

      if (_panel != nil)
      {
        field.stringValue = nativeText(_model->state().fields.at(index).text);
        [self refresh];
      }
    });
}

- (void)fieldActions:(NSButton*)sender
{
  nativeCallback(
    [&]
    {
      if (_panel == nil || _confirmingDiscard != NO || _model->state().busy || _model->state().stale ||
          _model->state().completed || _model->creditsEditor().isEditing())
      {
        return;
      }

      [_panel makeFirstResponder:sender];
      [self dismissCompletionControllers];
      _trackingFieldMenu = YES;
      [self refreshEmptyTagButton];
      NSMenu* const menu = sender.cell.representedObject;
      [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(0, sender.bounds.size.height) inView:sender];
      _trackingFieldMenu = NO;
      [self refresh];
    });
}

- (void)toggleSection:(NSButton*)sender
{
  [_panel makeFirstResponder:sender];
  [self layoutForm];
}

- (void)save:(id) [[maybe_unused]] sender
{
  if (_panel == nil || _confirmingDiscard != NO)
  {
    return;
  }

  nativeCallback(
    [&]
    {
      // End editing before submission, without requiring the Save button to accept key focus.
      if (![_panel makeFirstResponder:nil] || _panel == nil)
      {
        return;
      }

      _model->save();
      [self refresh];
    });
}

- (void)cancel:(id) [[maybe_unused]] sender
{
  std::ignore = [self requestClose];
}

- (ao::appkit::EntryCompletionAdapter*)completionControllerForField:(NSControl*)field
{
  if ([field isKindOfClass:NSTextField.class] == NO || _completionControllers.empty())
  {
    return nullptr;
  }

  NSUInteger const index = [_fields indexOfObjectIdenticalTo:static_cast<NSTextField*>(field)];

  if (index == NSNotFound || index >= _completionControllers.size())
  {
    return nullptr;
  }

  return _completionControllers[index].get();
}

- (void)dismissCompletionControllers
{
  for (auto const& controllerPtr : _completionControllers)
  {
    if (controllerPtr != nullptr)
    {
      controllerPtr->dismiss();
    }
  }
}

- (void)detachCompletionControllers
{
  for (auto const& controllerPtr : _completionControllers)
  {
    if (controllerPtr != nullptr)
    {
      controllerPtr->detach();
    }
  }

  _completionControllers.clear();
}
@end
