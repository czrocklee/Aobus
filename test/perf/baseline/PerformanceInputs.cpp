// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "test/perf/baseline/PerformanceInputs.h"

#include <rules_cc/cc/runfiles/runfiles.h>

#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ao::rt::test
{
  namespace
  {
    std::string& programPath()
    {
      static auto path = std::string{};
      return path;
    }
  } // namespace

  void setProgramPath(char const* argv0)
  {
    programPath() = argv0 == nullptr ? "" : argv0;
  }

  std::filesystem::path performanceInputPath(std::string_view workspaceRelativePath)
  {
    using rules_cc::cc::runfiles::Runfiles;
    auto error = std::string{};
    auto const runfilesPtr =
      std::unique_ptr<Runfiles>{Runfiles::Create(programPath(), BAZEL_CURRENT_REPOSITORY, &error)};

    if (!runfilesPtr)
    {
      throw std::runtime_error{"Cannot locate ao_perf_baseline runfiles: " + error};
    }

    return std::filesystem::path{runfilesPtr->Rlocation("_main/" + std::string{workspaceRelativePath})};
  }
} // namespace ao::rt::test
