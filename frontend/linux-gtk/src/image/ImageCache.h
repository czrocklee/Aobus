// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>

#include <boost/unordered/unordered_flat_map.hpp>
#include <gdkmm/pixbuf.h>
#include <glibmm/refptr.h>

#include <cstddef>
#include <cstdint>
#include <list>

namespace ao::gtk
{
  /** Resource plus usage/size, so thumbnails and full-size images cannot collide. */
  struct ImageCacheKey final
  {
    ResourceId resourceId{kInvalidResourceId};
    std::int32_t physicalPixelSize{};
    bool fullSize = false;

    static ImageCacheKey thumbnail(ResourceId resourceId, std::int32_t physicalPixelSize) noexcept;
    static ImageCacheKey full(ResourceId resourceId) noexcept;

    bool operator==(ImageCacheKey const&) const = default;
  };

  struct ImageCacheKeyHash final
  {
    std::size_t operator()(ImageCacheKey const& key) const noexcept;
  };

  class ImageCache final
  {
  public:
    static constexpr std::size_t kDefaultMaxSize = 50;

    explicit ImageCache(std::size_t maxSize = kDefaultMaxSize);
    ~ImageCache();

    ImageCache(ImageCache const&) = delete;
    ImageCache& operator=(ImageCache const&) = delete;
    ImageCache(ImageCache&&) = delete;
    ImageCache& operator=(ImageCache&&) = delete;

    /** Returns an empty RefPtr when @p key is not cached. */
    Glib::RefPtr<Gdk::Pixbuf> get(ImageCacheKey key);

    void put(ImageCacheKey key, Glib::RefPtr<Gdk::Pixbuf> const& pixbufPtr);

    void clear();

  private:
    struct CacheEntry final
    {
      ImageCacheKey key;
      Glib::RefPtr<Gdk::Pixbuf> pixbufPtr;
    };

    std::size_t _maxSize;
    std::list<CacheEntry> _entries;
    boost::unordered_flat_map<ImageCacheKey, std::list<CacheEntry>::iterator, ImageCacheKeyHash> _entryByKey;
  };
} // namespace ao::gtk
