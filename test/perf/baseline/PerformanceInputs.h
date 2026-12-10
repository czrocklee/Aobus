// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <filesystem>
#include <string_view>

namespace ao::rt::test
{
  // Records argv[0], which locates the runfiles of a `bazel run` launch. A
  // launch through `./ao measure performance` sets the runfiles environment
  // instead.
  void setProgramPath(char const* argv0);

  // Resolves a workspace-relative data dependency of //test:ao_perf_baseline.
  std::filesystem::path performanceInputPath(std::string_view workspaceRelativePath);
} // namespace ao::rt::test
