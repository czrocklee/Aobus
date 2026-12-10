// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lib/audio/backend/detail/AlsaDeviceDiscovery.h"

#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace ao::audio::backend::detail::test
{
  namespace
  {
    AlsaPlaybackEndpoint usbEndpoint()
    {
      return {
        .card = 2,
        .device = 0,
        .displayName = "USB Audio",
        .pcmId = "USB Audio",
        .cardIdentity =
          AlsaCardIdentity{
            .topology = "pci-0000:0e:00.0-usb-0:2.4:1.0",
            .model = "usb:22e1:f00d",
            .usbInterface = "00",
          },
      };
    }
  } // namespace

  TEST_CASE("AlsaDeviceDiscovery - resolves a saved endpoint at its current card index")
  {
    auto endpoint = usbEndpoint();
    auto const original = describeAlsaPlaybackEndpoints(std::array{endpoint});
    REQUIRE(original.size() == 1U);
    CHECK(original.front().description == "hw:2,0");
    CHECK(original.front().backendId == kBackendAlsa);
    // SHA-256 of the framed v1 fields, calculated independently with hashlib.
    auto const savedId = DeviceId{"alsa:port:v1:47359d0aaf33dd9ba04fd82851402024382521124e14b484eddf41d9ff1e0b28"};
    CHECK(original.front().id == savedId);

    auto const onboard = AlsaPlaybackEndpoint{
      .card = 2,
      .device = 0,
      .displayName = "Onboard Audio",
      .pcmId = "Analog",
      .cardIdentity = AlsaCardIdentity{.topology = "pci-0000:7a:00.6", .model = "pci:0x1022:0x15e3:0x1043:0x886b"},
    };
    endpoint.card = 4;
    endpoint.displayName = "USB Audio (renamed)";
    auto const current = std::array{onboard, endpoint};
    auto const renumbered = describeAlsaPlaybackEndpoints(current);
    REQUIRE(renumbered.size() == 2U);
    CHECK(renumbered[0].id != savedId);
    CHECK(renumbered[1].displayName == "USB Audio (renamed)");
    CHECK(renumbered[1].id == savedId);

    auto const optPcm = resolveAlsaPlaybackDevice(savedId, current);
    REQUIRE(optPcm);
    CHECK(optPcm->address == "hw:4,0");
    CHECK(optPcm->displayName == "USB Audio (renamed)");
    CHECK(renumbered[1].description == optPcm->address);
    CHECK_FALSE(resolveAlsaPlaybackDevice(savedId, std::array{onboard}));
  }

  TEST_CASE("AlsaDeviceDiscovery - a missing card label stays empty on resolution")
  {
    auto endpoint = usbEndpoint();
    endpoint.displayName.clear();
    auto const endpoints = std::array{endpoint};
    auto const published = describeAlsaPlaybackEndpoints(endpoints);
    REQUIRE(published.size() == 1U);
    CHECK(published.front().displayName == "hw:2,0");

    auto const optPcm = resolveAlsaPlaybackDevice(published.front().id, endpoints);
    REQUIRE(optPcm);
    CHECK(optPcm->address == "hw:2,0");
    CHECK(optPcm->displayName.empty());
  }

  TEST_CASE("AlsaDeviceDiscovery - does not match different physical endpoint evidence")
  {
    auto endpoint = usbEndpoint();
    auto const original = describeAlsaPlaybackEndpoints(std::array{endpoint});
    REQUIRE(original.size() == 1U);

    SECTION("different port")
    {
      endpoint.cardIdentity.topology = "pci-0000:0e:00.0-usb-0:2.5:1.0";
    }

    SECTION("different USB interface")
    {
      endpoint.cardIdentity.topology = "pci-0000:0e:00.0-usb-0:2.4:1.2";
      endpoint.cardIdentity.usbInterface = "02";
    }

    SECTION("different playback PCM number")
    {
      endpoint.device = 1;
    }

    SECTION("different playback PCM role at the same number")
    {
      endpoint.pcmId = "Secondary USB Audio";
    }

    SECTION("different model at the old port")
    {
      endpoint.cardIdentity.model = "usb:22e1:f00e";
    }

    auto const replacement = std::array{endpoint};
    auto const current = describeAlsaPlaybackEndpoints(replacement);
    REQUIRE(current.size() == 1U);
    CHECK(current.front().id != original.front().id);
    CHECK_FALSE(resolveAlsaPlaybackDevice(original.front().id, replacement));
  }

  TEST_CASE("AlsaDeviceDiscovery - a reported serial qualifies the endpoint without being exposed")
  {
    using namespace std::string_view_literals;

    auto endpoint = usbEndpoint();
    constexpr auto kOriginalSerial = "Aobus-SN-541F22"sv;
    endpoint.cardIdentity.reportedSerial = kOriginalSerial;
    auto const original = describeAlsaPlaybackEndpoints(std::array{endpoint});
    REQUIRE(original.size() == 1U);
    CHECK_FALSE(original.front().id.raw().contains(kOriginalSerial));
    CHECK_FALSE(original.front().displayName.contains(kOriginalSerial));

    SECTION("another reported serial at the same port")
    {
      endpoint.cardIdentity.reportedSerial = "Aobus-SN-541F23";
    }

    SECTION("the serial is no longer reported")
    {
      endpoint.cardIdentity.reportedSerial.clear();
    }

    SECTION("the same serial is reported at a different port")
    {
      endpoint.cardIdentity.topology = "pci-0000:0e:00.0-usb-0:2.9:1.0";
    }

    auto const replacement = std::array{endpoint};
    auto const current = describeAlsaPlaybackEndpoints(replacement);
    REQUIRE(current.size() == 1U);
    CHECK(current.front().id != original.front().id);
    CHECK_FALSE(resolveAlsaPlaybackDevice(original.front().id, replacement));
  }

  TEST_CASE("AlsaDeviceDiscovery - indistinguishable same-port replacements share a port-bound ID")
  {
    auto replacement = usbEndpoint();

    SECTION("neither unit reports a serial")
    {
    }

    SECTION("both units report the same generic serial")
    {
      replacement.cardIdentity.reportedSerial = "00000000";
    }

    auto const original = describeAlsaPlaybackEndpoints(std::array{replacement});
    REQUIRE(original.size() == 1U);
    replacement.card = 7;
    auto const optPcm = resolveAlsaPlaybackDevice(original.front().id, std::array{replacement});
    REQUIRE(optPcm);
    CHECK(optPcm->address == "hw:7,0");
  }

  TEST_CASE("AlsaDeviceDiscovery - even a known card needs a driver playback PCM ID")
  {
    auto endpoint = usbEndpoint();
    endpoint.pcmId.clear();
    auto issues = std::vector<std::string>{};
    CHECK(describeAlsaPlaybackEndpoints(std::array{endpoint}, &issues).empty());
    REQUIRE(issues.size() == 1U);
    CHECK(issues.front().starts_with("hw:2,0:"));
  }

  TEST_CASE("AlsaDeviceDiscovery - ambiguous identity hides every claimant without hiding unrelated endpoints")
  {
    auto const first = usbEndpoint();
    auto const original = describeAlsaPlaybackEndpoints(std::array{first});
    REQUIRE(original.size() == 1U);

    auto second = first;
    second.card = 6;
    second.displayName = "Another USB Audio label";
    auto third = first;
    third.device = 1;
    auto const endpoints = std::array{first, third, second};

    auto issues = std::vector<std::string>{};
    auto const published = describeAlsaPlaybackEndpoints(endpoints, &issues);
    REQUIRE(issues.size() == 2U);
    CHECK(issues[0].starts_with("hw:2,0:"));
    CHECK(issues[1].starts_with("hw:6,0:"));
    REQUIRE(published.size() == 1U);
    CHECK(published.front().description == "hw:2,1");
    CHECK_FALSE(resolveAlsaPlaybackDevice(original.front().id, endpoints));
  }

  TEST_CASE("AlsaDeviceDiscovery - native resolution rejects raw addresses and ALSA plugins")
  {
    CHECK_FALSE(resolveAlsaPlaybackDevice(DeviceId{"hw:3,0"}));
    CHECK_FALSE(resolveAlsaPlaybackDevice(DeviceId{"plughw:3,0"}));
    CHECK_FALSE(resolveAlsaPlaybackDevice(DeviceId{"default"}));
  }
} // namespace ao::audio::backend::detail::test
