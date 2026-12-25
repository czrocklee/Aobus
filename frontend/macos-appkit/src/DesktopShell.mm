// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "macos-appkit/AppKitText.h"
#include "macos-appkit/ArtworkView.h"
#include "macos-appkit/DesktopApplicationInternal.h"
#include "macos-appkit/DesktopControls.h"
#include "macos-appkit/DesktopWindowGeometry.h"
#include "macos-appkit/EntryCompletionAdapter.h"
#include "macos-appkit/LibraryBrowser.h"
#include "macos-appkit/LibrarySession.h"
#include "macos-appkit/PlaybackBar.h"
#include "macos-appkit/TrackInspector.h"
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <string_view>

namespace
{
  using ao::appkit::isInspectorSavedVisible;
  using ao::appkit::kBodyFontSize;
  using ao::appkit::kCaptionFontSize;
  using ao::appkit::kContentInset;
  using ao::appkit::kDockedInspectorMinimumWidth;
  using ao::appkit::kInitialWindowHeight;
  using ao::appkit::kInitialWindowWidth;
  using ao::appkit::kMinimumWindowHeight;
  using ao::appkit::kMinimumWindowWidth;
  using ao::appkit::label;
  using ao::appkit::nativeAppearance;
  using ao::appkit::nativeCallback;
  using ao::appkit::nativeText;
  using ao::appkit::utf8;
  using ao::i18n::SharedMessageId;
  constexpr CGFloat kInspectorSheetWidth = 420;
  constexpr CGFloat kClassicStatusAreaHeight = 24;
  constexpr CGFloat kMinimumEmptyActionWidth = 152.0;
  constexpr CGFloat kEmptyActionOffset = 76;
  constexpr CGFloat kPresentationWidth = 116;
  constexpr CGFloat kClassicPresentationTrailing = 132;
  constexpr CGFloat kClassicSearchTrailing = 152;
  constexpr CGFloat kClassicSearchLeading = 10;
  constexpr CGFloat kClassicBrowserControlTop = 13;
  constexpr CGFloat kClassicBrowserHeaderHeight = 50;
  constexpr CGFloat kClassicSidebarVerticalInsets = 110;
  constexpr CGFloat kClassicSidebarTop = 42;
  constexpr CGFloat kSidebarArtworkHeight = 50;
  constexpr CGFloat kSidebarRowHeight = 34;
  constexpr CGFloat kSidebarLabelHeight = 18;
  constexpr CGFloat kSidebarLabelLeading = 18;
  constexpr CGFloat kPreferredInspectorFraction = 0.22;
  constexpr CGFloat kMinimumInspectorWidth = 230;
  constexpr CGFloat kMaximumSidebarWidth = 300.0;
  constexpr CGFloat kInitialSidebarWidth = 210;
  constexpr CGFloat kMinimumSidebarWidth = 160.0;
  constexpr CGFloat kMinimumBrowserWidth = 430.0;
  constexpr CGFloat kInitialBrowserWidth = 740;
  constexpr CGFloat kInitialPaneHeight = 600;
  constexpr CGFloat kControlHeight = 28;
  constexpr CGFloat kLargeTitleFontSize = 20;
  constexpr CGFloat kSecondaryFontSize = 11;
  constexpr CGFloat kOuterInset = 20;
  constexpr CGFloat kContentGap = 12;
  constexpr CGFloat kCellInset = 6;

  NSViewController* viewController(NSView* view)
  {
    auto* const controller = [[NSViewController alloc] init];
    controller.view = view;
    return controller;
  }

  void detachView(NSView* view)
  {
    if ([view.superview isKindOfClass:NSStackView.class] != NO)
    {
      [static_cast<NSStackView*>(view.superview) removeArrangedSubview:view];
    }

    [view removeFromSuperview];
  }

  void setFrame(NSView* view, CGFloat left, CGFloat top, CGFloat width, CGFloat height)
  {
    view.frame = NSMakeRect(left, top, std::max(0.0, width), std::max(0.0, height));
  }

