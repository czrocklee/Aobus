// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "frontend/cli/src/OutputInitPosix.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <iostream>

namespace ao::cli
{
  bool tryInitializeOutput()
  {
    // A library lock can otherwise reuse a closed standard descriptor. Read-only
    // placeholders keep output writes failing without failing empty queries.
    for (int fd = STDIN_FILENO; fd <= STDERR_FILENO; ++fd)
    {
      if (::fcntl(fd, F_GETFD) >= 0) // NOLINT(cppcoreguidelines-pro-type-vararg)
      {
        continue;
      }

      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
      if (errno != EBADF || ::open("/dev/null", O_RDONLY | O_CLOEXEC) != fd)
      {
        std::cerr << "failed to reserve standard descriptors\n";
        return false;
      }
    }

    // Surface broken pipes and file size limits as write errors, including after a commit.
    if (std::signal(SIGPIPE, SIG_IGN) == SIG_ERR || std::signal(SIGXFSZ, SIG_IGN) == SIG_ERR)
    {
      std::cerr << "failed to configure output signals\n";
      return false;
    }

    return true;
  }
} // namespace ao::cli
