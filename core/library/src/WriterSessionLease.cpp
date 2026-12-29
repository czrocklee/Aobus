// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "library/WriterSessionLease.h"

#include "library/LockFile.h"
#include <ao/Error.h>
#include <ao/utility/FilesystemInspection.h>
#include <ao/utility/Path.h>

#include <expected>
#include <filesystem>
#include <format>
#include <utility>

namespace ao::library::detail
{
  Result<LockFile> lockWriterFile(std::filesystem::path const& databasePath,
                                  LockFile::Mode const mode,
                                  LockFile::Creation const creation)
  {
    auto lockRes =
      LockFile::acquire(databasePath / utility::pathFromUtf8(WriterSessionLease::kFileName), mode, creation);

    if (!lockRes && lockRes.error().code == Error::Code::ResourceBusy)
    {
      return makeError(Error::Code::Conflict,
                       std::format("Library already has a writable process or an initialization in progress: {}",
                                   utility::quoteDiagnosticPath(databasePath)));
    }

    return lockRes;
  }

  Result<WriterSessionLease> WriterSessionLease::acquire(std::filesystem::path const& databasePath)
  {
    auto lockRes = lockWriterFile(databasePath, LockFile::Mode::Exclusive);

    if (!lockRes)
    {
      return std::unexpected{std::move(lockRes.error())};
    }

    return WriterSessionLease{std::move(*lockRes)};
  }

  WriterSessionLease::WriterSessionLease(LockFile lock) noexcept
    : _lock{std::move(lock)}
  {
  }
} // namespace ao::library::detail
