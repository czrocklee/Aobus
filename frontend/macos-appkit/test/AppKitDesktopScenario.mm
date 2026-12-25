// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/testing/backend/CoreAudioTestSupport.h"
#include "macos-appkit/AppKitText.h"
#include "macos-appkit/DesktopWindowGeometry.h"
#include "macos-appkit/test/AppKitDesktopScenarioHelpers.h"
#include "macos-appkit/test/AppKitScenarioSupport.h"
#include <ao/Contract.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>

#include <CoreFoundation/CFRunLoop.h>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <print>
#include <string>
#include <utility>

namespace
{
  constexpr double kPollIntervalSeconds = 0.05;
  constexpr auto kScenarioTimeout = std::chrono::seconds{90};
  constexpr double kSeekFraction = 0.25;
  constexpr double kVolume = 0.35;
  constexpr double kControlTolerance = 0.02;
  constexpr double kMinimumPlaybackProgress = 0.005;

  enum class Stage : std::uint8_t
  {
    WaitForWindow,
    ChooseTestOutput,
    WaitForLibrary,
    VerifyIndexedReselection,
    WaitForExplicitRescan,
    SelectAlbums,
    WaitForAlbums,
    SelectTrack,
    WaitForSelectionAndPlay,
    WaitForPlayback,
    WaitForPlaybackProgress,
    OccludeWindow,
    WaitForOcclusion,
    VerifyOccludedRendering,
    RevealWindow,
    WaitForRenderingResume,
    PausePlayback,
    WaitForPause,
    Seek,
    WaitForSeek,
    ShowVolume,
    SetVolume,
    WaitForVolume,
    SortTitle,
    ReverseTitleSort,
    WaitForTitleSort,
    ReselectAlbums,
    WaitForAlbumsReset,
    ModernSearch,
    SelectClassic,
    WaitForClassic,
    ClassicSearch,
    SelectModern,
    WaitForModern,
    ResizeForInspector,
    ShowCompactInspector,
    WaitForCompactInspector,
    DismissCompactInspector,
    ReopenCompactInspector,
    EditInspectorProperties,
    WaitForInspectorProperties,
    RestoreWindowSize,
    CloseWindow,
    WaitForClosedWindow,
    ReopenWindow,
    WaitForReopenedWindow,
    OpenDirtyEditor,
    EditForQuitCancellation,
    WaitForQuitConfirmation,
    VerifyQuitCancellation,
    VerifySwitchUnavailable,
    CancelDirtyEditor,
    WaitForDiscardConfirmation,
    WaitForEditorClose,
    SwitchWhileScanning,
    EditSuccessorForQuit,
    JoinSuccessorQuit,
    DiscardSuccessorAfterQuit,
    Complete,
  };

  using ao::appkit::kDockedInspectorMinimumWidth;
  using namespace ao::appkit::test::desktop;

  bool matchesTestOutput(NSDictionary* route, ao::audio::Device const& output)
  {
    return [route isKindOfClass:NSDictionary.class] != NO &&
           [route[@"backend"] isEqual:ao::appkit::nativeText(output.backendId.raw())] != NO &&
           [route[@"device"] isEqual:ao::appkit::nativeText(output.id.raw())] != NO &&
           [route[@"profile"] isEqual:ao::appkit::nativeText(ao::audio::kProfileShared.raw())] != NO;
  }

  void requireSavedTestOutput(std::filesystem::path const& stateRoot, ao::audio::Device const& output)
  {
    auto* const settings = [NSDictionary dictionaryWithContentsOfFile:nativePath(stateRoot / "desktop.plist")];
    auto const saved = matchesTestOutput(settings[@"output"], output);
    // Persistence and the live native output menu are checked independently.
    AO_INVARIANT(
      saved, "The desktop and its successor must retain the exact requested test output UID {}", output.id.raw());
  }
} // namespace

@interface AobusDesktopScenarioDriver : NSObject {
  ao::appkit::DesktopLaunch _launch;
  std::filesystem::path _successorRoot;
  std::optional<ao::audio::Device> _optTestOutput;
  NSTimer* _timer;
  NSWindow* _window;
  NSWindow* _occluder;
  NSTableView* _table;
  __weak id<NSTableViewDelegate> _scanBrowser;
  NSControl* _emptyAction;
  NSString* _pendingOutputStatus;
  NSString* _selectedIdentity;
  NSString* _idleTransportText;
  NSString* _playingTransportText;
  NSString* _volumeDescription;
  NSString* _initialPlayingElapsed;
  NSString* _occludedElapsed;
  NSString* _unsortedFirstIdentity;
  double _initialPlayingFraction;
  NSTextView* _searchEditor;
  NSSize _initialContentSize;
  std::chrono::steady_clock::time_point _deadline;
  std::chrono::steady_clock::time_point _occlusionObservationDeadline;
  Stage _stage;
  char const* _playWaitReason;
  std::int32_t _searchStep;
  std::int32_t _settleTicks;
  BOOL _successor;
  BOOL _completed;
  BOOL _trackingNativeMenu;
  BOOL _indexedReselectionMarkerReached;
}
- (instancetype)initWithLaunch:(ao::appkit::DesktopLaunch const&)launch
                     successor:(BOOL)successor
           pendingOutputStatus:(NSString*)pendingOutputStatus;
- (void)start;
- (void)stop;
- (BOOL)completed;
- (void)verifyStoppedEmptyAction;
@end

@implementation AobusDesktopScenarioDriver
- (instancetype)initWithLaunch:(ao::appkit::DesktopLaunch const&)launch
                     successor:(BOOL)successor
           pendingOutputStatus:(NSString*)pendingOutputStatus
{
  self = [super init];

  if (self != nil)
  {
    auto outputRes = ao::audio::test::requestedCoreAudioTestOutput();
    auto const outputError = outputRes ? std::string{} : outputRes.error().message;
    AO_INVARIANT(outputRes, "The requested Core Audio desktop test output must be available: {}", outputError);
    _optTestOutput = std::move(*outputRes);

    if (_optTestOutput)
    {
      std::println("AppKit desktop test output request: backend={} uid={} profile={}",
                   _optTestOutput->backendId.raw(),
                   _optTestOutput->id.raw(),
                   ao::audio::kProfileShared.raw());
    }

    _launch = launch;
    _pendingOutputStatus = [pendingOutputStatus copy];
    _successorRoot = launch.stateRoot / "successor-library";
    _successor = successor;
    _stage = Stage::WaitForWindow;
    _deadline = std::chrono::steady_clock::now() + kScenarioTimeout;
  }

  return self;
}

- (void)start
{
  _timer = [NSTimer timerWithTimeInterval:kPollIntervalSeconds
                                   target:self
                                 selector:@selector(tick:)
                                 userInfo:nil
                                  repeats:YES];
  [NSRunLoop.mainRunLoop addTimer:_timer forMode:NSRunLoopCommonModes];
}

- (void)stop
{
  [_timer invalidate];
  _timer = nil;
}

- (BOOL)completed
{
  return _completed;
}

- (void)requestTermination
{
  ::CFRunLoopPerformBlock(::CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{ [NSApp terminate:nil]; });
  ::CFRunLoopWakeUp(::CFRunLoopGetMain());
}

- (NSControl*)control:(NSString*)identifier
{
  return ao::appkit::test::findControl(_window.contentView, identifier);
}

- (NSControl*)controlInAnyWindow:(NSString*)identifier
{
  auto* const windows = NSApp.windows;

  for (NSUInteger index = 0; index < windows.count; ++index)
  {
    auto* const window = windows[index];

    if (window.visible == NO)
    {
      continue;
    }

    if (auto* const control = ao::appkit::test::findControl(window.contentView, identifier); control != nil)
    {
      return control;
    }
  }

  return nil;
}

- (NSMenuItem*)menuItem:(NSString*)selector
{
  return findMenuItem(NSApp.mainMenu, ::NSSelectorFromString(selector));
}

