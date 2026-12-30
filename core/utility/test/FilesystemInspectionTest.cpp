// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/utility/FilesystemInspection.h>

#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>

#include <catch2/catch_test_macros.hpp>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <filesystem>
#include <fstream>
#ifdef _WIN32
#include <memory>
#include <string>
#endif

namespace ao::utility::test
{
  TEST_CASE("FilesystemInspection - missing directories are allowed but a file cannot be an ancestor")
  {
    auto const temp = ao::test::TempDir{};
    auto const path = temp.path() / "entry";
    CHECK(ao::test::requireValue(inspectFileType(path)) == std::filesystem::file_type::not_found);
    CHECK(ao::test::requireValue(inspectReferentType(path)) == std::filesystem::file_type::not_found);
    CHECK(validateDirectoryPath(path / "child"));
    CHECK(std::filesystem::is_empty(temp.path()));

    REQUIRE(std::ofstream{path});
    CHECK(ao::test::requireValue(inspectFileType(path)) == std::filesystem::file_type::regular);
    CHECK(ao::test::requireValue(inspectReferentType(path)) == std::filesystem::file_type::regular);
    auto const directoryRes = validateDirectoryPath(path / "child");
    REQUIRE_FALSE(directoryRes);
    CHECK(directoryRes.error().code == Error::Code::IoError);

    auto const emptyRes = validateDirectoryPath({});
    REQUIRE_FALSE(emptyRes);
    CHECK(emptyRes.error().code == Error::Code::InvalidInput);
  }

  TEST_CASE("FilesystemInspection - an embedded NUL cannot redirect inspection to a regular file")
  {
    auto const temp = ao::test::TempDir{};
    auto path = temp.path() / "file";
    REQUIRE(std::ofstream{path}.put('x'));
    path += std::filesystem::path::value_type{};
    path += "suffix";

    auto const referentRes = inspectReferentType(path);
    REQUIRE_FALSE(referentRes);
    CHECK(referentRes.error().code == Error::Code::InvalidInput);
    auto const typeRes = inspectFileType(path);
    REQUIRE_FALSE(typeRes);
    CHECK(typeRes.error().code == Error::Code::InvalidInput);
    auto const sizeRes = readableFileSize(path);
    REQUIRE_FALSE(sizeRes);
    CHECK(sizeRes.error().code == Error::Code::InvalidInput);
    auto const directoryRes = validateDirectoryPath(path);
    REQUIRE_FALSE(directoryRes);
    CHECK(directoryRes.error().code == Error::Code::InvalidInput);
  }

#ifndef _WIN32
  TEST_CASE("FilesystemInspection - a parent component must resolve before creating a missing suffix")
  {
    auto const temp = ao::test::TempDir{};
    auto const child = temp.path() / "child";
    auto const path = child / ".." / "new";
    auto const res = validateDirectoryPath(path);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(std::filesystem::is_empty(temp.path()));

    REQUIRE(std::filesystem::create_directory(child));
    CHECK(validateDirectoryPath(path));
    CHECK_FALSE(std::filesystem::exists(temp.path() / "new"));
  }
#endif

  TEST_CASE("FilesystemInspection - directory validation follows links and rejects dangling ancestors")
  {
    auto const temp = ao::test::TempDir{};
    auto const target = temp.path() / "target";
    auto const alias = temp.path() / "alias";
    REQUIRE(std::filesystem::create_directory(target));
#ifdef _WIN32
    auto const link = ao::test::JunctionFixture{target, alias};
#else
    auto const link = ao::test::SymlinkFixture{target, alias, ao::test::SymlinkType::Directory};
#endif
    CHECK(ao::test::requireValue(inspectFileType(alias)) == std::filesystem::file_type::directory);
    CHECK(ao::test::requireValue(inspectReferentType(alias)) == std::filesystem::file_type::directory);
    CHECK(validateDirectoryPath(alias / "missing" / "child"));
    REQUIRE(std::filesystem::remove(target));
    CHECK(ao::test::requireValue(inspectReferentType(alias)) == std::filesystem::file_type::not_found);
    auto const typeRes = inspectFileType(alias);
    REQUIRE_FALSE(typeRes);
    CHECK(typeRes.error().code == Error::Code::IoError);
    auto const directoryRes = validateDirectoryPath(alias / "missing" / "child");
    REQUIRE_FALSE(directoryRes);
    CHECK(directoryRes.error().code == Error::Code::IoError);
  }

  TEST_CASE("readableFileSize - reports the byte count including zero")
  {
    auto const temp = ao::test::TempDir{};
    auto const path = temp.path() / "file";
    REQUIRE(std::ofstream{path});
    CHECK(ao::test::requireValue(readableFileSize(path)) == 0);
    REQUIRE(std::ofstream{path}.put('a').put('b'));
    CHECK(ao::test::requireValue(readableFileSize(path)) == 2);
    REQUIRE(std::filesystem::remove(path));
    auto const removedRes = readableFileSize(path);
    REQUIRE_FALSE(removedRes);
    CHECK(removedRes.error().code == Error::Code::IoError);
  }

#ifdef _WIN32
  TEST_CASE("FilesystemInspection - an invalid Windows name is not a missing referent")
  {
    auto const temp = ao::test::TempDir{};
    auto const res = inspectReferentType(temp.path() / "bad|name");
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
  }

  TEST_CASE("FilesystemInspection - a lone surrogate cannot mask a Windows path diagnostic")
  {
    auto const path = std::filesystem::path{std::wstring(1, static_cast<wchar_t>(0xD800))};
    CHECK(quoteDiagnosticPath(path) == "\"<unrepresentable path>\"");
  }

  TEST_CASE("readableFileSize - Windows inspection shares delete access with a replacement")
  {
    auto const temp = ao::test::TempDir{};
    auto const path = temp.path() / "file";
    REQUIRE(std::ofstream{path}.put('x'));
    auto* const handle = ::CreateFileW(path.c_str(),
                                       DELETE,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr,
                                       OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL,
                                       nullptr);
    REQUIRE(handle != INVALID_HANDLE_VALUE);
    auto const replacementPtr = std::unique_ptr<void, decltype(&::CloseHandle)>{handle, &::CloseHandle};
    CHECK(ao::test::requireValue(readableFileSize(path)) == 1);
  }
#else
  TEST_CASE("readableFileSize - a known size does not imply read access")
  {
    auto const temp = ao::test::TempDir{};
    auto const path = temp.path() / "file";
    REQUIRE(std::ofstream{path});
    auto const restore = ao::test::denyFileAccess(path);
    REQUIRE(std::filesystem::file_size(path) == 0);

    auto const sizeRes = readableFileSize(path);
    REQUIRE_FALSE(sizeRes);
    CHECK(sizeRes.error().code == Error::Code::IoError);
  }
#endif
} // namespace ao::utility::test
