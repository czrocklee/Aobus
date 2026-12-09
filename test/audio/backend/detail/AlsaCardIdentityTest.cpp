// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lib/audio/backend/AlsaExclusiveBackend.h"
#include "lib/audio/backend/detail/AlsaDeviceDiscovery.h"
#include "test/audio/BackendTestSupport.h"
#include "test/audio/backend/detail/AlsaDiscoveryScanTestSupport.h"
#include <ao/audio/BackendIds.h>
#include <ao/audio/SignalFormat.h>

#include <catch2/catch_test_macros.hpp>

extern "C"
{
#include <alsa/asoundlib.h>
#include <libudev.h>
}

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Complete libudev's opaque tag for test tokens only. Their addresses identify
// scripted nodes and are never passed to the real library.
struct udev_device final
{};

namespace ao::audio::backend::detail::test
{
  namespace
  {
    struct UdevNode final
    {
      UdevNode* parent = nullptr;
      char const* subsystem = nullptr;
      char const* devtype = nullptr;
      char const* sysname = nullptr;
      char const* idPath = nullptr;
      std::unordered_map<std::string_view, char const*> attributes{};
      ::udev_device handle{};
    };

    std::span<UdevNode* const>& activeUdevNodes()
    {
      static thread_local std::span<UdevNode* const> nodes;
      return nodes;
    }

    struct UdevScript final
    {
      explicit UdevScript(std::span<UdevNode* const> const nodes) { activeUdevNodes() = nodes; }
      ~UdevScript() { activeUdevNodes() = {}; }

      UdevScript(UdevScript const&) = delete;
      UdevScript& operator=(UdevScript const&) = delete;
      UdevScript(UdevScript&&) = delete;
      UdevScript& operator=(UdevScript&&) = delete;
    };

    UdevNode const* scriptedNode(::udev_device const* const device)
    {
      for (auto const* const node : activeUdevNodes())
      {
        if (&node->handle == device)
        {
          return node;
        }
      }

      return nullptr;
    }

    std::string_view view(char const* const text)
    {
      return text != nullptr ? std::string_view{text} : std::string_view{};
    }

    auto readControlWithPath(UdevNode& control, std::int32_t const card, char const* const path)
    {
      control.idPath = path;
      return readAlsaControlIdentity(control.handle, card);
    }

    constexpr auto kUsbDevicePath = "pci-0000:0e:00.0-usb-0:2.4";
    constexpr auto kUsbInterfacePath = "pci-0000:0e:00.0-usb-0:2.4:1.0";

    struct UsbCard final
    {
      UdevNode controller{.subsystem = "pci", .sysname = "0000:0e:00.0"};
      UdevNode pciBridge{.subsystem = "pci", .sysname = "0000:00:00.0"};
      UdevNode pciRoot{.sysname = "pci0000:00"}; // The PCI root directory has no libudev subsystem.
      UdevNode platformController{.subsystem = "platform", .sysname = "soc-audio-usb"};
      UdevNode enclosingBus{.subsystem = "platform", .sysname = "soc-pcie"};
      UdevNode rootHub{.parent = &controller,
                       .subsystem = "usb",
                       .devtype = "usb_device",
                       .sysname = "usb1",
                       .attributes = {{"devpath", "0"}}};
      UdevNode hub{.parent = &rootHub,
                   .subsystem = "usb",
                   .devtype = "usb_device",
                   .sysname = "1-2",
                   .attributes = {{"devpath", "2"}}};
      UdevNode device{
        .parent = &hub,
        .subsystem = "usb",
        .devtype = "usb_device",
        .sysname = "1-2.4",
        .attributes = {{"devpath", "2.4"}, {"idVendor", "0644"}, {"idProduct", "8020"}, {"serial", "TASCAM-32042"}}};
      UdevNode interface{.parent = &device,
                         .subsystem = "usb",
                         .devtype = "usb_interface",
                         .sysname = "1-2.4:1.0",
                         .attributes = {{"bInterfaceNumber", "00"}}};
      UdevNode card{.parent = &device, .subsystem = "sound", .sysname = "card2"};
      UdevNode control{.parent = &card, .subsystem = "sound", .sysname = "controlC2"};
      std::array<UdevNode*, 11> nodes{&controller,
                                      &pciBridge,
                                      &pciRoot,
                                      &platformController,
                                      &enclosingBus,
                                      &rootHub,
                                      &hub,
                                      &device,
                                      &interface,
                                      &card,
                                      &control};
      UdevScript script{nodes};
    };

