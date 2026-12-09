// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lib/audio/backend/AlsaProvider.h"

#include "lib/audio/backend/detail/AlsaProviderMonitorHooks.h"
#include "test/runtime/AsyncTestSupport.h"
#include <ao/audio/Backend.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/Property.h>
#include <ao/audio/flow/Graph.h>
#include <ao/utility/ScopedRegistration.h>

#include <boost/asio/error.hpp>
#include <boost/system/error_code.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <semaphore>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::audio::backend::test
{
  constexpr auto kWaitTimeout = std::chrono::seconds{5};

  namespace
  {
    Device syntheticDevice()
    {
      return {.id = DeviceId{"hw:127,0"},
              .displayName = "Synthetic ALSA Output",
              .description = "hw:127,0",
              .backendId = kBackendAlsa};
    }

    std::shared_ptr<detail::AlsaProviderMonitorHooks> makeMonitorHooks()
    {
      auto hooksPtr = std::make_shared<detail::AlsaProviderMonitorHooks>();
      hooksPtr->enumerateDevices = [] { return std::vector{syntheticDevice()}; };
      return hooksPtr;
    }
  } // namespace

  TEST_CASE("AlsaProvider - exposes exclusive devices and rejects subscriptions after shutdown", "[concurrency]")
  {
    auto const hooksPtr = makeMonitorHooks();
    auto provider = AlsaProvider{hooksPtr};
    auto const status = provider.status();

    CHECK(status.descriptor.id == kBackendAlsa);
    REQUIRE(status.descriptor.supportedProfiles.size() == 1U);
    CHECK(status.descriptor.supportedProfiles.front().id == kProfileExclusive);
    REQUIRE(status.devices.size() == 1U);
    CHECK(status.devices.front().id == "hw:127,0");

    provider.shutdown();
    provider.shutdown();

    CHECK(provider.status().devices.empty());
    std::size_t deviceCalls = 0U;
    std::size_t graphCalls = 0U;
    CHECK_FALSE(provider.subscribeDevices([&](std::vector<Device> const&) { ++deviceCalls; }));
    CHECK_FALSE(provider.subscribeGraph("hw:127,0", [&](flow::Graph const&) { ++graphCalls; }));
    CHECK(deviceCalls == 0U);
    CHECK(graphCalls == 0U);
  }

  TEST_CASE("AlsaProvider - refreshes on native events and recovers after monitor failure", "[concurrency]")
  {
    enum class FailureMode : std::uint8_t
    {
      SetupFailure,
      Hangup,
      ReceiveOverrun,
    };

    enum class Catalog : std::uint8_t
    {
      Initial,
      AfterEnable,
      AfterEvent,
      Removed,
      Reconnected,
      Renumbered,
    };

    auto const failureMode = GENERATE(FailureMode::SetupFailure, FailureMode::Hangup, FailureMode::ReceiveOverrun);
    CAPTURE(static_cast<std::uint8_t>(failureMode));
    auto const processDeadline = rt::test::ScopedTestDeadline{};

    constexpr char kEventByte = 'x';
    auto pipeFds = std::array<int, 2>{};
    REQUIRE(::pipe2(pipeFds.data(), O_NONBLOCK | O_CLOEXEC) == 0);
    auto readEnd = utility::ScopedRegistration{[fd = pipeFds[0]] { std::ignore = ::close(fd); }};
    auto writeEnd = utility::ScopedRegistration{[fd = pipeFds[1]] { std::ignore = ::close(fd); }};

    if (failureMode == FailureMode::ReceiveOverrun)
    {
      readEnd.reset(); // The write end reports an error without readable data.
    }

    auto const initial = std::vector{
      Device{.id = DeviceId{"alsa:port:v1:6f9794c141f49f0663c3c8e24f8b279bbd726a1a34015bf8f1f14a523d0d5031"},
             .displayName = "ALSA playback endpoint",
             .description = "hw:127,0",
             .backendId = kBackendAlsa}};
    auto afterEnable = initial;
    afterEnable.front().description = "hw:128,0";
    auto afterEvent = initial;
    afterEvent.front().description = "hw:126,0";
    auto renumbered = initial;
    renumbered.front().description = "hw:129,0";
    auto const empty = std::vector<Device>{};
    auto startMonitor = std::binary_semaphore{0};
    auto nativePublished = std::counting_semaphore{0};
    auto recoveryWaiting = std::counting_semaphore{0};
    auto catalog = std::atomic{Catalog::Initial};
    auto delivered = std::vector<std::vector<Device>>{};
    auto waitResults = std::vector<bool>{};

    auto const hooksPtr = std::make_shared<detail::AlsaProviderMonitorHooks>();
    hooksPtr->enumerateDevices = [&]
    {
      switch (catalog.load())
      {
        case Catalog::Initial:
        case Catalog::Reconnected: return std::vector{initial};
        case Catalog::AfterEnable: return std::vector{afterEnable};
        case Catalog::AfterEvent: return std::vector{afterEvent};
        case Catalog::Removed: return std::vector{empty};
        case Catalog::Renumbered: return std::vector{renumbered};
      }

      return std::vector{empty};
    };
    using NativeSource = detail::AlsaProviderMonitorHooks::NativeSource;
    hooksPtr->openNativeSource = [&] -> std::optional<NativeSource>
    {
      if (!startMonitor.try_acquire_for(kWaitTimeout))
      {
        return std::nullopt;
      }

      if (failureMode == FailureMode::SetupFailure)
      {
        catalog.store(Catalog::Removed);
        return std::nullopt;
      }

      catalog.store(Catalog::AfterEnable);

      if (failureMode == FailureMode::ReceiveOverrun)
      {
        return NativeSource{.fd = pipeFds[1],
                            .receiveDevice = [&] -> boost::system::error_code
                            {
                              if (catalog.load() == Catalog::AfterEnable)
                              {
                                catalog.store(Catalog::AfterEvent);
                                return boost::asio::error::no_buffer_space;
                              }

                              catalog.store(Catalog::Removed);
                              return boost::system::errc::make_error_code(boost::system::errc::io_error);
                            }};
      }

      return NativeSource{.fd = pipeFds[0],
                          .receiveDevice = [fd = pipeFds[0], &catalog] -> boost::system::error_code
                          {
                            char byte = '\0';
                            auto const count = ::read(fd, &byte, sizeof(byte));

                            if (count < 0)
                            {
                              return {errno, boost::system::system_category()};
                            }

                            if (count == 0 || byte != kEventByte)
                            {
                              catalog.store(Catalog::Removed);
                              return boost::system::errc::make_error_code(boost::system::errc::io_error);
                            }

                            catalog.store(Catalog::AfterEvent);
                            return boost::system::error_code{};
                          }};
    };
    hooksPtr->recoveryWaitDeadline = [&]
    {
      if (waitResults.size() == 1U)
      {
        // With no signal pending, this wait expires after the unchanged scan.
        catalog.store(Catalog::Reconnected);
        return std::chrono::steady_clock::now();
      }

      // Signal-driven waits cannot expire during this test, even on a slow host.
      auto const deadline = std::chrono::steady_clock::now() + std::chrono::hours{1};
      recoveryWaiting.release();
      return deadline;
    };
    hooksPtr->onRecoveryWaitComplete = [&](bool const signaled) { waitResults.push_back(signaled); };

    auto provider = AlsaProvider{hooksPtr};
    auto sub = provider.subscribeDevices(
      [&](std::vector<Device> const& devices)
      {
        delivered.push_back(devices);

        if (devices == afterEnable || devices == afterEvent)
        {
          nativePublished.release();
        }
      });
    startMonitor.release();
    REQUIRE(sub);

    if (failureMode == FailureMode::Hangup)
    {
      REQUIRE(nativePublished.try_acquire_for(kWaitTimeout));
      REQUIRE(provider.status().devices == afterEnable);

      // Readability on the pipe drives a synthetic receive, not libudev itself.
      REQUIRE(::write(pipeFds[1], &kEventByte, sizeof(kEventByte)) == 1);
      REQUIRE(nativePublished.try_acquire_for(kWaitTimeout));
      REQUIRE(provider.status().devices == afterEvent);

      SECTION("shutdown while the writer is still open")
      {
        provider.shutdown();

        CHECK(::fcntl(pipeFds[0], F_GETFD) >= 0);
        CHECK(waitResults.empty());
        CHECK((delivered == std::vector{initial, afterEnable, afterEvent}));
        return;
      }

      SECTION("writer hangup")
      {
        // Closing the writer wakes the reader; simulated receive maps EOF to a terminal error.
        writeEnd.reset();
      }
    }

    REQUIRE(recoveryWaiting.try_acquire_for(kWaitTimeout));
    CHECK(provider.status().devices.empty());

    REQUIRE(hooksPtr->requestRefresh);
    hooksPtr->requestRefresh(); // Scan unchanged, then let the next deadline expire.
    REQUIRE(recoveryWaiting.try_acquire_for(kWaitTimeout));
    CHECK(provider.status().devices == initial);

    catalog.store(Catalog::Renumbered);
    hooksPtr->requestRefresh();
    REQUIRE(recoveryWaiting.try_acquire_for(kWaitTimeout));
    CHECK(provider.status().devices == renumbered);
    provider.shutdown(); // Wake the armed wait rather than waiting for its deadline.

    if (failureMode != FailureMode::SetupFailure)
    {
      auto const nativeFd = pipeFds[failureMode == FailureMode::ReceiveOverrun ? 1U : 0U];
      CHECK(::fcntl(nativeFd, F_GETFD) >= 0);
    }

    CHECK((waitResults == std::vector<bool>{true, false, true, true}));
    auto const expected = failureMode == FailureMode::SetupFailure
                            ? std::vector{initial, empty, initial, renumbered}
                            : std::vector{initial, afterEnable, afterEvent, empty, initial, renumbered};
    CHECK(delivered == expected);
  }

  TEST_CASE("AlsaProvider - keeps the native monitor after receive overrun", "[concurrency]")
  {
    auto const processDeadline = rt::test::ScopedTestDeadline{};
    constexpr char kOverrunByte = 'o';
    constexpr char kEventByte = 'x';
    auto pipeFds = std::array<int, 2>{};
    REQUIRE(::pipe2(pipeFds.data(), O_NONBLOCK | O_CLOEXEC) == 0);
    auto const readEnd = utility::ScopedRegistration{[fd = pipeFds[0]] { std::ignore = ::close(fd); }};
    auto const writeEnd = utility::ScopedRegistration{[fd = pipeFds[1]] { std::ignore = ::close(fd); }};

    auto const initial = std::vector{syntheticDevice()};
    auto afterOverrun = initial;
    afterOverrun.front().description = "hw:128,0";
    auto afterEvent = initial;
    afterEvent.front().description = "hw:129,0";
    // The constructor scans first; only the monitor reads and updates this pointer afterward.
    auto const* catalog = &initial;
    std::size_t sourceOpens = 0;
    bool enteredRecovery = false;
    auto monitorExited = std::atomic_bool{false};
    auto published = std::counting_semaphore{0};
    auto delivered = std::vector<std::vector<Device>>{};

    // The pipe supplies readiness; each byte selects a scripted receive result.
    auto const receiveDevice = [&, fd = pipeFds[0]] -> boost::system::error_code
    {
      char byte = '\0';
      auto const count = ::read(fd, &byte, sizeof(byte));

      if (count < 0)
      {
        return {errno, boost::system::system_category()};
      }

      if (count == 1 && byte == kOverrunByte)
      {
        catalog = &afterOverrun;
        return {ENOBUFS, boost::system::system_category()};
      }

      if (count == 1 && byte == kEventByte)
      {
        catalog = &afterEvent;
        return {};
      }

      return boost::system::errc::make_error_code(boost::system::errc::io_error);
    };

    auto const hooksPtr = std::make_shared<detail::AlsaProviderMonitorHooks>();
    hooksPtr->enumerateDevices = [&] { return *catalog; };
    using NativeSource = detail::AlsaProviderMonitorHooks::NativeSource;
    hooksPtr->openNativeSource = [&] -> std::optional<NativeSource>
    {
      ++sourceOpens;
      return NativeSource{.fd = pipeFds[0], .receiveDevice = receiveDevice};
    };
    hooksPtr->recoveryWaitDeadline = [&]
    {
      enteredRecovery = true;
      return std::chrono::steady_clock::now() + std::chrono::hours{1};
    };
    hooksPtr->onMonitorExit = [&] { monitorExited.store(true); };

    auto provider = AlsaProvider{hooksPtr};
    auto sub = provider.subscribeDevices(
      [&](std::vector<Device> const& devices)
      {
        delivered.push_back(devices);

        if (devices == afterOverrun || devices == afterEvent)
        {
          published.release();
        }
      });
    REQUIRE(sub);

    REQUIRE(::write(pipeFds[1], &kOverrunByte, sizeof(kOverrunByte)) == 1);
    REQUIRE(published.try_acquire_for(kWaitTimeout));
    REQUIRE(provider.status().devices == afterOverrun);
    REQUIRE(::write(pipeFds[1], &kEventByte, sizeof(kEventByte)) == 1);
    REQUIRE(published.try_acquire_for(kWaitTimeout));
    REQUIRE(provider.status().devices == afterEvent);

    provider.shutdown(); // Keep the writer open without sending another event.

    REQUIRE(monitorExited.load());
    CHECK(sourceOpens == 1U);
    CHECK_FALSE(enteredRecovery);
    CHECK((delivered == std::vector{initial, afterOverrun, afterEvent}));
    CHECK(::fcntl(pipeFds[0], F_GETFD) >= 0);
  }

  TEST_CASE("AlsaProvider - initial device callback may destroy provider", "[concurrency]")
  {
    auto monitorExited = std::binary_semaphore{0};
    auto monitorStateDestroyed = std::binary_semaphore{0};
    auto const hooksPtr = makeMonitorHooks();
    hooksPtr->onMonitorExit = [&] { monitorExited.release(); };
    hooksPtr->onMonitorStateDestroyed = [&] { monitorStateDestroyed.release(); };
    auto providerPtr = std::make_unique<AlsaProvider>(hooksPtr);
    std::size_t callbackCount = 0U;

    auto sub = providerPtr->subscribeDevices(
      [&](std::vector<Device> const& devices)
      {
        ++callbackCount;

        if (!devices.empty())
        {
          providerPtr.reset();
        }
      });

    CHECK(callbackCount == 1U);
    CHECK_FALSE(providerPtr);
    CHECK_FALSE(sub);
    REQUIRE(monitorExited.try_acquire_for(kWaitTimeout));
    REQUIRE(monitorStateDestroyed.try_acquire_for(kWaitTimeout));
    sub.reset();
  }

  TEST_CASE("AlsaProvider - nested provider callback may destroy the outer provider", "[concurrency]")
  {
    auto outerMonitorExited = std::binary_semaphore{0};
    auto outerStateDestroyed = std::binary_semaphore{0};
    auto const outerHooksPtr = makeMonitorHooks();
    outerHooksPtr->onMonitorExit = [&] { outerMonitorExited.release(); };
    outerHooksPtr->onMonitorStateDestroyed = [&] { outerStateDestroyed.release(); };
    auto outerProviderPtr = std::make_unique<AlsaProvider>(outerHooksPtr);
    auto innerProvider = AlsaProvider{makeMonitorHooks()};
    auto innerSub = utility::ScopedRegistration{};
    std::size_t outerCallbackCount = 0U;
    std::size_t innerCallbackCount = 0U;

    auto outerSub = outerProviderPtr->subscribeDevices(
      [&](std::vector<Device> const&)
      {
        ++outerCallbackCount;
        innerSub = innerProvider.subscribeDevices(
          [&](std::vector<Device> const&)
          {
            ++innerCallbackCount;
            outerProviderPtr.reset();
          });
      });

    CHECK_FALSE(outerProviderPtr);
    CHECK_FALSE(outerSub);
    REQUIRE(innerSub);
    CHECK(outerCallbackCount == 1U);
    CHECK(innerCallbackCount == 1U);
    REQUIRE(outerMonitorExited.try_acquire_for(kWaitTimeout));
    REQUIRE(outerStateDestroyed.try_acquire_for(kWaitTimeout));
    innerSub.reset();
  }

  TEST_CASE("AlsaProvider - monitor callback may destroy provider on its worker", "[concurrency]")
  {
    auto monitorExited = std::binary_semaphore{0};
    auto monitorStateDestroyed = std::binary_semaphore{0};
    auto const hooksPtr = makeMonitorHooks();
    hooksPtr->onMonitorExit = [&] { monitorExited.release(); };
    hooksPtr->onMonitorStateDestroyed = [&] { monitorStateDestroyed.release(); };
    auto providerPtr = std::make_unique<AlsaProvider>(hooksPtr);
    auto callbackCount = std::atomic<std::size_t>{0U};
    auto sub = providerPtr->subscribeDevices(
      [&](std::vector<Device> const&)
      {
        if (callbackCount.fetch_add(1U, std::memory_order_relaxed) != 0U)
        {
          providerPtr.reset();
        }
      });
    REQUIRE(sub);
    REQUIRE(hooksPtr->requestRefresh);

    hooksPtr->requestRefresh();

    REQUIRE(monitorExited.try_acquire_for(kWaitTimeout));
    REQUIRE(monitorStateDestroyed.try_acquire_for(kWaitTimeout));
    CHECK(callbackCount.load(std::memory_order_relaxed) == 2U);
    CHECK_FALSE(providerPtr);
    sub.reset();
    CHECK_FALSE(sub);
  }

  TEST_CASE("AlsaProvider - graph observer or its discarded capture may destroy provider during publication",
            "[concurrency]")
  {
    struct ExitHandoff final
    {
      std::binary_semaphore publicationReturned{0};
      std::binary_semaphore monitorExited{0};
      bool publisherReleasedMonitor = false;
    };

    auto const handoffPtr = std::make_shared<ExitHandoff>();
    auto const hooksPtr = makeMonitorHooks();
    hooksPtr->onMonitorExit = [handoffPtr]
    {
      // The monitor can need the publisher to return before it can exit.
      handoffPtr->publisherReleasedMonitor = handoffPtr->publicationReturned.try_acquire_for(kWaitTimeout);
      handoffPtr->monitorExited.release();
    };
    auto providerPtr = std::make_unique<AlsaProvider>(hooksPtr);
    std::size_t graphUpdateCount = 0U;
    bool destroyProvider = false;
    bool const destroyFromCapture = GENERATE(false, true);
    auto capturePtr =
      destroyFromCapture ? std::make_shared<utility::ScopedRegistration>([&] { providerPtr.reset(); }) : nullptr;
    auto graphSub = utility::ScopedRegistration{};
    graphSub = providerPtr->subscribeGraph("hw:127,0",
                                           [&, capturePtr = std::move(capturePtr)](flow::Graph const&)
                                           {
                                             ++graphUpdateCount;

                                             if (destroyProvider)
                                             {
                                               if (capturePtr)
                                               {
                                                 graphSub.reset();
                                               }
                                               else
                                               {
                                                 providerPtr.reset();
                                               }
                                             }
                                           });
    auto backendPtr = providerPtr->createBackend(syntheticDevice(), kProfileExclusive);
    REQUIRE(graphSub);
    REQUIRE(backendPtr);
    destroyProvider = true;

    auto const volumeRes = backendPtr->set(props::kVolume, 0.5F);
    handoffPtr->publicationReturned.release();
    REQUIRE(handoffPtr->monitorExited.try_acquire_for(kWaitTimeout));
    REQUIRE(volumeRes);
    CHECK_FALSE(providerPtr);
    CHECK(handoffPtr->publisherReleasedMonitor);
    REQUIRE(graphUpdateCount == 2U);
    REQUIRE(backendPtr->set(props::kVolume, 0.25F));
    backendPtr->close();
    CHECK(graphUpdateCount == 2U);
    graphSub.reset();
    CHECK_FALSE(graphSub);
  }

  TEST_CASE("AlsaProvider - retiring a subscriber may reenter shutdown")
  {
    auto const processDeadline = rt::test::ScopedTestDeadline{};
    auto provider = AlsaProvider{makeMonitorHooks()};
    bool captureRetired = false;
    auto capturePtr = std::make_shared<utility::ScopedRegistration>(
      [&]
      {
        provider.shutdown();
        captureRetired = true;
      });
    auto sub = utility::ScopedRegistration{};

    SECTION("device capture")
    {
      sub = provider.subscribeDevices([capturePtr = std::move(capturePtr)](std::vector<Device> const&) {});
    }

    SECTION("graph capture")
    {
      sub = provider.subscribeGraph("hw:127,0", [capturePtr = std::move(capturePtr)](flow::Graph const&) {});
    }

    REQUIRE(sub);
    REQUIRE_FALSE(captureRetired);

    provider.shutdown();

    CHECK(captureRetired);
    CHECK(provider.status().devices.empty());
  }

  TEST_CASE("AlsaProvider - device and graph subscriptions may outlive provider", "[concurrency]")
  {
    auto deviceSub = utility::ScopedRegistration{};
    auto graphSub = utility::ScopedRegistration{};

    {
      auto provider = AlsaProvider{makeMonitorHooks()};
      deviceSub = provider.subscribeDevices([](std::vector<Device> const&) {});
      graphSub = provider.subscribeGraph("hw:127,0", [](flow::Graph const&) {});
      REQUIRE(deviceSub);
      REQUIRE(graphSub);
    }

    deviceSub.reset();
    deviceSub.reset();
    graphSub.reset();
    graphSub.reset();
    CHECK_FALSE(deviceSub);
    CHECK_FALSE(graphSub);
  }

  TEST_CASE("AlsaProvider - concurrent subscriptions retain distinct registrations", "[concurrency]")
  {
    auto refreshComplete = std::binary_semaphore{0};
    auto const hooksPtr = makeMonitorHooks();
    hooksPtr->onRefreshComplete = [&] { refreshComplete.release(); };
    auto provider = AlsaProvider{hooksPtr};
    auto firstCalls = std::atomic<std::size_t>{0U};
    auto secondCalls = std::atomic<std::size_t>{0U};
    auto firstSub = utility::ScopedRegistration{};
    auto secondSub = utility::ScopedRegistration{};
    auto firstThread =
      std::jthread{[&]
                   {
                     firstSub = provider.subscribeDevices([&](std::vector<Device> const&)
                                                          { firstCalls.fetch_add(1U, std::memory_order_relaxed); });
                   }};
    auto secondThread =
      std::jthread{[&]
                   {
                     secondSub = provider.subscribeDevices([&](std::vector<Device> const&)
                                                           { secondCalls.fetch_add(1U, std::memory_order_relaxed); });
                   }};
    firstThread.join();
    secondThread.join();
    REQUIRE(firstSub);
    REQUIRE(secondSub);
    CHECK(firstCalls.load(std::memory_order_relaxed) == 1U);
    CHECK(secondCalls.load(std::memory_order_relaxed) == 1U);
    firstSub.reset();
    REQUIRE(hooksPtr->requestRefresh);

    hooksPtr->requestRefresh();

    REQUIRE(refreshComplete.try_acquire_for(kWaitTimeout));
    CHECK(firstCalls.load(std::memory_order_relaxed) == 1U);
    CHECK(secondCalls.load(std::memory_order_relaxed) == 2U);
    provider.shutdown();
  }

  TEST_CASE("AlsaProvider - reset removes a callback copied by monitor publication", "[concurrency]")
  {
    auto refreshComplete = std::binary_semaphore{0};
    auto const hooksPtr = makeMonitorHooks();
    hooksPtr->onRefreshComplete = [&] { refreshComplete.release(); };
    auto provider = AlsaProvider{hooksPtr};
    auto cancelSecond = std::atomic_bool{false};
    auto firstCalls = std::atomic<std::size_t>{0U};
    auto secondCalls = std::atomic<std::size_t>{0U};
    auto secondSub = utility::ScopedRegistration{};
    auto firstSub = provider.subscribeDevices(
      [&](std::vector<Device> const&)
      {
        firstCalls.fetch_add(1U, std::memory_order_relaxed);

        if (cancelSecond.load(std::memory_order_acquire))
        {
          secondSub.reset();
        }
      });
    secondSub = provider.subscribeDevices([&](std::vector<Device> const&)
                                          { secondCalls.fetch_add(1U, std::memory_order_relaxed); });
    REQUIRE(firstSub);
    REQUIRE(secondSub);
    cancelSecond.store(true, std::memory_order_release);
    REQUIRE(hooksPtr->requestRefresh);

    hooksPtr->requestRefresh();

    REQUIRE(refreshComplete.try_acquire_for(kWaitTimeout));
    CHECK(firstCalls.load(std::memory_order_relaxed) == 2U);
    CHECK(secondCalls.load(std::memory_order_relaxed) == 1U);
    provider.shutdown();
  }

  TEST_CASE("AlsaProvider - stopping drops copied device and ordinary graph updates but delivers the terminal graph",
            "[concurrency]")
  {
    auto entered = std::binary_semaphore{0};
    auto resume = std::binary_semaphore{0};
    auto refreshed = std::binary_semaphore{0};
    auto const hooksPtr = makeMonitorHooks();
    hooksPtr->onRefreshComplete = [&] { refreshed.release(); };
    auto provider = AlsaProvider{hooksPtr};
    auto backendPtr = provider.createBackend(syntheticDevice(), kProfileExclusive);
    std::size_t firstCalls = 0U;
    bool resumedDuringShutdown = false;
    auto firstSub = provider.subscribeDevices(
      [&](std::vector<Device> const&)
      {
        if (++firstCalls == 2U)
        {
          entered.release();
          resumedDuringShutdown = resume.try_acquire_for(kWaitTimeout);
        }
      });
    std::size_t secondCalls = 0U;
    auto secondSub = provider.subscribeDevices([&](std::vector<Device> const&) { ++secondCalls; });
    auto emptyGraphs = std::vector<bool>{};
    auto graphSub = provider.subscribeGraph(
      "hw:127,0", [&](flow::Graph const& graph) { emptyGraphs.push_back(graph.nodes.empty()); });
    REQUIRE(firstSub);
    REQUIRE(secondSub);
    REQUIRE(graphSub);
    REQUIRE(backendPtr);

    bool refreshFinished = false;
    bool volumeSet = false;
    bool inventoryEmpty = false;
    hooksPtr->onShutdownStarted = [&]
    {
      // Let the monitor try its already-captured second subscriber before either registry retires.
      resume.release();
      refreshFinished = refreshed.try_acquire_for(kWaitTimeout);
      inventoryEmpty = provider.status().devices.empty();
      volumeSet = backendPtr->set(props::kVolume, 0.5F).has_value();
    };
    hooksPtr->requestRefresh();
    auto const publicationEntered = entered.try_acquire_for(kWaitTimeout);
    provider.shutdown();

    REQUIRE(publicationEntered);
    REQUIRE(resumedDuringShutdown);
    REQUIRE(refreshFinished);
    REQUIRE(volumeSet);
    CHECK(inventoryEmpty);
    CHECK(secondCalls == 1U);
    CHECK((emptyGraphs == std::vector<bool>{false, true}));
  }

  TEST_CASE("AlsaProvider - concurrent external shutdown callers share callback quiescence", "[concurrency]")
  {
    auto callbackEntered = std::binary_semaphore{0};
    auto releaseCallback = std::binary_semaphore{0};
    auto shutdownStarted = std::binary_semaphore{0};
    auto shutdownWait = std::binary_semaphore{0};
    auto firstReturned = std::binary_semaphore{0};
    auto secondReturned = std::binary_semaphore{0};
    auto const hooksPtr = makeMonitorHooks();
    hooksPtr->onShutdownStarted = [&] { shutdownStarted.release(); };
    hooksPtr->onShutdownWait = [&] { shutdownWait.release(); };
    auto provider = AlsaProvider{hooksPtr};
    auto blockCallback = std::atomic_bool{false};
    auto sub = provider.subscribeDevices(
      [&](std::vector<Device> const&)
      {
        if (blockCallback.load(std::memory_order_acquire))
        {
          callbackEntered.release();
          releaseCallback.acquire();
        }
      });
    REQUIRE(sub);
    blockCallback.store(true, std::memory_order_release);
    REQUIRE(hooksPtr->requestRefresh);
    hooksPtr->requestRefresh();
    REQUIRE(callbackEntered.try_acquire_for(kWaitTimeout));

    auto firstShutdown = std::jthread{[&]
                                      {
                                        provider.shutdown();
                                        firstReturned.release();
                                      }};
    REQUIRE(shutdownStarted.try_acquire_for(kWaitTimeout));
    auto secondShutdown = std::jthread{[&]
                                       {
                                         provider.shutdown();
                                         secondReturned.release();
                                       }};
    REQUIRE(shutdownWait.try_acquire_for(kWaitTimeout));

    CHECK_FALSE(firstReturned.try_acquire());
    CHECK_FALSE(secondReturned.try_acquire());
    releaseCallback.release();
    firstShutdown.join();
    secondShutdown.join();
    CHECK(firstReturned.try_acquire());
    CHECK(secondReturned.try_acquire());
    CHECK(provider.status().devices.empty());
  }

  TEST_CASE("AlsaProvider - callback shutdown returns while later external shutdown waits", "[concurrency]")
  {
    auto callbackShutdownReturned = std::binary_semaphore{0};
    auto releaseCallback = std::binary_semaphore{0};
    auto shutdownWait = std::binary_semaphore{0};
    auto externalReturned = std::binary_semaphore{0};
    auto monitorExited = std::binary_semaphore{0};
    auto startLateSubscription = std::binary_semaphore{0};
    auto lateSubscriptionAttempted = std::binary_semaphore{0};
    auto lateSubscriptionFinished = std::binary_semaphore{0};
    auto const hooksPtr = makeMonitorHooks();
    hooksPtr->onShutdownWait = [&] { shutdownWait.release(); };
    hooksPtr->onMonitorExit = [&] { monitorExited.release(); };
    auto provider = AlsaProvider{hooksPtr};
    auto callbackCount = std::atomic<std::size_t>{0U};
    auto lateCalls = std::atomic<std::size_t>{0U};
    auto lateSub = utility::ScopedRegistration{};
    auto lateSubscriber =
      std::jthread{[&]
                   {
                     startLateSubscription.acquire();
                     lateSub = provider.subscribeDevices([&](std::vector<Device> const&)
                                                         { lateCalls.fetch_add(1U, std::memory_order_relaxed); });
                     lateSubscriptionAttempted.release();
                   }};
    auto sub = provider.subscribeDevices(
      [&](std::vector<Device> const&)
      {
        if (callbackCount.fetch_add(1U, std::memory_order_relaxed) == 0U)
        {
          return;
        }

        provider.shutdown();
        callbackShutdownReturned.release();
        startLateSubscription.release();
        lateSubscriptionAttempted.acquire();
        lateSubscriptionFinished.release();
        releaseCallback.acquire();
      });
    REQUIRE(sub);
    REQUIRE(hooksPtr->requestRefresh);

    hooksPtr->requestRefresh();
    REQUIRE(callbackShutdownReturned.try_acquire_for(kWaitTimeout));
    REQUIRE(lateSubscriptionFinished.try_acquire_for(kWaitTimeout));
    auto externalShutdown = std::jthread{[&]
                                         {
                                           provider.shutdown();
                                           externalReturned.release();
                                         }};
    REQUIRE(shutdownWait.try_acquire_for(kWaitTimeout));

    CHECK_FALSE(externalReturned.try_acquire());
    releaseCallback.release();
    externalShutdown.join();
    lateSubscriber.join();
    REQUIRE(monitorExited.try_acquire_for(kWaitTimeout));
    CHECK(externalReturned.try_acquire());
    CHECK(callbackCount.load(std::memory_order_relaxed) == 2U);
    CHECK(lateCalls.load(std::memory_order_relaxed) == 0U);
    CHECK_FALSE(lateSub);
  }
} // namespace ao::audio::backend::test
