// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/image/ResourceImageLoader.h"

#include "linux-gtk/image/ImageCache.h"
#include "linux-gtk/image/ImageRenderPolicy.h"
#include <ao/CoreIds.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/rt/Log.h>
#include <ao/rt/resource/ResourceByteMemoryCache.h>
#include <ao/rt/resource/ResourceBytes.h>
#include <ao/utility/ByteView.h>

#include <gdkmm/pixbuf.h>
#include <gdkmm/pixbufloader.h>
#include <glibmm/error.h>
#include <glibmm/refptr.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>

namespace ao::gtk
{
  namespace
  {
    constexpr std::int32_t kMaximumDecodedDimension = 8192;
    constexpr std::uint64_t kMaximumDecodedPixels = 32'000'000;
    constexpr std::size_t kDecodeInputChunkBytes = 4096;

    bool isWithinDimensionLimits(std::int32_t const width, std::int32_t const height)
    {
      if (width <= 0 || height <= 0 || width > kMaximumDecodedDimension || height > kMaximumDecodedDimension)
      {
        return false;
      }

      return static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) <= kMaximumDecodedPixels;
    }

    // A decode that ends without a pixbuf carries the reason it was refused,
    // so the caller can log it like a thrown decode error.
    struct DecodedImage final
    {
      Glib::RefPtr<Gdk::Pixbuf> pixbufPtr{};
      std::optional<std::string> optRejectReason{};
    };