    struct NativeScan;

    NativeScan*& activeScan()
    {
      static thread_local NativeScan* scan = nullptr;
      return scan;
    }

    constexpr std::int32_t kScanPcmDevice = 3;

    struct NativeScan final
    {
      NativeScan() { activeScan() = this; }
      ~NativeScan() { activeScan() = nullptr; }

      NativeScan(NativeScan const&) = delete;
      NativeScan& operator=(NativeScan const&) = delete;
      NativeScan(NativeScan&&) = delete;
      NativeScan& operator=(NativeScan&&) = delete;

      // The ALSA control token is only compared by the wraps, never dereferenced.
      ::snd_ctl_t* ctl() { return reinterpret_cast<::snd_ctl_t*>(&ctlToken); }

      UdevNode enclosingBus{.subsystem = "platform", .sysname = "soc-pcie"};
      UdevNode pciRoot{.sysname = "pci0000:00"};
      UdevNode pci{.parent = &pciRoot,
                   .subsystem = "pci",
                   .sysname = "0000:00:1b.0",
                   .attributes = {{"vendor", "0x8086"},
                                  {"device", "0x8c20"},
                                  {"subsystem_vendor", "0x1028"},
                                  {"subsystem_device", "0x05a4"}}};
      UdevNode card{.parent = &pci, .subsystem = "sound", .sysname = "card2"};
      UdevNode control{.parent = &card, .subsystem = "sound", .sysname = "controlC2", .idPath = "pci-0000:00:1b.0"};
      std::array<UdevNode*, 5> nodes{&enclosingBus, &pciRoot, &pci, &card, &control};
      UdevScript script{nodes};
      std::int32_t cardNumber = 2;
      char const* ctlAddress = "hw:2";
      char const* displayName = "PCI Audio (boot)";
      ::snd_ctl_type_t ctlType = SND_CTL_TYPE_HW;
      std::optional<std::int32_t> optReportedCardNumber;
      bool ctlOpen = false;
      ::snd_ctl_card_info_t const* cardInfo = nullptr;
      ::snd_pcm_info_t const* pcmInfo = nullptr;
      std::max_align_t ctlToken{};
      std::vector<std::string> pcmOpens;
    };

    bool isScriptedScanControl(::snd_ctl_t const* const ctl)
    {
      auto* const scan = activeScan();
      return scan != nullptr && scan->ctlOpen && ctl == scan->ctl();
    }
  } // namespace

  bool tryRecordScriptedScanPcmOpen(char const* const name)
  {
    if (auto* const scan = activeScan(); scan != nullptr)
    {
      scan->pcmOpens.emplace_back(name);
      return true;
    }

    return false;
  }

  // The three control wraps shared with the mixer tests dispatch here first.
  std::optional<::snd_ctl_type_t> readScriptedScanControlType(::snd_ctl_t const* const ctl)
  {
    if (isScriptedScanControl(ctl))
    {
      return activeScan()->ctlType;
    }

    return std::nullopt;
  }

  bool tryReadScriptedScanCardInfo(::snd_ctl_t const* const ctl, ::snd_ctl_card_info_t const* const info)
  {
    if (!isScriptedScanControl(ctl))
    {
      return false;
    }

    activeScan()->cardInfo = info;
    return true;
  }

  std::optional<std::int32_t> readScriptedScanCardNumber(::snd_ctl_card_info_t const* const info)
  {
    if (auto const* const scan = activeScan(); scan != nullptr && scan->cardInfo == info)
    {
      return scan->optReportedCardNumber.value_or(scan->cardNumber);
    }

    return std::nullopt;
  }

