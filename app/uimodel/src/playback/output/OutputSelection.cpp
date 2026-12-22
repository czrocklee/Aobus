// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/uimodel/playback/output/OutputSelection.h>

#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/OutputCatalog.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/rt/PlaybackState.h>

#include <algorithm>
#include <optional>

namespace ao::uimodel
{
  namespace
  {
    audio::OutputCatalogEntry const* findOutputBackend(rt::OutputState const& output,
                                                       audio::BackendId const& backendId) noexcept
    {
      auto const it = std::ranges::find_if(output.availableBackends,
                                           [&backendId](audio::OutputCatalogEntry const& backend)
                                           { return backend.descriptor.id == backendId; });
      return it == output.availableBackends.end() ? nullptr : &*it;
    }

    bool canRestoreWithPublishedBackend(audio::OutputDeviceSelection const& selection,
                                        audio::OutputCatalogEntry const& backend) noexcept
    {
      if (!std::ranges::contains(
            backend.descriptor.supportedProfiles, selection.profileId, &audio::ProfileDescriptor::id))
      {
        return false;
      }

      if (!selection.deviceId.empty())
      {
        return true;
      }

      return std::ranges::any_of(
        backend.devices,
        [&selection](audio::Device const& device)
        { return device.id.empty() && device.isDefault && rt::supportsOutputProfile(device, selection.profileId); });
    }
  } // namespace

  bool canRestoreOutputDeviceSelection(audio::OutputDeviceSelection const& selection,
                                       rt::OutputState const& output) noexcept
  {
    if (selection.backendId.empty() || selection.profileId.empty())
    {
      return false;
    }

    auto const* const backend = findOutputBackend(output, selection.backendId);

    if (backend == nullptr)
    {
      return !selection.deviceId.empty();
    }

    return canRestoreWithPublishedBackend(selection, *backend);
  }

  std::optional<audio::OutputDeviceSelection> resolveOutputDeviceSelectionToRestore(
    audio::OutputDeviceSelection const& preferred,
    audio::OutputDeviceSelection const& fallback,
    rt::OutputState const& output)
  {
    // A complete concrete preference is binding, even if its backend or profile is unavailable.
    // PipeWire also has a stable empty-ID shared route; discovery need not have published it yet.
    bool const hasConcretePreference =
      !preferred.deviceId.empty() && !preferred.backendId.empty() && !preferred.profileId.empty();
    bool const followsPipeWireDefault = preferred.backendId == audio::kBackendPipeWire && preferred.deviceId.empty() &&
                                        preferred.profileId == audio::kProfileShared;

    if (hasConcretePreference || followsPipeWireDefault || canRestoreOutputDeviceSelection(preferred, output))
    {
      return preferred;
    }

    return canRestoreOutputDeviceSelection(fallback, output) ? std::optional<audio::OutputDeviceSelection>{fallback}
                                                             : std::nullopt;
  }
} // namespace ao::uimodel
