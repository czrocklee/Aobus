// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "linux-gtk/test/app/ShellLayoutStoreTestSupport.h"

#include "linux-gtk/app/ShellLayoutStore.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>

#include <sys/resource.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>

namespace ao::gtk::test
{
  std::filesystem::file_time_type backdateWriteTime(std::filesystem::path const& path)
  {
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) - std::chrono::hours{24});
    return std::filesystem::last_write_time(path);
  }

  std::int32_t runLayoutPublicationProbe()
  {
    auto const dir = ao::test::TempDir{};
    auto const classic = dir.path() / "classic.yaml";
    auto const modern = dir.path() / "modern.yaml";
    auto const originalClassic = std::string{"# keep formatting\nlayout: {version: 1, root: {type: box}}\n"};
    auto const originalModern = std::string{"layout: {version: 1, root: {type: box, id: modern}}\n"};
    std::ofstream{classic} << originalClassic;
    std::ofstream{modern} << originalModern;
    auto const classicTime = backdateWriteTime(classic);
    auto const modernTime = backdateWriteTime(modern);
    auto store = ShellLayoutStore{dir.path()};
    auto small = uimodel::LayoutDocument{};
    small.root.type = "spacer";
    auto large = small;
    large.root.id = std::string(2048, 'x');

    // Let Classic publish and roll back, but force EFBIG while writing Modern's temporary file.
    auto originalLimit = ::rlimit{};

    if (::getrlimit(RLIMIT_FSIZE, &originalLimit) != 0)
    {
      return 1;
    }

    auto const limit = ::rlimit{.rlim_cur = 1024, .rlim_max = originalLimit.rlim_max};

    if (std::signal(SIGXFSZ, SIG_IGN) == SIG_ERR || ::setrlimit(RLIMIT_FSIZE, &limit) != 0)
    {
      std::println("Failed to limit file writes: {}", std::strerror(errno));
      return 1;
    }

    bool selected = false;
    auto const savedRes = store.saveEdits({{"classic", &small}, {"modern", &large}},
                                          [&] -> Result<>
                                          {
                                            selected = true;
                                            return {};
                                          });

    if (::setrlimit(RLIMIT_FSIZE, &originalLimit) != 0 || savedRes || savedRes.error().code != Error::Code::IoError)
    {
      return 1;
    }

    std::println("{}", savedRes.error().message);
    std::println("EFBIG={}", savedRes.error().message.contains(std::strerror(EFBIG)));
    std::println("classic rewritten={}", std::filesystem::last_write_time(classic) != classicTime);
    std::println("classic restored={}", ao::test::readFile(classic) == originalClassic);
    std::println("modern rewritten={}", std::filesystem::last_write_time(modern) != modernTime);
    std::println("modern unchanged={}", ao::test::readFile(modern) == originalModern);
    std::println("selection called={}", selected);
    return 0;
  }
} // namespace ao::gtk::test
