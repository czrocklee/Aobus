// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "testing/FilesystemTestSupport.h"
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_test_macros.hpp>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

namespace ao::test
{
  namespace
  {
    bool isAccessDenied(std::error_code const& ec)
    {
      return ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted;
    }

    bool isSymlinkCreationUnavailable(std::error_code const& ec)
    {
      return isAccessDenied(ec) || ec == std::errc::function_not_supported || ec == std::errc::read_only_file_system;
    }

    bool isReadRestrictionEffective(std::filesystem::path const& path)
    {
      auto ec = std::error_code{};
      [[maybe_unused]] auto const iterator = std::filesystem::directory_iterator{path, ec};

      if (!ec)
      {
        return false;
      }

      if (isAccessDenied(ec))
      {
        return true;
      }

      throw std::system_error{ec, "failed to probe denied directory read access"};
    }

    bool isWriteRestrictionEffective(std::filesystem::path const& path)
    {
      auto const probeTemplate = (path / ".ao.access-probe.XXXXXX").string();
      auto probePath = std::vector<char>{probeTemplate.begin(), probeTemplate.end()};
      probePath.push_back('\0');

      if (auto const file = ::mkstemp(probePath.data()); file >= 0)
      {
        auto const closeResult = ::close(file);
        auto const closeError = errno;
        auto const unlinkResult = ::unlink(probePath.data());
        auto const unlinkError = errno;

        if (closeResult != 0)
        {
          throw std::system_error{closeError, std::generic_category(), "failed to close directory access probe"};
        }

        if (unlinkResult != 0)
        {
          throw std::system_error{unlinkError, std::generic_category(), "failed to remove directory access probe"};
        }

        return false;
      }

      if (errno == EACCES || errno == EPERM)
      {
        return true;
      }

      throw std::system_error{errno, std::generic_category(), "failed to probe denied directory write access"};
    }
  } // namespace

  bool hasPrivateManagedFileAccess(std::filesystem::path const& path)
  {
    auto ec = std::error_code{};
    auto const permissions = std::filesystem::status(path, ec).permissions();

    if (ec)
    {
      throw std::system_error{ec, "failed to inspect private file permissions"};
    }

    auto const ownerAccess = permissions & std::filesystem::perms::owner_all;
    auto const ownerReadWrite = std::filesystem::perms::owner_read | std::filesystem::perms::owner_write;
    auto const broadAccess = permissions & (std::filesystem::perms::group_all | std::filesystem::perms::others_all);
    return ownerAccess == ownerReadWrite && broadAccess == std::filesystem::perms::none;
  }

  bool supportsSparseFiles(std::filesystem::path const& directory)
  {
    // POSIX has no portable volume flag for this, so extend a probe file without
    // writing to it and see whether the volume allocated the extension.
    constexpr auto kProbeBytes = std::int64_t{16} * 1024 * 1024;
    // st_blocks counts units of this size by definition.
    constexpr std::int64_t kStatBlockBytes = 512;
    auto const probeTemplate = (directory / ".ao.sparse-probe.XXXXXX").string();
    auto probePath = std::vector<char>{probeTemplate.begin(), probeTemplate.end()};
    probePath.push_back('\0');
    auto const file = ::mkstemp(probePath.data());

    if (file < 0)
    {
      throw std::system_error{errno, std::generic_category(), "failed to create sparse-file probe"};
    }

    using FileStatus = struct stat;
    auto status = FileStatus{};
    auto const measured = ::ftruncate(file, kProbeBytes) == 0 && ::fstat(file, &status) == 0;
    auto const measureError = errno;
    auto const closeResult = ::close(file);
    auto const closeError = errno;
    auto const unlinkResult = ::unlink(probePath.data());
    auto const unlinkError = errno;

    if (!measured)
    {
      throw std::system_error{measureError, std::generic_category(), "failed to extend sparse-file probe"};
    }

    if (closeResult != 0)
    {
      throw std::system_error{closeError, std::generic_category(), "failed to close sparse-file probe"};
    }

    if (unlinkResult != 0)
    {
      throw std::system_error{unlinkError, std::generic_category(), "failed to remove sparse-file probe"};
    }

    return static_cast<std::int64_t>(status.st_blocks) * kStatBlockBytes < kProbeBytes / 2;
  }

