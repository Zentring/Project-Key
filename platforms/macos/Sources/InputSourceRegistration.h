// Shared TIS registration and per-app sandboxed HIToolbox cache invalidation for ProjectKey.app.
#pragma once

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <Foundation/Foundation.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>

#include <functional>
#include <string>
#include <vector>

#include "IntlDataCache.h"

namespace ProjectKey {

constexpr int kKeyboardSettingsGracePolls = 5;
constexpr int kKeyboardSettingsSigtermPolls = 10;
constexpr int kKeyboardSettingsForcePolls = 5;
constexpr NSTimeInterval kKeyboardSettingsTerminatePollIntervalSec = 0.1;

// HIToolbox stores the menu-bar UI order of enabled input sources in an in-memory pasteboard inside
// /usr/libexec/pboard. During a pkg upgrade, installd's atomic shove briefly removes the old bundle
// before moving the new one in; if imklaunchagent rebuilds IntlDataCache during that window, it
// calls TSMDisableInputSource without com.apple.private.security.storage.inputsources, leaving disk
// prefs intact while overwriting this pasteboard without Project Key.
inline CFStringRef UIOrderPasteboardName() { return CFSTR("AppleInputSourcesInUIOrderPasteboard"); }
inline CFStringRef UIOrderPasteboardFlavor() { return CFSTR("AppleInputSourcesInUIOrderFlavor"); }
inline CFStringRef EnabledInputSourcesToolboxNotification() {
  return CFSTR("AppleEnabledInputSourcesChangedNotification");
}
inline NSString *UIOrderEntryBundleIDKey() { return @"Bundle ID"; }

namespace detail {

inline bool IsRunningAppAlive(NSRunningApplication *app) {
  if (app.isTerminated) return false;
  pid_t pid = app.processIdentifier;
  if (pid > 0 && kill(pid, 0) != 0 && errno == ESRCH) return false;
  return true;
}

inline bool WaitForAppsToTerminate(NSArray<NSRunningApplication *> *apps, int maxPolls) {
  NSRunLoop *runLoop = [NSRunLoop currentRunLoop];
  for (int poll = 0; poll < maxPolls; ++poll) {
    bool anyAlive = false;
    for (NSRunningApplication *app in apps) {
      if (IsRunningAppAlive(app)) {
        anyAlive = true;
        break;
      }
    }
    if (!anyAlive) return true;
    // Pump the run loop in default mode so NSRunningApplication.isTerminated updates promptly.
    [runLoop runMode:NSDefaultRunLoopMode
          beforeDate:[NSDate dateWithTimeIntervalSinceNow:kKeyboardSettingsTerminatePollIntervalSec]];
  }
  for (NSRunningApplication *app in apps) {
    if (IsRunningAppAlive(app)) return false;
  }
  return true;
}

// Checks whether the parent input method bundle is enabled in TIS preferences. Only the parent
// input method ID reflects user enablement; its Bopomofo mode reports enabled before being added.
inline bool IsBundleInputSourceEnabled(NSString *bundleID) {
  if (!bundleID.length) return false;
  NSDictionary *filter = @{(__bridge NSString *)kTISPropertyInputSourceID : bundleID};
  CFArrayRef list = TISCreateInputSourceList((__bridge CFDictionaryRef)filter, true);
  if (!list) return false;
  bool enabled = false;
  CFIndex count = CFArrayGetCount(list);
  for (CFIndex i = 0; i < count; ++i) {
    TISInputSourceRef source = (TISInputSourceRef)CFArrayGetValueAtIndex(list, i);
    CFBooleanRef flag =
        (CFBooleanRef)TISGetInputSourceProperty(source, kTISPropertyInputSourceIsEnabled);
    if (flag && CFBooleanGetValue(flag)) {
      enabled = true;
      break;
    }
  }
  CFRelease(list);
  return enabled;
}

}  // namespace detail

inline bool UIOrderPasteboardArrayContainsBundleID(NSArray *entries, NSString *bundleID) {
  if (![entries isKindOfClass:NSArray.class] || !bundleID.length) return false;
  NSString *bundleKey = UIOrderEntryBundleIDKey();
  for (id item in entries) {
    if (![item isKindOfClass:NSDictionary.class]) continue;
    id entryBundleID = [(NSDictionary *)item objectForKey:bundleKey];
    if ([entryBundleID isKindOfClass:NSString.class] &&
        [(NSString *)entryBundleID isEqualToString:bundleID]) {
      return true;
    }
  }
  return false;
}

// Reads a HIToolbox UI-order pasteboard and checks whether its array includes bundleID. Sets
// hasValidArray to true only when the flavor deserializes to a CFArray (i.e. not cleared/sentinel).
inline bool UIOrderPasteboardContainsBundleID(CFStringRef pasteboardName, NSString *bundleID,
                                              bool *hasValidArray) {
  if (hasValidArray) *hasValidArray = false;
  if (!pasteboardName || !bundleID.length) return false;

  PasteboardRef pasteboard = nullptr;
  if (PasteboardCreate(pasteboardName, &pasteboard) != noErr || !pasteboard) return false;

  PasteboardSynchronize(pasteboard);
  ItemCount itemCount = 0;
  if (PasteboardGetItemCount(pasteboard, &itemCount) != noErr) {
    CFRelease(pasteboard);
    return false;
  }

  bool found = false;
  CFStringRef flavor = UIOrderPasteboardFlavor();
  for (ItemCount i = 1; i <= itemCount; ++i) {
    PasteboardItemID itemID = nullptr;
    if (PasteboardGetItemIdentifier(pasteboard, static_cast<CFIndex>(i), &itemID) != noErr) {
      continue;
    }
    CFDataRef rawData = nullptr;
    if (PasteboardCopyItemFlavorData(pasteboard, itemID, flavor, &rawData) != noErr || !rawData) {
      continue;
    }
    id plist = [NSPropertyListSerialization propertyListWithData:(__bridge NSData *)rawData
                                                         options:NSPropertyListImmutable
                                                          format:nullptr
                                                           error:nullptr];
    CFRelease(rawData);
    if ([plist isKindOfClass:NSArray.class]) {
      if (hasValidArray) *hasValidArray = true;
      found = UIOrderPasteboardArrayContainsBundleID((NSArray *)plist, bundleID);
      break;
    }
  }

  CFRelease(pasteboard);
  return found;
}

// Clears a HIToolbox UI-order pasteboard so the next reader
// (_TSMCopySelectableInputSourcesInUIOrder) receives a missing-flavor error and rebuilds the
// pasteboard via UpdatePBInputSourcesInUIOrder from disk preferences and IntlDataCache.
inline bool InvalidateUIOrderPasteboard(CFStringRef pasteboardName) {
  if (!pasteboardName) return false;

  PasteboardRef pasteboard = nullptr;
  if (PasteboardCreate(pasteboardName, &pasteboard) != noErr || !pasteboard) return false;
  OSStatus status = PasteboardClear(pasteboard);
  CFRelease(pasteboard);
  return status == noErr;
}

// Notifies running HIToolbox clients (TextInputMenuAgent, imklaunchagent, TextInputSwitcher, apps)
// to drop their in-process enabled-source caches and refresh the input menu from disk preferences.
inline void NotifyEnabledInputSourcesChanged() {
  CFNotificationCenterRef center = CFNotificationCenterGetDistributedCenter();
  if (!center) return;
  CFNotificationCenterPostNotification(center, EnabledInputSourcesToolboxNotification(), nullptr,
                                       nullptr, true);
  CFNotificationCenterPostNotification(center, kTISNotifyEnabledKeyboardInputSourcesChanged,
                                       nullptr, nullptr, true);
}

// Repairs a poisoned UI-order pasteboard and notifies running HIToolbox clients whenever the bundle
// is enabled. Always notifying when enabled ensures agents holding a stale in-process UI-order
// array drop it even if the pasteboard was already empty, invalidated, or rebuilt by another
// process. Returns true when the pasteboard itself was invalidated.
inline bool RepairUIOrderPasteboardIn(CFStringRef pasteboardName, NSString *bundleID,
                                      bool isEnabled, const std::function<void()> &notify) {
  if (!isEnabled || !pasteboardName || !bundleID.length) return false;

  bool hasValidArray = false;
  bool present = UIOrderPasteboardContainsBundleID(pasteboardName, bundleID, &hasValidArray);
  bool invalidated = false;
  if (hasValidArray && !present) {
    invalidated = InvalidateUIOrderPasteboard(pasteboardName);
    if (!invalidated) {
      fprintf(stderr, "ProjectKeyRegister: failed to clear poisoned UI-order pasteboard.\n");
    }
  }
  if (notify) notify();
  return invalidated;
}

inline bool RepairUIOrderPasteboardIfNeeded(NSString *bundleID) {
  return RepairUIOrderPasteboardIn(UIOrderPasteboardName(), bundleID,
                                   detail::IsBundleInputSourceEnabled(bundleID),
                                   NotifyEnabledInputSourcesChanged);
}

// Bundle ID, resolved bundle path, and visible input mode IDs that must appear in a sandboxed
// app's TIS cache index.
inline std::vector<std::string> BuildIntlCacheMarkers(NSBundle *bundle, NSURL *bundleURL) {
  std::vector<std::string> markers;
  if (NSString *bundleID = bundle.bundleIdentifier; bundleID.length) {
    markers.emplace_back(bundleID.UTF8String);
  }
  if (NSURL *resolved = bundleURL.URLByResolvingSymlinksInPath) {
    if (const char *fsPath = resolved.fileSystemRepresentation; fsPath && fsPath[0] != '\0') {
      std::string path(fsPath);
      while (path.size() > 1 && path.back() == '/') path.pop_back();
      markers.push_back(std::move(path));
    }
  }
  NSDictionary *modes = bundle.infoDictionary[@"ComponentInputModeDict"];
  if ([modes isKindOfClass:NSDictionary.class]) {
    NSArray *ordered = modes[@"tsVisibleInputModeOrderedArrayKey"];
    if ([ordered isKindOfClass:NSArray.class]) {
      for (id mode in ordered) {
        if ([mode isKindOfClass:NSString.class] && [(NSString *)mode length]) {
          markers.emplace_back([(NSString *)mode UTF8String]);
        }
      }
    }
  }
  return markers;
}

// Stops any running KeyboardSettings.appex so it reloads the cleared TIS cache on next use.
// Returns true if at least one running instance was found.
inline bool TerminateKeyboardSettingsExtension() {
  NSString *bundleID = [NSString stringWithUTF8String:kKeyboardSettingsBundleID];
  NSArray<NSRunningApplication *> *running =
      [NSRunningApplication runningApplicationsWithBundleIdentifier:bundleID];
  if (running.count == 0) return false;

  for (NSRunningApplication *app in running) {
    [app terminate];
  }
  if (!detail::WaitForAppsToTerminate(running, kKeyboardSettingsGracePolls)) {
    // ExtensionKit appex processes may return YES from -terminate while ignoring kAEQuitApplication;
    // escalate to SIGTERM and then forceTerminate for any instance still alive.
    for (NSRunningApplication *app in running) {
      if (detail::IsRunningAppAlive(app)) {
        pid_t pid = app.processIdentifier;
        if (pid > 0) kill(pid, SIGTERM);
      }
    }
    if (!detail::WaitForAppsToTerminate(running, kKeyboardSettingsSigtermPolls)) {
      for (NSRunningApplication *app in running) {
        if (detail::IsRunningAppAlive(app)) [app forceTerminate];
      }
      detail::WaitForAppsToTerminate(running, kKeyboardSettingsForcePolls);
    }
  }
  return true;
}

// Registers the bundle with TIS, invalidates stale per-app sandboxed HIToolbox caches that predate
// Project Key so sandboxed apps (including KeyboardSettings.appex and App Store apps) rebuild their
// index on next launch, and repairs AppleInputSourcesInUIOrderPasteboard if imklaunchagent stripped
// Project Key during an atomic upgrade shove (Issue #120). Must run outside App Sandbox to refresh
// global and peer caches under DARWIN_USER_CACHE_DIR.
inline OSStatus RegisterInputSourceAndRefreshCaches(NSBundle *fallbackBundle, NSURL *bundleURL) {
  OSStatus status = TISRegisterInputSource((__bridge CFURLRef)bundleURL);
  if (status != noErr) return status;

  NSBundle *target = [NSBundle bundleWithURL:bundleURL] ?: fallbackBundle;
  std::vector<std::string> markers = BuildIntlCacheMarkers(target, bundleURL);
  IntlCacheInvalidationResult result = InvalidateStaleSandboxedIntlCachesDetailed(markers);

  // Restart KeyboardSettings.appex when its cache was stale or absent (e.g. first install or moved
  // bundle); normal upgrades where the cache already indexes Project Key leave it untouched.
  bool keyboardSettingsNeedsReload =
      result.keyboardSettingsInvalidated ||
      !IsSandboxedIntlCacheUpToDateForApp(kKeyboardSettingsBundleID, markers);
  if (keyboardSettingsNeedsReload && TerminateKeyboardSettingsExtension()) {
    InvalidateStaleSandboxedIntlCacheForApp(kKeyboardSettingsBundleID, markers);
  }
  if (HasStaleSandboxedIntlCacheForApp(kKeyboardSettingsBundleID, markers)) {
    fprintf(stderr,
            "ProjectKeyRegister: KeyboardSettings cache remains stale and could not be cleared.\n");
  }

  RepairUIOrderPasteboardIfNeeded(target.bundleIdentifier);
  return noErr;
}

}  // namespace ProjectKey