- (NSMenuItem*)modeItem:(NSInteger)tag
{
  return findMenuItem(NSApp.mainMenu, ::NSSelectorFromString(@"selectMode:"), true, tag);
}

// The preseeded settings hold values of types this build never writes.
- (void)requireSettingDefaults
{
  // The library has been saved by now, so the file is this build's rewrite.
  AO_INVARIANT(hasUnknownSetting(_launch.stateRoot), "A settings save must keep a top-level key it does not know");
  AO_INVARIANT(ao::appkit::test::findView(_window.contentView, @"playback.modern").window == _window,
               "A mode of another type must start in Modern mode");
  auto const contentSize = _window.contentView.bounds.size;
  AO_INVARIANT(
    std::abs(contentSize.width - 1240.0) < 0.5 && std::abs(contentSize.height - 800.0) < 0.5,
    "A frame of another type must retain the default 1240x800 content size, observed root {}x{}, frame {}x{}",
    contentSize.width,
    contentSize.height,
    _window.frame.size.width,
    _window.frame.size.height);
  auto* const toolbar = _window.toolbar;
  AO_INVARIANT(toolbar != nil && toolbar.displayMode == NSToolbarDisplayModeIconOnly,
               "A toolbar display mode of another type must retain the icon-only default");
  auto* const defaultToolbarItems = @[
    NSToolbarToggleSidebarItemIdentifier,
    NSToolbarSidebarTrackingSeparatorItemIdentifier,
    @"destination",
    NSToolbarFlexibleSpaceItemIdentifier,
    @"search",
    @"activity",
    NSToolbarInspectorTrackingSeparatorItemIdentifier,
    NSToolbarToggleInspectorItemIdentifier
  ];
  AO_INVARIANT([toolbar.itemIdentifiers isEqualToArray:defaultToolbarItems] != NO,
               "Toolbar identifiers of another type must retain the production default items in order");
  [self requireAppearance:@"Follow System" name:nil context:"An appearance of another type"];
  [self requireInspectorShown:NO mode:"Modern" context:"An inspector flag of another type"];
}

// The menu reports the docked inspector only on a window wide enough to dock
// it, so a narrower window would read as hidden whatever the saved flag says.
- (void)requireInspectorShown:(BOOL)shown mode:(char const*)mode context:(char const*)context
{
  AO_INVARIANT(_window.contentView.bounds.size.width >= kDockedInspectorMinimumWidth,
               "The {} window must be wide enough to dock the inspector",
               mode);
  auto* const inspector = [self menuItem:@"toggleInspector:"];
  AO_INVARIANT(inspector != nil, "The production menu must offer the inspector toggle");
  [inspector.menu update];
  AO_INVARIANT([inspector.title isEqual:shown != NO ? @"Hide Inspector" : @"Show Inspector"] != NO,
               "{} must leave the docked {} inspector {}",
               context,
               mode,
               shown != NO ? "shown" : "hidden");
}

- (void)requireAppearance:(NSString*)choice name:(NSAppearanceName)name context:(char const*)context
{
  AO_INVARIANT(name == nil ? NSApp.appearance == nil : [NSApp.appearance.name isEqual:name] != NO,
               "{} must apply the expected native appearance for {}",
               context,
               choice.UTF8String);
  auto* const appearance = findMenuItem(NSApp.mainMenu, ::NSSelectorFromString(@"selectAppearance:"), false, 0, choice);
  AO_INVARIANT(appearance != nil, "The production menu must offer {}", choice.UTF8String);
  [appearance.menu update];
  NSInteger checkedCount = 0;
  auto* const items = appearance.menu.itemArray;

  for (NSUInteger index = 0; index < items.count; ++index)
  {
    if (auto* const item = items[index];
        item.action == ::NSSelectorFromString(@"selectAppearance:") && item.state == NSControlStateValueOn)
    {
      ++checkedCount;
    }
  }

  AO_INVARIANT(checkedCount == 1 && appearance.state == NSControlStateValueOn,
               "{} must check exactly one appearance item, {}",
               context,
               choice.UTF8String);
}

- (void)verifyAppearanceActions
{
  auto* const action = ::NSSelectorFromString(@"selectAppearance:");
  auto* const system = findMenuItem(NSApp.mainMenu, action, false, 0, @"Follow System");
  AO_INVARIANT(system != nil, "The production menu must offer Follow System");
  activateMenuItem(findMenuItem(NSApp.mainMenu, action, false, 0, @"Light"), @"select Light appearance");
  [self requireAppearance:@"Light" name:NSAppearanceNameAqua context:"The Light action"];
  activateMenuItem(findMenuItem(NSApp.mainMenu, action, false, 0, @"Dark"), @"select Dark appearance");
  [self requireAppearance:@"Dark" name:NSAppearanceNameDarkAqua context:"The Dark action"];

  auto* const unknown = [[NSMenuItem alloc] initWithTitle:@"Unsupported scenario appearance"
                                                   action:system.action
                                            keyEquivalent:@""];
  unknown.target = system.target;
  unknown.representedObject = @"Unsupported scenario appearance";
  activateMenuItem(unknown, @"select an unknown appearance string");
  [self requireAppearance:@"Follow System" name:nil context:"An unknown appearance string"];
  activateMenuItem(system, @"restore Follow System appearance");
  [self requireAppearance:@"Follow System" name:nil context:"The Follow System action"];
}

// Switch away and back before checking numeric flags, so these assertions
// observe the production settings reader, not just the toggle's live state.
- (void)verifyNumericInspectorFlags
{
  activateMenuItem([self menuItem:@"toggleInspector:"], @"save Classic inspector @YES");
  [self requireInspectorShown:YES mode:"Classic" context:"The docked toggle"];
  activateMenuItem([self modeItem:1], @"read Modern inspector @NO while Classic is shown");
  [self requireInspectorShown:NO mode:"Modern" context:"Reading numeric @NO after a mode switch"];
  activateMenuItem([self menuItem:@"toggleInspector:"], @"save Modern inspector @YES");
  [self requireInspectorShown:YES mode:"Modern" context:"The docked toggle"];
  activateMenuItem([self modeItem:0], @"read Classic inspector @YES");
  [self requireInspectorShown:YES mode:"Classic" context:"Reading numeric @YES after a mode switch"];
  activateMenuItem([self menuItem:@"toggleInspector:"], @"save Classic inspector @NO");
  [self requireInspectorShown:NO mode:"Classic" context:"The docked toggle"];
  activateMenuItem([self modeItem:1], @"read Modern inspector @YES while Classic is hidden");
  [self requireInspectorShown:YES mode:"Modern" context:"Reading numeric @YES after a mode switch"];
  activateMenuItem([self menuItem:@"toggleInspector:"], @"save Modern inspector @NO");
  [self requireInspectorShown:NO mode:"Modern" context:"The docked toggle"];
  activateMenuItem([self modeItem:0], @"read Classic inspector @NO");
  [self requireInspectorShown:NO mode:"Classic" context:"Reading numeric @NO after a mode switch"];
  activateMenuItem([self modeItem:1], @"read Modern inspector @NO");
  [self requireInspectorShown:NO mode:"Modern" context:"Reading numeric @NO after a mode switch"];
  activateMenuItem([self modeItem:0], @"restore Classic with both inspectors hidden");
  [self requireInspectorShown:NO mode:"Classic" context:"Restoring the main scenario"];
}

- (NSMenuItem*)successorItem
{
  return findRecentLibraryItem(_successorRoot);
}

- (void)requireScanSessionRetained
{
  auto* const open = [self menuItem:@"openLibrary:"];
  [open.menu update];
  // An admitted successor disables the Open command before it releases the old browser.
  AO_INVARIANT(open.enabled != NO && _window.visible != NO && findDesktopWindow() == _window &&
                 findTrackTable(_window.contentView) == _table && _scanBrowser != nil &&
                 _table.delegate == _scanBrowser && hasSavedLibrary(_launch.stateRoot, _launch.optRequest->libraryRoot),
               "Same-root Open Recent must retain the existing library session without admitting a successor");
}

