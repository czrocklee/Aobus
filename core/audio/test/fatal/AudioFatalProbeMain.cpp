// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/test/fatal/AudioFatalProbeProtocol.h"
#include "audio/test/fatal/AudioFatalProbeScenario.h"
#include "testing/ProbeProcess.h"

#include <chrono>
#ifdef _WIN32
#include <cstdio>
#endif
#include <print>
#include <string_view>

namespace
{
  constexpr auto kProbeTimeout = std::chrono::seconds{15};

  bool tryVerifyProbe(ao::audio::test::AudioFatalProbeExpectation const& expectation,
                      ao::test::ProbeProcessResult const& result)
  {
    return result.hasPlatformAbort() && result.standardError.contains("AOBUS_FATAL") &&
           result.standardError.contains(expectation.category) && result.standardError.contains(expectation.context) &&
           result.standardError.contains("source=");
  }
} // namespace

int main(int argc, char* argv[])
{
  if (argc == 3 && std::string_view{argv[1]} == "--aobus-probe-child")
  {
    ao::test::reportProbeChildStarted();
    ao::test::suppressProbeChildCrashDump();
    return ao::audio::test::runAudioFatalProbeScenario(argv[2]);
  }

  if (argc != 1)
  {
    std::println(stderr, "Usage: ao_audio_fatal_probe [--aobus-probe-child <scenario>]");
    return 2;
  }

  auto const executablePath = ao::test::currentProbeExecutablePath();

  if (executablePath.empty())
  {
    std::println(stderr, "ao_audio_fatal_probe could not resolve its executable path");
    return 1;
  }

  for (auto const& expectation : ao::audio::test::audioFatalProbeExpectations())
  {
    auto const result = ao::test::runProbeProcess(executablePath, expectation.scenario, kProbeTimeout);

    if (!tryVerifyProbe(expectation, result))
    {
      std::println(stderr,
                   "ao_audio_fatal_probe scenario '{}' failed: started={} timed-out={} exited={} "
                   "exit-code={} signaled={} signal={} launch-error={}\nstdout:\n{}\nstderr:\n{}",
                   expectation.scenario,
                   result.started,
                   result.timedOut,
                   result.exited,
                   result.exitCode,
                   result.signaled,
                   result.signalNumber,
                   result.launchError,
                   result.standardOutput,
                   result.standardError);
      return 1;
    }
  }

  return 0;
}
