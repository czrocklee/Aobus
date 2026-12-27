// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lmdb/testing/LmdbProbeScratch.h"
#include "runtime/test/fatal/RuntimeFatalProbeProtocol.h"
#include "testing/ProbeProcess.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <new>
#include <string>
#include <string_view>

namespace ao::rt::test
{
  namespace
  {
    ao::test::ProbeProcessResult runScenario(std::string_view scenario)
    {
      constexpr auto kTimeout = std::chrono::seconds{15};
      auto const executablePath = ao::test::currentProbeExecutablePath();
      REQUIRE_FALSE(executablePath.empty());
      auto const scratch = ao::test::LmdbProbeScratch{};
      auto argument = std::string{scenario};
      argument.append(":").append(scratch.path().filename().string());
      return ao::test::runProbeProcess(executablePath, argument, kTimeout);
    }

    ao::test::ProbeProcessResult requireFatalScenario(std::string_view scenario)
    {
      INFO("probe: " << scenario);
      auto const expectations = runtimeFatalProbeExpectations();
      auto const it = std::ranges::find(expectations, scenario, &RuntimeFatalProbeExpectation::scenario);
      REQUIRE(it != expectations.end());
      auto const& expectation = *it;
      auto const result = runScenario(scenario);
      REQUIRE(result.started);
      CHECK(result.launchError.empty());
      CHECK_FALSE(result.timedOut);
      CHECK(result.hasFatalTermination());
      CHECK(result.hasPlatformAbort());
      CHECK(result.standardError.contains("AOBUS_FATAL"));
      CHECK(result.standardError.contains("category=" + std::string{expectation.category}));

      if (!expectation.condition.empty())
      {
        CHECK(result.standardError.contains("condition=" + std::string{expectation.condition}));
      }

      CHECK(result.standardError.contains(expectation.context));
      CHECK(result.standardError.contains(expectation.source));
      CHECK(result.standardError.contains(expectation.function));

      if (!expectation.marker.empty())
      {
        CHECK(result.standardError.contains(expectation.marker));
      }

      if (!expectation.secondMarker.empty())
      {
        CHECK(result.standardError.contains(expectation.secondMarker));
      }

      return result;
    }

    void requireFatalResourceReaderAllocationFailure(std::string_view scenario)
    {
      auto const result = requireFatalScenario(scenario);
      CHECK(result.standardError.contains("resource byte cache read: " + std::string{std::bad_alloc{}.what()}));
      CHECK_FALSE(result.standardError.contains("probe-resource-waiter-delivered"));
    }

    void requireCleanScenario(std::string_view scenario)
    {
      INFO("probe: " << scenario);
      REQUIRE(std::ranges::contains(runtimeCleanProbeScenarios(), scenario));
      auto const result = runScenario(scenario);
      REQUIRE(result.hasSuccessfulExit());
      CHECK_FALSE(result.standardError.contains("AOBUS_FATAL"));
    }
  } // namespace

  TEST_CASE("Runtime fatal roots - every registered probe scenario has its own case")
  {
    // Each registered scenario runs from its own case below, so a new registry
    // entry needs a matching case and an updated count here.
#ifdef _WIN32
    constexpr std::size_t kFatalScenarioCount = 51;
#else
    constexpr std::size_t kFatalScenarioCount = 49;
#endif
    CHECK(runtimeFatalProbeExpectations().size() == kFatalScenarioCount);
    CHECK(runtimeCleanProbeScenarios().size() == 2);
  }

  TEST_CASE("Runtime fatal roots - preparing a replacement requires clearing the prepared-next request")
  {
    auto const result = requireFatalScenario("duplicate-prepared-next");
    CHECK_FALSE(result.standardError.contains("PreparedNextContract"));
  }

  TEST_CASE("Runtime fatal roots - YAML export rejects a missing cover resource")
  {
    requireFatalScenario("yaml-export-missing-cover-resource");
  }

  TEST_CASE("Runtime fatal roots - snapshot row projection rejects a Track without its manifest")
  {
    requireFatalScenario("snapshot-missing-manifest");
  }

  TEST_CASE("Runtime fatal roots - snapshot file size rejects a Track without its manifest")
  {
    requireFatalScenario("snapshot-file-size-missing-manifest");
  }

  TEST_CASE("Runtime fatal roots - snapshot modification time rejects a Track without its manifest")
  {
    requireFatalScenario("snapshot-modified-time-missing-manifest");
  }