    DecodedImage decodePixbuf(std::span<std::byte const> const bytes, ImageCacheKey const key)
    {
      auto loaderPtr = Gdk::PixbufLoader::create();
      bool sizePrepared = false;
      bool rejected = false;
      std::int32_t preparedWidth = 0;
      std::int32_t preparedHeight = 0;
      [[maybe_unused]] auto const sizeConnection = loaderPtr->signal_size_prepared().connect(
        [&](std::int32_t const width, std::int32_t const height)
        {
          sizePrepared = true;
          preparedWidth = width;
          preparedHeight = height;

          if (!isWithinDimensionLimits(width, height))
          {
            rejected = true;
            loaderPtr->set_size(1, 1);
            return;
          }

          if (!key.fullSize)
          {
            auto const target = std::max(1, key.physicalPixelSize);
            auto targetWidth = target;
            auto targetHeight = target;

            if (width > height)
            {
              targetHeight =
                std::max(1, static_cast<std::int32_t>((static_cast<std::int64_t>(height) * target) / width));
            }
            else
            {
              targetWidth =
                std::max(1, static_cast<std::int32_t>((static_cast<std::int64_t>(width) * target) / height));
            }

            loaderPtr->set_size(targetWidth, targetHeight);
          }
        });

      std::size_t offset = 0;

      while (offset < bytes.size() && !rejected)
      {
        auto const chunkSize = std::min(kDecodeInputChunkBytes, bytes.size() - offset);
        // Gdk's C API consumes the same raw object representation as unsigned bytes.
        auto const* chunk = utility::bytes::unsignedCharData(bytes.subspan(offset, chunkSize));
        loaderPtr->write(chunk, chunkSize);
        offset += chunkSize;
      }

      try
      {
        loaderPtr->close();
      }
      catch (Glib::Error const&)
      {
        if (!rejected)
        {
          throw;
        }
      }

      auto optRejectReason = std::optional<std::string>{};

      if (rejected)
      {
        optRejectReason =
          std::format("rejected {}x{} beyond the decode dimension limits", preparedWidth, preparedHeight);
      }
      else if (!sizePrepared)
      {
        optRejectReason = std::string{"no image dimensions were prepared"};
      }

      return DecodedImage{
        .pixbufPtr = rejected || !sizePrepared ? Glib::RefPtr<Gdk::Pixbuf>{} : loaderPtr->get_pixbuf(),
        .optRejectReason = std::move(optRejectReason),
      };
    }
  } // namespace

  ResourceImageLoader::ResourceImageLoader(rt::ResourceByteMemoryCache& byteCache,
                                           ImageCache& cache,
                                           async::Runtime& runtime)
    : _byteCache{byteCache}, _cache{cache}, _runtime{runtime}
  {
  }

  ResourceImageLoader::~ResourceImageLoader()
  {
    _scope.cancelAll();
    _requests.clear();
  }

  Glib::RefPtr<Gdk::Pixbuf> ResourceImageLoader::getFull(ResourceId const resourceId)
  {
    return get(ImageCacheKey::full(resourceId));
  }

  Glib::RefPtr<Gdk::Pixbuf> ResourceImageLoader::getThumbnail(ResourceId const resourceId,
                                                              std::int32_t const physicalPixelSize)
  {
    auto const requiredPixels = std::max(1, physicalPixelSize);
    auto const cachedPtr = get(ImageCacheKey::thumbnail(resourceId, requiredPixels));

    if (!cachedPtr)
    {
      return {};
    }

    auto const largestDimension = std::max(cachedPtr->get_width(), cachedPtr->get_height());
    return largestDimension >= requiredPixels ? cachedPtr : Glib::RefPtr<Gdk::Pixbuf>{};
  }

  ResourceImageLoader::Request ResourceImageLoader::requestFull(ResourceId const resourceId, OnImageReady onReady)
  {
    return request(ImageCacheKey::full(resourceId), std::move(onReady));
  }

  ResourceImageLoader::Request ResourceImageLoader::requestThumbnail(ResourceId const resourceId,
                                                                     std::int32_t const physicalPixelSize,
                                                                     OnImageReady onReady)
  {
    return request(ImageCacheKey::thumbnail(resourceId, std::max(1, physicalPixelSize)), std::move(onReady));
  }

  ResourceImageLoader::Request ResourceImageLoader::requestHighQualityRender(Glib::RefPtr<Gdk::Pixbuf> sourcePixbufPtr,
                                                                             RenderTarget const renderedSize,
                                                                             OnImageReady onReady)
  {
    if (!sourcePixbufPtr || renderedSize.width <= 0 || renderedSize.height <= 0)
    {
      if (onReady)
      {
        onReady({});
      }

      return {};
    }

    return _runtime.spawnCancellable(
      [runtime = &_runtime, sourcePixbufPtr = std::move(sourcePixbufPtr), renderedSize, onReady = std::move(onReady)](
        std::stop_token const stopToken) mutable
      { return renderAsync(runtime, std::move(sourcePixbufPtr), renderedSize, std::move(onReady), stopToken); },
      "GTK high-quality image render workflow");
  }

  void ResourceImageLoader::prefetchThumbnail(ResourceId const resourceId, std::int32_t const physicalPixelSize)
  {
    prefetch(ImageCacheKey::thumbnail(resourceId, std::max(1, physicalPixelSize)));
  }

  Glib::RefPtr<Gdk::Pixbuf> ResourceImageLoader::get(ImageCacheKey const key)
  {
    if (key.resourceId == kInvalidResourceId)
    {
      return {};
    }

    return _cache.get(key);
  }

  ResourceImageLoader::Request ResourceImageLoader::request(ImageCacheKey const key, OnImageReady onReady)
  {
    if (key.resourceId == kInvalidResourceId)
    {
      if (onReady)
      {
        onReady(Glib::RefPtr<Gdk::Pixbuf>{});
      }

      return {};
    }

    auto const cachedPtr = key.fullSize ? getFull(key.resourceId) : getThumbnail(key.resourceId, key.physicalPixelSize);

    if (cachedPtr)
    {
      if (onReady)
      {
        onReady(cachedPtr);
      }

      return {};
    }

    auto callback = decltype(_requests)::Callback{};

    if (onReady)
    {
      callback = [onReady = std::move(onReady)](Glib::RefPtr<Gdk::Pixbuf> const& imagePtr) { onReady(imagePtr); };
    }

    return _requests.request(
      key, std::move(callback), [this, key](Requests::FlightToken token) { requestBytes(key, std::move(token)); });
  }

  void ResourceImageLoader::prefetch(ImageCacheKey const key)
  {
    if (key.resourceId == kInvalidResourceId)
    {
      return;
    }

    auto const cachedPtr = key.fullSize ? getFull(key.resourceId) : getThumbnail(key.resourceId, key.physicalPixelSize);

    if (cachedPtr)
    {
      return;
    }

    _requests.prefetch(key, [this, key](Requests::FlightToken token) { requestBytes(key, std::move(token)); });
  }

  void ResourceImageLoader::requestBytes(ImageCacheKey const key, Requests::FlightToken token)
  {
    auto dependency = _byteCache.request(key.resourceId,
                                         [this, key, token](rt::ResourceBytes bytes) mutable
                                         { spawnDecode(key, std::move(token), std::move(bytes)); });
    _requests.tryRetainDependency(token, std::move(dependency));
  }

  void ResourceImageLoader::spawnDecode(ImageCacheKey const key, Requests::FlightToken token, rt::ResourceBytes bytes)
  {
    // Runtime and its task service outlive this loader. Loader-owned state is
    // touched only after the cancellation-checked callback-executor hop.
    _runtime.spawnWithLifetime(
      _scope,
      [loader = this, runtime = &_runtime, key, token = std::move(token), bytes = std::move(bytes)](
        std::stop_token const stopToken) mutable
      { return decodeAsync(loader, runtime, key, std::move(token), std::move(bytes), stopToken); },
      "GTK resource image decode workflow");
  }

  async::Task<void> ResourceImageLoader::decodeAsync(ResourceImageLoader* const loader,
                                                     async::Runtime* const runtime,
                                                     ImageCacheKey const key,
                                                     Requests::FlightToken token,
                                                     rt::ResourceBytes bytes,
                                                     std::stop_token const stopToken)
  {
    auto decodedPtr = Glib::RefPtr<Gdk::Pixbuf>{};
    auto optDecodeError = std::optional<std::string>{};

    co_await runtime->resumeOnWorkerAsync(stopToken);

    // Empty bytes are the byte cache's legitimate result for a resource
    // without image content, not a decode failure: the request settles
    // empty without caching and stays silent.
    if (!bytes.empty())
    {
      try
      {
        auto const decoded = decodePixbuf(bytes.view(), key);
        decodedPtr = std::move(decoded.pixbufPtr);
        optDecodeError = std::move(decoded.optRejectReason);
      }
      catch (Glib::Error const& e)
      {
        decodedPtr.reset();
        optDecodeError = e.what();
      }
    }

    co_await runtime->resumeOnCallbackExecutorAsync(stopToken);

    // Failed decodes are not cached, so a corrupt or refused resource would
    // re-decode on every request (for example while scrolling). Log the first
    // failure per resource — a thrown error or a soft dimension reject — to
    // surface broken art without flooding.
    if (optDecodeError && loader->_decodeFailureLog.insert(key.resourceId).second)
    {
      APP_LOG_WARN("ResourceImageLoader: Failed to decode resource {}: {}", key.resourceId.raw(), *optDecodeError);
    }

    if (decodedPtr && !loader->get(key))
    {
      loader->_cache.put(key, decodedPtr);
    }

    loader->_requests.complete(token, decodedPtr);
  }

  async::Task<void> ResourceImageLoader::renderAsync(async::Runtime* const runtime,
                                                     Glib::RefPtr<Gdk::Pixbuf> sourcePixbufPtr,
                                                     RenderTarget const renderedSize,
                                                     OnImageReady onReady,
                                                     std::stop_token const stopToken)
  {
    auto renderedPixbufPtr = Glib::RefPtr<Gdk::Pixbuf>{};

    co_await runtime->resumeOnWorkerAsync(stopToken);

    try
    {
      // Pixbuf pixel storage is immutable for the duration of this request.
      // GTK widgets and textures remain confined to the callback executor.
      renderedPixbufPtr =
        sourcePixbufPtr->scale_simple(renderedSize.width, renderedSize.height, Gdk::InterpType::HYPER);
    }
    catch (Glib::Error const& e)
    {
      // Render failures are not deduplicated by design: the render task has
      // no resource identity to key on, and renders re-run per resize rather
      // than per scroll request, so the log stays bounded by the failure rate.
      renderedPixbufPtr.reset();
      APP_LOG_WARN(
        "ResourceImageLoader: Failed to render image to {}x{}: {}", renderedSize.width, renderedSize.height, e.what());
    }

    co_await runtime->resumeOnCallbackExecutorAsync(stopToken);

    if (onReady)
    {
      onReady(renderedPixbufPtr);
    }
  }
} // namespace ao::gtk
