// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/AppConfigStore.h"

#include "linux-gtk/app/WindowState.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/rt/AppState.h>
#include <ao/rt/ConfigStore.h>
#include <ao/uimodel/playback/output/OutputDeviceIntent.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <memory>

namespace ao::gtk::test
{
  TEST_CASE("AppConfigStore - a session with no configuration directory still opens")
  {
    // Reached when the platform names no home at all. The window runs on
    // defaults and forgets them; it does not refuse to start, and it does not
    // write into whatever directory the process was launched from.
    auto configStore = AppConfigStore{rt::ConfigStore::NoLocation{}};

    auto windowState = WindowState{};
    windowState.width = 1200;
    windowState.height = 800;
    configStore.loadWindow(windowState);

    CHECK(windowState.width == 1200);
    CHECK(windowState.height == 800);

    auto saved = WindowState{};
    saved.width = 1440;
    configStore.saveWindow(saved);

    auto update = rt::AppPrefsState{};
    update.lastLayoutPreset = "modern";
    REQUIRE(configStore.saveAppPrefsChecked(update));
    auto prefs = rt::AppPrefsState{};
    configStore.loadAppPrefs(prefs);
    CHECK(prefs.lastLayoutPreset == "modern");
    CHECK_FALSE(std::filesystem::exists("config.yaml"));
  }

  TEST_CASE("AppConfigStore - missing configuration preserves window defaults")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = std::filesystem::path{tempDir.path()} / "config.yaml";

    auto const configStore = AppConfigStore{configPath};

    auto windowState = WindowState{};
    windowState.width = 1200;
    windowState.height = 800;
    configStore.loadWindow(windowState);