  // Link interposition supplies metadata only for the active fixture's tokens;
  // unrelated calls still reach libudev, even while a script is active.
  extern "C"
  {
    decltype(::udev_device_get_parent) nativeUdevParent asm("__real_udev_device_get_parent");
    decltype(::udev_device_get_parent) scriptedUdevParent asm("__wrap_udev_device_get_parent");
    decltype(::udev_device_get_parent_with_subsystem_devtype) nativeUdevParentWithType asm(
      "__real_udev_device_get_parent_with_subsystem_devtype");
    decltype(::udev_device_get_parent_with_subsystem_devtype) scriptedUdevParentWithType asm(
      "__wrap_udev_device_get_parent_with_subsystem_devtype");
    decltype(::udev_device_get_sysname) nativeUdevSysname asm("__real_udev_device_get_sysname");
    decltype(::udev_device_get_sysname) scriptedUdevSysname asm("__wrap_udev_device_get_sysname");
    decltype(::udev_device_get_subsystem) nativeUdevSubsystem asm("__real_udev_device_get_subsystem");
    decltype(::udev_device_get_subsystem) scriptedUdevSubsystem asm("__wrap_udev_device_get_subsystem");
    decltype(::udev_device_get_devtype) nativeUdevDevtype asm("__real_udev_device_get_devtype");
    decltype(::udev_device_get_devtype) scriptedUdevDevtype asm("__wrap_udev_device_get_devtype");
    decltype(::udev_device_get_sysattr_value) nativeUdevSysattr asm("__real_udev_device_get_sysattr_value");
    decltype(::udev_device_get_sysattr_value) scriptedUdevSysattr asm("__wrap_udev_device_get_sysattr_value");
    decltype(::udev_device_get_property_value) nativeUdevProperty asm("__real_udev_device_get_property_value");
    decltype(::udev_device_get_property_value) scriptedUdevProperty asm("__wrap_udev_device_get_property_value");
    decltype(::udev_device_new_from_subsystem_sysname) nativeUdevDevice asm(
      "__real_udev_device_new_from_subsystem_sysname");
    decltype(::udev_device_new_from_subsystem_sysname) scriptedUdevDevice asm(
      "__wrap_udev_device_new_from_subsystem_sysname");
    decltype(::udev_device_unref) nativeUdevUnref asm("__real_udev_device_unref");
    decltype(::udev_device_unref) scriptedUdevUnref asm("__wrap_udev_device_unref");
    decltype(::snd_card_next) nativeCardNext asm("__real_snd_card_next");
    decltype(::snd_card_next) scriptedCardNext asm("__wrap_snd_card_next");
    decltype(::snd_ctl_open) nativeCtlOpen asm("__real_snd_ctl_open");
    decltype(::snd_ctl_open) scriptedCtlOpen asm("__wrap_snd_ctl_open");
    decltype(::snd_ctl_close) nativeCtlClose asm("__real_snd_ctl_close");
    decltype(::snd_ctl_close) scriptedCtlClose asm("__wrap_snd_ctl_close");
    decltype(::snd_ctl_card_info_get_name) nativeCtlInfoName asm("__real_snd_ctl_card_info_get_name");
    decltype(::snd_ctl_card_info_get_name) scriptedCtlInfoName asm("__wrap_snd_ctl_card_info_get_name");
    decltype(::snd_ctl_pcm_next_device) nativeCtlPcmNext asm("__real_snd_ctl_pcm_next_device");
    decltype(::snd_ctl_pcm_next_device) scriptedCtlPcmNext asm("__wrap_snd_ctl_pcm_next_device");
    decltype(::snd_ctl_pcm_info) nativeCtlPcmInfo asm("__real_snd_ctl_pcm_info");
    decltype(::snd_ctl_pcm_info) scriptedCtlPcmInfo asm("__wrap_snd_ctl_pcm_info");
    decltype(::snd_pcm_info_get_id) nativePcmInfoId asm("__real_snd_pcm_info_get_id");
    decltype(::snd_pcm_info_get_id) scriptedPcmInfoId asm("__wrap_snd_pcm_info_get_id");

    ::udev_device* scriptedUdevParent(::udev_device* const device)
    {
      if (auto const* const node = scriptedNode(device); node != nullptr)
      {
        return node->parent != nullptr ? &node->parent->handle : nullptr;
      }

      return nativeUdevParent(device);
    }

    ::udev_device* scriptedUdevParentWithType(::udev_device* const device,
                                              char const* const subsystem,
                                              char const* const devtype)
    {
      if (auto const* const node = scriptedNode(device); node != nullptr)
      {
        for (auto* parent = node->parent; parent != nullptr; parent = parent->parent)
        {
          if (view(parent->subsystem) == view(subsystem) && (devtype == nullptr || view(parent->devtype) == devtype))
          {
            return &parent->handle;
          }
        }

        return nullptr;
      }

      return nativeUdevParentWithType(device, subsystem, devtype);
    }

    char const* scriptedUdevSysname(::udev_device* const device)
    {
      auto const* const node = scriptedNode(device);
      return node != nullptr ? node->sysname : nativeUdevSysname(device);
    }

    char const* scriptedUdevSubsystem(::udev_device* const device)
    {
      auto const* const node = scriptedNode(device);
      return node != nullptr ? node->subsystem : nativeUdevSubsystem(device);
    }

    char const* scriptedUdevDevtype(::udev_device* const device)
    {
      auto const* const node = scriptedNode(device);
      return node != nullptr ? node->devtype : nativeUdevDevtype(device);
    }

    char const* scriptedUdevSysattr(::udev_device* const device, char const* const attr)
    {
      if (auto const* const node = scriptedNode(device); node != nullptr)
      {
        auto const it = node->attributes.find(view(attr));
        return it != node->attributes.end() ? it->second : nullptr;
      }

      return nativeUdevSysattr(device, attr);
    }

    char const* scriptedUdevProperty(::udev_device* const device, char const* const key)
    {
      if (auto const* const node = scriptedNode(device); node != nullptr)
      {
        return view(key) == "ID_PATH" ? node->idPath : nullptr;
      }

      return nativeUdevProperty(device, key);
    }

    ::udev_device* scriptedUdevDevice(::udev* const context, char const* const subsystem, char const* const name)
    {
      if (auto* const scan = activeScan(); scan != nullptr)
      {
        return view(subsystem) == "sound" && view(name) == scan->control.sysname ? &scan->control.handle : nullptr;
      }

      return nativeUdevDevice(context, subsystem, name);
    }

    ::udev_device* scriptedUdevUnref(::udev_device* const device)
    {
      return scriptedNode(device) != nullptr ? nullptr : nativeUdevUnref(device);
    }

    int scriptedCardNext(int* const card)
    {
      if (auto const* const scan = activeScan(); scan != nullptr)
      {
        *card = *card < 0 ? scan->cardNumber : -1;
        return 0;
      }

      return nativeCardNext(card);
    }

    int scriptedCtlOpen(::snd_ctl_t** const ctl, char const* const name, int const mode)
    {
      if (auto* const scan = activeScan(); scan != nullptr)
      {
        if (view(name) != scan->ctlAddress || (mode & SND_CTL_READONLY) == 0 || scan->ctlOpen)
        {
          return -ENODEV;
        }

        *ctl = scan->ctl();
        scan->ctlOpen = true;
        return 0;
      }

      return nativeCtlOpen(ctl, name, mode);
    }

    int scriptedCtlClose(::snd_ctl_t* const ctl)
    {
      if (isScriptedScanControl(ctl))
      {
        auto* const scan = activeScan();
        scan->ctlOpen = false;
        scan->cardInfo = nullptr;
        scan->pcmInfo = nullptr;
        return 0;
      }

      return nativeCtlClose(ctl);
    }

    char const* scriptedCtlInfoName(::snd_ctl_card_info_t const* const info)
    {
      auto const* const scan = activeScan();
      return scan != nullptr && scan->cardInfo == info ? scan->displayName : nativeCtlInfoName(info);
    }

    int scriptedCtlPcmNext(::snd_ctl_t* const ctl, int* const device)
    {
      if (isScriptedScanControl(ctl))
      {
        *device = *device < 0 ? kScanPcmDevice : -1;
        return 0;
      }

      return nativeCtlPcmNext(ctl, device);
    }

    int scriptedCtlPcmInfo(::snd_ctl_t* const ctl, ::snd_pcm_info_t* const info)
    {
      if (isScriptedScanControl(ctl))
      {
        if (::snd_pcm_info_get_device(info) != static_cast<std::uint32_t>(kScanPcmDevice) ||
            ::snd_pcm_info_get_subdevice(info) != 0U || ::snd_pcm_info_get_stream(info) != SND_PCM_STREAM_PLAYBACK)
        {
          return -ENOENT;
        }

        activeScan()->pcmInfo = info;
        return 0;
      }

      return nativeCtlPcmInfo(ctl, info);
    }

    char const* scriptedPcmInfoId(::snd_pcm_info_t const* const info)
    {
      auto const* const scan = activeScan();
      return scan != nullptr && scan->pcmInfo == info ? "PCI Playback" : nativePcmInfoId(info);
    }
  }