- (void)activateControl:(NSControl*)control obligation:(NSString*)obligation
{
  AO_INVARIANT(
    control != nil && control.action != nullptr, "Missing native control action for {}", obligation.UTF8String);
  AO_INVARIANT(control.enabled != 0, "Native control is disabled for {}", obligation.UTF8String);
  auto const sent = [NSApp sendAction:control.action to:control.target from:control];
  AO_INVARIANT(sent != 0, "Native control action failed for {}", obligation.UTF8String);
}

- (BOOL)inspectTestOutputChoosingReplacement:(BOOL)chooseReplacement
{
  if (!_optTestOutput)
  {
    return YES;
  }

  auto* const control = [self control:@"playback.output"];

  if (control == nil)
  {
    return NO;
  }

  auto const expectedOutput = *_optTestOutput;
  auto* const pendingStatus = _pendingOutputStatus;
  __block BOOL observed = NO;
  __block BOOL matched = NO;
  __block NSMenuItem* replacement = nil;
  _trackingNativeMenu = YES;
  auto const observer = [NSNotificationCenter.defaultCenter
    addObserverForName:NSMenuDidBeginTrackingNotification
                object:nil
                 queue:nil
            usingBlock:^(NSNotification* notification) {
              if (observed != NO)
              {
                return;
              }

              NSMenu* const menu = notification.object;
              AO_INVARIANT([menu isKindOfClass:NSMenu.class] != NO, "Native output tracking must expose its menu");
              observed = YES;
              std::int32_t checkedCount = 0;
              bool requestedOutputChecked = false;

              auto* const items = menu.itemArray;

              for (std::size_t itemIndex = 0; itemIndex < items.count; ++itemIndex)
              {
                auto* const item = items[itemIndex];

                auto const isTestOutput = item.action == ::NSSelectorFromString(@"selectOutput:") &&
                                          item.enabled != NO &&
                                          matchesTestOutput(item.representedObject, expectedOutput);

                if (isTestOutput && chooseReplacement != NO)
                {
                  replacement = item;
                }

                if (item.state == NSControlStateValueOn)
                {
                  ++checkedCount;
                  requestedOutputChecked = isTestOutput;
                }
              }

              if (chooseReplacement != NO)
              {
                auto* const status = items.firstObject;
                matched = static_cast<BOOL>(checkedCount == 0 && replacement != nil && status != nil &&
                                            status.enabled == NO && [status.title isEqual:pendingStatus] != NO &&
                                            [control.toolTip isEqual:pendingStatus] != NO);
              }
              else
              {
                // These checkmarks come from the engine-confirmed snapshot, not desktop.plist.
                matched = static_cast<BOOL>(checkedCount == 1 && requestedOutputChecked);
              }

              // Popup tracking is synchronous. Dismiss on its own run-loop mode,
              // after the tracking notification returns, even for a wrong route.
              ::CFRunLoopPerformBlock(::CFRunLoopGetMain(), (__bridge ::CFStringRef)NSEventTrackingRunLoopMode, ^{
                [menu cancelTrackingWithoutAnimation];
              });
              ::CFRunLoopWakeUp(::CFRunLoopGetMain());
            }];
  [self activateControl:control obligation:@"inspect the selected native test output"];
  [NSNotificationCenter.defaultCenter removeObserver:observer];
  _trackingNativeMenu = NO;
  AO_INVARIANT(observed != NO, "The native output action must open its observable menu");

  if (matched != NO && chooseReplacement != NO)
  {
    // Send only the exact verified test UID's action after nested menu tracking has finished.
    activateMenuItem(replacement, @"choose the available test output instead of the missing DAC");
  }
  else if (matched != NO)
  {
    std::println("AppKit desktop test output confirmed: backend={} uid={} profile={} successor={}",
                 expectedOutput.backendId.raw(),
                 expectedOutput.id.raw(),
                 ao::audio::kProfileShared.raw(),
                 _successor != NO);
  }

  return matched;
}

- (void)selectAlbumsWhileTracking:(NSPopUpButton*)picker
{
  auto* const menu = picker.menu;
  auto* const label = [picker itemAtIndex:0];
  NSString* const oldTitle = [label.title copy];
  auto* const automatic = [picker itemAtIndex:[picker indexOfItemWithRepresentedObject:NSNull.null]];
  auto* const albums = [picker itemAtIndex:[picker indexOfItemWithRepresentedObject:@"albums"]];
  AO_INVARIANT(
    label != nil && automatic.state == NSControlStateValueOn && albums != nil && albums.state == NSControlStateValueOff,
    "The fixture must start with a label, Auto checked, and Albums unpinned");
  [picker selectItem:label];

  __block BOOL selectedWhileTracking = NO;
  _trackingNativeMenu = YES;
  auto const observer = [NSNotificationCenter.defaultCenter
    addObserverForName:NSMenuDidBeginTrackingNotification
                object:menu
                 queue:nil
            usingBlock:^(NSNotification*) {
              ::CFRunLoopPerformBlock(::CFRunLoopGetMain(), (__bridge ::CFStringRef)NSEventTrackingRunLoopMode, ^{
                // Dispatch the real picker action while tracking, not as a consequence of dismissing the menu.
                [picker selectItem:albums];
                [self activateControl:picker obligation:@"pin Albums while the presentation menu tracks"];
                AO_INVARIANT([picker itemAtIndex:0] == label && [label.title isEqual:oldTitle] != NO &&
                               automatic.menu == menu && automatic.state == NSControlStateValueOn &&
                               albums.menu == menu && albums.state == NSControlStateValueOff,
                             "The tracking picker must keep its old label and Auto checkmark after choosing Albums");
                selectedWhileTracking = YES;
                [menu cancelTrackingWithoutAnimation];
              });
              ::CFRunLoopWakeUp(::CFRunLoopGetMain());
            }];
  [menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(0, picker.bounds.size.height) inView:picker];
  [NSNotificationCenter.defaultCenter removeObserver:observer];
  _trackingNativeMenu = NO;
  AO_INVARIANT(selectedWhileTracking != NO, "The native presentation menu must track before selecting Albums");
}

- (void)verifyStoppedEmptyAction
{
  AO_INVARIANT(_emptyAction.target != nil, "The stopped desktop must retain its native empty-state action target");
  [self activateControl:_emptyAction obligation:@"ignore an empty-state action after shutdown"];
  AO_INVARIANT(_window.visible == NO && _window.attachedSheet == nil,
               "A late empty-state action must not reopen the stopped desktop or present a sheet");
}

