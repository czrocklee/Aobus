// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

// Implementation of one coordinator across native shell and command-surface files.
// Presentation components must not depend on this header.
#include "macos-appkit/ActivityPopover.h"
#include "macos-appkit/AppKitText.h"
#include "macos-appkit/DesktopApplication.h"
#include "macos-appkit/DesktopControls.h"
#include "macos-appkit/EntryCompletionAdapter.h"
#include "macos-appkit/LibraryBrowser.h"
#include "macos-appkit/LibraryEditor.h"
#include "macos-appkit/LibrarySession.h"
#include "macos-appkit/NativeCallback.h"
#include "macos-appkit/PlaybackBar.h"
#include "macos-appkit/TrackInspector.h"
#include <ao/Contract.h>
#include <ao/i18n/MessageRef.h>
#include <ao/rt/TrackPresentation.h>

#import <AppKit/AppKit.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ao::appkit
{
  // One native presentation picker row. The popup rebuilds only when these
  // change, so an unchanged Library refresh keeps its menu items.
  struct PresentationMenuEntry final
  {
    enum class Kind : std::uint8_t
    {
      Current,
      Automatic,
      Choice,
      Separator,
    };

    Kind kind = Kind::Choice;
    std::string title{};
    std::optional<rt::TrackPresetId> optPresetId{};
    std::string toolTip{};
    bool enabled = true;
    bool checked = false;

    bool operator==(PresentationMenuEntry const&) const = default;
  };

  NSTextField* label(NSString* text, CGFloat size, BOOL secondary = NO);
  // The appearance a saved or chosen value names; a value of any other type
  // or name follows the system.
  NSAppearance* nativeAppearance(id name);
  // Whether one mode saved its inspector as visible; any value other than a
  // number reads as hidden.
  BOOL isInspectorSavedVisible(NSDictionary* settings, BOOL modern);
  inline constexpr CGFloat kContentInset = 16;
  inline constexpr CGFloat kCaptionFontSize = 10;
  inline constexpr CGFloat kBodyFontSize = 13;
} // namespace ao::appkit

