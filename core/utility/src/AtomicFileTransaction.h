// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace ao::utility::detail
{
  enum class AtomicReplacementMode : std::uint8_t
  {
    Durable,
    VisibilityOnly,
  };

  template<typename Operations>
  Result<std::filesystem::path> atomicReplacementPath(Operations const& operations,
                                                      std::filesystem::path const& targetPath)
  {
    // Native path APIs are null-terminated even when filesystem::path isn't.
    if (targetPath.native().contains(std::filesystem::path::value_type{}))
    {
      return makeFailure(Error::Code::IoError, "Atomic file target contains an embedded null");
    }

    return operations.normalizeTargetPath(targetPath);
  }

  /**
   * Runs the platform-independent atomic replacement state machine.
   *
   * Operations and its temporary-file result are private implementation seams.
   * The temporary-file destructor owns best-effort cleanup until replaceTarget
   * succeeds, which keeps every pre-replacement return on one RAII path.
   */
  template<typename Operations>
  Result<> runAtomicReplacement(Operations& operations,
                                std::filesystem::path const& targetPath,
                                std::string_view data,
                                AtomicReplacementMode const mode)
  {
    auto normalizedTargetRes = atomicReplacementPath(operations, targetPath);

    if (!normalizedTargetRes)
    {
      return makeFailure(normalizedTargetRes.error());
    }

    auto const& normalizedTarget = *normalizedTargetRes;
    auto const parentPath = normalizedTarget.parent_path();

    if (auto const res = operations.createParentDirectories(parentPath); !res)
    {
      return res;
    }

    auto temporaryFileRes = operations.createPrivateTemporaryFile(parentPath);

    if (!temporaryFileRes)
    {
      return makeFailure(temporaryFileRes.error());
    }

    auto& temporaryFile = *temporaryFileRes;

    if (auto const res = temporaryFile.writeAll(data); !res)
    {
      return res;
    }

    if (mode == AtomicReplacementMode::Durable)
    {
      if (auto const res = temporaryFile.synchronizeData(); !res)
      {
        return res;
      }
    }

    if (auto const res = temporaryFile.closeForReplacement(); !res)
    {
      return res;
    }

    if (auto const res = temporaryFile.replaceTarget(normalizedTarget, mode); !res)
    {
      return res;
    }

    if (mode == AtomicReplacementMode::Durable)
    {
      static_assert(noexcept(operations.synchronizeParentDirectoryBestEffort(parentPath)));
      operations.synchronizeParentDirectoryBestEffort(parentPath);
    }

    return {};
  }
} // namespace ao::utility::detail