  TEST_CASE("Runtime fatal roots - snapshot ordinal lookup rejects a missing carrier member")
  {
    requireFatalScenario("snapshot-missing-carrier-member");
  }

  TEST_CASE("Runtime fatal roots - snapshot ordinal lookup rejects a whole-file carrier member")
  {
    requireFatalScenario("snapshot-whole-file-member");
  }

  TEST_CASE("Runtime fatal roots - projection source-order mismatch aborts instead of publishing a reset")
  {
    requireFatalScenario("projection-source-order-mismatch");
  }

  TEST_CASE("Runtime fatal roots - library publication admission exceptions abort")
  {
    requireFatalScenario("library-publication-admission-exception");
  }

  TEST_CASE("Runtime fatal roots - library replica exceptions abort")
  {
    requireFatalScenario("library-publication-replica-exception");
  }

  TEST_CASE("Runtime fatal roots - library observer exceptions abort")
  {
    requireFatalScenario("library-publication-observer-exception");
  }

  TEST_CASE("Runtime fatal roots - library completion exceptions abort")
  {
    requireFatalScenario("library-publication-completion-exception");
  }

  TEST_CASE("Runtime fatal roots - library completion acknowledgment must match publication")
  {
    requireFatalScenario("library-publication-completion-ack-invariant");
  }

  TEST_CASE("Runtime fatal roots - nested library delivery cannot destroy its owner")
  {
    requireFatalScenario("library-nested-delivery-destruction");
  }

  TEST_CASE("Runtime fatal roots - library mutation cannot execute after preview apply")
  {
    requireFatalScenario("library-mutation-execute-after-apply");
  }

  TEST_CASE("Runtime fatal roots - library mutation rejects a prestamped changeset")
  {
    requireFatalScenario("library-mutation-prestamped-changeset");
  }

  TEST_CASE("Runtime fatal roots - cancellation cannot rethrow an empty exception")
  {
    requireFatalScenario("operation-cancelled-empty-rethrow");
  }

  TEST_CASE("Runtime fatal roots - callback hop dispatch exceptions abort")
  {
    constexpr auto kDiagnosticPrefix = std::string_view{"AOBUS_FATAL category="};
    constexpr auto kSinkMarker = std::string_view{"AOBUS_TEST sink=accepted"};
    auto const result = requireFatalScenario("runtime-callback-hop-dispatch-exception");
    REQUIRE(result.standardError.contains("AOBUS_FATAL category=unhandled-exception "));
    CHECK(result.standardError.find(kDiagnosticPrefix) == result.standardError.rfind(kDiagnosticPrefix));
    CHECK(result.standardError.find(kSinkMarker) == result.standardError.rfind(kSinkMarker));
  }

  TEST_CASE("Runtime fatal roots - logged task exceptions abort")
  {
    requireFatalScenario("runtime-spawn-logged-exception");
  }

  TEST_CASE("Runtime fatal roots - cancellable task exceptions abort")
  {
    requireFatalScenario("runtime-cancellable-exception");
  }

  TEST_CASE("Runtime fatal roots - lifetime task exceptions retire the scope before abort", "[concurrency]")
  {
    requireFatalScenario("runtime-lifetime-exception");
  }

  TEST_CASE("Runtime fatal roots - resource reader allocation failure during invocation aborts without delivery")
  {
    requireFatalResourceReaderAllocationFailure("resource-byte-reader-invoke-allocation-failure");
  }

  TEST_CASE("Runtime fatal roots - resource reader allocation failure during await aborts without delivery")
  {
    requireFatalResourceReaderAllocationFailure("resource-byte-reader-await-allocation-failure");
  }

  TEST_CASE("Runtime fatal roots - shutdown does not hide task exceptions", "[concurrency]")
  {
    requireFatalScenario("runtime-shutdown-exception");
  }

  TEST_CASE("Runtime fatal roots - queued callback exceptions preserve queue bookkeeping")
  {
    requireFatalScenario("queued-executor-callback-exception");
  }

  TEST_CASE("Runtime fatal roots - final executor drain must reach quiescence", "[concurrency]")
  {
    requireFatalScenario("queued-executor-final-drain-limit");
  }

  TEST_CASE("Runtime fatal roots - playback publication admission exceptions abort")
  {
    requireFatalScenario("playback-publication-admission-exception");
  }

  TEST_CASE("Runtime fatal roots - playback command drain admission exceptions abort")
  {
    requireFatalScenario("playback-command-drain-admission-exception");
  }