  TEST_CASE("AlsaDeviceDiscovery - a native scan resolves a renumbered PCI endpoint with its current label")
  {
    auto scan = NativeScan{};
    auto const original = enumerateAlsaPlaybackDevices();
    REQUIRE(original.size() == 1U);
    CHECK(original.front().description == "hw:2,3");
    CHECK(original.front().displayName == "PCI Audio (boot)");
    auto const& savedId = original.front().id;
    CHECK(savedId == DeviceId{"alsa:port:v1:6f9794c141f49f0663c3c8e24f8b279bbd726a1a34015bf8f1f14a523d0d5031"});

    scan.cardNumber = 5;
    scan.ctlAddress = "hw:5";
    scan.card.sysname = "card5";
    scan.control.sysname = "controlC5";
    scan.displayName = "PCI Audio (current)";

    auto const optPcm = resolveAlsaPlaybackDevice(savedId);
    REQUIRE(optPcm);
    CHECK(optPcm->address == "hw:5,3");
    CHECK(optPcm->displayName == "PCI Audio (current)");
    REQUIRE(scan.pcmOpens.empty());

    auto backend = AlsaExclusiveBackend{original.front(), kProfileExclusive};
    auto target = ::ao::audio::test::NoopRenderTarget{};
    auto const opened = backend.open(SignalFormat{.sampleRate = 48000, .channels = 2, .precisionBits = 16}, target);
    REQUIRE_FALSE(opened); // The native open is intercepted before it can touch a device.
    CHECK(scan.pcmOpens == std::vector<std::string>{"hw:5,3"});
  }

