// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "macos-appkit/test/AppKitDesktopScenarioHelpers.h"

#include "audio/testing/backend/CoreAudioTestSupport.h"
#include "macos-appkit/AppKitText.h"
#include "macos-appkit/test/AppKitScenarioSupport.h"
#include <ao/Contract.h>
#include <ao/audio/BackendIds.h>
#include <ao/desktop/LibraryPath.h>
#include <ao/utility/Path.h>

#include <cstdint>
#include <filesystem>
#include <string>

namespace ao::appkit::test::desktop
{
  NSString* const kPendingFixtureTrack = @"AppKit Fixture Track 20";

  namespace
  {
    NSString* const kUnknownSettingKey = @"scenarioUnknownSetting";

    NSDictionary* unknownSettingValue()
    {
      return @{@"kept": @YES, @"revision": @2};
    }

    bool isVisible(NSView* view)
    {
      return view != nil && view.window != nil && view.hiddenOrHasHiddenAncestor == NO;
    }

    void appendText(NSView* view, NSMutableString* result)
    {
      if ([view isKindOfClass:NSTextField.class] != NO)
      {
        if (auto* const field = static_cast<NSTextField*>(view); field.stringValue.length > 0)
        {
          [result appendFormat:@"\x1f%@", field.stringValue];
        }
      }

      auto* const children = view.subviews;

      for (NSUInteger index = 0; index < children.count; ++index)
      {
        appendText(children[index], result);
      }
    }

    bool isGroupRow(NSTableView* table, NSInteger row)
    {
      auto const delegate = table.delegate;
      return [delegate respondsToSelector:@selector(tableView:isGroupRow:)] != NO && [delegate tableView:table
                                                                                              isGroupRow:row] != NO;
    }

    template<typename Matches>
    NSMenuItem* findMatchingMenuItem(NSMenu* menu, Matches const& matches)
    {
      if (menu == nil)
      {
        return nil;
      }

      if (auto const delegate = menu.delegate; [delegate respondsToSelector:@selector(menuNeedsUpdate:)] != NO)
      {
        [delegate menuNeedsUpdate:menu];
      }

      auto* const items = menu.itemArray;

      for (NSUInteger index = 0; index < items.count; ++index)
      {
        auto* const item = items[index];

        if (matches(item))
        {
          return item;
        }

        if (auto* const found = findMatchingMenuItem(item.submenu, matches); found != nil)
        {
          return found;
        }
      }

      return nil;
    }
  } // namespace

  NSString* nativePath(std::filesystem::path const& path)
  {
    auto const value = path.string();
    auto* const result = [NSString stringWithUTF8String:value.c_str()];
    AO_INVARIANT(result != nil, "Scenario paths must be valid UTF-8");
    return result;
  }

  NSWindow* findDesktopWindow()
  {
    auto* const windows = NSApp.windows;

    for (NSUInteger index = 0; index < windows.count; ++index)
    {
      if (auto* const window = windows[index]; [window isKindOfClass:NSPanel.class] == NO &&
                                               window.contentView != nil && window.delegate != nil &&
                                               (window.styleMask & NSWindowStyleMaskTitled) != 0)
      {
        return window;
      }
    }

    return nil;
  }

  NSTableView* findTrackTable(NSView* view)
  {
    if ([view isKindOfClass:NSTableView.class] != NO && [view isKindOfClass:NSOutlineView.class] == NO)
    {
      auto* const table = static_cast<NSTableView*>(view);
      bool hasTitle = false;
      bool hasDuration = false;

      auto* const columns = table.tableColumns;

      for (NSUInteger index = 0; index < columns.count; ++index)
      {
        auto* const column = columns[index];
        hasTitle = hasTitle || [column.identifier isEqual:@"Title"] != NO;
        hasDuration = hasDuration || [column.identifier isEqual:@"Duration"] != NO;
      }

      if (hasTitle && hasDuration && table.dataSource != nil && table.delegate != nil)
      {
        return table;
      }
    }

    auto* const children = view.subviews;

    for (NSUInteger index = 0; index < children.count; ++index)
    {
      if (auto* const table = findTrackTable(children[index]); table != nil)
      {
        return table;
      }
    }

    return nil;
  }

  std::int32_t selectableRowCount(NSTableView* table)
  {
    std::int32_t count = 0;

    for (NSInteger row = 0; row < table.numberOfRows; ++row)
    {
      if (!isGroupRow(table, row))
      {
        ++count;
      }
    }

    return count;
  }

