// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/rt/ConfigStore.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string_view>

namespace ao::uimodel
{
  struct LayoutDocument;
}

namespace ao::gtk
{
  inline constexpr auto kShellLayoutConfigGroup = std::string_view{"layout"};

  /**
   * @brief Persistence for customized shell layouts.
   *
   * Exclusively owns the layouts/ directory next to the global config.
   * One file per preset: layouts/<presetId>.yaml. Absence of a file means
   * "not customized" — callers fall back to the built-in preset.
   * Existing rejected files are preserved instead of being rewritten.
   */
  class ShellLayoutStore final
  {
  public:
    explicit ShellLayoutStore(std::filesystem::path layoutsDir,
                              uimodel::LayoutDocumentLimits limits = uimodel::LayoutDocumentLimits{});

    /**
     * @brief A store for a session with no configuration directory to own.
     *
     * Every preset reads as not customized and every write keeps nothing, so
     * the shell runs on its built-in presets. Without this the empty directory
     * would resolve preset files relative to whatever directory the process was
     * launched from, which is a worse answer than keeping nothing.
     */
    explicit ShellLayoutStore(rt::ConfigStore::NoLocation /*noLocation*/,
                              uimodel::LayoutDocumentLimits limits = uimodel::LayoutDocumentLimits{});
    ~ShellLayoutStore();

    ShellLayoutStore(ShellLayoutStore const&) = delete;
    ShellLayoutStore& operator=(ShellLayoutStore const&) = delete;
    ShellLayoutStore(ShellLayoutStore&&) noexcept;
    ShellLayoutStore& operator=(ShellLayoutStore&&) noexcept;

    Result<std::optional<uimodel::LayoutDocument>> load(std::string_view presetId) const;
    /// Whether a newer version of Aobus saved the preset, which `load` then rejects; false when it cannot tell.
    bool isNewer(std::string_view presetId) const;
    /// Save and remove fail as `NotSupported`, changing nothing, for a preset a newer version saved.
    /// Remove also keeps a preset whose bytes it cannot read, and returns that failure.
    /// A single save or removal replaces or unlinks a dangling symbolic link without following it.
    Result<> save(uimodel::LayoutDocument const& doc, std::string_view presetId);
    Result<> remove(std::string_view presetId);

    /// A null document removes the override. Keys and documents are borrowed until saveEdits returns.
    using PresetEdits = std::map<std::string_view, uimodel::LayoutDocument const*>;

    /// Requires a single writer. Calls saveSelection synchronously after publishing all overrides
    /// unless the callback is empty. Multiple edits or a callback require recoverable destinations
    /// and reject dangling links. On a returned error, restore prior bytes or absence and report
    /// failed restorations. Recovery does not preserve links or metadata or cover process crashes.
    Result<> saveEdits(PresetEdits const& edits, std::function<Result<>()> const& saveSelection);

    uimodel::LayoutDocumentLimits const& limits() const noexcept { return _limits; }

  private:
    std::filesystem::path filePath(std::string_view presetId) const;
    /// Fails when the file's bytes cannot be read.
    Result<bool> isNewerFile(std::filesystem::path const& path) const;
    Result<> checkRemoval(std::filesystem::path const& path) const;

    std::filesystem::path _layoutsDir;
    uimodel::LayoutDocumentLimits _limits;
    bool _hasLocation = true;
  };
} // namespace ao::gtk