  TEST_CASE("AlsaDeviceDiscovery - a native scan rejects substituted ALSA controls")
  {
    auto scan = NativeScan{};
    auto const original = enumerateAlsaPlaybackDevices();
    REQUIRE(original.size() == 1U);

    SECTION("plugin control claims the right card")
    {
      scan.ctlType = SND_CTL_TYPE_EXT;
    }

    SECTION("hardware control reports the wrong card")
    {
      scan.optReportedCardNumber = 5;
    }

    CHECK(enumerateAlsaPlaybackDevices().empty());
    CHECK_FALSE(resolveAlsaPlaybackDevice(original.front().id));
  }

  TEST_CASE("AlsaCardIdentity - device and interface at the same USB port produce distinct endpoint IDs")
  {
    auto usb = UsbCard{};
    auto const optDevice = readControlWithPath(usb.control, 2, kUsbDevicePath);
    REQUIRE(optDevice);
    CHECK(optDevice->topology == kUsbDevicePath);
    CHECK(optDevice->model == "usb:0644:8020");
    CHECK(optDevice->usbInterface.empty());
    CHECK(optDevice->reportedSerial == "TASCAM-32042");

    usb.card.parent = &usb.interface;
    auto const optInterface = readControlWithPath(usb.control, 2, kUsbInterfacePath);
    REQUIRE(optInterface);
    CHECK(optInterface->topology == kUsbInterfacePath);
    CHECK(optInterface->model == optDevice->model);
    CHECK(optInterface->reportedSerial == optDevice->reportedSerial);
    CHECK(optInterface->usbInterface == "00");

    auto const endpoints =
      std::array{AlsaPlaybackEndpoint{.card = 2, .device = 0, .pcmId = "USB Audio", .cardIdentity = *optDevice},
                 AlsaPlaybackEndpoint{.card = 3, .device = 0, .pcmId = "USB Audio", .cardIdentity = *optInterface}};
    auto const published = describeAlsaPlaybackEndpoints(endpoints);
    REQUIRE(published.size() == 2U);
    CHECK(published[0].id != published[1].id);
  }

