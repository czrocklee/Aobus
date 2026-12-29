// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/ConfigStore.h>

#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/rt/Log.h>
#include <ao/utility/AtomicFile.h>
#include <ao/utility/Path.h>
#include <ao/yaml/RymlAdapter.h>
#include <ao/yaml/Serialization.h>

#include <ryml.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace ao::rt
{
  namespace
  {
    // A 64-node layout path uses a node map and children sequence per level. Allow
    // the config, template and property/list wrappers without unbounding YAML emission.
    constexpr ryml::id_type kMaxConfigYamlDepth = 132;

    bool isWithinEmissionDepth(ryml::ConstNodeRef node, ryml::id_type depth)
    {
      if (depth > kMaxConfigYamlDepth)
      {
        return false;
      }

      for (auto child = node.first_child(); child.readable(); child = child.next_sibling())
      {
        if (child.is_container() && !isWithinEmissionDepth(child, depth + 1))
        {
          return false;
        }
      }

      return true;
    }
  } // namespace

  ConfigStore::ConfigStore(std::filesystem::path filePath, OpenMode mode, std::optional<std::size_t> optMaxFileBytes)
    : _filePath{std::move(filePath)}
    , _yamlErrorState{utility::pathToUtf8(_filePath)}
    , _mode{mode}
    , _optMaxFileBytes{optMaxFileBytes}
  {
  }

  ConfigStore::ConfigStore(NoLocation /*noLocation*/)
    : _yamlErrorState{"<no configuration location>"}, _hasLocation{false}
  {
  }

  bool ConfigStore::hasNewerGroup(std::string_view const group) const
  {
    return std::ranges::contains(_newerGroups, group);
  }

  void ConfigStore::preserveGroup(std::string_view const group)
  {
    if (!std::ranges::contains(_preservedGroups, group))
    {
      _preservedGroups.emplace_back(group);
    }
  }

  Result<> ConfigStore::checkGroupReplacement(std::string_view const group) const
  {
    if (std::ranges::contains(_preservedGroups, group))
    {
      return makeFailure(Error::Code::InvalidState,
                         "Config group '{}' could not be restored; it is kept unchanged",
                         yaml::boundedErrorContext(group));
    }

    return {};
  }

  Result<bool> ConfigStore::contains(std::string_view const group)
  {
    if (auto const loadedRes = ensureLoaded(); !loadedRes)
    {
      return makeFailure(loadedRes.error());
    }

    return _root.rootref()[yaml::toCsubstr(group)].readable();
  }

  Result<> ConfigStore::removeGroup(std::string_view const group)
  {
    auto candidateRes = prepareWriteCandidate();

    if (!candidateRes)
    {
      return makeFailure(candidateRes.error());
    }

    if (hasNewerGroup(group))
    {
      return makeFailure(Error::Code::NotSupported,
                         "Config group '{}' was written by a newer version of Aobus; it is kept unchanged",
                         yaml::boundedErrorContext(group));
    }

    auto candidate = std::move(*candidateRes);
    auto const groupName = yaml::toCsubstr(group);

    if (auto root = candidate.rootref(); root[groupName].readable())
    {
      root.remove_child(groupName);

      if (auto res = commitCandidate(std::move(candidate)); !res)
      {
        return res;
      }
    }

    std::erase(_preservedGroups, group);
    return {};
  }

  Result<> ConfigStore::refuseNewerGroup(std::string_view const group, std::uint32_t const currentVersion)
  {
    auto const child = _root.rootref()[yaml::toCsubstr(group)];

    if (!child.readable() || !child.is_map())
    {
      return {};
    }

    // A missing or malformed version is the schema's to reject.
    auto const versionRes = yaml::requireScalar<std::uint32_t>(child, "version", "protected config group");

    if (!versionRes || *versionRes <= currentVersion)
    {
      return {};
    }

    if (!hasNewerGroup(group))
    {
      _newerGroups.emplace_back(group);
    }

    return makeFailure(Error::Code::NotSupported,
                       "Config group '{}' has version {}, which a newer version of Aobus wrote (this build "
                       "writes version {}); it is kept unchanged",
                       yaml::boundedErrorContext(group),
                       *versionRes,
                       currentVersion);
  }

  std::unexpected<Error> ConfigStore::groupFailure(Error const& error,
                                                   std::string_view operation,
                                                   std::string_view group)
  {
    return makeFailure(error,
                       "Failed to {} config group '{}': {}",
                       operation,
                       yaml::boundedErrorContext(group),
                       yaml::boundedErrorContext(error.message));
  }

  Result<> ConfigStore::ensureLoaded()
  {
    if (_loaded)
    {
      return {};
    }

    if (!_hasLocation)
    {
      // Nothing was ever written anywhere, so an empty document is the honest
      // answer: every group reads as absent and callers take their defaults.
      _root.set_map(0);
      _loaded = true;
      return {};
    }

    auto fileEc = std::error_code{};
    auto const fileExists = std::filesystem::exists(_filePath, fileEc);

    if (fileEc)
    {
      return makeFailure(Error::Code::IoError,
                         "Failed to inspect config file '{}': {}",
                         utility::pathToUtf8(_filePath),
                         fileEc.message());
    }

    if (!fileExists)
    {
      if (_mode == OpenMode::ReadOnly)
      {
        return makeFailure(Error::Code::NotFound, "Config file not found: {}", utility::pathToUtf8(_filePath));
      }

      _root.set_map(0);
      _loaded = true;
      return {};
    }

    auto bufferRes = yaml::readFileResult(_filePath, _optMaxFileBytes);

    if (!bufferRes)
    {
      return makeFailure(bufferRes.error());
    }

    auto inputBuffer = std::move(*bufferRes);
    auto root = ryml::Tree{yaml::callbacks()};

    if (auto const parsedRes = yaml::parseInPlace(root, inputBuffer, _yamlErrorState); !parsedRes)
    {
      return makeFailure(parsedRes.error(),
                         "Failed to parse config file '{}': {}",
                         utility::pathToUtf8(_filePath),
                         parsedRes.error().message);
    }

    if (!root.is_map(0))
    {
      return makeFailure(Error::Code::FormatRejected,
                         "Config file '{}' does not contain a top-level mapping",
                         utility::pathToUtf8(_filePath));
    }

    constexpr auto kNoFixedGroups = std::array<std::string_view, 0>{};

    if (auto const res =
          yaml::validateMapKeys(root.rootref(), kNoFixedGroups, "config document", yaml::UnknownKeyPolicy::Allow);
        !res)
    {
      return makeFailure(res.error(), "Config file '{}': {}", utility::pathToUtf8(_filePath), res.error().message);
    }

    _inputBuffer = std::move(inputBuffer);
    _root = std::move(root);
    _loaded = true;
    return {};
  }

  Result<ryml::Tree> ConfigStore::prepareWriteCandidate()
  {
    AO_EXPECTS(_mode != OpenMode::ReadOnly, "write called on ReadOnly ConfigStore");

    if (auto const loadedRes = ensureLoaded(); !loadedRes)
    {
      return makeFailure(loadedRes.error());
    }

    AO_INVARIANT(_root.is_map(0), "Successful ConfigStore initialization must establish a top-level mapping");

    // The complete-tree snapshot isolates serialization failures until atomic replacement succeeds.
    return _root;
  }

  Result<std::string> ConfigStore::serializeCandidate(ryml::Tree const& candidate) const
  {
    // The candidate includes retained groups outside the writer's schema. Reject an
    // over-depth tree before RapidYAML would invoke its fatal tree-error callback.
    if (!isWithinEmissionDepth(candidate.rootref(), 0))
    {
      return makeFailure(Error::Code::ValueTooLarge,
                         "Config file '{}' exceeds the YAML depth limit of {}",
                         utility::pathToUtf8(_filePath),
                         kMaxConfigYamlDepth);
    }

    auto yaml = ryml::emitrs_yaml<std::string>(candidate, ryml::EmitOptions{}.max_depth(kMaxConfigYamlDepth));

    if (_optMaxFileBytes && yaml.size() > *_optMaxFileBytes)
    {
      return makeFailure(Error::Code::ValueTooLarge,
                         "Serialized config file '{}' is {} bytes; maximum allowed is {}",
                         utility::pathToUtf8(_filePath),
                         yaml.size(),
                         *_optMaxFileBytes);
    }

    return yaml;
  }

  Result<> ConfigStore::commitCandidate(ryml::Tree&& candidate)
  {
    static_assert(std::is_nothrow_move_assignable_v<ryml::Tree>);

    if (!_hasLocation)
    {
      // Keep the write in memory so the rest of the session reads back what it
      // just set, and report success: this store promised no file, so failing
      // every checkpoint would report a fault that does not exist.
      _root = std::move(candidate);
      return {};
    }

    APP_LOG_INFO("Saving config to: {}", utility::pathToUtf8(_filePath));
    auto const bytesRes = serializeCandidate(candidate);

    if (!bytesRes)
    {
      return makeFailure(bytesRes.error());
    }

    if (auto const writtenRes = utility::writeAtomically(_filePath, *bytesRes); !writtenRes)
    {
      return writtenRes;
    }

    _root = std::move(candidate);
    return {};
  }
} // namespace ao::rt