  TEST_CASE("Runtime fatal roots - playback command exceptions close playback before abort")
  {
    requireFatalScenario("playback-command-exception");
  }

  TEST_CASE("Runtime fatal roots - playing track reveal requires executor affinity", "[concurrency]")
  {
    requireFatalScenario("playback-reveal-off-executor");
  }

  TEST_CASE("Runtime fatal roots - playback snapshot delivery cannot destroy its owner")
  {
    requireFatalScenario("playback-service-destroy-from-snapshot");
  }

  TEST_CASE("Runtime fatal roots - playback snapshot delivery cannot synchronously shut down")
  {
    requireFatalScenario("playback-service-shutdown-from-snapshot");
  }

  TEST_CASE("Runtime fatal roots - playback snapshot reads require executor affinity", "[concurrency]")
  {
    requireFatalScenario("playback-service-snapshot-off-executor");
  }

  TEST_CASE("Runtime fatal roots - playback commands require executor affinity", "[concurrency]")
  {
    requireFatalScenario("playback-service-command-off-executor");
  }

  TEST_CASE("Runtime fatal roots - playback subscriptions require executor affinity", "[concurrency]")
  {
    requireFatalScenario("playback-service-event-off-executor");
  }

  TEST_CASE("Runtime fatal roots - runtime ordering changes require executor affinity", "[concurrency]")
  {
    requireFatalScenario("runtime-ordering-off-executor");
  }

  TEST_CASE("Runtime fatal roots - view reads require executor affinity", "[concurrency]")
  {
    requireFatalScenario("view-service-read-off-executor");
  }

  TEST_CASE("Runtime fatal roots - a protected config save that writes no version aborts")
  {
    requireFatalScenario("config-protected-schema-without-version");
  }

  TEST_CASE("Runtime fatal roots - a protected config save that writes another version aborts")
  {
    requireFatalScenario("config-protected-schema-other-version");
  }

  TEST_CASE("Runtime fatal roots - workspace observation admission exceptions abort")
  {
    requireFatalScenario("workspace-observation-admission-exception");
  }

  TEST_CASE("Runtime fatal roots - view projection observation admission exceptions abort")
  {
    requireFatalScenario("view-projection-observation-admission-exception");
  }

  TEST_CASE("Runtime fatal roots - view presentation observation admission exceptions abort")
  {
    requireFatalScenario("view-presentation-observation-admission-exception");
  }

  TEST_CASE("Runtime fatal roots - signal connection requires owner affinity", "[concurrency]")
  {
    requireFatalScenario("signal-connect-off-owner");
  }

  TEST_CASE("Runtime fatal roots - signal disconnection requires owner affinity", "[concurrency]")
  {
    requireFatalScenario("signal-disconnect-off-owner");
  }

  TEST_CASE("Runtime fatal roots - signal emission requires owner affinity", "[concurrency]")
  {
    requireFatalScenario("signal-emit-off-owner");
  }

  TEST_CASE("Runtime fatal roots - signal observer exceptions abort")
  {
    requireFatalScenario("signal-observer-exception");
  }

  TEST_CASE("Runtime fatal roots - signal delivery diagnoses a payload copy exception")
  {
    requireFatalScenario("signal-emit-payload-copy-exception");
  }

  TEST_CASE("Runtime fatal roots - terminal signal delivery diagnoses a payload copy exception")
  {
    requireFatalScenario("signal-terminal-payload-copy-exception");
  }

  TEST_CASE("Runtime fatal roots - task future completion requires a result")
  {
    requireFatalScenario("task-future-missing-result");
  }

#ifdef _WIN32

  TEST_CASE("Runtime fatal roots - destructive restart release exceptions abort after successor launch")
  {
    requireFatalScenario("destructive-restart-release-exception");
  }

  TEST_CASE("Runtime fatal roots - destructive restart launch exceptions abort")
  {
    requireFatalScenario("destructive-restart-launch-exception");
  }
#endif

  TEST_CASE("Runtime shutdown cancellation - joined tasks retire their lifetime scope without fatal diagnostics",
            "[concurrency]")
  {
    requireCleanScenario("runtime-shutdown-cancellation");
  }

  TEST_CASE(
    "Runtime shutdown cancellation - closing retires rejected library control delivery without fatal diagnostics",
    "[concurrency]")
  {
    requireCleanScenario("library-control-delivery-closing-race");
  }
} // namespace ao::rt::test