  TEST_CASE("AlsaCardIdentity - a USB port on a platform host uses the host's own path")
  {
    auto usb = UsbCard{};
    usb.rootHub.parent = &usb.platformController;
    usb.platformController.idPath = "platform-soc-audio-usb";
    auto const* path = "platform-soc-audio-usb-usb-0:2.4";

    SECTION("device-level card")
    {
    }

    SECTION("interface-level card")
    {
      usb.card.parent = &usb.interface;
      path = "platform-soc-audio-usb-usb-0:2.4:1.0";
    }

    auto const optIdentity = readControlWithPath(usb.control, 2, path);
    REQUIRE(optIdentity);
    CHECK(optIdentity->topology == path);
    CHECK(optIdentity->model == "usb:0644:8020");

    usb.platformController.idPath = nullptr;
    CHECK_FALSE(readControlWithPath(usb.control, 2, path));
  }

  TEST_CASE("AlsaCardIdentity - a USB device requires matching topology and model evidence")
  {
    auto usb = UsbCard{};
    auto const* path = kUsbDevicePath;

    SECTION("a different PCI controller in the path")
    {
      path = "pci-0000:0f:00.0-usb-0:2.4";
    }

    SECTION("a different port on the same controller")
    {
      path = "pci-0000:0e:00.0-usb-0:2.5";
    }

    SECTION("the PCI host reports a conflicting path")
    {
      usb.controller.idPath = "pci-0000:0f:00.0";
    }

    SECTION("the subsystem-less PCI root does not match the bridge")
    {
      usb.controller.parent = &usb.pciBridge;
      usb.pciBridge.parent = &usb.pciRoot;
      usb.pciRoot.sysname = "pci0000:02";
    }

    SECTION("an interface-qualified path without an interface parent")
    {
      path = kUsbInterfacePath;
    }

    SECTION("missing product evidence")
    {
      usb.device.attributes.erase("idProduct");
    }

    SECTION("missing path")
    {
      path = {};
    }

    SECTION("no hardware parent")
    {
      usb.card.parent = nullptr;
    }

    CHECK_FALSE(readControlWithPath(usb.control, 2, path));
  }

  TEST_CASE("AlsaCardIdentity - a USB interface requires matching host and interface evidence")
  {
    auto usb = UsbCard{};
    usb.card.parent = &usb.interface;
    auto const* path = kUsbInterfacePath;

    SECTION("a platform path for a PCI host")
    {
      path = "platform-wrong-usb-0:2.4:1.0";
    }

    SECTION("a path for a distant PCI ancestor instead of the root hub's host")
    {
      usb.rootHub.parent = &usb.platformController;
      usb.platformController.parent = &usb.controller;
    }

    SECTION("a different interface in the path")
    {
      path = "pci-0000:0e:00.0-usb-0:2.4:1.1";
    }

    SECTION("an interface number that disagrees with the sysname")
    {
      usb.interface.attributes["bInterfaceNumber"] = "01";
    }

    CHECK_FALSE(readControlWithPath(usb.control, 2, path));
  }

  TEST_CASE("AlsaCardIdentity - a USB path qualifies through a PCI bridge")
  {
    auto usb = UsbCard{};
    usb.controller.parent = &usb.pciBridge;
    usb.controller.idPath = "pci-0000:0e:00.0";

    SECTION("the bridge is the topmost node")
    {
    }

    SECTION("the bridge reaches a subsystem-less PCI root")
    {
      usb.pciBridge.parent = &usb.pciRoot;
    }

    auto const identity = readControlWithPath(usb.control, 2, kUsbDevicePath);
    REQUIRE(identity);
    CHECK(identity->topology == kUsbDevicePath);
  }

  TEST_CASE("AlsaCardIdentity - a USB path rejects a PCI host with an enclosing bus")
  {
    auto usb = UsbCard{};
    usb.card.parent = &usb.interface;
    usb.controller.parent = &usb.pciBridge;
    usb.pciBridge.parent = &usb.pciRoot;
    usb.pciRoot.parent = &usb.enclosingBus;
    auto const* path = kUsbInterfacePath;

    SECTION("the host and control agree on the composite platform and PCI path")
    {
      usb.controller.idPath = "platform-soc-pcie-pci-0000:0e:00.0";
      path = "platform-soc-pcie-pci-0000:0e:00.0-usb-0:2.4:1.0";
    }

    SECTION("the control omits the platform and the host has no ID_PATH")
    {
    }

    SECTION("the control omits a non-platform enclosing bus")
    {
      usb.enclosingBus.subsystem = "amba";
    }

    CHECK_FALSE(readControlWithPath(usb.control, 2, path));
  }

