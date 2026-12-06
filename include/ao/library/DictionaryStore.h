// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/lmdb/Database.h>
#include <ao/lmdb/Transaction.h>

#include <boost/unordered/unordered_flat_set.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>

namespace ao::library
{
  namespace detail
  {
    class DictionaryTerms;
    class LibraryIdentity;

    inline constexpr std::uint32_t kDictionaryReadCacheCapacity = 4096;
  }

  class WriteTransaction;
  class MusicLibrary;

  /**
   * DictionaryStore - Stores id → string mappings with in-memory string → id index.
   *
   * Uses LMDB for persistent storage (id → string) and builds an in-memory
   * hash map for fast string → id lookups when loaded.
   */
  class DictionaryStore final
  {
  public:
    class Writer;

    DictionaryStore(DictionaryStore&&) = delete;
    DictionaryStore& operator=(DictionaryStore&&) = delete;
    DictionaryStore(DictionaryStore const&) = delete;
    DictionaryStore& operator=(DictionaryStore const&) = delete;
    ~DictionaryStore() = default;

    /**
     * Look up a string by its ID using in-memory index.
     * @param id The dictionary ID
     * @return A borrowed view that remains valid until this store is destroyed.
     *         Published non-empty entries are immutable.
     * Passing zero or an out-of-range ID violates the caller contract.
     */
    std::string_view get(DictionaryId id) const;

    /**
     * Look up a string by its ID, returning a default if the ID is invalid.
     * @param id The dictionary ID
     * @param defaultValue Value to return when id is 0 or out of range
     * @return The stored string as a borrowed view, or defaultValue. A stored
     *         non-empty view remains valid until this store is destroyed.
     */
    std::string_view getOrDefault(DictionaryId id, std::string_view defaultValue = {}) const;

    /// A published ID yields its borrowed text, including an empty string, for the lifetime of this store.
    /// A zero or unknown ID yields std::nullopt.
    /// Takes no lock, so publication and refresh never block it; get() and
    /// getOrDefault() share this path.
    std::optional<std::string_view> findText(DictionaryId id) const;

    /**
     * Look up a committed ID by its canonical stored text.
     * Callers admitting external text must normalize it to NFC first.
     * @return The committed ID, or std::nullopt when the text is absent.
     */
    std::optional<DictionaryId> findId(std::string_view str) const;

    /**
     * Return the process-local committed dictionary generation.
     * Advances once per non-empty local publication or external tail refresh.
     * One refresh may observe several external transactions.
     */
    std::uint64_t generation() const;

    /**
     * Get the total number of dictionary entries.
     * @return The number of entries
     */
    std::size_t size() const;

  private:
    DictionaryStore(lmdb::IntegerKeyDatabase db,
                    lmdb::ReadTransaction const& transaction,
                    detail::LibraryIdentity const& identity);

    void refresh(lmdb::IntegerKeyDatabase::Reader const& reader);

    // The text of every prepared ID, at index ID - 1. Entries live in blocks
    // that double in size, from 1,024 entries to enough for every 32-bit ID. A
    // block is allocated uninitialized when its first entry is appended and
    // freed when that entry is removed, and each entry is constructed and
    // destroyed in place, so the unused part of a block costs neither memory
    // nor time. A block never moves or resizes, so an entry keeps its address
    // while later entries are appended or removed. Appending and removing
    // require the owner's exclusive _mutex; reading an entry needs only that
    // the entry was appended before the read, as publication guarantees for
    // findText().
    class TextTable final
    {
    public:
      TextTable() = default;
      TextTable(TextTable const&) = delete;
      TextTable& operator=(TextTable const&) = delete;
      TextTable(TextTable&&) = delete;
      TextTable& operator=(TextTable&&) = delete;
      ~TextTable();

      std::size_t size() const noexcept { return _size; }

      std::string const& operator[](std::size_t index) const noexcept;

      void append(std::string text);
      void popBack() noexcept;

    private:
      static constexpr std::size_t kFirstBlockBits = 10;
      // Block b holds 2^(b + 10) entries; 23 blocks cover IDs up to 2^32 - 1.
      static constexpr std::size_t kBlockCount = 33 - kFirstBlockBits;

      struct Location final
      {
        std::size_t block;
        std::size_t offset;
      };

      static Location locate(std::size_t index) noexcept;
      static std::size_t blockCapacity(std::size_t block) noexcept;

      std::array<std::string*, kBlockCount> _blocks{};
      std::size_t _size = 0;
    };

    struct DictHash final
    {
      using is_transparent = void;
      TextTable const* texts;

      std::size_t operator()(DictionaryId id) const { return std::hash<std::string_view>{}((*texts)[id.raw() - 1]); }

      std::size_t operator()(std::string_view str) const { return std::hash<std::string_view>{}(str); }
    };

