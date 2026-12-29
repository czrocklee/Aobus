// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/image/ResourceImageLoader.h"

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "linux-gtk/image/ImageCache.h"
#include "linux-gtk/image/ImageRenderPolicy.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/test/image/ImageTestSupport.h"
#include "testing/TestFixtureSupport.h"
#ifdef AOBUS_HAS_SYSTEM_MEDIA
#include <ao/systemmedia/linux/MprisArtUrlCache.h>
#endif
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/resource/ResourceByteMemoryCache.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_test_macros.hpp>
#include <gdkmm/pixbuf.h>
#include <glibmm/refptr.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace ao::gtk::test
{
  namespace
  {
    async::Task<Result<std::optional<std::vector<std::byte>>>> readEmptyAfterOneFailureAsync(
      std::shared_ptr<std::atomic_bool> failNextPtr,
      rt::test::AsyncTestState<std::size_t> readCount,
      ResourceId /*resourceId*/,
      std::stop_token /*stopToken*/)
    {
      readCount.increment();

      if (failNextPtr->exchange(false))
      {
        co_return makeFailure(Error::Code::IoError, "injected resource read failure");
      }

      co_return std::optional<std::vector<std::byte>>{};
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> cancelResourceReadAsync(
      rt::test::AsyncTestState<std::size_t> readCount,
      ResourceId /*resourceId*/,
      std::stop_token /*stopToken*/)
    {
      readCount.increment();
      async::throwOperationCancelled();
      co_return std::optional<std::vector<std::byte>>{};
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> readResourceAfterReleaseAsync(
      rt::test::AsyncTestState<std::size_t> readCount,
      rt::test::AsyncBarrier* release,
      std::vector<std::byte> bytes,
      ResourceId /*resourceId*/,
      std::stop_token const stopToken)
    {
      readCount.increment();
      release->wait();
      async::throwIfStopRequested(stopToken);
      co_return std::optional{std::move(bytes)};
    }
  } // namespace

  TEST_CASE("ResourceImageLoader - resolves image sources into pixbuf results", "[concurrency]")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto const validBytes = encodePng(makePixbuf(256));
    constexpr auto kBadBytes = std::array{std::byte{0xDE}, std::byte{0xAD}, std::byte{0xBE}, std::byte{0xEF}};
    auto const oversizedDimensionBytes = encodePng(makePixbuf(8193, 1));
    auto validResourceId = kInvalidResourceId;
    auto malformedResourceId = kInvalidResourceId;
    auto oversizedDimensionResourceId = kInvalidResourceId;
    auto fixture =
      GtkRuntimeFixture{[&](library::MusicLibrary& musicLibrary)
                        {
                          validResourceId = writeRawResource(musicLibrary, validBytes);
                          malformedResourceId = writeRawResource(musicLibrary, std::span<std::byte const>{kBadBytes});
                          oversizedDimensionResourceId = writeRawResource(musicLibrary, oversizedDimensionBytes);
                        }};

    for (auto const& bytes : {
           std::span<std::byte const>{validBytes},
           std::span<std::byte const>{kBadBytes},
           std::span<std::byte const>{oversizedDimensionBytes},
         })
    {
      installCoverCacheEntry(fixture.cacheDirectory(), bytes);
    }

    auto& runtime = fixture.runtime();
    auto cache = ImageCache{200};
    auto loader = ResourceImageLoader{runtime.resourceBytes(), cache, runtime.async()};

    constexpr std::int32_t kPixelSize = 48;

    SECTION("full-size request decodes off-thread under a distinct cache key")
    {
      auto receivedPtr = Glib::RefPtr<Gdk::Pixbuf>{};
      auto request = loader.requestFull(
        validResourceId, [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr) { receivedPtr = pixbufPtr; });
      REQUIRE(request);

      REQUIRE(tryPumpGtkEventsUntil([&] { return static_cast<bool>(receivedPtr); }));
      CHECK(receivedPtr->get_width() == 256);
      CHECK(loader.getFull(validResourceId).get() == receivedPtr.get());
      CHECK_FALSE(loader.getThumbnail(validResourceId, kPixelSize));
    }

    SECTION("high-quality render publishes the worker result on the GTK executor")
    {
      auto const ownerThread = std::this_thread::get_id();
      auto const sourcePixbufPtr = makePixbuf(512, 384);
      sourcePixbufPtr->fill(0x4f82baffU);
      auto renderedPixbufPtr = Glib::RefPtr<Gdk::Pixbuf>{};
      auto callbackThread = std::thread::id{};
      auto request = loader.requestHighQualityRender(sourcePixbufPtr,
                                                     RenderTarget{.width = 96, .height = 72},
                                                     [&](Glib::RefPtr<Gdk::Pixbuf> const& resultPtr)
                                                     {
                                                       callbackThread = std::this_thread::get_id();
                                                       renderedPixbufPtr = resultPtr;
                                                     });
      REQUIRE(request);

      REQUIRE(tryPumpGtkEventsUntil([&] { return static_cast<bool>(renderedPixbufPtr); }));
      CHECK(callbackThread == ownerThread);
      CHECK(renderedPixbufPtr->get_width() == 96);
      CHECK(renderedPixbufPtr->get_height() == 72);
      // Rendered frames are widget-owned and intentionally do not expand the
      // shared decoded-resource cache.
      CHECK_FALSE(loader.getThumbnail(validResourceId, 96));
    }

    SECTION("request decodes off-thread, populates the cache, and invokes the callback")
    {
      auto const resourceId = validResourceId;

      auto receivedPtr = Glib::RefPtr<Gdk::Pixbuf>{};
      std::int32_t callbackCount = 0;
      auto request = loader.requestThumbnail(resourceId,
                                             kPixelSize,
                                             [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr)
                                             {
                                               receivedPtr = pixbufPtr;
                                               ++callbackCount;
                                             });
      REQUIRE(request);

      REQUIRE(tryPumpGtkEventsUntil([&] { return callbackCount > 0; }));
      CHECK(callbackCount == 1);
      REQUIRE(receivedPtr);
      // Decode-at-scale bounds the result below the 256px source.
      CHECK(receivedPtr->get_width() <= kPixelSize);
      CHECK(receivedPtr->get_width() < 256);

      auto const cachedPtr = loader.getThumbnail(resourceId, kPixelSize);
      REQUIRE(cachedPtr);
      CHECK(cachedPtr.get() == receivedPtr.get());
    }

    SECTION("concurrent requests for the same id coalesce into a single decode")
    {
      auto const resourceId = validResourceId;

      auto firstPtr = Glib::RefPtr<Gdk::Pixbuf>{};
      auto secondPtr = Glib::RefPtr<Gdk::Pixbuf>{};
      bool firstDone = false;
      bool secondDone = false;

      auto firstRequest = loader.requestThumbnail(resourceId,
                                                  kPixelSize,
                                                  [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr)
                                                  {
                                                    firstPtr = pixbufPtr;
                                                    firstDone = true;
                                                  });
      auto secondRequest = loader.requestThumbnail(resourceId,
                                                   kPixelSize,
                                                   [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr)
                                                   {
                                                     secondPtr = pixbufPtr;
                                                     secondDone = true;
                                                   });
      REQUIRE(firstRequest);
      REQUIRE(secondRequest);

      REQUIRE(tryPumpGtkEventsUntil([&] { return firstDone && secondDone; }));
      CHECK(firstPtr);
      CHECK(secondPtr);
      // Both callbacks receive the very same decoded object: only one decode ran.
      CHECK(firstPtr.get() == secondPtr.get());
    }

    SECTION("waiters for a coalesced decode are invoked in request order")
    {
      auto const resourceId = validResourceId;
      auto callbackOrder = std::vector<int>{};
      auto requests = std::vector<ResourceImageLoader::Request>{};

      for (std::int32_t index = 0; index < 4; ++index)
      {
        requests.push_back(loader.requestThumbnail(
          resourceId, kPixelSize, [&, index](Glib::RefPtr<Gdk::Pixbuf> const&) { callbackOrder.push_back(index); }));
      }

      REQUIRE(tryPumpGtkEventsUntil([&] { return callbackOrder.size() == 4; }));
      CHECK(callbackOrder == std::vector<int>{0, 1, 2, 3});
    }

    SECTION("larger requests are not satisfied by smaller in-flight decodes")
    {
      auto const resourceId = validResourceId;

      auto smallPtr = Glib::RefPtr<Gdk::Pixbuf>{};
      auto largePtr = Glib::RefPtr<Gdk::Pixbuf>{};

      auto smallRequest = loader.requestThumbnail(
        resourceId, 48, [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr) { smallPtr = pixbufPtr; });
      auto largeRequest = loader.requestThumbnail(
        resourceId, 96, [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr) { largePtr = pixbufPtr; });
      REQUIRE(smallRequest);
      REQUIRE(largeRequest);

      REQUIRE(tryPumpGtkEventsUntil([&] { return smallPtr && largePtr; }));
      CHECK(smallPtr.get() != largePtr.get());
      CHECK(std::max(smallPtr->get_width(), smallPtr->get_height()) <= 48);
      CHECK(std::max(largePtr->get_width(), largePtr->get_height()) >= 96);
      CHECK(loader.getThumbnail(resourceId, 96));
    }

    SECTION("prefetch warms the cache without a callback")
    {
      auto const resourceId = validResourceId;

      loader.prefetchThumbnail(resourceId, kPixelSize);

      REQUIRE(tryPumpGtkEventsUntil([&] { return static_cast<bool>(loader.getThumbnail(resourceId, kPixelSize)); }));
      CHECK(loader.getThumbnail(resourceId, kPixelSize));
    }

    SECTION("a cache hit invokes the callback synchronously")
    {
      auto const resourceId = ResourceId{4242};
      cache.put(ImageCacheKey::thumbnail(resourceId, kPixelSize), makePixbuf(kPixelSize));

      bool invokedSynchronously = false;
      auto request = loader.requestThumbnail(resourceId,
                                             kPixelSize,
                                             [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr)
                                             { invokedSynchronously = static_cast<bool>(pixbufPtr); });

      // No pumping: the hit path must run inline.
      CHECK(invokedSynchronously);
      CHECK_FALSE(request);
    }

    SECTION("request accepts an empty callback and still warms the cache")
    {
      auto const resourceId = validResourceId;

      auto request = loader.requestThumbnail(resourceId, kPixelSize, ResourceImageLoader::OnImageReady{});
      CHECK_FALSE(request);

      REQUIRE(tryPumpGtkEventsUntil([&] { return static_cast<bool>(loader.getThumbnail(resourceId, kPixelSize)); }));
      CHECK(loader.getThumbnail(resourceId, kPixelSize));
    }

    SECTION("an invalid id reports an empty result and caches nothing")
    {
      bool called = false;
      bool wasEmpty = false;
      auto request = loader.requestThumbnail(kInvalidResourceId,
                                             kPixelSize,
                                             [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr)
                                             {
                                               called = true;
                                               wasEmpty = !pixbufPtr;
                                             });

      CHECK(called);
      CHECK(wasEmpty);
      CHECK_FALSE(request);
      CHECK_FALSE(loader.getThumbnail(kInvalidResourceId, kPixelSize));
    }

    SECTION("a missing resource id reports an empty result and clears the in-flight entry")
    {
      std::int32_t callbackCount = 0;
      bool wasEmpty = false;
      auto const missingId = ResourceId{987654};

      auto request = loader.requestThumbnail(missingId,
                                             kPixelSize,
                                             [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr)
                                             {
                                               ++callbackCount;
                                               wasEmpty = !pixbufPtr;
                                             });
      REQUIRE(request);

      REQUIRE(tryPumpGtkEventsUntil([&] { return callbackCount == 1; }));
      CHECK(wasEmpty);
      CHECK_FALSE(loader.getThumbnail(missingId, kPixelSize));

      auto retryRequest =
        loader.requestThumbnail(missingId, kPixelSize, [&](Glib::RefPtr<Gdk::Pixbuf> const&) { ++callbackCount; });
      REQUIRE(retryRequest);
      REQUIRE(tryPumpGtkEventsUntil([&] { return callbackCount == 2; }));
    }

    SECTION("malformed image bytes report an empty result and are not cached")
    {
      auto const resourceId = malformedResourceId;
      std::int32_t callbackCount = 0;
      bool wasEmpty = false;

      auto request = loader.requestThumbnail(resourceId,
                                             kPixelSize,
                                             [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr)
                                             {
                                               ++callbackCount;
                                               wasEmpty = !pixbufPtr;
                                             });
      REQUIRE(request);

      REQUIRE(tryPumpGtkEventsUntil([&] { return callbackCount == 1; }));
      CHECK(wasEmpty);
      CHECK_FALSE(loader.getThumbnail(resourceId, kPixelSize));
    }

    SECTION("corrupt full-size bytes complete empty across repeated requests")
    {
      auto const resourceId = malformedResourceId;
      std::int32_t firstCount = 0;
      std::int32_t secondCount = 0;
      bool firstEmpty = false;
      bool secondEmpty = false;

      auto firstRequest = loader.requestFull(resourceId,
                                             [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr)
                                             {
                                               ++firstCount;
                                               firstEmpty = !pixbufPtr;
                                             });
      REQUIRE(firstRequest);
      REQUIRE(tryPumpGtkEventsUntil([&] { return firstCount == 1; }));
      CHECK(firstEmpty);
      CHECK_FALSE(loader.getFull(resourceId));

      // A failed decode is not cached, so the corrupt resource decodes again;
      // the request must still complete empty rather than hang or throw.
      auto secondRequest = loader.requestFull(resourceId,
                                              [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr)
                                              {
                                                ++secondCount;
                                                secondEmpty = !pixbufPtr;
                                              });
      REQUIRE(secondRequest);
      REQUIRE(tryPumpGtkEventsUntil([&] { return secondCount == 1; }));
      CHECK(secondEmpty);
      CHECK_FALSE(loader.getFull(resourceId));
    }

    SECTION("source dimensions above the interactive limit are rejected before full decode")
    {
      bool completed = false;
      auto receivedPtr = Glib::RefPtr<Gdk::Pixbuf>{};
      auto request = loader.requestFull(oversizedDimensionResourceId,
                                        [&](Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr)
                                        {
                                          receivedPtr = pixbufPtr;
                                          completed = true;
                                        });
      REQUIRE(request);

      REQUIRE(tryPumpGtkEventsUntil([&] { return completed; }));
      CHECK_FALSE(receivedPtr);
      CHECK_FALSE(loader.getFull(oversizedDimensionResourceId));
    }

    SECTION("destroying a request cancels its callback without cancelling the shared decode")
    {
      auto const resourceId = validResourceId;
      std::int32_t callbackCount = 0;

      auto request =
        loader.requestThumbnail(resourceId, kPixelSize, [&](Glib::RefPtr<Gdk::Pixbuf> const&) { ++callbackCount; });
      REQUIRE(request);

      request.reset();

      REQUIRE(tryPumpGtkEventsUntil([&] { return static_cast<bool>(loader.getThumbnail(resourceId, kPixelSize)); }));
      CHECK(callbackCount == 0);
    }

    SECTION("destroying the loader cancels pending callbacks")
    {
      auto const resourceId = validResourceId;
      std::int32_t callbackCount = 0;
      auto request = ResourceImageLoader::Request{};

      {
        auto scopedLoader = ResourceImageLoader{runtime.resourceBytes(), cache, runtime.async()};
        request = scopedLoader.requestThumbnail(
          resourceId, kPixelSize, [&](Glib::RefPtr<Gdk::Pixbuf> const&) { ++callbackCount; });
        REQUIRE(request);
      }

      CHECK(callbackCount == 0);
      request.reset();

      auto replacementLoader = ResourceImageLoader{runtime.resourceBytes(), cache, runtime.async()};
      std::int32_t replacementCallbackCount = 0;
      auto replacementRequest = replacementLoader.requestThumbnail(
        resourceId, kPixelSize, [&](Glib::RefPtr<Gdk::Pixbuf> const&) { ++replacementCallbackCount; });
      REQUIRE(replacementRequest);
      REQUIRE(tryPumpGtkEventsUntil([&] { return replacementCallbackCount == 1; }));
      CHECK(callbackCount == 0);
    }
  }

  TEST_CASE("ResourceImageLoader - thumbnail prefetch shares a normalized flight with a later waiter", "[concurrency]")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    constexpr auto kResourceId = ResourceId{8182};
    auto release = rt::test::AsyncBarrier{};
    auto executor = rt::test::ManualExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto const readCount = rt::test::AsyncTestState<std::size_t>::create(0);
    // A one-byte budget prevents a raw cache hit from hiding work on a warm thumbnail.
    auto byteCache = rt::ResourceByteMemoryCache{
      runtime, std::bind_front(readResourceAfterReleaseAsync, readCount, &release, encodePng(makePixbuf(64))), 1, 1};
    auto cache = ImageCache{};
    auto optLoader = std::optional<ResourceImageLoader>{std::in_place, byteCache, cache, runtime};
    auto releaseRead = utility::ScopedRegistration{[&] { release.release(); }};

    optLoader->prefetchThumbnail(kResourceId, 0);
    REQUIRE(readCount.tryWaitUntil(1));
    auto received = std::vector<Glib::RefPtr<Gdk::Pixbuf>>{};
    auto request = optLoader->requestThumbnail(
      kResourceId, 1, [&](Glib::RefPtr<Gdk::Pixbuf> const& imagePtr) { received.push_back(imagePtr); });
    REQUIRE(request);
    optLoader->prefetchThumbnail(kResourceId, 1);
    releaseRead.reset();
    REQUIRE(executor.tryWaitUntilQueued());
    REQUIRE(executor.tryRunOne());
    REQUIRE(executor.tryWaitUntilQueued());
    CHECK(received.empty());

    SECTION("the waiter receives the cached thumbnail and warm or invalid prefetch does no work")
    {
      REQUIRE(executor.tryRunOne());
      REQUIRE(received.size() == 1);
      REQUIRE(received.front());
      CHECK(received.front()->get_width() == 1);
      CHECK(received.front()->get_height() == 1);

      optLoader->prefetchThumbnail(kResourceId, 0);
      optLoader->prefetchThumbnail(kInvalidResourceId, 1);
      CHECK(optLoader->getThumbnail(kResourceId, 1) == received.front());
      CHECK_FALSE(cache.get(ImageCacheKey::thumbnail(kInvalidResourceId, 1)));
    }

    SECTION("retiring the loader before queued delivery silences the live waiter")
    {
      optLoader.reset();
      REQUIRE(executor.tryRunOne());
      CHECK(received.empty());
      CHECK_FALSE(cache.get(ImageCacheKey::thumbnail(kResourceId, 1)));
    }

    // Fence the single worker so extra reads or decode deliveries cannot race these checks.
    runtime.spawn(runtime.resumeOnWorkerAsync()).get();
    CHECK(executor.queuedCount() == 0);
    CHECK(readCount.load() == 1);
  }

  TEST_CASE("ResourceImageLoader - failed resource reads terminate their request flight", "[concurrency]")
  {
    auto executor = rt::test::QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto cache = ImageCache{200};
    constexpr auto kMissingResourceId = ResourceId{987655};
    constexpr std::int32_t kPixelSize = 48;

    SECTION("a Result failure completes empty and permits retry")
    {
      auto callbackCount = rt::test::AsyncTestState<std::size_t>::create(0);
      auto readCount = rt::test::AsyncTestState<std::size_t>::create(0);
      auto const receivedImage = rt::test::AsyncTestState<bool>::create(true);
      auto failNextPtr = std::make_shared<std::atomic_bool>(true);
      auto byteCache =
        rt::ResourceByteMemoryCache{runtime, std::bind_front(readEmptyAfterOneFailureAsync, failNextPtr, readCount)};
      auto loader = ResourceImageLoader{byteCache, cache, runtime};

      auto request = loader.requestThumbnail(kMissingResourceId,
                                             kPixelSize,
                                             [callbackCount, receivedImage](Glib::RefPtr<Gdk::Pixbuf> const& imagePtr)
                                             {
                                               receivedImage.set(static_cast<bool>(imagePtr));
                                               callbackCount.increment();
                                             });
      REQUIRE(request);
      REQUIRE(executor.tryDrainUntil([&] { return callbackCount.load() == 1; }));
      CHECK_FALSE(receivedImage.load());

      auto const retryReceivedImage = rt::test::AsyncTestState<bool>::create(true);
      auto retry =
        loader.requestThumbnail(kMissingResourceId,
                                kPixelSize,
                                [callbackCount, retryReceivedImage](Glib::RefPtr<Gdk::Pixbuf> const& imagePtr)
                                {
                                  retryReceivedImage.set(static_cast<bool>(imagePtr));
                                  callbackCount.increment();
                                });
      REQUIRE(retry);
      REQUIRE(executor.tryDrainUntil([&] { return callbackCount.load() == 2; }));
      CHECK(readCount.load() == 2);
      CHECK_FALSE(retryReceivedImage.load());

      runtime.requestStop();
      runtime.join();
    }

    SECTION("cancellation escapes without invoking the waiter")
    {
      auto const callbackCount = rt::test::AsyncTestState<std::size_t>::create(0);
      auto const readCount = rt::test::AsyncTestState<std::size_t>::create(0);
      auto byteCache = rt::ResourceByteMemoryCache{runtime, std::bind_front(cancelResourceReadAsync, readCount)};
      auto loader = ResourceImageLoader{byteCache, cache, runtime};

      auto request =
        loader.requestThumbnail(kMissingResourceId,
                                kPixelSize,
                                [callbackCount](Glib::RefPtr<Gdk::Pixbuf> const&) { callbackCount.increment(); });
      REQUIRE(request);
      REQUIRE(readCount.tryWaitUntil(1));

      runtime.requestStop();
      runtime.join();
      CHECK(callbackCount.load() == 0);
    }
  }

#ifdef AOBUS_HAS_SYSTEM_MEDIA

  TEST_CASE("ResourceByteMemoryCache - GTK derivatives share one owner-affine raw resource flight", "[concurrency]")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto const tempDir = ao::test::TempDir{};
    auto release = rt::test::AsyncBarrier{};
    auto executor = rt::test::QueuedExecutor{};
    auto runtime = async::Runtime{executor, 4};
    auto const ownerThread = std::this_thread::get_id();
    auto readCount = rt::test::AsyncTestState<std::size_t>::create(0);
    auto const pngBytes = encodePng(makePixbuf(256));
    auto byteCache = rt::ResourceByteMemoryCache{
      runtime, std::bind_front(readResourceAfterReleaseAsync, readCount, &release, pngBytes)};
    auto imageCache = ImageCache{200};
    auto imageLoader = ResourceImageLoader{byteCache, imageCache, runtime};
    auto artUrlCache = systemmedia::MprisArtUrlCache{byteCache, runtime, tempDir.path() / "shared-resource-bytes"};
    constexpr auto kResourceId = ResourceId{8181};
    auto urlCallbackCount = rt::test::AsyncTestState<std::size_t>::create(0);
    auto const nonEmptyUrlCount = rt::test::AsyncTestState<std::size_t>::create(0);
    auto callbacksOnOwner = rt::test::AsyncTestState<bool>::create(true);
    auto retireWork = utility::ScopedRegistration{[&]
                                                  {
                                                    release.release();
                                                    runtime.requestStop();
                                                    runtime.join();
                                                    executor.drain();
                                                  }};
    auto urlRequest =
      artUrlCache.requestUrl(kResourceId,
                             [ownerThread, callbacksOnOwner, urlCallbackCount, nonEmptyUrlCount](std::string result)
                             {
                               if (std::this_thread::get_id() != ownerThread)
                               {
                                 callbacksOnOwner.set(false);
                               }

                               if (!result.empty())
                               {
                                 nonEmptyUrlCount.increment();
                               }

                               urlCallbackCount.increment();
                             });
    REQUIRE(urlRequest);
    REQUIRE(executor.tryDrainUntil([&] { return readCount.load() == 1; }));

    auto imageCallbackCount = rt::test::AsyncTestState<std::size_t>::create(0);
    auto nonEmptyImageCount = rt::test::AsyncTestState<std::size_t>::create(0);
    auto const requestImage = [&](std::int32_t const physicalPixelSize)
    {
      return imageLoader.requestThumbnail(kResourceId,
                                          physicalPixelSize,
                                          [ownerThread, callbacksOnOwner, imageCallbackCount, nonEmptyImageCount](
                                            Glib::RefPtr<Gdk::Pixbuf> const& imagePtr)
                                          {
                                            if (std::this_thread::get_id() != ownerThread)
                                            {
                                              callbacksOnOwner.set(false);
                                            }

                                            if (imagePtr)
                                            {
                                              nonEmptyImageCount.increment();
                                            }

                                            imageCallbackCount.increment();
                                          });
    };
    auto smallRequest = requestImage(48);
    auto largeRequest = requestImage(96);
    REQUIRE(smallRequest);
    REQUIRE(largeRequest);
    CHECK(readCount.load() == 1);

    release.release();
    REQUIRE(executor.tryDrainUntil([&] { return urlCallbackCount.load() == 1 && imageCallbackCount.load() == 2; }));
    CHECK(imageLoader.getThumbnail(kResourceId, 48));
    CHECK(imageLoader.getThumbnail(kResourceId, 96));

    retireWork.reset();

    CHECK(callbacksOnOwner.load());
    CHECK(urlCallbackCount.load() == 1);
    CHECK(imageCallbackCount.load() == 2);
    CHECK(nonEmptyUrlCount.load() == 1);
    CHECK(nonEmptyImageCount.load() == 2);
    CHECK(readCount.load() == 1);
    CHECK(executor.queuedCount() == 0);
  }
#endif
} // namespace ao::gtk::test