  TEST_CASE("AlsaCardIdentity - identical evidence from two USB roots resolves only a sole claimant")
  {
    auto usb = UsbCard{};
    usb.card.parent = &usb.interface;
    usb.rootHub.attributes["speed"] = "480";
    auto const optFirst = readControlWithPath(usb.control, 2, kUsbInterfacePath);
    REQUIRE(optFirst);
    auto const first = AlsaPlaybackEndpoint{.card = 2, .device = 0, .pcmId = "USB Audio", .cardIdentity = *optFirst};
    auto const published = describeAlsaPlaybackEndpoints(std::array{first});
    REQUIRE(published.size() == 1U);
    auto const& savedId = published.front().id;

    // The second logical root can report the same plain ID_PATH (systemd #19406).
    usb.rootHub.sysname = "usb2";
    usb.rootHub.attributes["speed"] = "10000";
    usb.hub.sysname = "2-2";
    usb.device.sysname = "2-2.4";
    usb.interface.sysname = "2-2.4:1.0";
    usb.card.sysname = "card5";
    usb.control.sysname = "controlC5";
    auto const optSecond = readControlWithPath(usb.control, 5, kUsbInterfacePath);
    REQUIRE(optSecond);
    auto const second = AlsaPlaybackEndpoint{.card = 5, .device = 0, .pcmId = "USB Audio", .cardIdentity = *optSecond};

    SECTION("neither endpoint is selectable when both claim the ID")
    {
      auto const concurrent = std::array{first, second};
      CHECK(describeAlsaPlaybackEndpoints(concurrent).empty());
      CHECK_FALSE(resolveAlsaPlaybackDevice(savedId, concurrent));
    }

    SECTION("the saved ID resolves when only the second endpoint is present later")
    {
      auto const optPcm = resolveAlsaPlaybackDevice(savedId, std::array{second});
      REQUIRE(optPcm);
      CHECK(optPcm->address == "hw:5,0");
    }
  }

  TEST_CASE("AlsaCardIdentity - a USB path reported by either the card or its control qualifies the card")
  {
    auto usb = UsbCard{};

    SECTION("only the card reports the path")
    {
      usb.card.idPath = kUsbDevicePath;
    }

    SECTION("only the control reports the path")
    {
      usb.control.idPath = kUsbDevicePath;
    }

    SECTION("both report the same path")
    {
      usb.card.idPath = kUsbDevicePath;
      usb.control.idPath = kUsbDevicePath;
    }

    auto const identity = readAlsaControlIdentity(usb.control.handle, 2);
    REQUIRE(identity);
    CHECK(identity->topology == kUsbDevicePath);
  }

  TEST_CASE("AlsaCardIdentity - a control rejects contradictory or missing USB card evidence")
  {
    auto usb = UsbCard{};
    usb.control.idPath = kUsbDevicePath;

    SECTION("only the card's conflicting path agrees with ancestry")
    {
      usb.card.idPath = kUsbDevicePath;
      usb.control.idPath = kUsbInterfacePath;
    }

    SECTION("only the control's conflicting path agrees with ancestry")
    {
      usb.card.idPath = kUsbInterfacePath;
    }

    SECTION("neither reports a path")
    {
      usb.control.idPath = nullptr;
    }

    SECTION("the control's parent is a different numbered card")
    {
      usb.card.sysname = "card3";
    }

    SECTION("the control's parent is not in the sound subsystem")
    {
      usb.card.subsystem = "platform";
    }

    CHECK_FALSE(readAlsaControlIdentity(usb.control.handle, 2));
  }

