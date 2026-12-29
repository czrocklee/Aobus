// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "library/LockFile.h"
#include <ao/Error.h>

#include <filesystem>
#include <string_view>

namespace ao::library::detail
{
  /// Shared probes exclude writers but not each other. RequireExisting returns
  /// NotFound without creating the writer lock file.
  Result<LockFile> lockWriterFile(std::filesystem::path const& databasePath,
                                  LockFile::Mode mode,
                                  LockFile::Creation creation = LockFile::Creation::CreateIfMissing);

  /// The exclusive lock that admits one writer process to a database at a time.
  class WriterSessionLease final
  {
  public:
    static constexpr std::string_view kFileName = ".aobus-writer.lock";

    /// Fails as `Conflict` while another writer session holds the lease.
    static Result<WriterSessionLease> acquire(std::filesystem::path const& databasePath);

  private:
    explicit WriterSessionLease(LockFile lock) noexcept;

    LockFile _lock;
  };
} // namespace ao::library::detail