  NSRect clampedWindowFrame(NSRect frame)
  {
    NSScreen* target = nil;
    CGFloat largestIntersection = 0;

    auto* const screens = NSScreen.screens;

    for (NSUInteger index = 0; index < screens.count; ++index)
    {
      auto* const screen = screens[index];
      auto const intersection = ::NSIntersectionRect(frame, screen.visibleFrame);
      auto const area = intersection.size.width * intersection.size.height;

      if (area > largestIntersection)
      {
        largestIntersection = area;
        target = screen;
      }
    }

    if (target == nil)
    {
      target = NSScreen.mainScreen;

      if (target == nil)
      {
        target = NSScreen.screens.firstObject;
      }
    }

    if (target == nil)
    {
      return frame;
    }

    auto const visible = target.visibleFrame;
    frame.size.width = std::min(std::max(frame.size.width, kMinimumWindowWidth), visible.size.width);
    frame.size.height = std::min(std::max(frame.size.height, kMinimumWindowHeight), visible.size.height);
    frame.origin.x = std::clamp(frame.origin.x, NSMinX(visible), NSMaxX(visible) - frame.size.width);
    frame.origin.y = std::clamp(frame.origin.y, NSMinY(visible), NSMaxY(visible) - frame.size.height);
    return frame;
  }
} // namespace