- (BOOL)driveSearch
{
  switch (_searchStep)
  {
    case 0:
      activateMenuItem([self menuItem:@"focusSearch:"], @"focus search");
      _searchStep = 1;
      return NO;
    case 1:
    {
      auto* const field = findSearchField(_window);

      if (field == nil || field.currentEditor == nil)
      {
        return NO;
      }

      [field selectText:nil];
      _searchEditor = static_cast<NSTextView*>(field.currentEditor);
      AO_INVARIANT(_searchEditor != nil, "Search must use the native field editor");
      [_searchEditor insertText:@"abcd" replacementRange: ::NSMakeRange(0, _searchEditor.string.length)];
      _searchEditor.selectedRange = ::NSMakeRange(2, 0);
      [_searchEditor insertText:@"x" replacementRange:_searchEditor.selectedRange];
      [self activateControl:field obligation:@"filter tracks"];
      _searchStep = 2;
      return NO;
    }
    case 2:
    {
      auto* const field = findSearchField(_window);

      if (_table.numberOfRows != 0)
      {
        return NO;
      }

      AO_INVARIANT(field.currentEditor == _searchEditor && [_searchEditor.string isEqual:@"abxcd"] != 0,
                   "Filtering must retain the active native field editor");
      AO_INVARIANT(::NSEqualRanges(_searchEditor.selectedRange, ::NSMakeRange(3, 0)),
                   "Filtering must retain the mid-string caret");
      [_searchEditor insertText:@"y" replacementRange:_searchEditor.selectedRange];
      [self activateControl:field obligation:@"mid-string filter update"];
      _settleTicks = 0;
      _searchStep = 3;
      return NO;
    }
    case 3:
    {
      if (++_settleTicks < 2)
      {
        return NO;
      }

      auto* const field = findSearchField(_window);
      AO_INVARIANT(field.currentEditor == _searchEditor && [_searchEditor.string isEqual:@"abxycd"] != 0,
                   "The second filter update must keep the same field editor");
      AO_INVARIANT(::NSEqualRanges(_searchEditor.selectedRange, ::NSMakeRange(4, 0)),
                   "The second filter update must preserve the mid-string caret");
      [_searchEditor insertText:@"" replacementRange: ::NSMakeRange(0, _searchEditor.string.length)];
      [self activateControl:field obligation:@"clear filter"];
      [_window makeFirstResponder:_table];
      _searchStep = 4;
      return NO;
    }
    case 4:
      if (selectableRowCount(_table) < 3 || _table.selectedRow < 0)
      {
        return NO;
      }

      AO_INVARIANT([rowIdentity(_table, _table.selectedRow) isEqual:_selectedIdentity] != NO,
                   "Filtering must preserve the selected track: expected {}, observed {}",
                   _selectedIdentity.UTF8String,
                   rowIdentity(_table, _table.selectedRow).UTF8String);
      activateMenuItem([self menuItem:@"focusSearch:"], @"focus search completion");
      _searchStep = 5;
      return NO;
    case 5:
    {
      auto* const field = findSearchField(_window);

      if (field == nil || field.currentEditor == nil)
      {
        return NO;
      }

      _searchEditor = static_cast<NSTextView*>(field.currentEditor);
      [_searchEditor insertText:@"\"Aobus Fixture Ar" replacementRange: ::NSMakeRange(0, _searchEditor.string.length)];
      _searchStep = 6;
      return NO;
    }
    case 6:
    {
      auto* const suggestions = static_cast<NSTableView*>([self controlInAnyWindow:@"completion-list"]);

      if (suggestions == nil || suggestions.window.visible == NO || suggestions.numberOfRows == 0)
      {
        return NO;
      }

      [_searchEditor doCommandBySelector:@selector(insertNewline:)];
      _searchStep = 7;
      return NO;
    }
    case 7:
    {
      auto* const field = findSearchField(_window);
      auto* const suggestions = [self controlInAnyWindow:@"completion-list"];
      AO_INVARIANT([_searchEditor.string isEqual:@"\"Aobus Fixture Artist\""] != NO &&
                     [field.stringValue isEqual:_searchEditor.string] != NO,
                   "Return must insert the quick-filter's quoted value, not its display text: {}",
                   _searchEditor.string.UTF8String);
      AO_INVARIANT(suggestions == nil || suggestions.window.visible == NO,
                   "Accepting a search completion must dismiss its transient native window");

      if (selectableRowCount(_table) < 3)
      {
        return NO;
      }

      [_searchEditor insertText:@"$ti" replacementRange: ::NSMakeRange(0, _searchEditor.string.length)];
      _searchStep = 8;
      return NO;
    }
    case 8:
    {
      auto* const suggestions = static_cast<NSTableView*>([self controlInAnyWindow:@"completion-list"]);

      if (suggestions == nil || suggestions.window.visible == NO || suggestions.numberOfRows == 0)
      {
        return NO;
      }

      [_searchEditor doCommandBySelector:@selector(insertTab:)];
      AO_INVARIANT([_searchEditor.string isEqual:@"$title"] != NO,
                   "Explicit-expression search completion must apply the shared field token");
      [_searchEditor insertText:@"" replacementRange: ::NSMakeRange(0, _searchEditor.string.length)];
      [self activateControl:findSearchField(_window) obligation:@"clear completed search"];
      [_window makeFirstResponder:_table];
      _searchStep = 9;
      return NO;
    }
    case 9:
      if (selectableRowCount(_table) < 3 || _table.selectedRow < 0)
      {
        return NO;
      }

      AO_INVARIANT([rowIdentity(_table, _table.selectedRow) isEqual:_selectedIdentity] != NO,
                   "Accepting and clearing completion must preserve Runtime selection");
      _searchStep = 0;
      _searchEditor = nil;
      return YES;
    default: AO_INVARIANT(false, "Unknown native search stage");
  }
}

- (void)runSuccessor
{
  if (_stage == Stage::EditSuccessorForQuit)
  {
    if (_window.attachedSheet != nil)
    {
      ao::appkit::test::editText(_window.attachedSheet, @"Name", @"Discard before quitting successor");
      auto* const cancel = findActionControl(_window.attachedSheet.contentView, ::NSSelectorFromString(@"cancel:"));
      [self activateControl:cancel obligation:@"open discard confirmation before Quit"];
      _stage = Stage::JoinSuccessorQuit;
    }

    return;
  }

  if (_stage == Stage::JoinSuccessorQuit)
  {
    if (_window.attachedSheet.attachedSheet != nil)
    {
      [self requestTermination];
      _stage = Stage::DiscardSuccessorAfterQuit;
    }

    return;
  }

  if (_stage == Stage::DiscardSuccessorAfterQuit)
  {
    auto* const editor = _window.attachedSheet;
    AO_INVARIANT(editor.attachedSheet != nil, "Quit must join the already-open discard confirmation");
    _completed = YES;
    _stage = Stage::Complete;
    [editor endSheet:editor.attachedSheet returnCode:NSAlertSecondButtonReturn];
    return;
  }

  auto* const seek = static_cast<NSSlider*>([self control:@"playback.seek"]);
  auto* const soul = [self control:@"playback.soul"];

  if (selectableRowCount(_table) < kIndexedFixtureTrackCount || seek == nil || soul == nil ||
      seek.accessibilityValueDescription.length == 0 ||
      !hasSavedLibrary(_launch.stateRoot, _launch.optRequest->libraryRoot))
  {
    return;
  }

  if (_optTestOutput)
  {
    requireSavedTestOutput(_launch.stateRoot, *_optTestOutput);

    if ([self inspectTestOutputChoosingReplacement:NO] == NO)
    {
      return;
    }
  }

  requireIndexedOpenWithoutScan(_table, "Opening a different indexed library from Open Recent");
  AO_INVARIANT(seek.enabled == 0 && std::abs(seek.doubleValue) < kControlTolerance,
               "The successor must start with idle native seek state");
  AO_INVARIANT([seek.accessibilityValueDescription isEqual:@"0:00 of 0:00"] != 0,
               "The successor seek control must expose its idle accessibility value");
  auto* const title = static_cast<NSTextField*>([self control:@"playback.title"]);
  auto* const artist = static_cast<NSTextField*>([self control:@"playback.artist"]);
  AO_INVARIANT([soul.toolTip isEqual:@"Play"] != 0 && [title.stringValue isEqual:@"Not Playing"] != 0 &&
                 artist != nil && artist.stringValue.length == 0,
               "The successor must clear the previous now-playing presentation and show idle transport");
  activateMenuItem([self menuItem:@"newList:"], @"open successor list editor");
  _stage = Stage::EditSuccessorForQuit;
}