  TEST_CASE("AlsaCardIdentity - OF and ACPI audio require a path matching the live platform device")
  {
    auto platformRoot = UdevNode{.sysname = "platform"};
    auto soc = UdevNode{.parent = &platformRoot, .subsystem = "platform", .sysname = "soc"};
    auto platform = UdevNode{.parent = &soc,
                             .subsystem = "platform",
                             .sysname = "fe00b840.hdmi",
                             .attributes = {{"modalias", "of:NhdmiT(null)Cbrcm,bcm2711-hdmi0"}}};
    auto card = UdevNode{.parent = &platform, .subsystem = "sound", .sysname = "card2"};
    auto control = UdevNode{.parent = &card, .subsystem = "sound", .sysname = "controlC2"};
    auto const nodes = std::array{&platformRoot, &soc, &platform, &card, &control};
    auto const script = UdevScript{nodes};
    constexpr auto kOfPath = "platform-fe00b840.hdmi";

    SECTION("OF path agrees even without the parent's ID_PATH property")
    {
      auto const identity = readControlWithPath(control, 2, kOfPath);
      REQUIRE(identity);
      CHECK(identity->topology == kOfPath);
      CHECK(identity->model == "of:NhdmiT(null)Cbrcm,bcm2711-hdmi0");
    }

    SECTION("ACPI path agrees with the live parent and its reported path")
    {
      constexpr auto kAcpiPath = "platform-10EC5651:00";
      platform.sysname = "10EC5651:00";
      platform.idPath = kAcpiPath;
      platform.attributes["modalias"] = "acpi:10EC5651:";
      auto const identity = readControlWithPath(control, 2, kAcpiPath);
      REQUIRE(identity);
      CHECK(identity->topology == kAcpiPath);
      CHECK(identity->model == "acpi:10EC5651:");
    }

    SECTION("wrong bus prefix with the right platform suffix")
    {
      CHECK_FALSE(readControlWithPath(control, 2, "pci-fe00b840.hdmi"));
    }

    SECTION("the same model at a different platform device")
    {
      platform.sysname = "fe00c840.hdmi";
      CHECK_FALSE(readControlWithPath(control, 2, kOfPath));
    }

    SECTION("the live parent reports a conflicting path")
    {
      platform.idPath = "platform-fe00c840.hdmi";
      CHECK_FALSE(readControlWithPath(control, 2, kOfPath));
    }

    SECTION("an enclosing non-platform bus cannot be dropped")
    {
      soc.subsystem = "amba";
      CHECK_FALSE(readControlWithPath(control, 2, kOfPath));
    }

    SECTION("no path is reported")
    {
      CHECK_FALSE(readControlWithPath(control, 2, nullptr));
    }
  }

  TEST_CASE("AlsaCardIdentity - a direct PCI card derives identity from its slot and model")
  {
    auto scan = NativeScan{};

    SECTION("no reported path is needed")
    {
      auto const identity = readControlWithPath(scan.control, 2, nullptr);
      REQUIRE(identity);
      CHECK(identity->topology == "pci-0000:00:1b.0");
      CHECK(identity->model == "pci:0x8086:0x8c20:0x1028:0x05a4");
    }

    SECTION("a reported path names a different slot")
    {
      CHECK_FALSE(readControlWithPath(scan.control, 2, "pci-0000:00:1f.0"));
    }

    SECTION("a missing path cannot hide an enclosing platform bus")
    {
      scan.pciRoot.parent = &scan.enclosingBus;
      CHECK_FALSE(readControlWithPath(scan.control, 2, nullptr));
      CHECK_FALSE(readControlWithPath(scan.control, 2, "pci-0000:00:1b.0"));
    }

    SECTION("PCI subsystem model evidence is missing")
    {
      scan.pci.attributes.erase("subsystem_device");
      CHECK_FALSE(readAlsaControlIdentity(scan.control.handle, 2));
    }
  }

  TEST_CASE("AlsaCardIdentity - a platform machine cannot borrow its PCI parent's identity")
  {
    auto pci = UdevNode{
      .subsystem = "pci",
      .sysname = "0000:00:1f.3",
      .attributes = {
        {"vendor", "0x8086"}, {"device", "0x7e28"}, {"subsystem_vendor", "0x1028"}, {"subsystem_device", "0x0b0c"}}};
    auto machine = UdevNode{
      .parent = &pci, .subsystem = "platform", .sysname = "sof_sdw", .attributes = {{"modalias", "platform:sof_sdw"}}};
    auto card = UdevNode{.parent = &machine, .subsystem = "sound", .sysname = "card2"};
    auto control = UdevNode{.parent = &card, .subsystem = "sound", .sysname = "controlC2"};
    auto const nodes = std::array{&pci, &machine, &card, &control};
    auto const script = UdevScript{nodes};

    CHECK_FALSE(readControlWithPath(control, 2, nullptr));
    CHECK_FALSE(readControlWithPath(control, 2, "pci-0000:00:1f.3-platform-sof_sdw"));
  }
} // namespace ao::audio::backend::detail::test