    CHECK(windowState.width == 1200);
    CHECK(windowState.height == 800);
  }

  TEST_CASE("AppConfigStore - persists window state")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    auto configStore = AppConfigStore{configPath};

    auto saveState = WindowState{};
    saveState.width = 1440;
    saveState.height = 900;
    saveState.maximized = true;

    configStore.saveWindow(saveState);

    auto const restoredStore = AppConfigStore{configPath};
    auto loadState = WindowState{};
    restoredStore.loadWindow(loadState);

    CHECK(loadState.width == 1440);
    CHECK(loadState.height == 900);
    CHECK(loadState.maximized == true);
  }

  TEST_CASE("AppConfigStore - persists application preferences")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    auto configStore = AppConfigStore{configPath};

    auto savePrefs = rt::AppPrefsState{};
    savePrefs.preferredOutputSelection.backendId = audio::BackendId{"test-backend"};
    savePrefs.preferredOutputSelection.deviceId = audio::DeviceId{"test-device"};
    savePrefs.preferredOutputSelection.profileId = audio::ProfileId{"test-profile"};
    savePrefs.lastLayoutPreset = "modern";
    savePrefs.lastThemePreset = "modern";
    configStore.saveAppPrefs(savePrefs);

    auto const restoredStore = AppConfigStore{configPath};
    auto loadPrefs = rt::AppPrefsState{};
    restoredStore.loadAppPrefs(loadPrefs);

    CHECK(loadPrefs.preferredOutputSelection.backendId == "test-backend");
    CHECK(loadPrefs.preferredOutputSelection.deviceId == "test-device");
    CHECK(loadPrefs.preferredOutputSelection.profileId == "test-profile");
    CHECK(loadPrefs.lastLayoutPreset == "modern");
    CHECK(loadPrefs.lastThemePreset == "modern");
  }

  TEST_CASE("AppConfigStore - saving preferences reports a newer runtime group without a prior load")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    std::ofstream{configPath} << "runtime:\n  version: 2\n";
    auto configStore = AppConfigStore{configPath};

    auto const savedRes = configStore.saveAppPrefsChecked({});
    REQUIRE_FALSE(savedRes);
    CHECK(savedRes.error().code == Error::Code::NotSupported);
    CHECK(configStore.hasNewerGroup(rt::kAppPrefsConfigGroup));
  }

  TEST_CASE("AppConfigStore - persists session state")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    auto configStore = AppConfigStore{configPath};

    auto saveSession = rt::AppSessionState{};
    saveSession.lastLibraryPath = "/tmp/music";
    saveSession.lastOutputSelection.backendId = audio::BackendId{"session-backend"};
    saveSession.lastOutputSelection.deviceId = audio::DeviceId{"session-device"};
    saveSession.lastOutputSelection.profileId = audio::ProfileId{"session-profile"};
    REQUIRE(configStore.saveAppSession(saveSession));

    auto const restoredStore = AppConfigStore{configPath};
    auto loadSession = rt::AppSessionState{};
    restoredStore.loadAppSession(loadSession);

    CHECK(loadSession.lastLibraryPath == "/tmp/music");
    CHECK(loadSession.lastOutputSelection.backendId == "session-backend");
    CHECK(loadSession.lastOutputSelection.deviceId == "session-device");
    CHECK(loadSession.lastOutputSelection.profileId == "session-profile");
  }

  TEST_CASE("AppConfigStore - window decoding admits compatible fields atomically")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";

    SECTION("Partial window groups retain seeded fields and allow unknown keys")
    {
      auto output = std::ofstream{configPath};
      output << "window:\n"
                "  width: 1200\n"
                "  futurePlacementPolicy: centered\n";
      output.close();

      auto const configStore = AppConfigStore{configPath};
      auto state = WindowState{.width = 640, .height = 480, .maximized = true};
      configStore.loadWindow(state);

      CHECK(state.width == 1200);
      CHECK(state.height == 480);
      CHECK(state.maximized);
    }

    SECTION("Malformed known fields reject the whole group")
    {
      auto output = std::ofstream{configPath};
      output << "window:\n"
                "  width: 1200\n"
                "  height: malformed\n"
                "  maximized: false\n";
      output.close();

      auto const configStore = AppConfigStore{configPath};
      auto state = WindowState{.width = 640, .height = 480, .maximized = true};
      configStore.loadWindow(state);

      CHECK(state.width == 640);
      CHECK(state.height == 480);
      CHECK(state.maximized);
    }
  }

  TEST_CASE("AppConfigStore - partial preferences retain seeded output fields")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    auto output = std::ofstream{configPath};
    output << "runtime:\n"
              "  version: 1\n"
              "  lastOutputBackendId: replacement-backend\n";
    output.close();

    auto const configStore = AppConfigStore{configPath};
    auto state = rt::AppPrefsState{};
    state.preferredOutputSelection = {
      .backendId = audio::BackendId{"seed-backend"},
      .deviceId = audio::DeviceId{"seed-device"},
      .profileId = audio::ProfileId{"seed-profile"},
    };
    configStore.loadAppPrefs(state);

    CHECK(state.preferredOutputSelection.backendId == "replacement-backend");
    CHECK(state.preferredOutputSelection.deviceId == "seed-device");
    CHECK(state.preferredOutputSelection.profileId == "seed-profile");
  }

  TEST_CASE("preferredOutputDeviceRecorder - a recorded route updates only the preferred selection")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configStorePtr = std::make_shared<AppConfigStore>(tempDir.path() / "app_config.yaml");
    configStorePtr->saveAppPrefs(rt::AppPrefsState{
      .lastLayoutPreset = "classic",
      .lastThemePreset = "modern",
    });

    auto const selection = audio::OutputDeviceSelection{
      .backendId = audio::kBackendPipeWire,
      .deviceId = audio::DeviceId{"node:headphones"},
      .profileId = audio::kProfileExclusive,
      .routingPolicy = audio::OutputRoutingPolicy::AllowSystemReroute,
    };

    preferredOutputDeviceRecorder(configStorePtr).record(selection);

    // Choosing a device states a preference for the next start; it is not a
    // reason to forget the unrelated preferences already stored beside it.
    auto const restoredStore = AppConfigStore{tempDir.path() / "app_config.yaml"};
    auto loadedPrefs = rt::AppPrefsState{};
    restoredStore.loadAppPrefs(loadedPrefs);
    CHECK(loadedPrefs.preferredOutputSelection == selection);
    CHECK(loadedPrefs.lastLayoutPreset == "classic");
    CHECK(loadedPrefs.lastThemePreset == "modern");
  }
} // namespace ao::gtk::test