- (void)tick:(NSTimer*) [[maybe_unused]] timer
{
  @autoreleasepool
  {
    // Native popups run a nested tracking loop; do not advance this driver on their stacks.
    if (_trackingNativeMenu != NO)
    {
      return;
    }

    if (auto const beforeDeadline = std::chrono::steady_clock::now() <= _deadline; !beforeDeadline)
    {
      char const* reason = "stage did not advance";

      if (_stage == Stage::WaitForSelectionAndPlay)
      {
        reason = _playWaitReason;
      }
      else if (_stage == Stage::VerifyIndexedReselection && _indexedReselectionMarkerReached == NO)
      {
        reason = "waiting for the common-modes block after same-root Open Recent";
      }
      else if (_stage == Stage::WaitForAlbums)
      {
        reason = "waiting for grouped Albums and the deferred picker refresh after tracking";
      }

      AO_INVARIANT(beforeDeadline,
                   "Desktop scenario timed out at stage {} search step {}: {}",
                   static_cast<std::int32_t>(_stage),
                   _searchStep,
                   reason);
    }

    if (_stage == Stage::Complete)
    {
      return;
    }

    if (_window == nil)
    {
      _window = findDesktopWindow();

      if (_window == nil)
      {
        return;
      }

      AO_INVARIANT(_window.restorable == NO, "The production window must not participate in AppKit restoration");
      _initialContentSize = _window.contentView.bounds.size;
      _table = findTrackTable(_window.contentView);
      AO_INVARIANT(_table != nil, "The production window must expose its native track table");
      _emptyAction = findActionControl(_window.contentView, ::NSSelectorFromString(@"emptyAction:"));
      AO_INVARIANT(_emptyAction != nil, "The production window must expose its native empty-state action");
      _stage = _optTestOutput && _successor == NO ? Stage::ChooseTestOutput : Stage::WaitForLibrary;
    }

    if (_successor != NO)
    {
      [self runSuccessor];
      return;
    }

    switch (_stage)
    {
      case Stage::ChooseTestOutput:
      {
        auto* const saved = [NSDictionary dictionaryWithContentsOfFile:nativePath(_launch.stateRoot / "desktop.plist")];
        AO_INVARIANT([saved[@"output"] isEqual:missingOutputRoute()] != NO,
                     "Restoring an unavailable DAC must preserve its complete request until an explicit pick");

        if ([self inspectTestOutputChoosingReplacement:YES] != NO)
        {
          _stage = Stage::WaitForLibrary;
        }

        break;
      }
      case Stage::WaitForLibrary:
      {
        if ([self control:@"playback.soul"] != nil && selectableRowCount(_table) >= kIndexedFixtureTrackCount &&
            hasSavedLibrary(_launch.stateRoot, _launch.optRequest->libraryRoot))
        {
          [self requireSettingDefaults];
          [self verifyAppearanceActions];
          requireIndexedOpenWithoutScan(_table, "Opening an indexed library with --library");
          auto* const active = findRecentLibraryItem(_launch.optRequest->libraryRoot);
          activateMenuItem(active, @"reselect the active indexed library");
          requireIndexedOpenWithoutScan(_table, "Reselecting the active indexed library");
          _stage = Stage::VerifyIndexedReselection;
          // Queue behind any common-modes service block already scheduled by the action.
          __weak AobusDesktopScenarioDriver* weakSelf = self;
          ::CFRunLoopPerformBlock(::CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
            if (auto* const owner = weakSelf; owner != nil)
            {
              owner->_indexedReselectionMarkerReached = YES;
            }
          });
          ::CFRunLoopWakeUp(::CFRunLoopGetMain());
        }

        break;
      }
      case Stage::VerifyIndexedReselection:
      {
        if (_indexedReselectionMarkerReached == NO)
        {
          break;
        }

        requireIndexedOpenWithoutScan(_table, "Reselecting the active indexed library after queued service work");
        _scanBrowser = _table.delegate;
        auto* const rescan = [self menuItem:@"rescan:"];
        activateMenuItem(rescan, @"import the added track with explicit Rescan");
        // Scan completion returns to the main executor, so it cannot race this same-turn reselection.
        [rescan.menu update];
        AO_INVARIANT(rescan.enabled == NO && trackRow(_table, kPendingFixtureTrack) < 0,
                     "Explicit Rescan must be active before reselecting the same library");
        auto* const active = findRecentLibraryItem(_launch.optRequest->libraryRoot);
        activateMenuItem(active, @"reselect the active indexed library while scanning");
        [self requireScanSessionRetained];
        [rescan.menu update];
        AO_INVARIANT(rescan.enabled == NO, "Same-root Open Recent must leave the original Rescan active");
        _stage = Stage::WaitForExplicitRescan;
        break;
      }
      case Stage::WaitForExplicitRescan:
      {
        [self requireScanSessionRetained];
        auto* const rescan = [self menuItem:@"rescan:"];
        [rescan.menu update];

        if (rescan.enabled != NO && trackRow(_table, kPendingFixtureTrack) >= 0)
        {
          AO_INVARIANT(selectableRowCount(_table) == kIndexedFixtureTrackCount + 1,
                       "The original Rescan must add the new track and preserve the existing tracks");
          _stage = Stage::SelectAlbums;
        }

        break;
      }
      case Stage::SelectAlbums:
      {
        auto* const control = findActionControl(_window.contentView, ::NSSelectorFromString(@"selectPresentation:"));
        AO_INVARIANT([control isKindOfClass:NSPopUpButton.class] != 0,
                     "The production window must expose its native presentation control");
        auto* const presentation = static_cast<NSPopUpButton*>(control);
        AO_INVARIANT(presentation.numberOfItems > 4, "The native presentation control must expose the shared catalog");
        auto* const manual = [presentation itemAtIndex:[presentation indexOfItemWithRepresentedObject:@"list-order"]];
        auto* const automatic = [presentation itemAtIndex:[presentation indexOfItemWithRepresentedObject:NSNull.null]];
        AO_INVARIANT(manual.enabled == NO && manual.toolTip.length > 0 && [automatic.title isEqual:@"Auto"] != NO,
                     "The native catalog must explain All Tracks Manual Order unavailability and expose Auto");
        auto const rowCount = _table.numberOfRows;
        [presentation selectItem:nil];
        AO_INVARIANT(
          presentation.indexOfSelectedItem == -1, "The native control must expose its no-selection sentinel");
        [self activateControl:presentation obligation:@"ignore an absent presentation selection"];
        AO_INVARIANT(presentation.indexOfSelectedItem == -1 && _table.numberOfRows == rowCount,
                     "An absent presentation selection must leave browsing unchanged");
        [presentation addItemWithTitle:@"Unsupported scenario presentation"];
        auto const unsupportedIndex = presentation.numberOfItems - 1;
        auto* const unsupported = [presentation itemAtIndex:unsupportedIndex];
        unsupported.representedObject = @1;
        [presentation selectItemAtIndex:unsupportedIndex];
        [self activateControl:presentation obligation:@"ignore an unsupported presentation selection"];
        AO_INVARIANT(presentation.indexOfSelectedItem == unsupportedIndex && _table.numberOfRows == rowCount,
                     "An unsupported presentation selection must leave browsing unchanged");
        unsupported.representedObject = @"invalid-preset-key";
        [self activateControl:presentation obligation:@"ignore an invalid preset key"];
        AO_INVARIANT(presentation.indexOfSelectedItem == unsupportedIndex && _table.numberOfRows == rowCount,
                     "An invalid preset key must not select Auto or change the active view");
        [presentation removeItemAtIndex:unsupportedIndex];
        [self selectAlbumsWhileTracking:presentation];
        _stage = Stage::WaitForAlbums;
        break;
      }
      case Stage::WaitForAlbums:
      {
        auto* const picker = static_cast<NSPopUpButton*>([self control:@"presentation-picker"]);
        auto* const albums = [picker itemAtIndex:[picker indexOfItemWithRepresentedObject:@"albums"]];

        if (albums.state == NSControlStateValueOn && selectableRowCount(_table) >= 3 &&
            _table.numberOfRows > selectableRowCount(_table))
        {
          NSInteger checkedCount = 0;

          for (NSInteger index = 0; index < picker.numberOfItems; ++index)
          {
            checkedCount += [picker itemAtIndex:index].state == NSControlStateValueOn ? 1 : 0;
          }

          AO_INVARIANT(picker.indexOfSelectedItem == 0 && [picker itemAtIndex:0].enabled == NO &&
                         [picker.title isEqual:albums.title] != NO,
                       "After tracking, the picker must show Albums on the display-only label row");
          AO_INVARIANT(checkedCount == 1, "After tracking, only the newly pinned Albums preset may be checked");
          _stage = Stage::SelectTrack;
        }

        break;
      }
      case Stage::SelectTrack:
      {
        auto const row = firstSelectableRow(_table);
        AO_INVARIANT(row >= 0, "A scanned native track row must be selectable");
        [_table scrollRowToVisible:row];
        [_table selectRowIndexes:[NSIndexSet indexSetWithIndex:static_cast<NSUInteger>(row)] byExtendingSelection:NO];
        _selectedIdentity = [rowIdentity(_table, row) copy];
        AO_INVARIANT(_selectedIdentity.length > 0, "The selected native row must render track identity");
        _playWaitReason = "waiting for the intended selection and enabled primary Play";
        _stage = Stage::WaitForSelectionAndPlay;
        break;
      }
      case Stage::WaitForSelectionAndPlay:
      {
        auto const readyToPlay = [&]
        {
          if (auto const row = _table.selectedRow;
              row < 0 || _table.numberOfSelectedRows != 1 || [rowIdentity(_table, row) isEqual:_selectedIdentity] == NO)
          {
            _playWaitReason = "the intended track is not the only selected row";
            return false;
          }

          if ([self control:@"playback.soul"].enabled == NO)
          {
            _playWaitReason = "primary Play is disabled for the selected track";
            return false;
          }

          return true;
        };

        if (!readyToPlay())
        {
          break;
        }

        if (_optTestOutput)
        {
          requireSavedTestOutput(_launch.stateRoot, *_optTestOutput);

          if ([self inspectTestOutputChoosingReplacement:NO] == NO)
          {
            _playWaitReason = "the native output menu has not confirmed the exact test route";
            break;
          }
        }

        auto* const menu = _table.menu;
        auto const delegate = menu.delegate;
        AO_INVARIANT([delegate respondsToSelector:@selector(menuNeedsUpdate:)] != 0,
                     "The native track menu must have a public update delegate");
        auto* const play = findMenuItem(menu, ::NSSelectorFromString(@"playSelection:"));

        // Output-menu tracking pumps a nested run loop. Recheck before dispatching Play on this turn.
        if (!readyToPlay())
        {
          break;
        }

        _idleTransportText = [[self control:@"playback.soul"].toolTip copy];
        activateMenuItem(play, @"play selected track");
        _stage = Stage::WaitForPlayback;
        break;
      }
      case Stage::WaitForPlayback:
      {
        auto* const soul = [self control:@"playback.soul"];
        auto* const seek = static_cast<NSSlider*>([self control:@"playback.seek"]);
        auto* const title = static_cast<NSTextField*>([self control:@"playback.title"]);

        if (seek.enabled != NO && title != nil && [title.stringValue isEqual:@"Not Playing"] == NO &&
            [soul.toolTip isEqual:_idleTransportText] == NO)
        {
          _playingTransportText = [soul.toolTip copy];
          _initialPlayingElapsed = [static_cast<NSTextField*>([self control:@"playback.elapsed"]).stringValue copy];
          _initialPlayingFraction = seek.doubleValue;
          _stage = Stage::WaitForPlaybackProgress;
        }

        break;
      }
      case Stage::WaitForPlaybackProgress:
      {
        auto* const seek = static_cast<NSSlider*>([self control:@"playback.seek"]);
        auto* const elapsed = static_cast<NSTextField*>([self control:@"playback.elapsed"]);

        if (auto* const soul = [self control:@"playback.soul"];
            seek.doubleValue > _initialPlayingFraction + kMinimumPlaybackProgress &&
            [elapsed.stringValue isEqualToString:_initialPlayingElapsed] == NO &&
            [soul.toolTip isEqualToString:_playingTransportText] != NO)
        {
          _stage = Stage::OccludeWindow;
        }

        break;
      }
      case Stage::OccludeWindow:
        _occluder = [[NSWindow alloc] initWithContentRect:_window.frame
                                                styleMask:NSWindowStyleMaskBorderless
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
        _occluder.releasedWhenClosed = NO;
        _occluder.backgroundColor = NSColor.blackColor;
        _occluder.opaque = YES;
        _occluder.level = NSFloatingWindowLevel;
        [_occluder orderFrontRegardless];
        _stage = Stage::WaitForOcclusion;
        break;
      case Stage::WaitForOcclusion:
        if ((_window.occlusionState & NSWindowOcclusionStateVisible) == 0)
        {
          _occludedElapsed = [static_cast<NSTextField*>([self control:@"playback.elapsed"]).stringValue copy];
          _occlusionObservationDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{1250};
          _stage = Stage::VerifyOccludedRendering;
        }

        break;
      case Stage::VerifyOccludedRendering:
        if (std::chrono::steady_clock::now() >= _occlusionObservationDeadline)
        {
          auto* const elapsed = static_cast<NSTextField*>([self control:@"playback.elapsed"]);
          AO_INVARIANT([elapsed.stringValue isEqualToString:_occludedElapsed] != 0,
                       "A fully occluded window must stop rendering playback frames");
          _stage = Stage::RevealWindow;
        }

        break;
      case Stage::RevealWindow:
        [_occluder orderOut:nil];
        _stage = Stage::WaitForRenderingResume;
        break;
      case Stage::WaitForRenderingResume:
        if ((_window.occlusionState & NSWindowOcclusionStateVisible) != 0)
        {
          auto* const elapsed = static_cast<NSTextField*>([self control:@"playback.elapsed"]);

          if ([elapsed.stringValue isEqualToString:_occludedElapsed] == NO)
          {
            [_occluder close];
            _occluder = nil;
            _stage = Stage::PausePlayback;
          }
        }

        break;
      case Stage::PausePlayback:
        [self activateControl:[self control:@"playback.soul"] obligation:@"pause playback"];
        _stage = Stage::WaitForPause;
        break;
      case Stage::WaitForPause:
      {
        if (auto* const soul = [self control:@"playback.soul"]; [soul.toolTip isEqual:_playingTransportText] == NO)
        {
          _stage = Stage::Seek;
        }

        break;
      }
      case Stage::Seek:
      {
        auto* const seek = static_cast<NSSlider*>([self control:@"playback.seek"]);
        AO_INVARIANT(seek.enabled != NO, "The paused playable track must remain seekable");
        seek.doubleValue = kSeekFraction;
        [self activateControl:seek obligation:@"seek playback"];
        // The next projection must restore the accepted position from playback,
        // rather than accepting the value this driver just wrote as readback.
        seek.doubleValue = 0.5;
        _stage = Stage::WaitForSeek;
        break;
      }
      case Stage::WaitForSeek:
      {
        auto* const seek = static_cast<NSSlider*>([self control:@"playback.seek"]);
        auto* const elapsed = static_cast<NSTextField*>([self control:@"playback.elapsed"]);
        auto* const duration = static_cast<NSTextField*>([self control:@"playback.duration"]);

        if (std::abs(seek.doubleValue - kSeekFraction) < kControlTolerance)
        {
          AO_INVARIANT(elapsed.stringValue.length > 0 && duration.stringValue.length > 0,
                       "Seeking must retain the public playback time labels");
          auto* const expectedDescription =
            [NSString stringWithFormat:@"%@ of %@", elapsed.stringValue, duration.stringValue];

          if ([seek.accessibilityValueDescription isEqualToString:expectedDescription] != NO)
          {
            _stage = Stage::ShowVolume;
          }
        }

        break;
      }
      case Stage::ShowVolume:
        [self activateControl:[self control:@"playback.volume-button"] obligation:@"show volume"];
        _stage = Stage::SetVolume;
        break;
      case Stage::SetVolume:
      {
        auto* const volume = static_cast<NSSlider*>([self controlInAnyWindow:@"playback.volume"]);

        if (volume == nil || volume.window == _window)
        {
          return;
        }

        _volumeDescription = [volume.accessibilityValueDescription copy];
        volume.doubleValue = kVolume;
        [self activateControl:volume obligation:@"set volume"];
        _stage = Stage::WaitForVolume;
        break;
      }
      case Stage::WaitForVolume:
      {
        auto* const volume = static_cast<NSSlider*>([self controlInAnyWindow:@"playback.volume"]);

        if (volume != nil && std::abs(volume.doubleValue - kVolume) < kControlTolerance &&
            [volume.accessibilityValueDescription isEqual:_volumeDescription] == NO)
        {
          AO_INVARIANT(volume.accessibilityValueDescription.length > 0,
                       "Volume changes must refresh the native accessibility value");
          [self activateControl:[self control:@"playback.volume-button"] obligation:@"dismiss volume"];
          _stage = Stage::SortTitle;
        }

        break;
      }
      case Stage::SortTitle:
      {
        AO_INVARIANT(_table.sortDescriptors.count == 0, "Albums must not mark any header before a click");
        _unsortedFirstIdentity = [rowIdentity(_table, firstSelectableRow(_table)) copy];
        _table.sortDescriptors = @[[[NSSortDescriptor alloc] initWithKey:@"Title" ascending:YES]];
        _stage = Stage::ReverseTitleSort;
        break;
      }
      case Stage::ReverseTitleSort:
        AO_INVARIANT(_table.sortDescriptors.count == 1 &&
                       [_table.sortDescriptors.firstObject.key isEqual:@"Title"] != NO &&
                       _table.sortDescriptors.firstObject.ascending != 0,
                     "The first Title sort must show an ascending indicator");
        _table.sortDescriptors = @[[[NSSortDescriptor alloc] initWithKey:@"Title" ascending:NO]];
        _stage = Stage::WaitForTitleSort;
        break;
      case Stage::WaitForTitleSort:
        if (_table.selectedRow >= 0 &&
            [rowIdentity(_table, firstSelectableRow(_table)) isEqual:_unsortedFirstIdentity] == NO &&
            [rowIdentity(_table, _table.selectedRow) isEqual:_selectedIdentity] != NO)
        {
          AO_INVARIANT(_table.sortDescriptors.count == 1 &&
                         [_table.sortDescriptors.firstObject.key isEqual:@"Title"] != 0 &&
                         _table.sortDescriptors.firstObject.ascending == 0,
                       "The native Title header must retain descending sort state");
          _stage = Stage::ReselectAlbums;
        }

        break;
      case Stage::ReselectAlbums:
      {
        auto* const picker = static_cast<NSPopUpButton*>([self control:@"presentation-picker"]);
        auto const index = [picker indexOfItemWithRepresentedObject:@"albums"];
        AO_INVARIANT(index > 0 && [picker itemAtIndex:index].state == NSControlStateValueOn &&
                       [picker.title isEqual:@"Albums"] != NO && [picker.toolTip isEqual:picker.title] != NO,
                     "Sorting must keep the Albums label, tooltip, and pin");
        [picker selectItemAtIndex:index];
        [self activateControl:picker obligation:@"reselect the active Albums preset"];
        _stage = Stage::WaitForAlbumsReset;
        break;
      }
      case Stage::WaitForAlbumsReset:
        if (_table.sortDescriptors.count == 0 &&
            [rowIdentity(_table, firstSelectableRow(_table)) isEqual:_unsortedFirstIdentity] != NO)
        {
          _stage = Stage::ModernSearch;
        }

        break;
      case Stage::ModernSearch:
        if ([self driveSearch] != NO)
        {
          _stage = Stage::SelectClassic;
        }

        break;
      case Stage::SelectClassic:
        activateMenuItem([self modeItem:0], @"select Classic mode");
        _stage = Stage::WaitForClassic;
        break;
      case Stage::WaitForClassic:
        if (ao::appkit::test::findView(_window.contentView, @"playback.classic").window == _window)
        {
          // The first switch reads the classic flag the settings were seeded with.
          [self requireInspectorShown:NO mode:"Classic" context:"An inspector flag of another type"];
          [self verifyNumericInspectorFlags];
          _stage = Stage::ClassicSearch;
        }

        break;
      case Stage::ClassicSearch:
        if ([self driveSearch] != NO)
        {
          _stage = Stage::SelectModern;
        }

        break;
      case Stage::SelectModern:
        activateMenuItem([self modeItem:1], @"select Modern mode");
        _stage = Stage::WaitForModern;
        break;
      case Stage::WaitForModern:
        if (ao::appkit::test::findView(_window.contentView, @"playback.modern").window == _window)
        {
          _stage = Stage::ResizeForInspector;
        }

        break;
      case Stage::ResizeForInspector:
        [_window setContentSize: ::NSMakeSize(780, 520)];
        _stage = Stage::ShowCompactInspector;
        break;
      case Stage::ShowCompactInspector:
        if (_window.contentView.bounds.size.width < kDockedInspectorMinimumWidth)
        {
          activateMenuItem([self menuItem:@"toggleInspector:"], @"show compact inspector");
          _stage = Stage::WaitForCompactInspector;
        }

        break;
      case Stage::WaitForCompactInspector:
        if (_window.attachedSheet != nil)
        {
          auto* const scroll = static_cast<NSScrollView*>(
            findAccessibilityView(_window.attachedSheet.contentView, @"compact-inspector-scroll"));
          AO_INVARIANT([scroll isKindOfClass:NSScrollView.class] != 0 && scroll.hasVerticalScroller &&
                         [scroll.documentView isKindOfClass:NSTextView.class] != 0 &&
                         static_cast<NSTextView*>(scroll.documentView).string.length > 0,
                       "Compact inspector must present selected track details in a native scrolling sheet");
          _stage = Stage::DismissCompactInspector;
        }

        break;
      case Stage::DismissCompactInspector:
        if (auto* const sheet = _window.attachedSheet; sheet == nil)
        {
          _stage = Stage::ReopenCompactInspector;
        }
        else if (sheet.keyWindow != NO)
        {
          // AppKit may ignore input during sheet presentation; retry only while this sheet remains attached.
          [NSApp sendEvent:[NSEvent keyEventWithType:NSEventTypeKeyDown
                                                location:NSZeroPoint
                                           modifierFlags:0
                                               timestamp:NSProcessInfo.processInfo.systemUptime
                                            windowNumber:sheet.windowNumber
                                                 context:nil
                                              characters:@"\x1b"
                             charactersIgnoringModifiers:@"\x1b"
                                               isARepeat:NO
                                                 keyCode:53]];
        }

        break;
      case Stage::ReopenCompactInspector:
        activateMenuItem([self menuItem:@"toggleInspector:"], @"reopen compact inspector");
        _stage = Stage::EditInspectorProperties;
        break;
      case Stage::EditInspectorProperties:
        if (auto* const sheet = _window.attachedSheet; sheet != nil && sheet.keyWindow != NO)
        {
          auto* const properties = findActionControl(sheet.contentView, ::NSSelectorFromString(@"editProperties:"));
          [self activateControl:properties obligation:@"edit properties from compact inspector"];
          _stage = Stage::WaitForInspectorProperties;
        }

        break;
      case Stage::WaitForInspectorProperties:
        if (auto* const sheet = _window.attachedSheet;
            sheet != nil && ao::appkit::test::findControl(sheet.contentView, @"genre") != nil)
        {
          AO_INVARIANT([rowIdentity(_table, _table.selectedRow) isEqual:_selectedIdentity] != NO,
                       "Opening Properties from the compact inspector must preserve the selected track");
          auto* const cancel = findActionControl(sheet.contentView, ::NSSelectorFromString(@"cancel:"));
          [self activateControl:cancel obligation:@"close properties opened from compact inspector"];
          _stage = Stage::RestoreWindowSize;
        }

        break;
      case Stage::RestoreWindowSize:
        if (_window.attachedSheet == nil)
        {
          [_window setContentSize:_initialContentSize];
          _stage = Stage::CloseWindow;
        }

        break;
      case Stage::CloseWindow:
        [_window performClose:nil];
        _stage = Stage::WaitForClosedWindow;
        break;
      case Stage::WaitForClosedWindow:
        if (_window.visible == NO)
        {
          AO_INVARIANT(
            [NSApp.windows containsObject:_window] != 0, "Closing must retain the production desktop window");
          _stage = Stage::ReopenWindow;
        }

        break;
      case Stage::ReopenWindow:
        activateMenuItem([self menuItem:@"showMainWindow:"], @"show retained desktop window");
        _stage = Stage::WaitForReopenedWindow;
        break;
      case Stage::WaitForReopenedWindow:
        if (_window.visible != NO && selectableRowCount(_table) >= 3)
        {
          AO_INVARIANT(
            _table.selectedRow >= 0 && [rowIdentity(_table, _table.selectedRow) isEqual:_selectedIdentity] != NO,
            "Reopening must retain the library and selected track");
          _stage = Stage::OpenDirtyEditor;
        }

        break;
      case Stage::OpenDirtyEditor:
        activateMenuItem([self menuItem:@"showProperties:"], @"open Properties editor");
        _stage = Stage::EditForQuitCancellation;
        break;
      case Stage::EditForQuitCancellation:
        if (_window.attachedSheet != nil)
        {
          ao::appkit::test::editText(_window.attachedSheet, @"genre", @"Quit cancellation smoke");
          _stage = Stage::WaitForQuitConfirmation;
          [self requestTermination];
        }

        break;
      case Stage::WaitForQuitConfirmation:
      {
        if (auto* const editor = _window.attachedSheet; editor.attachedSheet != nil)
        {
          [editor endSheet:editor.attachedSheet returnCode:NSAlertFirstButtonReturn];
          _settleTicks = 0;
          _stage = Stage::VerifyQuitCancellation;
        }

        break;
      }
      case Stage::VerifyQuitCancellation:
      {
        if (auto* const editor = _window.attachedSheet;
            editor != nil && editor.attachedSheet == nil && _window.visible != NO && ++_settleTicks >= 2)
        {
          AO_INVARIANT(ao::appkit::test::findControl(editor.contentView, @"genre") != nil,
                       "Cancelling Quit must retain the dirty editor");
          _stage = Stage::VerifySwitchUnavailable;
        }

        break;
      }
      case Stage::VerifySwitchUnavailable:
      {
        auto* const recent = [self successorItem];
        auto* const openLibrary = [self menuItem:@"openLibrary:"];
        AO_INVARIANT(recent != nil && openLibrary != nil, "The native library commands must exist");
        [recent.menu update];
        [openLibrary.menu update];
        AO_INVARIANT(recent.enabled == 0 && openLibrary.enabled == 0 && _window.attachedSheet != nil &&
                       hasSavedLibrary(_launch.stateRoot, _launch.optRequest->libraryRoot),
                     "A Properties sheet must block menu-driven library switching without changing settings");
        _stage = Stage::CancelDirtyEditor;
        break;
      }
      case Stage::CancelDirtyEditor:
      {
        auto* const cancel = findActionControl(_window.attachedSheet.contentView, ::NSSelectorFromString(@"cancel:"));
        [self activateControl:cancel obligation:@"cancel dirty Properties editor"];
        _stage = Stage::WaitForDiscardConfirmation;
        break;
      }
      case Stage::WaitForDiscardConfirmation:
      {
        if (auto* const editor = _window.attachedSheet; editor.attachedSheet != nil)
        {
          [editor endSheet:editor.attachedSheet returnCode:NSAlertSecondButtonReturn];
          _stage = Stage::WaitForEditorClose;
        }

        break;
      }
      case Stage::WaitForEditorClose:
        if (_window.attachedSheet == nil)
        {
          _stage = Stage::SwitchWhileScanning;
        }

        break;
      case Stage::SwitchWhileScanning:
      {
        auto* const rescan = [self menuItem:@"rescan:"];
        activateMenuItem(rescan, @"rescan active library while idle");
        // The scan cannot complete on the main executor before this turn returns.
        [rescan.menu update];
        AO_INVARIANT(rescan.enabled == NO, "The File menu must disable Rescan while scanning");
        activateMenuItem([self successorItem], @"accept recent library switch while scan is active");
        _completed = YES;
        _stage = Stage::Complete;
        break;
      }
      case Stage::Complete:
      case Stage::EditSuccessorForQuit:
      case Stage::JoinSuccessorQuit:
      case Stage::DiscardSuccessorAfterQuit:
      case Stage::WaitForWindow: break;
    }
  }
}
@end