    struct DictEqual final
    {
      using is_transparent = void;
      TextTable const* texts;

      bool operator()(DictionaryId lhs, DictionaryId rhs) const
      {
        return (*texts)[lhs.raw() - 1] == (*texts)[rhs.raw() - 1];
      }

      bool operator()(DictionaryId id, std::string_view str) const { return (*texts)[id.raw() - 1] == str; }

      bool operator()(std::string_view str, DictionaryId id) const { return (*texts)[id.raw() - 1] == str; }
    };

    // Requires _mutex. The reverse index may already contain a prepared, hidden tail.
    std::optional<DictionaryId> findPublishedId(std::string_view text) const;
    std::uint64_t bindSymbols(std::span<std::string const> symbols, std::span<DictionaryId> ids) const;

    lmdb::IntegerKeyDatabase _database;
    detail::LibraryIdentity const* _identity;

    // Serializes the complete native-write/publish boundary. LMDB itself has one
    // writer, but this gate begins before the native transaction so allocation and
    // in-process publication share the same order.
    mutable std::mutex _writerMutex;

    // A local commit and a refresh importing a newer LMDB snapshot must not
    // install the same tail twice. Ordinary readers do not take this lock.
    std::mutex _tailPublicationMutex;

    // Protects the indices and their visible prefix, never held across LMDB
    // commit. findText() reads the visible prefix of _texts without it.
    mutable std::shared_mutex _mutex;

    // The number of published IDs. Only a holder of the exclusive _mutex
    // stores it, with release ordering after appending the entries it
    // publishes; findText() loads it with acquire ordering, which makes those
    // entries visible without _mutex. Loads under _mutex may be relaxed.
    std::atomic<std::size_t> _publishedSize{0};

    // In-memory index: id → string, the owner of all strings. Entries keep
    // their addresses, so a string_view returned by get() remains valid until
    // the store is destroyed.
    TextTable _texts;

    // In-memory index: string_view → id (transparent lookup)
    boost::unordered_flat_set<DictionaryId, DictHash, DictEqual> _stringToId;

    std::uint64_t _generation = 1;

    friend class DictionaryReadContext;
    friend class TrackBuilder;
    friend class WriteTransaction;
    friend class MusicLibrary;
  };

  /**
   * Transaction-local dictionary interning port.
   *
   * New mappings are written into the owning LMDB transaction and remain hidden
   * from DictionaryStore readers until WriteTransaction::commit succeeds.
   */
  class [[nodiscard]] DictionaryStore::Writer final
  {
  public:
    ~Writer();

    Writer(Writer const&) = delete;
    Writer& operator=(Writer const&) = delete;
    Writer(Writer&&) noexcept;
    Writer& operator=(Writer&&) noexcept;

    Result<DictionaryId> intern(std::string_view value);

  private:
    Writer(DictionaryStore& dictionary, lmdb::WriteTransaction& transaction);

    std::optional<std::string_view> findText(DictionaryId id) const;
    void preparePublication();
    void publish() noexcept;
    void rollbackPublication() noexcept;

    struct Impl;
    std::unique_ptr<Impl> _implPtr;

    friend class TrackWriter;
    friend class WriteTransaction;
    friend class detail::DictionaryTerms;
  };

  /**
   * Reuses immutable dictionary values during one bounded read batch.
   *
   * The cache is not thread-safe. It borrows values from the DictionaryStore
   * and must not outlive that store. Its collision-replacing table has bounded
   * memory; eviction only causes a later store read and never changes results.
   * Empty values are deliberately not cached; a later read simply consults the
   * store again.
   */
  class DictionaryReadCache final
  {
  public:
    explicit DictionaryReadCache(DictionaryStore const& dictionary);

    std::string_view get(DictionaryId id);
    DictionaryStore const& dictionary() const noexcept;

  private:
    struct Entry final
    {
      DictionaryId id{};
      std::string_view value{};
    };

    DictionaryStore const* _dictionary;
    std::unique_ptr<std::array<Entry, detail::kDictionaryReadCacheCapacity>> _entriesPtr;
  };

  /**
   * Bounded synchronous dictionary context for query and format evaluation.
   *
   * The context borrows the store and optional batch cache. It must not outlive
   * either owner and does not provide a multi-call dictionary snapshot.
   */
  class DictionaryReadContext final
  {
  public:
    explicit DictionaryReadContext(DictionaryStore const& dictionary);
    explicit DictionaryReadContext(DictionaryReadCache& cache);

    std::uint64_t bind(std::span<std::string const> symbols, std::span<DictionaryId> ids) const;
    std::string_view get(DictionaryId id);

  private:
    DictionaryStore const* _dictionary;
    DictionaryReadCache* _cache = nullptr;
  };
} // namespace ao::library
