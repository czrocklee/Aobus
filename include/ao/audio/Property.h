// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#pragma once

#include <cstdint>
#include <optional>
#include <variant>

namespace ao::audio
{
  enum class PropertyId : std::uint8_t
  {
    Volume,
    Muted,
  };

  using PropertyValue = std::variant<float, bool>;

  struct PropertyInfo final
  {
    bool canRead = false;
    bool canWrite = false;
    bool isAvailable = false;
    bool emitsChangeNotifications = false;

    /// For Volume, indicates the volume write/read is handled by a hardware mixer;
    /// for other properties, defaults to false.
    bool isHardwareAssisted = false;

    constexpr bool operator==(PropertyInfo const&) const noexcept = default;
  };

  /**
   * @brief Backend-published snapshot for a runtime property change.
   *
   * The changed property's value is optional so a backend can still publish a
   * capability refresh when the concrete value is unavailable. info describes
   * the property identified by id.
   */
  struct PropertySnapshot final
  {
    PropertyId id{};
    std::optional<PropertyValue> optValue;
    PropertyInfo info;
  };

  template<typename T, PropertyId Id>
  struct TypedProperty final
  {
    using ValueType = T;
    static constexpr PropertyId kId = Id;
  };

  namespace props
  {
    inline constexpr auto kVolume = TypedProperty<float, PropertyId::Volume>{};
    inline constexpr auto kMuted = TypedProperty<bool, PropertyId::Muted>{};
  }
} // namespace ao::audio