namespace ao::appkit::test
{
  std::int32_t runDesktopScenario(DesktopLaunch launch, i18n::MessageCatalog catalog, bool successor)
  {
    NSString* const runToken = [NSProcessInfo.processInfo.environment[@"AOBUS_APPKIT_TEST_RUN_ID"] copy];
    AO_INVARIANT(runToken.length > 0, "The desktop scenario requires its isolated run token");
    auto* const markerContents = [runToken stringByAppendingString:@"\n"];

    AO_INVARIANT(launch.optRequest, "The desktop scenario requires an initial library request");

    if (successor)
    {
      AO_INVARIANT(!launch.optRequest->scanAfterOpen,
                   "Opening a different library from Open Recent must not carry explicit scan intent");
    }
    else
    {
      preindexLibraryWithPendingTrack(launch.optRequest->libraryRoot, launch.stateRoot);
      preseedSettings(launch);
    }

    auto const stateRoot = launch.stateRoot;
    auto* const pendingStatus = catalogText(catalog, i18n::SharedMessageId::OutputDevicePendingStatus);
    auto* const driver = [[AobusDesktopScenarioDriver alloc] initWithLaunch:launch
                                                                  successor:static_cast<BOOL>(successor)
                                                        pendingOutputStatus:pendingStatus];
    auto const terminationObserver = [NSNotificationCenter.defaultCenter
      addObserverForName:NSApplicationWillTerminateNotification
                  object:NSApp
                   queue:nil
              usingBlock:^(NSNotification*) {
                AO_INVARIANT(driver.completed != 0, "The application must not terminate before its scenario completes");

                if (successor)
                {
                  // AppKit termination can exit without returning from -run. The
                  // production delegate has released its session before this notification.
                  [driver verifyStoppedEmptyAction];
                  writeMarker(stateRoot / "successor-pass.txt", markerContents);
                }
              }];
    [driver start];
    auto const applicationResult = runDesktopApplication(std::move(launch), std::move(catalog));
    [driver stop];
    [NSNotificationCenter.defaultCenter removeObserver:terminationObserver];

    if (applicationResult != 0)
    {
      return applicationResult;
    }

    if (driver.completed == NO)
    {
      return 1;
    }

    if (!successor)
    {
      // The library switch closed the window through the close-time save,
      // which rewrites the frame and toolbar before it writes the file.
      AO_INVARIANT(
        hasUnknownSetting(stateRoot), "The close-time settings save must keep a top-level key it does not know");
    }

    writeMarker(stateRoot / (successor ? "successor-pass.txt" : "desktop-pass.txt"), markerContents);
    return 0;
  }
} // namespace ao::appkit::test