  NSInteger firstSelectableRow(NSTableView* table)
  {
    for (NSInteger row = 0; row < table.numberOfRows; ++row)
    {
      if (!isGroupRow(table, row))
      {
        return row;
      }
    }

    return -1;
  }

  NSString* rowIdentity(NSTableView* table, NSInteger row)
  {
    if (row < 0 || row >= table.numberOfRows || isGroupRow(table, row))
    {
      return @"";
    }

    auto* const result = [NSMutableString string];
    // Album visibility differs by presentation mode; compare the common columns.
    auto* const identifiers = @[@"#", @"Title", @"Artist", @"Duration"];

    for (NSUInteger index = 0; index < identifiers.count; ++index)
    {
      auto const column = [table columnWithIdentifier:identifiers[index]];
      AO_INVARIANT(column >= 0, "The native track table must expose its identity columns");

      if (auto* const cell = [table viewAtColumn:column row:row makeIfNecessary:YES]; cell != nil)
      {
        appendText(cell, result);
      }
    }

    return [result copy];
  }

  NSInteger trackRow(NSTableView* table, NSString* title)
  {
    auto const column = [table columnWithIdentifier:@"Title"];
    AO_INVARIANT(column >= 0, "The native track table must expose its Title column");

    for (NSInteger row = 0; row < table.numberOfRows; ++row)
    {
      if (isGroupRow(table, row))
      {
        continue;
      }

      auto* const cell = static_cast<NSTableCellView*>([table viewAtColumn:column row:row makeIfNecessary:YES]);

      if ([cell.textField.stringValue isEqual:title] != NO)
      {
        return row;
      }
    }

    return -1;
  }

  NSMenuItem* findMenuItem(NSMenu* menu, SEL action, bool matchTag, NSInteger tag, NSString* representedObject)
  {
    return findMatchingMenuItem(
      menu,
      [&](NSMenuItem* item)
      {
        return item.action == action && (!matchTag || item.tag == tag) &&
               (representedObject == nil || [item.representedObject isEqual:representedObject] != NO);
      });
  }

  NSMenuItem* findRecentLibraryItem(std::filesystem::path const& root)
  {
    auto* const action = ::NSSelectorFromString(@"openRecentLibrary:");
    return findMatchingMenuItem(NSApp.mainMenu,
                                [&](NSMenuItem* item)
                                {
                                  id const payload = item.representedObject;

                                  if (item.action != action || [payload isKindOfClass:NSString.class] == NO)
                                  {
                                    return false;
                                  }

                                  NSString* const path = payload;
                                  auto const* const native = path.fileSystemRepresentation;
                                  return native != nullptr && *native != '\0' &&
                                         ao::desktop::isSameLibraryRoot(root, utility::pathFromNative(native));
                                });
  }

  void activateMenuItem(NSMenuItem* item, NSString* obligation)
  {
    AO_INVARIANT(item != nil, "Missing native menu item for {}", obligation.UTF8String);
    [item.menu update];
    AO_INVARIANT(item.enabled != 0, "Native menu item is disabled for {}", obligation.UTF8String);
    auto const sent = [NSApp sendAction:item.action to:item.target from:item];
    AO_INVARIANT(sent != 0, "Native menu action failed for {}", obligation.UTF8String);
  }

  NSControl* findActionControl(NSView* view, SEL action)
  {
    if ([view isKindOfClass:NSControl.class] != NO)
    {
      if (auto* const control = static_cast<NSControl*>(view); control.action == action)
      {
        return control;
      }
    }

    auto* const children = view.subviews;

    for (NSUInteger index = 0; index < children.count; ++index)
    {
      if (auto* const control = findActionControl(children[index], action); control != nil)
      {
        return control;
      }
    }

    return nil;
  }

  NSView* findAccessibilityView(NSView* view, NSString* identifier)
  {
    if ([view.accessibilityIdentifier isEqual:identifier] != NO)
    {
      return view;
    }

    auto* const children = view.subviews;

    for (NSUInteger index = 0; index < children.count; ++index)
    {
      if (auto* const found = findAccessibilityView(children[index], identifier); found != nil)
      {
        return found;
      }
    }

    return nil;
  }

  NSSearchField* findSearchField(NSWindow* window)
  {
    auto findInView = [&](this auto const& self, NSView* view) -> NSSearchField*
    {
      if ([view isKindOfClass:NSSearchField.class] != 0 && isVisible(view))
      {
        return static_cast<NSSearchField*>(view);
      }

      auto* const children = view.subviews;

      for (NSUInteger index = 0; index < children.count; ++index)
      {
        if (auto* const field = self(children[index]); field != nil)
        {
          return field;
        }
      }

      return nil;
    };

    if (auto* const field = findInView(window.contentView); field != nil)
    {
      return field;
    }

    auto* const items = window.toolbar.items;

    for (NSUInteger index = 0; index < items.count; ++index)
    {
      if (auto* const item = items[index]; [item isKindOfClass:NSSearchToolbarItem.class] != NO)
      {
        auto* const field = static_cast<NSSearchToolbarItem*>(item).searchField;

        if (isVisible(field))
        {
          return field;
        }
      }
    }

    return nil;
  }