@implementation AobusDesktopDelegate (Shell)
- (void)buildWindow
{
  _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, kInitialWindowWidth, kInitialWindowHeight)
                                        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                  NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
  _window.title = @"Aobus";
  _window.styleMask |= NSWindowStyleMaskFullSizeContentView;
  _window.minSize = NSMakeSize(kMinimumWindowWidth, kMinimumWindowHeight);
  _window.releasedWhenClosed = NO;
  _window.restorable = NO;
  _window.delegate = self;
  _window.titlebarAppearsTransparent = YES;
  [_window center];

  if (NSString* const savedFrame = _settings[@"windowFrame"]; [savedFrame isKindOfClass:NSString.class] != NO)
  {
    if (auto const frame = ::NSRectFromString(savedFrame);
        frame.size.width >= kMinimumWindowWidth && frame.size.height >= kMinimumWindowHeight)
    {
      [_window setFrame:clampedWindowFrame(frame) display:NO];
    }
  }

  _root = [[AobusRootSurface alloc] initWithFrame:NSMakeRect(0, 0, kInitialWindowWidth, kInitialWindowHeight)];
  _root.material = NSVisualEffectMaterialWindowBackground;
  _root.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  _root.libraryDropDestination = self;
  [_root registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
  _rootController = viewController(_root);
  _window.contentViewController = _rootController;
  _splitController = [[NSSplitViewController alloc] init];
  [_rootController addChildViewController:_splitController];
  _split = _splitController.splitView;
  _split.vertical = YES;
  _split.dividerStyle = NSSplitViewDividerStyleThin;
  _splitController.view.translatesAutoresizingMaskIntoConstraints = NO;
  [_root addSubview:_splitController.view];
  _splitTopConstraint = [_splitController.view.topAnchor constraintEqualToAnchor:_root.topAnchor];
  _splitBottomConstraint = [_splitController.view.bottomAnchor constraintEqualToAnchor:_root.bottomAnchor];
  [NSLayoutConstraint activateConstraints:@[
    [_splitController.view.leadingAnchor constraintEqualToAnchor:_root.leadingAnchor],
    [_splitController.view.trailingAnchor constraintEqualToAnchor:_root.trailingAnchor],
    _splitTopConstraint,
    _splitBottomConstraint
  ]];
  [NSNotificationCenter.defaultCenter addObserver:self
                                         selector:@selector(splitViewDidResizeSubviews:)
                                             name:NSSplitViewDidResizeSubviewsNotification
                                           object:_split];

  if (@available(macOS 26.0, *))
  {
    _sidebar = [[AobusFlippedView alloc] initWithFrame:NSMakeRect(0, 0, kInitialSidebarWidth, kInitialPaneHeight)];
  }
  else
  {
    auto* const sidebar =
      [[AobusSurface alloc] initWithFrame:NSMakeRect(0, 0, kInitialSidebarWidth, kInitialPaneHeight)];
    sidebar.material = NSVisualEffectMaterialSidebar;
    sidebar.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    _sidebar = sidebar;
  }

  _browser = [[AobusSurface alloc] initWithFrame:NSMakeRect(0, 0, kInitialBrowserWidth, kInitialPaneHeight)];
  _browser.material = NSVisualEffectMaterialWindowBackground;

  __weak AobusDesktopDelegate* inspectorHost = self;
  _trackInspector = [[AobusTrackInspector alloc] initWithCatalog:_sessionPtr->catalog()
    revealHandler:^{
      if (AobusDesktopDelegate* const host = inspectorHost; host != nil && host->_closing == NO && host->_sessionPtr)
      {
        [host revealSelection:nil];
      }
    }
    propertiesHandler:^{
      if (AobusDesktopDelegate* const host = inspectorHost; host != nil && host->_closing == NO && host->_sessionPtr)
      {
        [host showProperties:nil];
      }
    }
    dismissHandler:^{ [inspectorHost requestService]; }];
  _inspector = _trackInspector.view;

  _sidebarItem = [NSSplitViewItem sidebarWithViewController:viewController(_sidebar)];
  _sidebarItem.minimumThickness = kMinimumSidebarWidth;
  _sidebarItem.maximumThickness = kMaximumSidebarWidth;
  _sidebarItem.allowsFullHeightLayout = YES;
  _sidebarItem.canCollapse = YES;
  _sidebarItem.canCollapseFromWindowResize = NO;
  _sidebarItem.collapseBehavior = NSSplitViewItemCollapseBehaviorPreferResizingSiblingsWithFixedSplitView;
  _sidebarItem.holdingPriority = NSLayoutPriorityDefaultHigh + 1;
  _browserItem = [NSSplitViewItem splitViewItemWithViewController:viewController(_browser)];
  _browserItem.minimumThickness = kMinimumBrowserWidth;
  _browserItem.canCollapse = NO;
  _browserItem.holdingPriority = NSLayoutPriorityDefaultLow;
  _inspectorItem = [NSSplitViewItem inspectorWithViewController:_trackInspector];
  _inspectorItem.minimumThickness = kMinimumInspectorWidth;
  _inspectorItem.maximumThickness = kInspectorSheetWidth;
  _inspectorItem.allowsFullHeightLayout = YES;
  _inspectorItem.preferredThicknessFraction = kPreferredInspectorFraction;
  _inspectorItem.canCollapse = YES;
  _inspectorItem.canCollapseFromWindowResize = YES;
  _inspectorItem.collapseBehavior = NSSplitViewItemCollapseBehaviorPreferResizingSiblingsWithFixedSplitView;
  _inspectorItem.collapsed = static_cast<BOOL>(_inspectorVisible == NO);
  [_splitController addSplitViewItem:_sidebarItem];
  [_splitController addSplitViewItem:_browserItem];
  [_splitController addSplitViewItem:_inspectorItem];
  _libraryLabel = label([[self text:SharedMessageId::LibrarySection] uppercaseString], kCaptionFontSize, YES);
  _libraryLabel.font = [NSFont systemFontOfSize:kCaptionFontSize weight:NSFontWeightSemibold];
  [_sidebar addSubview:_libraryLabel];
  _libraryBrowser = [[AobusLibraryBrowser alloc] initWithModel:_sessionPtr->browser() delegate:self];
  _listMenu = [[NSMenu alloc] initWithTitle:[self text:SharedMessageId::ListsLabel]];
  _listMenu.delegate = self;
  _libraryBrowser.lists.menu = _listMenu;
  _trackMenu = [[NSMenu alloc] initWithTitle:[self text:SharedMessageId::TracksLabel]];
  _trackMenu.delegate = self;
  _libraryBrowser.tracks.menu = _trackMenu;
  [_sidebar addSubview:_libraryBrowser.listScroll];
  [_browser addSubview:_libraryBrowser.trackScroll];
  _sidebarCover = [[AobusArtworkView alloc] initWithFrame:NSZeroRect];
  _sidebarCover.imageScaling = NSImageScaleProportionallyUpOrDown;
  _sidebarCover.accessibilityElement = YES;
  _sidebarCover.accessibilityLabel = [self text:SharedMessageId::PlayingArtwork];
  _sidebarCover.accessibilityValue = [self text:SharedMessageId::CoverArtNone];
  [_sidebar addSubview:_sidebarCover];
  _search = [[NSSearchField alloc] initWithFrame:NSZeroRect];
  _search.bezelStyle = NSTextFieldRoundedBezel;
  _search.placeholderString = [self text:SharedMessageId::LibraryFilterPlaceholder];
  _search.target = self;
  _search.action = @selector(filterTracks:);
  _search.delegate = self;
  _search.sendsSearchStringImmediately = YES;
  [self installSearchCompletion:_search toolbar:NO];
  [_browser addSubview:_search];
  _presentation = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
  _presentationEntries.clear();
  _presentation.bezelStyle = NSBezelStyleRounded;
  _presentation.identifier = @"presentation-picker";
  _presentation.menu.autoenablesItems = NO;
  // The disabled current-label row is selected for display only; checkmarks mark the stored preference.
  _presentation.altersStateOfSelectedItem = NO;
  _presentation.menu.delegate = self;
  _presentation.target = self;
  _presentation.action = @selector(selectPresentation:);
  [_browser addSubview:_presentation];
  _browserTitle = label([self text:SharedMessageId::LibraryAllTracks], kLargeTitleFontSize);
  _browserTitle.font = [NSFont systemFontOfSize:kLargeTitleFontSize weight:NSFontWeightSemibold];
  [_browser addSubview:_browserTitle];
  _count = label(@"", kSecondaryFontSize, YES);
  [_browser addSubview:_count];
  _empty = label([self text:SharedMessageId::EmptyLibraryTitle], kLargeTitleFontSize, YES);
  _empty.alignment = NSTextAlignmentCenter;
  _empty.font = [NSFont systemFontOfSize:kLargeTitleFontSize weight:NSFontWeightSemibold];
  [_browser addSubview:_empty];
  _emptyHint = label(@"", kBodyFontSize, YES);
  _emptyHint.alignment = NSTextAlignmentCenter;
  [_browser addSubview:_emptyHint];
  _emptyAction = [NSButton buttonWithTitle:[self text:SharedMessageId::ShellOpenLibrary]
                                    target:self
                                    action:@selector(emptyAction:)];
  [_browser addSubview:_emptyAction];
  _status = label([self text:SharedMessageId::CommonReady], kSecondaryFontSize, YES);
  [_root addSubview:_status];
  _playbackBar = [[AobusPlaybackBar alloc] initWithCatalog:_sessionPtr->catalog()
                                                    target:self
                                           transportAction:@selector(transport:)
                                                seekAction:@selector(seek:)
                                              volumeAction:@selector(volume:)
                                          showVolumeAction:@selector(showVolume:)
                                          showOutputAction:@selector(showOutput:)
                                         showOptionsAction:@selector(showPlaybackOptions:)
                                      playingArtworkMirror:_sidebarCover];

  _modernHeader = [NSStackView stackViewWithViews:@[_presentation, _count]];
  _modernHeader.orientation = NSUserInterfaceLayoutOrientationHorizontal;
  _modernHeader.alignment = NSLayoutAttributeCenterY;
  _modernHeader.distribution = NSStackViewDistributionFill;
  _modernHeader.spacing = 8;
  [_count setContentHuggingPriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
  [_presentation setContentHuggingPriority:NSLayoutPriorityDefaultHigh
                            forOrientation:NSLayoutConstraintOrientationHorizontal];
  [_browser addSubview:_modernHeader];
  _modernHeader.translatesAutoresizingMaskIntoConstraints = NO;
  _libraryBrowser.trackScroll.translatesAutoresizingMaskIntoConstraints = NO;
  _modernBrowserConstraints = @[
    [_modernHeader.leadingAnchor constraintEqualToAnchor:_browser.leadingAnchor constant:kContentInset],
    [_modernHeader.trailingAnchor constraintEqualToAnchor:_browser.trailingAnchor constant:-kContentInset],
    [_modernHeader.topAnchor constraintEqualToAnchor:_browser.safeAreaLayoutGuide.topAnchor constant:kContentGap],
    [_libraryBrowser.trackScroll.leadingAnchor constraintEqualToAnchor:_browser.leadingAnchor constant:kCellInset],
    [_libraryBrowser.trackScroll.trailingAnchor constraintEqualToAnchor:_browser.trailingAnchor constant:-kCellInset],
    [_libraryBrowser.trackScroll.topAnchor constraintEqualToAnchor:_modernHeader.bottomAnchor constant:kContentGap],
    [_libraryBrowser.trackScroll.bottomAnchor constraintEqualToAnchor:_browser.bottomAnchor constant:-kContentGap]
  ];

  auto* const toolbar = [[NSToolbar alloc] initWithIdentifier:@"AobusToolbar"];
  toolbar.delegate = self;
  toolbar.displayMode = NSToolbarDisplayModeIconOnly;
  toolbar.allowsUserCustomization = YES;
  toolbar.autosavesConfiguration = NO;
  // Attaching initializes the default items; restore the user's layout afterward.
  _window.toolbar = toolbar;
  _window.toolbarStyle = NSWindowToolbarStyleUnified;

  if (NSDictionary* const configuration = _settings[@"toolbarConfiguration"];
      [configuration isKindOfClass:NSDictionary.class] != NO)
  {
    if (NSArray* const savedItems = configuration[@"itemIdentifiers"]; [savedItems isKindOfClass:NSArray.class] != NO)
    {
      auto* const items = [NSMutableArray<NSToolbarItemIdentifier> array];
      auto* const allowed = [self toolbarAllowedItemIdentifiers:toolbar];

      for (NSUInteger index = 0; index < savedItems.count; ++index)
      {
        if (id const identifier = savedItems[index];
            [identifier isKindOfClass:NSString.class] != NO && [allowed containsObject:identifier] != NO)
        {
          [items addObject:identifier];
        }
      }

      toolbar.itemIdentifiers = items;
    }

    if (NSNumber* const savedMode = configuration[@"displayMode"];
        [savedMode isKindOfClass:NSNumber.class] != NO &&
        savedMode.integerValue >= static_cast<NSInteger>(NSToolbarDisplayModeDefault) &&
        savedMode.integerValue <= static_cast<NSInteger>(NSToolbarDisplayModeLabelOnly))
    {
      toolbar.displayMode = static_cast<NSToolbarDisplayMode>(savedMode.integerValue);
    }
  }

  auto containsToolbarItem = [&](NSToolbarItemIdentifier identifier)
  {
    auto* const items = toolbar.items;

    for (NSUInteger index = 0; index < items.count; ++index)
    {
      if (auto* const item = items[index]; [item.itemIdentifier isEqual:identifier] != 0)
      {
        return true;
      }
    }

    return false;
  };
  auto ensureToolbarItem = [&](NSToolbarItemIdentifier identifier, NSInteger index)
  {
    if (!containsToolbarItem(identifier))
    {
      [toolbar insertItemWithItemIdentifier:identifier
                                    atIndex:std::min(index, static_cast<NSInteger>(toolbar.items.count))];
    }
  };
  ensureToolbarItem(NSToolbarToggleSidebarItemIdentifier, 0);
  ensureToolbarItem(NSToolbarSidebarTrackingSeparatorItemIdentifier, 1);
  ensureToolbarItem(@"destination", 2);
  auto const toolbarItemCount = toolbar.items.count;
  auto inspectorIndex = static_cast<NSInteger>(toolbarItemCount);

  for (NSUInteger index = 0; index < toolbarItemCount; ++index)
  {
    if ([toolbar.items[index].itemIdentifier isEqual:NSToolbarToggleInspectorItemIdentifier] != NO)
    {
      inspectorIndex = static_cast<NSInteger>(index);
      break;
    }
  }

  ensureToolbarItem(NSToolbarInspectorTrackingSeparatorItemIdentifier, inspectorIndex);
  [self layoutContent];
}

- (void)layoutContent
{
  if (_root == nil)
  {
    return;
  }

  _window.toolbar.visible = _modern;
  _window.titleVisibility = (_modern != NO) ? NSWindowTitleHidden : NSWindowTitleVisible;
  _emptyAction.bezelStyle = NSBezelStyleRounded;
  _emptyAction.controlSize = _modern != NO ? NSControlSizeLarge : NSControlSizeRegular;
  _search.controlSize = NSControlSizeRegular;
  _toolbarSearch.controlSize = NSControlSizeLarge;
  _presentation.controlSize = _modern != NO ? NSControlSizeLarge : NSControlSizeRegular;
  auto const width = _root.bounds.size.width;
  auto const height = _root.bounds.size.height;
  auto const classicTop = _root.safeAreaInsets.top;
  auto const splitTop = (_modern != NO) ? 0 : classicTop + [_playbackBar heightForModern:NO];
  _splitTopConstraint.constant = splitTop;
  _splitBottomConstraint.constant = (_modern != NO) ? -[_playbackBar heightForModern:YES] : -kClassicStatusAreaHeight;
  auto const showInspector = (_inspectorVisible != NO) && width >= kDockedInspectorMinimumWidth;
  _inspectorItem.collapsed = static_cast<BOOL>(!showInspector);
  [_root layoutSubtreeIfNeeded];

  auto const sideWidth = _sidebar.bounds.size.width;
  auto const sideHeight = _sidebar.bounds.size.height;
  auto const sidebarTop = _modern != NO ? _sidebar.safeAreaInsets.top + 8 : kClassicSidebarTop;
  setFrame(_libraryLabel, kSidebarLabelLeading, kContentInset, sideWidth - 32, kSidebarLabelHeight);
  _libraryLabel.hidden = _modern;
  setFrame(_libraryBrowser.listScroll,
           8,
           sidebarTop,
           sideWidth - kContentInset,
           (_modern != NO) ? sideHeight - sidebarTop - 8 : sideHeight - kClassicSidebarVerticalInsets);
  _sidebarCover.hidden = _modern;
  setFrame(_sidebarCover,
           kContentGap,
           sideHeight - kSidebarArtworkHeight - kContentGap,
           sideWidth - (2 * kContentGap),
           kSidebarArtworkHeight);
  auto const browserWidth = _browser.bounds.size.width;
  auto const browserHeight = _browser.bounds.size.height;

  _count.alignment = NSTextAlignmentRight;
  _browserTitle.hidden = YES;
  _count.hidden = NO;
  _modernHeader.hidden = static_cast<BOOL>(_modern == NO);
  _search.hidden = _modern;
  [_playbackBar layoutInRoot:_root modern:_modern];

  if (_modern != NO)
  {
    if (_presentation.superview != _modernHeader)
    {
      detachView(_presentation);
      [_modernHeader insertArrangedSubview:_presentation atIndex:0];
      _presentation.translatesAutoresizingMaskIntoConstraints = NO;
    }

    _libraryBrowser.trackScroll.translatesAutoresizingMaskIntoConstraints = NO;
    [NSLayoutConstraint activateConstraints:_modernBrowserConstraints];
  }
  else
  {
    [NSLayoutConstraint deactivateConstraints:_modernBrowserConstraints];

    if (_presentation.superview != _browser)
    {
      detachView(_presentation);
      [_browser addSubview:_presentation];
      _presentation.translatesAutoresizingMaskIntoConstraints = YES;
    }

    _libraryBrowser.trackScroll.translatesAutoresizingMaskIntoConstraints = YES;
    setFrame(_presentation,
             browserWidth - kClassicPresentationTrailing,
             kClassicBrowserControlTop,
             kPresentationWidth,
             _presentation.fittingSize.height);
    setFrame(_search,
             kClassicSearchLeading,
             kClassicBrowserControlTop,
             browserWidth - kClassicSearchTrailing,
             _search.fittingSize.height);
    setFrame(_libraryBrowser.trackScroll,
             0,
             kClassicBrowserHeaderHeight,
             browserWidth,
             browserHeight - kClassicBrowserHeaderHeight);
  }

  [_root layoutSubtreeIfNeeded];
  auto const tableFrame = _libraryBrowser.trackScroll.frame;
  auto const emptyTop = tableFrame.origin.y + std::max(0.0, tableFrame.size.height / 3);
  setFrame(_empty, kOuterInset, emptyTop, browserWidth - (2 * kOuterInset), kControlHeight);
  setFrame(_emptyHint, kOuterInset, emptyTop + kSidebarRowHeight, browserWidth - (2 * kOuterInset), kControlHeight);
  // The title changes with the browser state and locale, so the action keeps
  // its former width only as a minimum and otherwise fits its whole title.
  auto const emptyActionSize = _emptyAction.fittingSize;
  auto const emptyActionWidth = std::min(std::max(kMinimumEmptyActionWidth, std::ceil(emptyActionSize.width)),
                                         std::max(0.0, browserWidth - (2 * kOuterInset)));
  setFrame(_emptyAction,
           (browserWidth - emptyActionWidth) / 2,
           emptyTop + kEmptyActionOffset,
           emptyActionWidth,
           emptyActionSize.height);

  [_libraryBrowser layoutForModern:_modern browserWidth:browserWidth];

  [_trackInspector layoutForModern:_modern];
  _status.hidden = _modern;
  setFrame(_status, kContentGap, height - kOuterInset, width - (2 * kContentGap), kContentInset);
}

- (void)windowDidResize:(NSNotification*) [[maybe_unused]] notification
{
  _layoutPending = YES;
  [self requestService];
}

- (NSSize)windowWillResize:(NSWindow*) [[maybe_unused]] window toSize:(NSSize)size
{
  _inspectorItem.collapsed = static_cast<BOOL>(_inspectorVisible == NO || size.width < kDockedInspectorMinimumWidth);
  return size;
}

- (void)splitViewDidResizeSubviews:(NSNotification*) [[maybe_unused]] notification
{
  _layoutPending = YES;
  [self requestService];
}

- (void)selectMode:(NSMenuItem*)sender
{
  if ((_closing != NO) || _window.attachedSheet != nil)
  {
    return;
  }

  if (auto* const editor = (_modern != NO ? _toolbarSearch : _search).currentEditor;
      ([editor isKindOfClass:NSTextView.class] != NO) && ([static_cast<NSTextView*>(editor) hasMarkedText] != NO))
  {
    return;
  }

  nativeCallback(
    [&]
    {
      if (_searchCompletionPtr)
      {
        _searchCompletionPtr->dismiss();
      }

      if (_toolbarSearchCompletionPtr)
      {
        _toolbarSearchCompletionPtr->dismiss();
      }

      auto const origin = _libraryBrowser.trackScroll.contentView.bounds.origin;
      _settings[_modern ? @"modernInspector" : @"classicInspector"] = @(_inspectorVisible);
      _modern = static_cast<BOOL>(sender.tag != 0);
      _settings[@"mode"] = _modern ? @"modern" : @"classic";
      _inspectorVisible = isInspectorSavedVisible(_settings, _modern);
      [self layoutContent];
      [_libraryBrowser.trackScroll.contentView scrollToPoint:origin];
      [_libraryBrowser.trackScroll reflectScrolledClipView:_libraryBrowser.trackScroll.contentView];
      [self saveSettings];
      _libraryDirty = YES;
      _playbackDirty = YES;
      [self requestService];
    });
}

- (void)selectAppearance:(NSMenuItem*)sender
{
  _settings[@"appearance"] = sender.representedObject;
  NSApp.appearance = nativeAppearance(sender.representedObject);
  _layoutPending = YES;
  [self requestService];
  [self saveSettings];
}

- (void)toggleInspector:(id) [[maybe_unused]] sender
{
  if (_trackInspector.sheet != nil)
  {
    [self dismissInspector:nil];
    return;
  }

  if (_root.bounds.size.width < kDockedInspectorMinimumWidth && (_closing == NO))
  {
    if (_window.attachedSheet != nil)
    {
      return;
    }

    [_trackInspector presentSheetForWindow:_window];
    return;
  }

  _inspectorVisible = static_cast<BOOL>(_inspectorVisible == NO);
  _settings[(_modern != NO) ? @"modernInspector" : @"classicInspector"] = @(_inspectorVisible);
  [self layoutContent];
  [self saveSettings];
}

- (void)dismissInspector:(id) [[maybe_unused]] sender
{
  [_trackInspector dismissSheet];
  [self requestService];
}

- (void)toggleSidebar:(id) [[maybe_unused]] sender
{
  auto const collapsed = static_cast<BOOL>(_sidebarItem.collapsed == NO);

  if (NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion != NO)
  {
    _sidebarItem.collapsed = collapsed;
  }
  else
  {
    [[_sidebarItem animator] setCollapsed:collapsed];
  }
}

- (void)focusSearch:(id) [[maybe_unused]] sender
{
  if (_modern != NO)
  {
    if (_toolbarSearchItem == nil)
    {
      auto* const toolbar = _window.toolbar;
      auto insertionIndex = static_cast<NSInteger>(toolbar.items.count);

      for (NSUInteger index = 0; index < toolbar.items.count; ++index)
      {
        if (auto const identifier = toolbar.items[index].itemIdentifier;
            [identifier isEqual:@"activity"] != NO ||
            [identifier isEqual:NSToolbarInspectorTrackingSeparatorItemIdentifier] != NO)
        {
          insertionIndex = static_cast<NSInteger>(index);
          break;
        }
      }

      [toolbar insertItemWithItemIdentifier:@"search" atIndex:insertionIndex];

      if (_toolbarSearch != nil)
      {
        _toolbarSearch.stringValue = nativeText(_sessionPtr->state().filter.entryText);
      }
    }

    [_toolbarSearchItem beginSearchInteraction];
  }
  else
  {
    [_window makeFirstResponder:_search];
  }
}

- (void)selectPresentation:(id) [[maybe_unused]] sender
{
  if (_closing != NO || !_sessionPtr || _presentation == nil)
  {
    return;
  }

  nativeCallback(
    [&]
    {
      id const identifier = _presentation.selectedItem.representedObject;

      auto optPresetId = std::optional<ao::rt::TrackPresetId>{};

      if (identifier != NSNull.null)
      {
        if ([identifier isKindOfClass:NSString.class] == NO)
        {
          return;
        }

        optPresetId = ao::rt::parseTrackPresetId(utf8(static_cast<NSString*>(identifier)));

        if (!optPresetId)
        {
          return;
        }
      }

      if (auto const res = _sessionPtr->setPresentation(optPresetId); !res)
      {
        _sessionPtr->runtime().notifications().post(
          ao::rt::NotificationSeverity::Error, res.error().message, ao::rt::NotificationLifetime::history());
      }

      [self refreshLibrary];
    });
}

- (void)emptyAction:(id) [[maybe_unused]] sender
{
  if (_closing != NO || !_sessionPtr)
  {
    return;
  }

  if (_sessionPtr->state().filter.entryText.empty())
  {
    if ([self activeListId] == ao::rt::kAllTracksListId)
    {
      [self openLibrary:nil];
    }
    else
    {
      _sessionPtr->navigate(ao::rt::kAllTracksListId);
    }
  }
  else
  {
    _search.stringValue = @"";
    _toolbarSearch.stringValue = @"";
    [self filterTracks:_search];
  }
}

- (void)installSearchCompletion:(NSSearchField*)field toolbar:(BOOL)toolbar
{
  if (_closing != NO || !_sessionPtr || field == nil)
  {
    return;
  }

  nativeCallback(
    [&]
    {
      auto completer = ao::uimodel::TrackFilterCompleter{_sessionPtr->runtime().completion()};
      auto& controllerPtr = toolbar != NO ? _toolbarSearchCompletionPtr : _searchCompletionPtr;
      controllerPtr = std::make_unique<ao::appkit::EntryCompletionAdapter>(
        field,
        _sessionPtr->catalog(),
        [completer](std::string_view text, std::size_t cursor) mutable { return completer.complete(text, cursor); },
        ao::appkit::EntryCompletionOptions{.acceptOnReturn = true});
    });
}

- (ao::appkit::EntryCompletionAdapter*)completionForSearch:(NSControl*)field
{
  if (_closing != NO || !_sessionPtr)
  {
    return nullptr;
  }

  if (field == _search)
  {
    return _searchCompletionPtr.get();
  }

  return field == _toolbarSearch ? _toolbarSearchCompletionPtr.get() : nullptr;
}

- (void)controlTextDidChange:(NSNotification*)notification
{
  nativeCallback(
    [&]
    {
      if (auto* const controller = [self completionForSearch:notification.object]; controller != nullptr)
      {
        [self filterTracks:notification.object];
        controller->update();
      }
    });
}

- (void)controlTextDidEndEditing:(NSNotification*)notification
{
  nativeCallback(
    [&]
    {
      if (auto* const controller = [self completionForSearch:notification.object]; controller != nullptr)
      {
        controller->dismiss();
      }
    });
}

- (BOOL)control:(NSControl*)control textView:(NSTextView*) [[maybe_unused]] textView doCommandBySelector:(SEL)command
{
  BOOL consumed = NO;
  nativeCallback(
    [&]
    {
      if (auto* const controller = [self completionForSearch:control]; controller != nullptr)
      {
        consumed = static_cast<BOOL>(controller->tryHandleCommand(command));
      }
    });
  return consumed;
}

- (void)filterTracks:(id) [[maybe_unused]] sender
{
  auto* field = (_modern != NO) ? _toolbarSearch : _search;

  if ([sender isKindOfClass:NSSearchField.class] != NO)
  {
    field = static_cast<NSSearchField*>(sender);
  }

  if (field == nil)
  {
    return;
  }

  if (auto* const editor = field.currentEditor;
      (_closing == NO) && _sessionPtr &&
      (([editor isKindOfClass:NSTextView.class] == NO) || ([static_cast<NSTextView*>(editor) hasMarkedText] == NO)))
  {
    auto* const peer = field == _search ? _toolbarSearch : _search;

    if (peer.currentEditor == nil && [peer.stringValue isEqualToString:field.stringValue] == NO)
    {
      peer.stringValue = field.stringValue;
    }

    // Both the immediate search action and the delegate's text change report
    // each edit; the delegate also covers completion's programmatic insertion.
    nativeCallback(
      [&]
      {
        if (auto const text = utf8(field.stringValue); text != _sessionPtr->state().filter.entryText)
        {
          _sessionPtr->filter(text);
        }
      });
  }
}

- (void)showVolume:(id) [[maybe_unused]] sender
{
  if (_closing != NO)
  {
    return;
  }

  [_playbackBar toggleVolumePopover];
}

@end
