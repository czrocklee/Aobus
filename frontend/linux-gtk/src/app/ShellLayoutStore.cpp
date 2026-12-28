// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/ShellLayoutStore.h"

#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/rt/ConfigStore.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>
#include <ao/uimodel/layout/document/LayoutYaml.h>
#include <ao/utility/AtomicFile.h>
#include <ao/utility/Path.h>
#include <ao/yaml/RymlAdapter.h>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::gtk
{
  namespace
  {
    Result<bool> presetExists(std::filesystem::path const& path)
    {
      auto ec = std::error_code{};
      auto const exists = std::filesystem::exists(path, ec);

      if (ec)
      {
        return makeError(
          Error::Code::IoError,
          std::format("Failed to inspect shell layout file '{}': {}", utility::pathToUtf8(path), ec.message()));
      }

      return exists;
    }

    Result<bool> presetDestinationExists(std::filesystem::path const& path, bool needsRecovery)
    {
      if (auto existsRes = presetExists(path); !needsRecovery || !existsRes || *existsRes)
      {
        return existsRes;
      }

      // A dangling link can start resolving when another preset is published.
      auto ec = std::error_code{};
      auto const entry = std::filesystem::symlink_status(path, ec);

      if (std::filesystem::is_symlink(entry))
      {
        return makeError(Error::Code::IoError,
                         std::format("Cannot restore a dangling symbolic link at '{}'", utility::pathToUtf8(path)));
      }

      if (entry.type() != std::filesystem::file_type::not_found)
      {
        return makeError(
          Error::Code::IoError,
          std::format("Failed to inspect shell layout file '{}': {}", utility::pathToUtf8(path), ec.message()));
      }

      return false;
    }

    Result<uimodel::LayoutDocument> readPreset(rt::ConfigStore& store,
                                               std::filesystem::path const& path,
                                               uimodel::LayoutDocumentLimits const& limits)
    {
      auto doc = uimodel::LayoutDocument{};
      auto const loadedRes = uimodel::loadLayout(store, kShellLayoutConfigGroup, doc);

      if (!loadedRes)
      {
        return std::unexpected{loadedRes.error()};
      }

      if (!*loadedRes)
      {
        return makeError(Error::Code::FormatRejected,
                         std::format("Shell layout file '{}' has no 'layout' group", utility::pathToUtf8(path)));
      }

      if (auto preparedRes = uimodel::prepareLayout(doc, limits); !preparedRes)
      {
        return std::unexpected{preparedRes.error()};
      }

      return doc;
    }

    Result<> removePresetFile(std::filesystem::path const& path)
    {
      auto ec = std::error_code{};
      std::filesystem::remove(path, ec);

      if (ec)
      {
        return makeError(
          Error::Code::IoError,
          std::format("Failed to remove shell layout file '{}': {}", utility::pathToUtf8(path), ec.message()));
      }

      return {};
    }

    struct PresetChange final
    {
      std::filesystem::path path;
      std::optional<std::string> optReplacement;
      std::optional<std::vector<char>> optOriginal;

      Error withPath(Error error) const
      {
        if (auto const destination = utility::pathToUtf8(path); !error.message.contains(destination))
        {
          error.message = std::format("{}: {}", destination, error.message);
        }

        return error;
      }

      Result<> prepareWrite(uimodel::LayoutDocument const& document,
                            bool exists,
                            uimodel::LayoutDocumentLimits const& limits)
      {
        auto store = rt::ConfigStore{path, rt::ConfigStore::OpenMode::ReadWrite, limits.maxFileBytes};

        if (exists)
        {
          if (auto previousRes = readPreset(store, path, limits); !previousRes)
          {
            return std::unexpected{std::move(previousRes.error())};
          }
        }

        auto bytesRes = store.serializeUpdate(kShellLayoutConfigGroup, document, uimodel::LayoutDocumentYamlSchema{});

        if (!bytesRes)
        {
          return std::unexpected{std::move(bytesRes.error())};
        }

        optReplacement = std::move(*bytesRes);
        return {};
      }

      Result<> publish() const
      {
        return optReplacement ? utility::writeAtomically(path, *optReplacement) : removePresetFile(path);
      }

      Result<> restore() const
      {
        return optOriginal ? utility::writeAtomically(path, std::string_view{*optOriginal}) : removePresetFile(path);
      }
    };

    Result<> restorePresets(std::span<PresetChange const> published, Error error)
    {
      for (auto const& change : published | std::views::reverse)
      {
        if (auto restoredRes = change.restore(); !restoredRes)
        {
          error.message +=
            std::format("\nFailed to restore '{}': {}", utility::pathToUtf8(change.path), restoredRes.error().message);
        }
      }

      return std::unexpected{std::move(error)};
    }

    Result<> publishPresets(std::span<PresetChange const> changes, std::function<Result<>()> const& saveSelection)
    {
      for (std::size_t i = 0; i < changes.size(); ++i)
      {
        if (auto publishedRes = changes[i].publish(); !publishedRes)
        {
          return restorePresets(changes.first(i), changes[i].withPath(std::move(publishedRes.error())));
        }
      }

      if (saveSelection)
      {
        if (auto savedRes = saveSelection(); !savedRes)
        {
          return restorePresets(changes, std::move(savedRes.error()));
        }
      }

      return {};
    }
  } // namespace

  ShellLayoutStore::ShellLayoutStore(std::filesystem::path layoutsDir, uimodel::LayoutDocumentLimits limits)
    : _layoutsDir{std::move(layoutsDir)}, _limits{limits}
  {
  }

  ShellLayoutStore::ShellLayoutStore(rt::ConfigStore::NoLocation /*noLocation*/, uimodel::LayoutDocumentLimits limits)
    : _limits{std::move(limits)}, _hasLocation{false}
  {
  }

  ShellLayoutStore::~ShellLayoutStore() = default;
  ShellLayoutStore::ShellLayoutStore(ShellLayoutStore&&) noexcept = default;
  ShellLayoutStore& ShellLayoutStore::operator=(ShellLayoutStore&&) noexcept = default;

  std::filesystem::path ShellLayoutStore::filePath(std::string_view presetId) const
  {
    AO_EXPECTS(!(presetId.empty() || presetId.contains('/') || presetId.contains('\\') || presetId.contains("..")),
               "Invalid preset ID: path traversal attempt or empty ID");

    return _layoutsDir / utility::pathFromUtf8(std::format("{}.yaml", presetId));
  }

  Result<bool> ShellLayoutStore::isNewerFile(std::filesystem::path const& path) const
  {
    auto store = rt::ConfigStore{path, rt::ConfigStore::OpenMode::ReadOnly, _limits.maxFileBytes};
    auto const presentRes = store.contains(kShellLayoutConfigGroup);

    if (!presentRes)
    {
      // Unparseable content is removable; unreadable or oversized files are not.
      if (presentRes.error().code == Error::Code::FormatRejected)
      {
        return false;
      }

      return std::unexpected{presentRes.error()};
    }

    if (!*presentRes)
    {
      return false;
    }

    // The bytes are loaded. ConfigStore checks the protected version before interpreting
    // the group's payload, so a rejected v1 payload must not prevent an explicit Reset.
    auto doc = uimodel::LayoutDocument{};
    std::ignore = uimodel::loadLayout(store, kShellLayoutConfigGroup, doc);
    return store.hasNewerGroup(kShellLayoutConfigGroup);
  }

  Result<std::optional<uimodel::LayoutDocument>> ShellLayoutStore::load(std::string_view presetId) const
  {
    if (!_hasLocation)
    {
      return std::nullopt;
    }

    auto const path = filePath(presetId);
    auto const existsRes = presetExists(path);

    if (!existsRes)
    {
      return std::unexpected{existsRes.error()};
    }

    if (!*existsRes)
    {
      return std::nullopt;
    }

    auto store = rt::ConfigStore{path, rt::ConfigStore::OpenMode::ReadOnly, _limits.maxFileBytes};
    return readPreset(store, path, _limits);
  }

  bool ShellLayoutStore::isNewer(std::string_view const presetId) const
  {
    if (!_hasLocation)
    {
      return false;
    }

    auto const path = filePath(presetId);
    auto ec = std::error_code{};
    return std::filesystem::exists(path, ec) && !ec && isNewerFile(path).value_or(false);
  }

  Result<> ShellLayoutStore::save(uimodel::LayoutDocument const& doc, std::string_view presetId)
  {
    return saveEdits({{presetId, &doc}}, {});
  }

  Result<> ShellLayoutStore::remove(std::string_view presetId)
  {
    return saveEdits({{presetId, nullptr}}, {});
  }

  Result<> ShellLayoutStore::checkRemoval(std::filesystem::path const& path) const
  {
    auto const newerRes = isNewerFile(path);

    if (!newerRes)
    {
      return std::unexpected{newerRes.error()};
    }

    if (*newerRes)
    {
      return makeError(Error::Code::NotSupported,
                       std::format("Shell layout file '{}' was saved by a newer version of Aobus; it is kept",
                                   utility::pathToUtf8(path)));
    }

    return {};
  }

  Result<> ShellLayoutStore::saveEdits(PresetEdits const& edits, std::function<Result<>()> const& saveSelection)
  {
    auto const needsRecovery = saveSelection || edits.size() > 1;
    auto changes = std::vector<PresetChange>{};
    changes.reserve(edits.size());

    for (auto const& [id, document] : edits)
    {
      if (document != nullptr)
      {
        if (auto preparedRes = uimodel::prepareLayout(*document, _limits); !preparedRes)
        {
          auto& error = preparedRes.error();
          error.message = std::format("Layout preset '{}': {}", id, error.message);
          return std::unexpected{std::move(error)};
        }
      }

      if (!_hasLocation)
      {
        continue;
      }

      auto const path = filePath(id);
      auto const existsRes = presetDestinationExists(path, needsRecovery);

      if (!existsRes)
      {
        return std::unexpected{existsRes.error()};
      }

      if (!*existsRes && document == nullptr)
      {
        if (!needsRecovery)
        {
          return removePresetFile(path);
        }

        continue;
      }

      auto& change = changes.emplace_back();
      change.path = path;

      auto readyRes = document != nullptr ? change.prepareWrite(*document, *existsRes, _limits) : checkRemoval(path);

      if (!readyRes)
      {
        return std::unexpected{change.withPath(std::move(readyRes.error()))};
      }

      if (*existsRes && needsRecovery)
      {
        auto bytesRes = yaml::readFileResult(path, _limits.maxFileBytes);

        if (!bytesRes)
        {
          return std::unexpected{bytesRes.error()};
        }

        change.optOriginal = std::move(*bytesRes);
      }
    }

    return publishPresets(changes, saveSelection);
  }
} // namespace ao::gtk