  bool hasSavedLibrary(std::filesystem::path const& stateRoot, std::filesystem::path const& expected)
  {
    auto* const settings = [NSDictionary dictionaryWithContentsOfFile:nativePath(stateRoot / "desktop.plist")];
    id const root = settings[@"libraryRoot"];
    return [root isKindOfClass:NSString.class] != NO && [root isEqual:nativePath(expected)] != NO;
  }

  void writeMarker(std::filesystem::path const& path, NSString* contents)
  {
    NSError* error = nil;
    auto const written = [contents writeToFile:nativePath(path)
                                    atomically:YES
                                      encoding:NSUTF8StringEncoding
                                         error:&error];
    auto* const diagnostic = error != nil ? error.localizedDescription : @"unknown write failure";
    AO_INVARIANT(written != 0, "Could not write scenario marker: {}", diagnostic.UTF8String);
  }

  NSDictionary* missingOutputRoute()
  {
    return @{
      @"backend": nativeText(audio::kBackendCoreAudio.raw()),
      @"device": @"aobus-smoke-missing-DAC",
      @"profile": nativeText(audio::kProfileShared.raw())
    };
  }

  void requireIndexedOpenWithoutScan(NSTableView* table, char const* context)
  {
    auto* const rescan = findMenuItem(NSApp.mainMenu, ::NSSelectorFromString(@"rescan:"));
    [rescan.menu update];
    AO_INVARIANT(rescan.enabled != NO, "{} must leave Rescan enabled, not start a scan", context);
    AO_INVARIANT(selectableRowCount(table) == kIndexedFixtureTrackCount && trackRow(table, kPendingFixtureTrack) < 0,
                 "{} must show the saved index without importing the newly added track",
                 context);
  }

  void preseedSettings(DesktopLaunch const& launch)
  {
    AO_INVARIANT(launch.optRequest, "The desktop smoke requires an initial library request");
    auto const successorRoot = launch.stateRoot / "successor-library";
    preindexLibraryWithPendingTrack(successorRoot, launch.stateRoot);
    auto const settingsPath = launch.stateRoot / "desktop.plist";
    NSMutableDictionary* settings = [[NSDictionary dictionaryWithContentsOfFile:nativePath(settingsPath)] mutableCopy];

    if (settings == nil)
    {
      settings = [NSMutableDictionary dictionary];
    }

    auto outputRes = audio::test::requestedCoreAudioTestOutput();
    auto const outputError = outputRes ? std::string{} : outputRes.error().message;
    AO_INVARIANT(outputRes, "The requested Core Audio desktop test output must be available: {}", outputError);

    if (*outputRes)
    {
      // The parent must recover using the native picker before the first Play action.
      settings[@"output"] = missingOutputRoute();
    }

    // The public --library root must win over this valid saved root.
    settings[@"libraryRoot"] = nativePath(successorRoot);
    settings[@"recentLibraries"] = @[nativePath(successorRoot)];
    // desktop.plist carries no version. Each value below has a type this build
    // never writes, as a damaged or hand-edited file can hold, so startup uses
    // the default; the unknown key stands for one a later build adds.
    settings[@"mode"] = @1;
    settings[@"modernInspector"] = @[@YES];
    settings[@"classicInspector"] = @{@"visible": @YES};
    settings[@"appearance"] = @[@"Dark"];
    settings[@"windowFrame"] = @1240;
    settings[@"toolbarConfiguration"] = @{@"itemIdentifiers": @"search", @"displayMode": @"icon"};
    settings[kUnknownSettingKey] = unknownSettingValue();
    auto const written = [settings writeToFile:nativePath(settingsPath) atomically:YES];
    AO_INVARIANT(written != 0, "The isolated desktop settings must be writable");
  }

  bool hasUnknownSetting(std::filesystem::path const& stateRoot)
  {
    auto* const settings = [NSDictionary dictionaryWithContentsOfFile:nativePath(stateRoot / "desktop.plist")];
    return [settings[kUnknownSettingKey] isEqual:unknownSettingValue()] != NO;
  }
} // namespace ao::appkit::test::desktop