@interface AobusDesktopDelegate
  : NSObject<NSApplicationDelegate, NSWindowDelegate, AobusLibraryDropDestination, AobusLibraryBrowserDelegate> {
  ao::appkit::DesktopLaunch _launch;
  std::unique_ptr<ao::appkit::LibrarySession> _sessionPtr;
  std::optional<ao::desktop::LibrarySwitchRequest> _optPendingSuccessor;
  // desktop.plist, which carries no version, so its keys are frozen:
  // - every top-level key keeps its value schema, including the output and
  //   toolbarConfiguration subtrees that a save replaces whole;
  // - new content takes a new top-level key, which an older build keeps,
  //   because a save rewrites the whole dictionary;
  // - every read checks the value's type: a value of another type, or a name
  //   this build does not know, reads as the default, and a list skips each
  //   such item.
  NSMutableDictionary* _settings;
  NSWindow* _window;
  NSViewController* _rootController;
  NSSplitViewController* _splitController;
  NSSplitViewItem* _sidebarItem;
  NSSplitViewItem* _browserItem;
  NSSplitViewItem* _inspectorItem;
  AobusRootSurface* _root;
  NSSplitView* _split;
  NSLayoutConstraint* _splitTopConstraint;
  NSLayoutConstraint* _splitBottomConstraint;
  NSView* _sidebar;
  AobusSurface* _browser;
  NSView* _inspector;
  AobusTrackInspector* _trackInspector;
  NSStackView* _modernHeader;
  AobusPlaybackBar* _playbackBar;
  NSMenu* _playbackMenu;
  NSArray<NSLayoutConstraint*>* _modernBrowserConstraints;
  AobusLibraryBrowser* _libraryBrowser;
  NSSearchField* _search;
  NSSearchField* _toolbarSearch;
  std::unique_ptr<ao::appkit::EntryCompletionAdapter> _searchCompletionPtr;
  std::unique_ptr<ao::appkit::EntryCompletionAdapter> _toolbarSearchCompletionPtr;
  NSSearchToolbarItem* _toolbarSearchItem;
  NSToolbarItem* _toolbarActivityItem;
  NSPopUpButton* _presentation;
  std::vector<ao::appkit::PresentationMenuEntry> _presentationEntries;
  BOOL _trackingPresentationMenu;
  NSTextField* _libraryLabel;
  NSTextField* _count;
  NSTextField* _toolbarTitle;
  NSTextField* _toolbarCount;
  NSButton* _activityButton;
  AobusActivityPopover* _activityPopover;
  NSTextField* _status;
  NSTextField* _empty;
  NSTextField* _emptyHint;
  NSButton* _emptyAction;
  NSTextField* _browserTitle;
  NSImageView* _sidebarCover;
  BOOL _modern;
  BOOL _inspectorVisible;
  BOOL _closing;
  BOOL _layoutPending;
  BOOL _presentingMenu;
  BOOL _libraryDirty;
  BOOL _playbackDirty;
  NSMenu* _trackMenu;
  NSMenu* _listMenu;
  NSMenu* _recentLibrariesMenu;
}
- (instancetype)initWithLaunch:(ao::appkit::DesktopLaunch)launch catalog:(ao::i18n::MessageCatalog)catalog;
- (void)applicationDidFinishLaunching:(NSNotification*) [[maybe_unused]] notification;
- (NSString*)text:(ao::i18n::MessageRef)message;
- (void)windowDidMiniaturize:(NSNotification*) [[maybe_unused]] notification;
- (void)windowDidDeminiaturize:(NSNotification*) [[maybe_unused]] notification;
- (void)windowDidChangeOcclusionState:(NSNotification*) [[maybe_unused]] notification;
- (void)applicationDidHide:(NSNotification*) [[maybe_unused]] notification;
- (void)applicationDidUnhide:(NSNotification*) [[maybe_unused]] notification;
- (void)invalidate:(ao::appkit::DesktopInvalidation)invalidation;
- (void)invalidateAll;
- (void)requestService;
- (void)requestEditorCloseForLifecycle;
- (BOOL)tryServiceLibrarySwitch;
- (BOOL)tryServiceQuit;
- (BOOL)tryFinishClosing;
- (void)serviceViewUpdates;
- (void)service;
- (void)updateFrameTimer;
- (BOOL)isWindowVisibleForRendering;
- (void)frameTick:(NSTimer*) [[maybe_unused]] timer;
- (void)sheetDidEnd:(NSNotification*) [[maybe_unused]] notification;
- (void)refreshLibrary;
- (void)refreshPresentationPicker;
- (void)refreshPlayback;
- (void)refreshPlaybackProgress;
- (void)refreshInspector;
- (void)refreshInspectorWithSelection:(std::vector<ao::TrackId> const&)selection;
- (void)transport:(NSControl*)sender;
- (void)seek:(NSSlider*)sender;
- (void)volume:(NSSlider*)sender;
- (void)rescan:(id) [[maybe_unused]] sender;
- (void)showActivity:(id) [[maybe_unused]] sender;
- (void)refreshActivity;
- (void)selectOutput:(NSMenuItem*)sender;
- (void)revealSelection:(id)sender;
- (NSURL*)revealURL:(id)sender;
- (BOOL)saveSettings;
- (void)openLibrary:(id) [[maybe_unused]] sender;
- (void)rememberLibraryURL:(NSURL*)url;
- (void)openRecentLibrary:(NSMenuItem*)sender;
- (void)clearRecentLibraries:(id) [[maybe_unused]] sender;
- (NSDragOperation)validateLibraryDrop:(id<NSDraggingInfo>)sender;
- (BOOL)performLibraryDrop:(id<NSDraggingInfo>)sender;
- (void)showMainWindow:(id) [[maybe_unused]] sender;
- (void)openLibraryAtURL:(NSURL*)url;
- (void)prepareLibrarySwitch;
- (BOOL)windowShouldClose:(NSWindow*)window;
- (BOOL)applicationShouldHandleReopen:(NSApplication*) [[maybe_unused]] app
                    hasVisibleWindows:(BOOL) [[maybe_unused]] visible;
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*) [[maybe_unused]] app;
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*) [[maybe_unused]] app;
- (void)requestQuit:(id) [[maybe_unused]] sender;
- (BOOL)prepareToClose;
- (void)finishClosing;
- (ao::ListId)activeListId;
- (ao::ListId)capturedList:(id)sender;
- (std::vector<ao::TrackId>)capturedTracks:(id)sender;
- (BOOL)isLibraryBrowserClosing:(AobusLibraryBrowser*)browser;
- (BOOL)isLibraryBrowserSheetBlocked:(AobusLibraryBrowser*)browser;
- (void)libraryBrowserSelectionDidChange:(AobusLibraryBrowser*)browser;
- (BOOL)libraryBrowser:(AobusLibraryBrowser*)browser
  requestMembershipForTracks:(std::vector<ao::TrackId> const&)trackIds
                      listId:(ao::ListId)listId;
