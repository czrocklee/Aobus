// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lib/audio/backend/detail/BackendGraphRegistry.h"

#include "lib/audio/backend/detail/BackendObserverDispatcher.h"
#include "test/runtime/AsyncTestSupport.h"
#include <ao/audio/flow/Graph.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <latch>
#include <memory>
#include <mutex>
#include <semaphore>
#include <stop_token>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::audio::backend::detail::test
{
  namespace
  {
    flow::Graph graphWithNode(std::string id)
    {
      return {.nodes = {{.id = std::move(id), .type = flow::NodeType::Stream}}};
    }
  } // namespace

  TEST_CASE("BackendGraphRegistry - only retirement marks an empty graph as terminal")
  {
    auto registry = BackendGraphRegistry{};
    auto terminal = std::vector<bool>{};
    auto const sub = registry.subscribeWithDelivery(
      "route-a", [&](flow::Graph const&, bool const isTerminal) { terminal.push_back(isTerminal); });
    registry.clear("route-a");

    SECTION("terminal delivery")
    {
      registry.shutdown();
      CHECK((terminal == std::vector<bool>{false, false, true}));
    }

    SECTION("silent retirement")
    {
      registry.shutdown(false);
      registry.shutdown();
      CHECK((terminal == std::vector<bool>{false, false}));
    }
  }

  TEST_CASE("BackendGraphRegistry - prepared delivery retains the callable without copying its target")
  {
    auto registry = BackendGraphRegistry{};
    auto const released = graphWithNode("released");
    auto releasePtr = std::make_shared<utility::ScopedRegistration>([&] { registry.publish("route-b", released); });
    auto deliveries = std::vector<std::pair<flow::Graph, long>>{};
    auto sub = registry.subscribe("route-a",
                                  [releasePtr = std::move(releasePtr), &deliveries](flow::Graph const& graph)
                                  { deliveries.emplace_back(graph, releasePtr.use_count()); });
    // The synchronous initial callback can still share its target with subscribe's argument.
    deliveries.clear();
    auto const prepared = graphWithNode("prepared");
    auto pending = registry.preparePublish("route-a", prepared);
    CHECK(deliveries.empty());
    std::move(pending).deliver();
    REQUIRE(deliveries.size() == 1U);
    auto const& [graph, ownerCount] = deliveries.front();
    CHECK(graph == prepared);
    CHECK(ownerCount == 1);
    sub.reset();
    auto received = flow::Graph{};
    auto const lateSub = registry.subscribe("route-b", [&](flow::Graph const& graph) { received = graph; });
    CHECK(received == released);
  }

  TEST_CASE("BackendGraphRegistry - preparation commits current facts without delivering observers")
  {
    auto registry = BackendGraphRegistry{};
    auto received = std::vector<flow::Graph>{};
    auto const sub = registry.subscribe("route-a", [&](flow::Graph const& graph) { received.push_back(graph); });
    auto const current = graphWithNode("prepared");
    auto pending = registry.preparePublish("route-a", current);
    REQUIRE(received.size() == 1U);
    CHECK(received[0] == flow::Graph{});

    auto late = std::vector<flow::Graph>{};
    auto const lateSub = registry.subscribe("route-a", [&](flow::Graph const& graph) { late.push_back(graph); });
    CHECK(late == std::vector<flow::Graph>{current});
    std::move(pending).deliver();
    CHECK((received == std::vector<flow::Graph>{{}, current}));
    CHECK(late == std::vector<flow::Graph>{current});

    // Dropping a ticket cancels only its delivery, not its committed facts.
    auto droppedReceived = std::vector<flow::Graph>{};
    auto const droppedSub =
      registry.subscribe("route-b", [&](flow::Graph const& graph) { droppedReceived.push_back(graph); });
    {
      auto const dropped = registry.preparePublish("route-b", current);
    }
    CHECK(droppedReceived == std::vector<flow::Graph>{{}});
    auto stored = flow::Graph{};
    auto const storedSub = registry.subscribe("route-b", [&](flow::Graph const& graph) { stored = graph; });
    CHECK(stored == current);
  }

  TEST_CASE("BackendGraphRegistry - a newer clear retires delayed prepared publication")
  {
    auto registry = BackendGraphRegistry{};
    auto received = std::vector<flow::Graph>{};
    auto const sub = registry.subscribe("route-a", [&](flow::Graph const& graph) { received.push_back(graph); });
    auto pending = registry.preparePublish("route-a", graphWithNode("retired"));
    registry.clear("route-a");
    std::move(pending).deliver();
    CHECK((received == std::vector<flow::Graph>{{}, {}}));
    auto stored = graphWithNode("sentinel");
    auto const lateSub = registry.subscribe("route-a", [&](flow::Graph const& graph) { stored = graph; });
    CHECK(stored == flow::Graph{});
  }

  TEST_CASE("BackendGraphRegistry - delayed prepared clear cannot replace a newer publication")
  {
    auto registry = BackendGraphRegistry{};
    auto received = std::vector<flow::Graph>{};
    auto const sub = registry.subscribe("route-a", [&](flow::Graph const& graph) { received.push_back(graph); });
    auto pending = registry.prepareClear("route-a");
    auto const current = graphWithNode("newer");
    registry.publish("route-a", current);
    std::move(pending).deliver();
    CHECK((received == std::vector<flow::Graph>{{}, current}));
  }

  TEST_CASE("BackendGraphRegistry - pending delivery is move-only and one-shot across observer reentry")
  {
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<BackendGraphRegistry::PendingDelivery>);
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<BackendGraphRegistry::PendingDelivery>);
    STATIC_REQUIRE(std::is_nothrow_move_assignable_v<BackendGraphRegistry::PendingDelivery>);
    auto registry = BackendGraphRegistry{};
    auto received = std::vector<flow::Graph>{};
    auto pending = BackendGraphRegistry::PendingDelivery{};
    auto const sub = registry.subscribe("route-a",
                                        [&](flow::Graph const& graph)
                                        {
                                          received.push_back(graph);
                                          std::move(pending).deliver();
                                        });
    auto const current = graphWithNode("once");
    auto original = registry.preparePublish("route-a", current);
    pending = std::move(original);
    REQUIRE(received.size() == 1U);
    std::move(pending).deliver();
    CHECK((received == std::vector<flow::Graph>{{}, current}));
  }

  TEST_CASE("BackendGraphRegistry - pending tickets do not pin a cancelled observer")
  {
    auto registry = BackendGraphRegistry{};
    auto ownerPtr = std::make_shared<std::uint32_t>(17U);
    auto const weakOwnerPtr = std::weak_ptr<std::uint32_t>{ownerPtr};
    auto received = std::vector<std::uint32_t>{};
    auto sub =
      registry.subscribe("route-a", [ownerPtr, &received](flow::Graph const&) { received.push_back(*ownerPtr); });
    auto original = registry.preparePublish("route-a", graphWithNode("pending"));
    auto transferred = std::move(original);
    ownerPtr.reset();
    REQUIRE_FALSE(weakOwnerPtr.expired());
    sub.reset();
    CHECK(weakOwnerPtr.expired());
    std::move(transferred).deliver();
    CHECK(received == std::vector<std::uint32_t>{17U});
  }

  TEST_CASE("BackendGraphRegistry - move assignment over an armed delivery drops only the old ticket")
  {
    auto registry = BackendGraphRegistry{};
    auto receivedA = std::vector<flow::Graph>{};
    auto receivedB = std::vector<flow::Graph>{};
    auto const subA = registry.subscribe("route-a", [&](flow::Graph const& graph) { receivedA.push_back(graph); });
    auto const subB = registry.subscribe("route-b", [&](flow::Graph const& graph) { receivedB.push_back(graph); });
    REQUIRE((receivedA == std::vector<flow::Graph>{{}}));
    REQUIRE((receivedB == std::vector<flow::Graph>{{}}));

    auto const currentA = graphWithNode("route-a-current");
    auto const currentB = graphWithNode("route-b-current");
    auto armed = registry.preparePublish("route-a", currentA);
    auto replacement = registry.preparePublish("route-b", currentB);

    // The routes are independent: the stale route-a ticket stays current for
    // route-a, so revision supersession cannot mask a resurrected old delivery.
    armed = std::move(replacement);

    CHECK((receivedA == std::vector<flow::Graph>{{}}));

    // The dropped ticket's committed snapshot survives for late route-a observers.
    auto lateA = flow::Graph{};
    auto const lateSubA = registry.subscribe("route-a", [&](flow::Graph const& graph) { lateA = graph; });
    CHECK(lateA == currentA);

    std::move(armed).deliver();
    CHECK((receivedB == std::vector<flow::Graph>{{}, currentB}));
    CHECK((receivedA == std::vector<flow::Graph>{{}}));
    CHECK(lateA == currentA);

    // The delivered destination and the moved-from source stay inert. The
    // exchange transfers any unexpectedly retained work into the probe,
    // where a stale callback would still be delivered and counted, and
    // reinitializes the ticket instead of reusing moved-from storage.
    std::exchange(armed, BackendGraphRegistry::PendingDelivery{}).deliver();
    std::exchange(replacement, BackendGraphRegistry::PendingDelivery{}).deliver();
    CHECK((receivedB == std::vector<flow::Graph>{{}, currentB}));
    CHECK((receivedA == std::vector<flow::Graph>{{}}));
    CHECK(lateA == currentA);
  }

  TEST_CASE("BackendGraphRegistry - prepared deliveries retain cancellation and retirement checks")
  {
    auto received = std::vector<flow::Graph>{};
    auto pending = BackendGraphRegistry::PendingDelivery{};
    {
      auto registry = BackendGraphRegistry{};
      auto sub = registry.subscribe("route-a", [&](flow::Graph const& graph) { received.push_back(graph); });
      auto cancelled = registry.preparePublish("route-a", graphWithNode("cancelled"));
      sub.reset();
      std::move(cancelled).deliver();
      CHECK(received == std::vector<flow::Graph>{{}});
      auto const liveSub = registry.subscribe("route-a", [&](flow::Graph const& graph) { received.push_back(graph); });
      pending = registry.preparePublish("route-a", graphWithNode("retired"));
      registry.shutdown();
      CHECK((received == std::vector<flow::Graph>{{}, graphWithNode("cancelled"), {}}));
    }
    auto const afterRetirement = received;
    std::move(pending).deliver();
    CHECK(received == afterRetirement);
  }

  TEST_CASE("BackendGraphRegistry - initial observer can retire a competing owner-committed publication",
            "[concurrency]")
  {
    auto registry = BackendGraphRegistry{};
    auto ownerMutex = std::mutex{};
    auto releaseMutex = std::mutex{};
    auto releaseSignal = std::condition_variable_any{};
    bool prepareRequested = false;
    auto prepared = std::latch{1};
    auto received = std::vector<flow::Graph>{};
    bool retired = false;

    // No assertion can unwind while owning the snapshot mutex. Stop-aware
    // parking also permits a failed subscription to retire the worker safely.
    auto publisher = std::jthread{[&](std::stop_token stopToken)
                                  {
                                    {
                                      auto lock = std::unique_lock{releaseMutex};

                                      if (!releaseSignal.wait(lock, stopToken, [&] { return prepareRequested; }))
                                      {
                                        return;
                                      }
                                    }

                                    auto pending = BackendGraphRegistry::PendingDelivery{};
                                    {
                                      auto const lock = std::scoped_lock{ownerMutex};
                                      pending = registry.preparePublish("route-a", graphWithNode("old"));
                                    }
                                    prepared.count_down();
                                    std::move(pending).deliver();
                                  }};

    auto sub = registry.subscribe("route-a",
                                  [&](flow::Graph const& graph)
                                  {
                                    received.push_back(graph);

                                    if (retired)
                                    {
                                      return;
                                    }

                                    retired = true;
                                    {
                                      auto const lock = std::scoped_lock{releaseMutex};
                                      prepareRequested = true;
                                    }
                                    releaseSignal.notify_all();
                                    prepared.wait();
                                    auto pending = BackendGraphRegistry::PendingDelivery{};
                                    {
                                      auto const lock = std::scoped_lock{ownerMutex};
                                      pending = registry.prepareClear("route-a");
                                    }
                                    std::move(pending).deliver();
                                  });
    REQUIRE(sub);
    publisher.join();
    CHECK((received == std::vector<flow::Graph>{{}, {}}));
  }

  TEST_CASE("BackendGraphRegistry - subscriber receives empty then current route snapshot")
  {
    auto registry = BackendGraphRegistry{};
    auto received = std::vector<flow::Graph>{};
    auto const firstSub = registry.subscribe("route-a", [&](flow::Graph const& graph) { received.push_back(graph); });

    REQUIRE(received.size() == 1);
    CHECK(received.front().nodes.empty());

    registry.publish("route-a", graphWithNode("stream-a"));

    REQUIRE(received.size() == 2);
    REQUIRE(received.back().nodes.size() == 1);
    CHECK(received.back().nodes.front().id == "stream-a");

    auto lateGraph = flow::Graph{};
    auto const lateSub = registry.subscribe("route-a", [&](flow::Graph const& graph) { lateGraph = graph; });
    REQUIRE(lateGraph.nodes.size() == 1);
    CHECK(lateGraph.nodes.front().id == "stream-a");
  }

  TEST_CASE("BackendGraphRegistry - route fallback applies only before publication")
  {
    auto registry = BackendGraphRegistry{};
    auto received = flow::Graph{};
    auto const firstSub =
      registry.subscribe("route-a", [&](flow::Graph const& graph) { received = graph; }, graphWithNode("fallback"));

    REQUIRE(received.nodes.size() == 1U);
    CHECK(received.nodes.front().id == "fallback");

    registry.publish("route-a", graphWithNode("published"));
    auto const lateSub =
      registry.subscribe("route-a", [&](flow::Graph const& graph) { received = graph; }, graphWithNode("ignored"));

    REQUIRE(received.nodes.size() == 1U);
    CHECK(received.nodes.front().id == "published");
  }

  TEST_CASE("BackendGraphRegistry - equal snapshots do not redeliver and remain available to late subscribers")
  {
    auto registry = BackendGraphRegistry{};
    auto received = std::vector<flow::Graph>{};
    auto const sub = registry.subscribe("route-a", [&](flow::Graph const& graph) { received.push_back(graph); });
    auto const current = graphWithNode("current");

    registry.publish("route-a", current);
    registry.publish("route-a", current);

    CHECK((received == std::vector<flow::Graph>{{}, current}));
    auto lateGraphs = std::vector<flow::Graph>{};
    auto const lateSub = registry.subscribe("route-a", [&](flow::Graph const& graph) { lateGraphs.push_back(graph); });
    CHECK(lateGraphs == std::vector<flow::Graph>{current});

    registry.publish("route-b", current);
    CHECK(received.size() == 2U);
  }

  TEST_CASE("BackendGraphRegistry - initial callback publication drains without nesting or losing the current graph")
  {
    auto registry = BackendGraphRegistry{};
    auto const current = graphWithNode("current");
    auto received = std::vector<flow::Graph>{};
    std::size_t depth = 0U;
    std::size_t maxDepth = 0U;
    auto sub = registry.subscribe("route-a",
                                  [&](flow::Graph const& graph)
                                  {
                                    ++depth;
                                    maxDepth = std::max(maxDepth, depth);
                                    received.push_back(graph);

                                    // This limit only prevents a regression from exhausting the runner's stack.
                                    if (depth < 8U)
                                    {
                                      registry.publish("route-a", current);
                                    }

                                    --depth;
                                  });

    CHECK(maxDepth == 1U);
    CHECK((received == std::vector<flow::Graph>{{}, current}));
    REQUIRE(sub);
    sub.reset();
    registry.publish("route-a", graphWithNode("after-cancellation"));
    CHECK(received.size() == 2U);
  }

  TEST_CASE("BackendGraphRegistry - reentrant subscription defers its initial callback and remains cancellable",
            "[concurrency]")
  {
    bool cancelInitial = false;

    SECTION("initial callback publishes the current graph")
    {
    }

    SECTION("subscription is cancelled before its initial callback")
    {
      cancelInitial = true;
    }

    auto registry = BackendGraphRegistry{};
    auto innerSub = utility::ScopedRegistration{};
    auto innerGraphs = std::vector<flow::Graph>{};
    auto const current = graphWithNode("current");
    std::size_t depth = 0U;
    std::size_t maxDepth = 0U;
    bool returnedFromSubscribe = false;
    bool initialAfterSubscribe = false;
    auto const outerSub = registry.subscribe("outer",
                                             [&](flow::Graph const& graph)
                                             {
                                               if (graph.nodes.empty())
                                               {
                                                 return;
                                               }

                                               ++depth;
                                               innerSub = registry.subscribe("inner",
                                                                             [&](flow::Graph const& innerGraph)
                                                                             {
                                                                               ++depth;
                                                                               maxDepth = std::max(maxDepth, depth);
                                                                               initialAfterSubscribe =
                                                                                 returnedFromSubscribe;
                                                                               innerGraphs.push_back(innerGraph);

                                                                               if (depth < 8U)
                                                                               {
                                                                                 registry.publish("inner", current);
                                                                               }

                                                                               --depth;
                                                                             });
                                               returnedFromSubscribe = true;

                                               if (cancelInitial)
                                               {
                                                 innerSub.reset();
                                               }

                                               --depth;
                                             });

    registry.publish("outer", graphWithNode("trigger"));

    if (cancelInitial)
    {
      CHECK(innerGraphs.empty());
      CHECK_FALSE(innerSub);
    }
    else
    {
      CHECK(maxDepth == 1U);
      CHECK(initialAfterSubscribe);
      CHECK((innerGraphs == std::vector<flow::Graph>{{}, current}));
      CHECK(innerSub);
    }
  }

  TEST_CASE("BackendGraphRegistry - reentrant real changes coalesce and supersede unfinished delivery", "[concurrency]")
  {
    auto registry = BackendGraphRegistry{};
    auto firstGraphs = std::vector<flow::Graph>{};
    auto secondGraphs = std::vector<flow::Graph>{};
    auto const obsolete = graphWithNode("obsolete");
    auto const current = graphWithNode("current");
    std::size_t depth = 0U;
    std::size_t maxDepth = 0U;
    auto const firstSub = registry.subscribe("route-a",
                                             [&](flow::Graph const& graph)
                                             {
                                               ++depth;
                                               maxDepth = std::max(maxDepth, depth);
                                               firstGraphs.push_back(graph);

                                               if (graph == obsolete)
                                               {
                                                 registry.publish("route-a", graphWithNode("intermediate"));
                                                 registry.publish("route-a", current);
                                               }

                                               --depth;
                                             });
    auto const secondSub =
      registry.subscribe("route-a", [&](flow::Graph const& graph) { secondGraphs.push_back(graph); });

    registry.publish("route-a", obsolete);

    CHECK(maxDepth == 1U);
    CHECK((firstGraphs == std::vector<flow::Graph>{{}, obsolete, current}));
    CHECK((secondGraphs == std::vector<flow::Graph>{{}, current}));
  }

  TEST_CASE("BackendGraphRegistry - cancellation discards a reentrant publication for the cancelled subscriber",
            "[concurrency]")
  {
    auto registry = BackendGraphRegistry{};
    auto received = std::vector<flow::Graph>{};
    auto const obsolete = graphWithNode("obsolete");
    auto sub = utility::ScopedRegistration{};
    sub = registry.subscribe("route-a",
                             [&](flow::Graph const& graph)
                             {
                               received.push_back(graph);

                               if (graph == obsolete)
                               {
                                 registry.publish("route-a", graphWithNode("current"));
                                 sub.reset();
                               }
                             });

    registry.publish("route-a", obsolete);

    CHECK_FALSE(sub);
    CHECK((received == std::vector<flow::Graph>{{}, obsolete}));
    auto lateGraph = flow::Graph{};
    auto const lateSub = registry.subscribe("route-a", [&](flow::Graph const& graph) { lateGraph = graph; });
    CHECK(lateGraph == graphWithNode("current"));
  }

  TEST_CASE("BackendGraphRegistry - cancellation removes callback already copied for route publication",
            "[concurrency]")
  {
    auto registry = BackendGraphRegistry{};
    bool cancelSecond = false;
    std::int32_t firstCalls = 0;
    std::int32_t secondCalls = 0;
    auto secondSub = utility::ScopedRegistration{};
    auto const firstSub = registry.subscribe("route-a",
                                             [&](flow::Graph const&)
                                             {
                                               ++firstCalls;

                                               if (cancelSecond)
                                               {
                                                 secondSub.reset();
                                               }
                                             });
    secondSub = registry.subscribe("route-a", [&](flow::Graph const&) { ++secondCalls; });
    cancelSecond = true;

    registry.publish("route-a", graphWithNode("stream-a"));

    CHECK(firstCalls == 2);
    CHECK(secondCalls == 1);
  }

  TEST_CASE("BackendGraphRegistry - clear affects only the selected route")
  {
    auto registry = BackendGraphRegistry{};
    auto routeAGraph = flow::Graph{};
    std::int32_t routeBCalls = 0;
    auto const routeASub = registry.subscribe("route-a", [&](flow::Graph const& graph) { routeAGraph = graph; });
    auto const routeBSub = registry.subscribe("route-b", [&](flow::Graph const&) { ++routeBCalls; });
    registry.publish("route-a", graphWithNode("stream-a"));
    registry.publish("route-b", graphWithNode("stream-b"));

    registry.clear("route-a");

    CHECK(routeAGraph.nodes.empty());
    CHECK(routeAGraph.connections.empty());
    CHECK(routeBCalls == 2);
  }

  TEST_CASE("BackendGraphRegistry - reentrant clear supersedes an older publication", "[concurrency]")
  {
    auto registry = BackendGraphRegistry{};
    auto secondSubscriberGraphs = std::vector<flow::Graph>{};
    std::size_t depth = 0U;
    std::size_t maxDepth = 0U;
    auto const firstSub = registry.subscribe("route-a",
                                             [&](flow::Graph const& graph)
                                             {
                                               ++depth;
                                               maxDepth = std::max(maxDepth, depth);

                                               if (!graph.nodes.empty())
                                               {
                                                 registry.clear("route-a");
                                               }

                                               --depth;
                                             });
    auto const secondSub =
      registry.subscribe("route-a", [&](flow::Graph const& graph) { secondSubscriberGraphs.push_back(graph); });

    registry.publish("route-a", graphWithNode("obsolete"));

    CHECK(maxDepth == 1U);
    REQUIRE(secondSubscriberGraphs.size() == 2U);
    CHECK(secondSubscriberGraphs[0].nodes.empty());
    CHECK(secondSubscriberGraphs[1].nodes.empty());
  }

  TEST_CASE("BackendGraphRegistry - a blocked publisher keeps delivery ownership after superseding a route",
            "[concurrency]")
  {
    constexpr auto kWaitTimeout = std::chrono::seconds{5};
    auto registry = BackendGraphRegistry{};
    auto const obsolete = graphWithNode("obsolete");
    auto const latest = graphWithNode("latest");
    auto callbackEntered = std::binary_semaphore{0};
    auto releaseCallback = std::binary_semaphore{0};
    auto duplicateReturned = std::binary_semaphore{0};
    auto firstGraphs = std::vector<flow::Graph>{};
    auto secondGraphs = std::vector<flow::Graph>{};
    auto latestCallbackThreads = std::vector<std::thread::id>{};
    auto const firstSub = registry.subscribe("route-a",
                                             [&](flow::Graph const& graph)
                                             {
                                               firstGraphs.push_back(graph);

                                               if (graph == obsolete)
                                               {
                                                 callbackEntered.release();
                                                 releaseCallback.acquire();
                                               }

                                               if (graph == latest)
                                               {
                                                 latestCallbackThreads.push_back(std::this_thread::get_id());
                                               }
                                             });
    auto const secondSub = registry.subscribe("route-a",
                                              [&](flow::Graph const& graph)
                                              {
                                                secondGraphs.push_back(graph);

                                                if (graph == latest)
                                                {
                                                  latestCallbackThreads.push_back(std::this_thread::get_id());
                                                }
                                              });
    auto obsoletePublisher = std::jthread{[&] { registry.publish("route-a", obsolete); }};
    auto const entered = callbackEntered.try_acquire_for(kWaitTimeout);
    auto start = std::barrier{3};
    auto firstReturned = std::atomic_bool{false};
    auto secondReturned = std::atomic_bool{false};
    auto firstReturnedIndex = std::atomic<std::int32_t>{0};
    auto publishLatest = [&](std::int32_t const index, std::atomic_bool& returned)
    {
      start.arrive_and_wait();
      registry.publish("route-a", latest);
      returned.store(true);

      if (std::int32_t expected = 0; firstReturnedIndex.compare_exchange_strong(expected, index))
      {
        duplicateReturned.release();
      }
    };
    auto firstPublisher = std::jthread{[&] { publishLatest(1, firstReturned); }};
    auto secondPublisher = std::jthread{[&] { publishLatest(2, secondReturned); }};
    auto const firstThread = firstPublisher.get_id();
    auto const secondThread = secondPublisher.get_id();
    start.arrive_and_wait();

    // One caller commits latest and must wait for its turn. Its equal-graph peer
    // can return only after observing that committed revision under the state lock.
    auto const duplicateFinished = duplicateReturned.try_acquire_for(kWaitTimeout);
    auto const duplicateIndex = firstReturnedIndex.load();
    auto const writerWasWaiting =
      duplicateIndex == 1 ? !secondReturned.load() : duplicateIndex == 2 && !firstReturned.load();
    releaseCallback.release();
    obsoletePublisher.join();
    firstPublisher.join();
    secondPublisher.join();

    // Always release and join before asserting, including timeout failures.
    REQUIRE(entered);
    REQUIRE(duplicateFinished);
    CHECK(writerWasWaiting);
    REQUIRE((duplicateIndex == 1 || duplicateIndex == 2));
    auto const publisherThread = duplicateIndex == 1 ? secondThread : firstThread;
    CHECK((firstGraphs == std::vector<flow::Graph>{{}, obsolete, latest}));
    CHECK((secondGraphs == std::vector<flow::Graph>{{}, latest}));
    CHECK((latestCallbackThreads == std::vector{publisherThread, publisherThread}));
  }

  TEST_CASE("BackendGraphRegistry - an already stopped delivery skips an idle dispatch turn")
  {
    auto registry = BackendGraphRegistry{};
    auto graphs = std::vector<flow::Graph>{};
    auto const sub = registry.subscribe("route-a", [&](flow::Graph const& graph) { graphs.push_back(graph); });
    auto ticket = registry.preparePublish("route-a", graphWithNode("committed"));
    auto stop = std::stop_source{};
    stop.request_stop();
    std::move(ticket).deliver(stop.get_token());
    CHECK(graphs == std::vector<flow::Graph>{{}});
  }

  TEST_CASE("BackendGraphRegistry - stopping a waiting delivery leaves its committed graph intact", "[concurrency]")
  {
    auto const processDeadline = rt::test::ScopedTestDeadline{};
    auto const dispatcherPtr = std::make_shared<BackendObserverDispatcher>();
    auto registry = BackendGraphRegistry{dispatcherPtr};
    auto const current = graphWithNode("committed");
    auto graphs = std::vector<flow::Graph>{};
    auto const sub = registry.subscribe("route-a", [&](flow::Graph const& graph) { graphs.push_back(graph); });
    auto callbackEntered = std::latch{1};
    auto releaseCallback = std::latch{1};
    auto const blockSub = registry.subscribe("route-b",
                                             [&](flow::Graph const& graph)
                                             {
                                               if (!graph.nodes.empty())
                                               {
                                                 callbackEntered.count_down();
                                                 releaseCallback.wait();
                                               }
                                             });
    auto publisher = std::jthread{[&] { registry.publish("route-b", graphWithNode("busy")); }};
    callbackEntered.wait();
    auto probeArmed = std::latch{1};
    auto returned = std::binary_semaphore{0};
    auto worker = std::jthread{[&](std::stop_token stop)
                               {
                                 auto ticket = registry.preparePublish("route-a", current);
                                 probeArmed.wait();
                                 std::move(ticket).deliver(std::move(stop));
                                 returned.release();
                               }};
    dispatcherPtr->observeNextPublisherWait(probeArmed);
    worker.request_stop();
    auto const stoppedWhileBusy = returned.try_acquire_for(std::chrono::seconds{5});
    releaseCallback.count_down();
    publisher.join();
    worker.join();

    CHECK(stoppedWhileBusy);
    CHECK(graphs == std::vector<flow::Graph>{{}});
    auto latest = flow::Graph{};
    auto const lateSub = registry.subscribe("route-a", [&](flow::Graph const& graph) { latest = graph; });
    CHECK(latest == current);
  }

  TEST_CASE("BackendGraphRegistry - external reset cancels a pending terminal callback during another's delivery",
            "[concurrency]")
  {
    auto const processDeadline = rt::test::ScopedTestDeadline{};
    auto registry = BackendGraphRegistry{};
    auto entered = std::latch{1};
    auto cancelled = std::binary_semaphore{0};
    bool cancelledDuringFinal = false;
    auto const first = registry.subscribeWithDelivery("route-a",
                                                      [&](flow::Graph const&, bool const isTerminal)
                                                      {
                                                        if (isTerminal)
                                                        {
                                                          entered.count_down();
                                                          cancelledDuringFinal =
                                                            cancelled.try_acquire_for(std::chrono::seconds{5});
                                                        }
                                                      });
    auto secondCalls = std::vector<bool>{};
    auto second = registry.subscribeWithDelivery(
      "route-a", [&](flow::Graph const&, bool const isTerminal) { secondCalls.push_back(isTerminal); });
    auto retiree = std::jthread{[&] { registry.shutdown(); }};
    entered.wait();
    second.reset();
    cancelled.release();
    retiree.join();

    CHECK(cancelledDuringFinal);
    CHECK(secondCalls == std::vector<bool>{false});
  }

  TEST_CASE("BackendGraphRegistry - shutdown waits for an active callback and closes admission", "[concurrency]")
  {
    auto registry = BackendGraphRegistry{};
    auto callbackEntered = std::binary_semaphore{0};
    auto releaseCallback = std::binary_semaphore{0};
    auto shutdownReturned = std::binary_semaphore{0};
    auto nonEmptyCalls = std::atomic<std::int32_t>{0};
    auto emptyCalls = std::atomic<std::int32_t>{0};
    auto blockPublication = std::atomic_bool{false};
    auto const sub = registry.subscribe("route-a",
                                        [&](flow::Graph const& graph)
                                        {
                                          if (graph.nodes.empty())
                                          {
                                            ++emptyCalls;
                                            return;
                                          }

                                          ++nonEmptyCalls;

                                          if (blockPublication.load())
                                          {
                                            callbackEntered.release();
                                            releaseCallback.acquire();
                                          }
                                        });
    blockPublication = true;
    auto publisher = std::jthread{[&] { registry.publish("route-a", graphWithNode("stream-a")); }};
    callbackEntered.acquire();
    auto shutdownThread = std::jthread{[&]
                                       {
                                         registry.shutdown();
                                         shutdownReturned.release();
                                       }};

    CHECK_FALSE(shutdownReturned.try_acquire());
    releaseCallback.release();
    publisher.join();
    shutdownThread.join();

    CHECK(nonEmptyCalls.load() == 1);
    CHECK(emptyCalls.load() == 2);
    registry.publish("route-a", graphWithNode("late"));
    CHECK(nonEmptyCalls.load() == 1);
    auto lateSub = registry.subscribe("route-a", [](flow::Graph const&) {});
    CHECK_FALSE(lateSub);
  }

  TEST_CASE(
    "BackendGraphRegistry - callback shutdown delivers final empties before returning and respects cancellation",
    "[concurrency]")
  {
    auto registry = BackendGraphRegistry{};
    auto received = std::vector<flow::Graph>{};
    auto cancelledGraphs = std::vector<flow::Graph>{};
    auto cancelledSub = utility::ScopedRegistration{};
    bool shutdownReturned = false;
    bool callbackAfterShutdown = false;
    std::size_t callsAtShutdownReturn = 0U;
    auto const sub = registry.subscribe("route-a",
                                        [&](flow::Graph const& graph)
                                        {
                                          callbackAfterShutdown = callbackAfterShutdown || shutdownReturned;
                                          received.push_back(graph);

                                          if (!graph.nodes.empty() && graph.nodes.front().id == "current")
                                          {
                                            registry.publish("route-a", graphWithNode("pending"));
                                            cancelledSub.reset();
                                            registry.shutdown();
                                            callsAtShutdownReturn = received.size();
                                            shutdownReturned = true;
                                          }
                                        });
    cancelledSub = registry.subscribe("route-a", [&](flow::Graph const& graph) { cancelledGraphs.push_back(graph); });
    auto const current = graphWithNode("current");

    registry.publish("route-a", current);
    registry.publish("route-a", graphWithNode("late"));
    registry.clear("route-a");
    registry.shutdown();

    // Shutdown's synchronous final delivery is intentionally a separate retirement contract.
    CHECK(shutdownReturned);
    CHECK(callsAtShutdownReturn == 3U);
    CHECK_FALSE(callbackAfterShutdown);
    CHECK((received == std::vector<flow::Graph>{{}, current, {}}));
    CHECK(cancelledGraphs == std::vector<flow::Graph>{{}});
    CHECK_FALSE(registry.subscribe("route-a", [](flow::Graph const&) {}));
  }

  TEST_CASE("BackendGraphRegistry - shutdown inside a terminal callback settles the remaining registrations")
  {
    bool deliverRemaining = true;

    SECTION("nested shutdown delivers remaining finals before returning")
    {
    }

    SECTION("nested silent shutdown revokes remaining finals")
    {
      deliverRemaining = false;
    }

    auto registry = BackendGraphRegistry{};
    auto events = std::vector<std::string>{};
    auto const first = registry.subscribeWithDelivery("route-a",
                                                      [&](flow::Graph const&, bool const isTerminal)
                                                      {
                                                        if (isTerminal)
                                                        {
                                                          events.emplace_back("first");

                                                          if (events.size() == 1U)
                                                          {
                                                            registry.shutdown(deliverRemaining);
                                                            events.emplace_back("nested shutdown returned");
                                                          }
                                                        }
                                                      });
    auto const second = registry.subscribeWithDelivery("route-b",
                                                       [&](flow::Graph const&, bool const isTerminal)
                                                       {
                                                         if (isTerminal)
                                                         {
                                                           events.emplace_back("second");
                                                         }
                                                       });
    registry.shutdown();

    if (deliverRemaining)
    {
      CHECK((events == std::vector<std::string>{"first", "second", "nested shutdown returned"}));
    }
    else
    {
      CHECK((events == std::vector<std::string>{"first", "nested shutdown returned"}));
    }
  }

  TEST_CASE("BackendGraphRegistry - subscription may outlive registry")
  {
    auto sub = utility::ScopedRegistration{};

    {
      auto registryPtr = std::make_unique<BackendGraphRegistry>();
      sub = registryPtr->subscribe("route-a", [](flow::Graph const&) {});
      REQUIRE(sub);
    }

    sub.reset();
    CHECK_FALSE(sub);
  }
} // namespace ao::audio::backend::detail::test