  SymlinkFixture::SymlinkFixture(std::filesystem::path target, std::filesystem::path link, SymlinkType const type)
    : _link{std::move(link)}
  {
    auto ec = std::error_code{};

    if (type == SymlinkType::Directory)
    {
      std::filesystem::create_directory_symlink(target, _link, ec);
    }
    else
    {
      std::filesystem::create_symlink(target, _link, ec);
    }

    if (!ec)
    {
      _created = true;
      return;
    }

    if (isSymlinkCreationUnavailable(ec))
    {
      SKIP("symlink fixture is unavailable: " << ec.message());
    }

    throw std::system_error{ec, "failed to create symlink fixture"};
  }

  SymlinkFixture::~SymlinkFixture() noexcept
  {
    if (!_created)
    {
      return;
    }

    auto ec = std::error_code{};
    std::filesystem::remove(_link, ec);

    if (ec)
    {
      // NOLINTNEXTLINE(modernize-use-std-print): C I/O cannot throw from this noexcept cleanup path.
      std::fprintf(stderr, "Aobus test symlink cleanup failed (error %d)\n", ec.value());
    }
  }

  utility::ScopedRegistration denyFileAccess(std::filesystem::path const& path)
  {
    REQUIRE(std::ifstream{path});
    auto const original = std::filesystem::status(path).permissions();
    auto restore = utility::ScopedRegistration{[path, original]
                                               {
                                                 auto ec = std::error_code{};
                                                 std::filesystem::permissions(path, original, ec);
                                               }};
    std::filesystem::permissions(path, std::filesystem::perms::none);

    if (std::ifstream{path})
    {
      SKIP("The current process can bypass file access restrictions");
    }

    return restore;
  }

  struct ScopedDirectoryAccessGuard::Impl final
  {
    Impl(std::filesystem::path inputPath, DeniedDirectoryAccess inputAccess)
      : path{std::move(inputPath)}
    {
      auto ec = std::error_code{};
      originalPermissions = std::filesystem::status(path, ec).permissions();

      if (ec)
      {
        throw std::system_error{ec, "failed to inspect directory permissions"};
      }

      auto deniedPermissions = std::filesystem::perms::none;

      switch (inputAccess)
      {
        case DeniedDirectoryAccess::Read: break;
        case DeniedDirectoryAccess::List: deniedPermissions = std::filesystem::perms::owner_exec; break;
        case DeniedDirectoryAccess::Write:
          deniedPermissions = std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec;
          break;
      }

      std::filesystem::permissions(path, deniedPermissions, std::filesystem::perm_options::replace, ec);

      if (ec)
      {
        throw std::system_error{ec, "failed to deny directory access"};
      }

      applied = true;

      try
      {
        restrictionEffective = inputAccess == DeniedDirectoryAccess::Write ? isWriteRestrictionEffective(path)
                                                                           : isReadRestrictionEffective(path);
      }
      catch (...)
      {
        restore();
        throw;
      }
    }

    Impl(Impl const&) = delete;
    Impl& operator=(Impl const&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    ~Impl() noexcept { restore(); }

    void restore() noexcept
    {
      if (!applied)
      {
        return;
      }

      auto ec = std::error_code{};
      std::filesystem::permissions(path, originalPermissions, std::filesystem::perm_options::replace, ec);
      applied = false;

      if (ec)
      {
        // NOLINTNEXTLINE(modernize-use-std-print): C I/O cannot throw from this noexcept cleanup path.
        std::fprintf(stderr, "Aobus test directory permission restore failed (error %d)\n", ec.value());
      }
    }

    std::filesystem::path path;
    std::filesystem::perms originalPermissions = std::filesystem::perms::unknown;
    bool applied = false;
    bool restrictionEffective = false;
  };

  ScopedDirectoryAccessGuard::ScopedDirectoryAccessGuard(std::filesystem::path path, DeniedDirectoryAccess access)
    : _implPtr{std::make_unique<Impl>(std::move(path), access)}
  {
  }

  ScopedDirectoryAccessGuard::~ScopedDirectoryAccessGuard() noexcept = default;

  bool ScopedDirectoryAccessGuard::isEffective() const noexcept
  {
    return _implPtr->restrictionEffective;
  }
} // namespace ao::test