- (void)showProperties:(id)sender;
- (void)newList:(id) [[maybe_unused]] sender;
- (void)newChildList:(id)sender;
- (void)editList:(id)sender;
- (void)deleteList:(id)sender;
- (void)changeMembership:(NSMenuItem*)sender;
- (void)presentEditor;
- (void)refreshEditor;
- (void)playSelection:(id) [[maybe_unused]] sender;
- (std::int32_t)exitCode;
@end

@interface AobusDesktopDelegate (Shell)<NSSearchFieldDelegate>
- (void)buildWindow;
- (void)layoutContent;
- (void)windowDidResize:(NSNotification*) [[maybe_unused]] notification;
- (NSSize)windowWillResize:(NSWindow*) [[maybe_unused]] window toSize:(NSSize)size;
- (void)splitViewDidResizeSubviews:(NSNotification*) [[maybe_unused]] notification;
- (void)selectMode:(NSMenuItem*)sender;
- (void)selectAppearance:(NSMenuItem*)sender;
- (void)toggleInspector:(id) [[maybe_unused]] sender;
- (void)dismissInspector:(id) [[maybe_unused]] sender;
- (void)toggleSidebar:(id) [[maybe_unused]] sender;
- (void)focusSearch:(id) [[maybe_unused]] sender;
- (void)selectPresentation:(id) [[maybe_unused]] sender;
- (void)emptyAction:(id) [[maybe_unused]] sender;
- (void)filterTracks:(id) [[maybe_unused]] sender;
- (void)installSearchCompletion:(NSSearchField*)field toolbar:(BOOL)toolbar;
- (ao::appkit::EntryCompletionAdapter*)completionForSearch:(NSControl*)field;
- (void)showVolume:(id) [[maybe_unused]] sender;
@end

@interface AobusDesktopDelegate (
  CommandSurface)<NSToolbarDelegate, NSMenuDelegate, NSMenuItemValidation, NSToolbarItemValidation>
- (void)buildMenu;
- (NSArray<NSToolbarItemIdentifier>*)toolbarAllowedItemIdentifiers:(NSToolbar*) [[maybe_unused]] toolbar;
- (NSArray<NSToolbarItemIdentifier>*)toolbarDefaultItemIdentifiers:(NSToolbar*) [[maybe_unused]] toolbar;
- (NSSet<NSToolbarItemIdentifier>*)toolbarImmovableItemIdentifiers:(NSToolbar*) [[maybe_unused]] toolbar;
- (NSToolbarItem*)toolbar:(NSToolbar*) [[maybe_unused]] toolbar
      itemForItemIdentifier:(NSToolbarItemIdentifier)identifier
  willBeInsertedIntoToolbar:(BOOL)flag;
- (void)toolbarWillAddItem:(NSNotification*)notification;
- (void)toolbarDidRemoveItem:(NSNotification*)notification;
- (void)showPlaybackOptions:(id) [[maybe_unused]] sender;
- (void)showOutput:(id) [[maybe_unused]] sender;
- (void)refreshRecentLibrariesMenu;
- (void)openHelp:(id) [[maybe_unused]] sender;
- (void)customizeToolbar:(id) [[maybe_unused]] sender;
- (void)persistToolbarConfiguration;
- (void)menuNeedsUpdate:(NSMenu*)menu;
- (void)menuWillOpen:(NSMenu*)menu;
- (void)menuDidClose:(NSMenu*)menu;
- (BOOL)tryValidateAuthoringMenuItem:(NSMenuItem*)item result:(BOOL*)result;
- (BOOL)tryValidateViewMenuItem:(NSMenuItem*)item result:(BOOL*)result;
- (BOOL)validateMenuItem:(NSMenuItem*)item;
- (BOOL)validateToolbarItem:(NSToolbarItem*)item;
@end
