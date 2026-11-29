// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "backend/detail/AlsaDeviceDiscovery.h"

#include "backend/detail/AlsaPcmLookup.h"
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/utility/Raii.h>
#include <ao/utility/Sha256.h>

extern "C"
{
#include <alsa/asoundlib.h>
#include <libudev.h>
}

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ao::audio::backend::detail
{
  namespace
  {
    constexpr std::string_view kAlsaPortIdPrefix = "alsa:port:v1:";

    std::string_view view(char const* const text)
    {
      return text != nullptr ? std::string_view{text} : std::string_view{};
    }

    std::string_view sysattr(::udev_device& device, char const* const name)
    {
      return view(::udev_device_get_sysattr_value(&device, name));
    }

    bool isHexId(std::string_view const value, std::size_t const digits)
    {
      return value.size() == digits &&
             std::ranges::all_of(
               value, [](char const ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); });
    }

    // path_id collapses consecutive devices on the same bus to a single segment.
    std::pair<::udev_device*, ::udev_device*> busBoundary(::udev_device& first, std::string_view const bus)
    {
      auto* last = &first;
      auto* parent = ::udev_device_get_parent(last);

      while (parent != nullptr && view(::udev_device_get_subsystem(parent)) == bus)
      {
        last = parent;
        parent = ::udev_device_get_parent(last);
      }

      return {last, parent};
    }

    bool hasPlatformRoot(::udev_device& first)
    {
      auto* const top = busBoundary(first, "platform").second;
      return top == nullptr ||
             (::udev_device_get_subsystem(top) == nullptr && view(::udev_device_get_sysname(top)) == "platform" &&
              ::udev_device_get_parent(top) == nullptr);
    }

    std::string pciSlotPath(::udev_device& pci)
    {
      auto const slot = view(::udev_device_get_sysname(&pci));

      if (slot.empty())
      {
        return {};
      }

      auto [bridge, parent] = busBoundary(pci, "pci");

      if (parent != nullptr && ::udev_device_get_subsystem(parent) == nullptr)
      {
        // libudev can expose /devices/.../pciDDDD:BB as a subsystem-less node.
        if (auto const bdf = view(::udev_device_get_sysname(bridge));
            view(::udev_device_get_sysname(parent)) != std::format("pci{}", bdf.substr(0, bdf.rfind(':'))))
        {
          return {};
        }

        parent = ::udev_device_get_parent(parent);
      }

      // An enclosing bus is part of the route. Never truncate it to a PCI slot.
      return parent == nullptr ? std::format("pci-{}", slot) : std::string{};
    }

    bool matchesUsbPort(::udev_device& device, std::string_view const path, std::string_view const interfaceSuffix)
    {
      // The same USB port numbers occur on different controllers. Follow the
      // hub chain to its actual host; a more distant PCI ancestor is not evidence.
      auto* root = &device;
      auto* host = ::udev_device_get_parent(root);

      while (host != nullptr && view(::udev_device_get_subsystem(host)) == "usb" &&
             view(::udev_device_get_devtype(host)) == "usb_device")
      {
        root = host;
        host = ::udev_device_get_parent(root);
      }

      auto const ports = sysattr(device, "devpath");

      if (root == &device || sysattr(*root, "devpath") != "0" || host == nullptr || ports.empty())
      {
        return false;
      }

      auto const hostPath = view(::udev_device_get_property_value(host, "ID_PATH"));

      if (view(::udev_device_get_subsystem(host)) == "pci")
      {
        auto const derived = pciSlotPath(*host);
        return !derived.empty() && (hostPath.empty() || hostPath == derived) &&
               path == std::format("{}-usb-0:{}{}", derived, ports, interfaceSuffix);
      }

      return !hostPath.empty() && path == std::format("{}-usb-0:{}{}", hostPath, ports, interfaceSuffix);
    }

    std::optional<AlsaCardIdentity> usbCardIdentity(::udev_device& device,
                                                    std::string_view const path,
                                                    std::string_view const interfaceNumber)
    {
      auto const vendor = sysattr(device, "idVendor");
      auto const product = sysattr(device, "idProduct");

      if (!isHexId(vendor, 4U) || !isHexId(product, 4U))
      {
        return std::nullopt;
      }

      return AlsaCardIdentity{.topology = std::string{path},
                              .model = std::format("usb:{}:{}", vendor, product),
                              .usbInterface = std::string{interfaceNumber},
                              .reportedSerial = std::string{sysattr(device, "serial")}};
    }

    std::optional<AlsaCardIdentity> usbInterfaceIdentity(::udev_device& interface, std::string_view const path)
    {
      auto* const device = ::udev_device_get_parent(&interface);
      auto const sysname = view(::udev_device_get_sysname(&interface));
      auto const colon = sysname.find(':');
      auto const dot = sysname.rfind('.');

      if (device == nullptr || view(::udev_device_get_devtype(device)) != "usb_device" ||
          colon == std::string_view::npos || dot == std::string_view::npos || dot <= colon ||
          sysname.substr(0, colon) != view(::udev_device_get_sysname(device)) ||
          !matchesUsbPort(*device, path, sysname.substr(colon)))
      {
        return std::nullopt;
      }

      // The kernel names the interface in decimal; bInterfaceNumber is hexadecimal.
      auto const number = sysattr(interface, "bInterfaceNumber");
      auto const suffix = sysname.substr(dot + 1U);
      std::uint32_t index = 0;
      auto const [end, error] = std::from_chars(suffix.data(), suffix.data() + suffix.size(), index);

      if (error != std::errc{} || end != suffix.data() + suffix.size() || !isHexId(number, 2U) ||
          number != std::format("{:02x}", index))
      {
        return std::nullopt;
      }

      return usbCardIdentity(*device, path, number);
    }

    std::optional<AlsaCardIdentity> pciCardIdentity(::udev_device& pci, std::string_view const path)
    {
      auto const topology = pciSlotPath(pci);
      auto const vendor = sysattr(pci, "vendor");
      auto const device = sysattr(pci, "device");
      auto const subVendor = sysattr(pci, "subsystem_vendor");
      auto const subDevice = sysattr(pci, "subsystem_device");

      if (topology.empty() || (!path.empty() && path != topology) || vendor.empty() || device.empty() ||
          subVendor.empty() || subDevice.empty())
      {
        return std::nullopt;
      }

      return AlsaCardIdentity{
        .topology = topology, .model = std::format("pci:{}:{}:{}:{}", vendor, device, subVendor, subDevice)};
    }

    void noteIssue(std::vector<std::string>* const issues,
                   std::string_view const location,
                   std::string_view const reason)
    {
      if (issues != nullptr)
      {
        issues->push_back(std::format("{}: {}", location, reason));
      }
    }

    std::expected<AlsaCardIdentity, std::string_view> readCardIdentity(::udev& context, std::int32_t const card)
    {
      auto const controlName = std::format("controlC{}", card);
      auto const controlPtr = utility::makeUniquePtr<::udev_device_unref>(
        ::udev_device_new_from_subsystem_sysname(&context, "sound", controlName.c_str()));

      if (!controlPtr)
      {
        return std::unexpected{"udev sound control not found"};
      }

      return readAlsaControlIdentity(*controlPtr, card);
    }

    std::vector<AlsaPlaybackEndpoint> scanAlsaPlaybackEndpoints(std::vector<std::string>* const issues = nullptr)
    {
      auto const contextPtr = utility::makeUniquePtr<::udev_unref>(::udev_new());

      if (!contextPtr)
      {
        noteIssue(issues, "udev", "cannot create device context");
        return {};
      }

      auto endpoints = std::vector<AlsaPlaybackEndpoint>{};
      ::snd_ctl_card_info_t* cardInfo = nullptr;
      ::snd_pcm_info_t* pcmInfo = nullptr;
      snd_ctl_card_info_alloca(&cardInfo);
      snd_pcm_info_alloca(&pcmInfo);

      int card = -1;
      std::int32_t cardStatus = 0;

      while ((cardStatus = ::snd_card_next(&card)) == 0 && card >= 0)
      {
        auto const control = std::format("hw:{}", card);
        ::snd_ctl_t* rawCtl = nullptr;

        if (auto const status = ::snd_ctl_open(&rawCtl, control.c_str(), SND_CTL_READONLY); status < 0)
        {
          noteIssue(issues, control, ::snd_strerror(status));
          continue;
        }

        auto const ctlPtr = utility::makeUniquePtr<::snd_ctl_close>(rawCtl);

        if (::snd_ctl_type(ctlPtr.get()) != SND_CTL_TYPE_HW || ::snd_ctl_card_info(ctlPtr.get(), cardInfo) < 0 ||
            ::snd_ctl_card_info_get_card(cardInfo) != card)
        {
          noteIssue(issues, control, "control does not verify the requested hardware card");
          continue;
        }

        auto const displayName = view(::snd_ctl_card_info_get_name(cardInfo));
        auto const identity = readCardIdentity(*contextPtr, card);

        if (!identity)
        {
          noteIssue(issues, control, identity.error());
          continue;
        }

        // Query playback on the same open control after reading the udev data.
        // If the card was disconnected, the old handle cannot query its replacement.
        int device = -1;
        auto pcmStatus = ::snd_ctl_pcm_next_device(ctlPtr.get(), &device);

        if (pcmStatus == 0 && device < 0)
        {
          noteIssue(issues, control, "no PCM devices");
        }

        while (pcmStatus == 0 && device >= 0)
        {
          ::snd_pcm_info_set_device(pcmInfo, static_cast<std::uint32_t>(device));
          ::snd_pcm_info_set_subdevice(pcmInfo, 0U);
          ::snd_pcm_info_set_stream(pcmInfo, SND_PCM_STREAM_PLAYBACK);

          if (auto const status = ::snd_ctl_pcm_info(ctlPtr.get(), pcmInfo); status == 0)
          {
            endpoints.push_back({.card = card,
                                 .device = device,
                                 .displayName = std::string{displayName},
                                 .pcmId = std::string{view(::snd_pcm_info_get_id(pcmInfo))},
                                 .cardIdentity = *identity});
          }
          else if (issues != nullptr)
          {
            issues->push_back(std::format("{},{}: playback PCM info: {} ({}){}",
                                          control,
                                          device,
                                          ::snd_strerror(status),
                                          status,
                                          status == -ENOENT ? "; may be capture-only" : ""));
          }

          pcmStatus = ::snd_ctl_pcm_next_device(ctlPtr.get(), &device);
        }

        if (pcmStatus < 0)
        {
          noteIssue(issues, control, "cannot enumerate remaining PCM devices");
        }
      }

      if (cardStatus < 0)
      {
        noteIssue(issues, "ALSA", "cannot enumerate remaining cards");
      }

      return endpoints;
    }

    std::optional<DeviceId> playbackId(AlsaPlaybackEndpoint const& endpoint)
    {
      if (endpoint.card < 0 || endpoint.device < 0 || endpoint.pcmId.empty())
      {
        return std::nullopt;
      }

      auto const& [topology, model, usbInterface, serial] = endpoint.cardIdentity;
      // Frame each variable-length field. A serial supplements the port key;
      // even two units reporting the same nonempty serial may be indistinguishable.
      auto const fields = std::to_array<std::string_view>({topology, model, usbInterface, serial, endpoint.pcmId});
      auto key = std::string{};

      for (auto const field : fields)
      {
        std::format_to(std::back_inserter(key), "{}:{}", field.size(), field);
      }

      std::format_to(std::back_inserter(key), "{}", endpoint.device);
      auto const digest = utility::computeSha256(std::as_bytes(std::span<char const>{key}));
      return DeviceId{std::format("{}{}", kAlsaPortIdPrefix, utility::sha256Hex(digest))};
    }

    std::string pcmAddress(AlsaPlaybackEndpoint const& endpoint)
    {
      return std::format("hw:{},{}", endpoint.card, endpoint.device);
    }

    std::optional<AlsaCardIdentity> platformCardIdentity(::udev_device& platform,
                                                         std::string_view const path,
                                                         std::string_view const model)
    {
      auto const name = view(::udev_device_get_sysname(&platform));
      auto const parentPath = view(::udev_device_get_property_value(&platform, "ID_PATH"));

      // Verify the single platform segment against the live device and its enclosing bus.
      if (name.empty() || path != std::format("platform-{}", name) || (!parentPath.empty() && parentPath != path) ||
          !hasPlatformRoot(platform))
      {
        return std::nullopt;
      }

      return AlsaCardIdentity{.topology = std::string{path}, .model = std::string{model}};
    }

    std::optional<AlsaCardIdentity> readAlsaCardIdentity(::udev_device& cardDevice, std::string_view const path)
    {
      auto* const parent = ::udev_device_get_parent(&cardDevice);

      if (parent == nullptr)
      {
        return std::nullopt;
      }

      if (auto* const usb = ::udev_device_get_parent_with_subsystem_devtype(&cardDevice, "usb", nullptr);
          usb != nullptr)
      {
        auto const type = view(::udev_device_get_devtype(usb));

        if (type == "usb_interface")
        {
          return usbInterfaceIdentity(*usb, path);
        }

        if (type == "usb_device" && usb == parent && matchesUsbPort(*usb, path, {}))
        {
          return usbCardIdentity(*usb, path, {});
        }

        return std::nullopt;
      }

      auto const bus = view(::udev_device_get_subsystem(parent));

      if (bus == "pci")
      {
        return pciCardIdentity(*parent, path);
      }

      if (bus != "platform")
      {
        return std::nullopt;
      }

      auto const model = sysattr(*parent, "modalias");

      if (!model.starts_with("of:") && !model.starts_with("acpi:"))
      {
        return std::nullopt;
      }

      return platformCardIdentity(*parent, path, model);
    }
  } // namespace

  std::expected<AlsaCardIdentity, std::string_view> readAlsaControlIdentity(::udev_device& control,
                                                                            std::int32_t const card)
  {
    auto* const cardDevice = ::udev_device_get_parent(&control);

    if (cardDevice == nullptr || view(::udev_device_get_subsystem(cardDevice)) != "sound" ||
        view(::udev_device_get_sysname(cardDevice)) != std::format("card{}", card))
    {
      return std::unexpected{"udev control does not belong to the requested sound card"};
    }

    auto const cardPath = view(::udev_device_get_property_value(cardDevice, "ID_PATH"));
    auto const controlPath = view(::udev_device_get_property_value(&control, "ID_PATH"));

    if (!cardPath.empty() && !controlPath.empty() && cardPath != controlPath)
    {
      return std::unexpected{"card and control report conflicting udev paths"};
    }

    auto const path = cardPath.empty() ? controlPath : cardPath;

    if (auto optIdentity = readAlsaCardIdentity(*cardDevice, path); optIdentity)
    {
      return std::move(*optIdentity);
    }

    return std::unexpected{path.empty() ? "no udev path or independently verifiable card identity"
                                        : "cannot verify the reported path and hardware model"};
  }

  std::vector<Device> describeAlsaPlaybackEndpoints(std::span<AlsaPlaybackEndpoint const> const endpoints,
                                                    std::vector<std::string>* const issues)
  {
    auto counts = std::unordered_map<DeviceId, std::size_t>{};
    auto devices = std::vector<Device>{};

    for (auto const& endpoint : endpoints)
    {
      if (auto optId = playbackId(endpoint); optId)
      {
        auto const hwAddress = pcmAddress(endpoint);
        ++counts[*optId];
        devices.push_back({.id = std::move(*optId),
                           .displayName = endpoint.displayName.empty() ? hwAddress : endpoint.displayName,
                           .description = hwAddress,
                           .isDefault = false,
                           .backendId = kBackendAlsa});
      }
      else if (issues != nullptr)
      {
        noteIssue(issues, pcmAddress(endpoint), "missing hardware address or driver PCM id");
      }
    }

    std::erase_if(devices,
                  [&](Device const& device)
                  {
                    if (counts.at(device.id) == 1U)
                    {
                      return false;
                    }

                    noteIssue(issues, device.description, "multiple playback endpoints have this identity");
                    return true;
                  });
    return devices;
  }

  std::optional<AlsaResolvedPcm> resolveAlsaPlaybackDevice(DeviceId const& id,
                                                           std::span<AlsaPlaybackEndpoint const> const endpoints)
  {
    auto optPcm = std::optional<AlsaResolvedPcm>{};

    for (auto const& endpoint : endpoints)
    {
      if (playbackId(endpoint) == id)
      {
        if (optPcm)
        {
          return std::nullopt;
        }

        optPcm = AlsaResolvedPcm{.address = pcmAddress(endpoint), .displayName = endpoint.displayName};
      }
    }

    return optPcm;
  }

  std::vector<Device> enumerateAlsaPlaybackDevices()
  {
    return describeAlsaPlaybackEndpoints(scanAlsaPlaybackEndpoints());
  }

  AlsaDiscoveryReport inspectAlsaPlaybackDevices()
  {
    auto report = AlsaDiscoveryReport{};
    auto const endpoints = scanAlsaPlaybackEndpoints(&report.issues);
    report.devices = describeAlsaPlaybackEndpoints(endpoints, &report.issues);
    return report;
  }

  std::optional<AlsaResolvedPcm> resolveAlsaPlaybackDevice(DeviceId const& id)
  {
    if (!id.raw().starts_with(kAlsaPortIdPrefix))
    {
      return std::nullopt;
    }

    return resolveAlsaPlaybackDevice(id, scanAlsaPlaybackEndpoints());
  }
} // namespace ao::audio::backend::detail
