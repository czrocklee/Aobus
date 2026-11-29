// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "detail/AlsaPcmLookup.h"
#include <ao/Error.h>
#include <ao/audio/Backend.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/PcmFormat.h>
#include <ao/audio/Property.h>
#include <ao/audio/SignalFormat.h>

#include <memory>
#include <optional>

namespace ao::audio
{
  class RenderTarget;
  struct Device;
}

namespace ao::audio::backend::detail
{
  class AlsaGraphPublisher;
  class AlsaMixerSession;
}

namespace ao::audio::backend
{
  /**
   * @brief Audio backend using ALSA in exclusive (hardware) mode.
   */
  class AlsaExclusiveBackend final : public Backend
  {
  public:
    explicit AlsaExclusiveBackend(Device const& device, ProfileId const& profile);
    explicit AlsaExclusiveBackend(Device const& device,
                                  ProfileId const& profile,
                                  detail::AlsaGraphPublisher graphPublisher);
    /// The injected session is mandatory and retains its mixer-open factory borrow.
    AlsaExclusiveBackend(Device const& device,
                         ProfileId const& profile,
                         detail::AlsaGraphPublisher graphPublisher,
                         std::unique_ptr<detail::AlsaMixerSession> mixerPtr);
    AlsaExclusiveBackend(Device const& device,
                         ProfileId const& profile,
                         detail::AlsaGraphPublisher graphPublisher,
                         std::unique_ptr<detail::AlsaMixerSession> mixerPtr,
                         detail::AlsaPcmLookup pcmLookup);
    ~AlsaExclusiveBackend() override;

    AlsaExclusiveBackend(AlsaExclusiveBackend const&) = delete;
    AlsaExclusiveBackend& operator=(AlsaExclusiveBackend const&) = delete;
    AlsaExclusiveBackend(AlsaExclusiveBackend&&) = delete;
    AlsaExclusiveBackend& operator=(AlsaExclusiveBackend&&) = delete;

    std::optional<PcmFormat> prewarmFormatHint(SignalFormat const& sourceFormat) const noexcept override;
    bool canReuseFormat(PcmFormat const& currentFormat, PcmFormat const& nextFormat) const noexcept override;

    BackendOpenResult open(SignalFormat const& sourceFormat, RenderTarget& target) override;
    void start() override;
    void pause() override;
    void resume() override;
    void flush() override;
    void stop() override;
    void close() override;

    BackendId backendId() const override;
    ProfileId profileId() const override;

    Result<> setProperty(PropertyId id, PropertyValue const& value) override;
    Result<PropertyValue> property(PropertyId id) const override;
    PropertyInfo queryProperty(PropertyId id) const noexcept override;

  private:
    struct Impl;
    std::unique_ptr<Impl> _implPtr;
  };
} // namespace ao::audio::backend
