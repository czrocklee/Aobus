// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/lmdb/Environment.h>
#include <ao/lmdb/Transaction.h>

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

// LMDB native handles, kept opaque (see Environment.h).
struct MDB_cursor;
struct MDB_txn;

namespace ao::lmdb
{
  namespace detail
  {
    class DatabaseAccess;
    class ReservationWriterAccess;
  } // namespace detail

  class ReadTransaction;
  class WriteTransaction;

  /**
   * IntegerKeyDatabase - An LMDB DBI with native uint32 integer keys.
   */
  class IntegerKeyDatabase final
  {
  public:
    class Reader;
    class Writer;

    static Result<IntegerKeyDatabase> open(WriteTransaction& transaction, std::string const& name);
    static Result<IntegerKeyDatabase> openExisting(WriteTransaction& transaction, std::string const& name);

    Reader reader(ReadTransaction const& transaction) const;
    Writer writer(WriteTransaction& transaction) const;

  private:
    explicit IntegerKeyDatabase(DbiHandle dbi) noexcept
      : _dbi{dbi}
    {
    }

    DbiHandle _dbi;

    friend class detail::DatabaseAccess;
  };

  /**
   * ByteKeyDatabase - An LMDB DBI with non-empty byte-string keys.
   */
  class ByteKeyDatabase final
  {
  public:
    class Reader;
    class Writer;

    static Result<ByteKeyDatabase> open(WriteTransaction& transaction, std::string const& name);
    static Result<ByteKeyDatabase> openExisting(WriteTransaction& transaction, std::string const& name);
    static Result<ByteKeyDatabase> main(WriteTransaction& transaction);

    Reader reader(ReadTransaction const& transaction) const;
    Writer writer(WriteTransaction& transaction) const;

  private:
    explicit ByteKeyDatabase(DbiHandle dbi) noexcept
      : _dbi{dbi}
    {
    }

    DbiHandle _dbi;
  };

  /**
   * IntegerKeyDatabase::Reader - Read-only integer-key access within a transaction.
   *
   * The referenced owner must outlive operations on its borrowers and remain
   * active. Moving or replacing the owner invalidates existing bindings, even
   * if its native handle returns; self-move preserves them. Reader destruction
   * remains safe after the transaction ends; an iterator from a read-only
   * transaction must be destroyed before that transaction ends.
   */
  class IntegerKeyDatabase::Reader final
  {
  public:
    class Iterator;

    /**
     * KeyView - Raw integer-key bytes retained for storage-integrity checks.
     */
    class KeyView final
    {
    public:
      ~KeyView() = default;
      KeyView(KeyView const&) = default;
      KeyView& operator=(KeyView const&) = default;
      KeyView(KeyView&&) = default;
      KeyView& operator=(KeyView&&) = default;

      std::byte const* data() const noexcept { return _bytes.data(); }
      std::size_t size() const noexcept { return _bytes.size(); }
      bool empty() const noexcept { return _bytes.empty(); }
      auto begin() const noexcept { return _bytes.begin(); }
      auto end() const noexcept { return _bytes.end(); }
      std::span<std::byte const> bytes() const noexcept { return _bytes; }

      explicit operator std::uint32_t() const;

    private:
      explicit KeyView(std::span<std::byte const> bytes) noexcept
        : _bytes{bytes}
      {
      }

      std::span<std::byte const> _bytes;

      friend class Iterator;
    };

    struct EndSentinel
    {};
    using Value = std::pair<KeyView, std::span<std::byte const>>;

    Iterator begin() const;
    /// First record whose key is not less than `id`; equals end() when none.
    Iterator lowerBound(std::uint32_t id) const;
    EndSentinel end() const { return {}; }

    std::optional<std::span<std::byte const>> get(std::uint32_t id) const;
    std::size_t entryCount() const;
    std::uint32_t maxKey() const;

    ~Reader() = default;
    Reader(Reader const&) = default;
    Reader& operator=(Reader const&) = default;
    Reader(Reader&&) = default;
    Reader& operator=(Reader&&) = default;

  private:
    Reader(DbiHandle dbi, MDB_txn* transaction, ReadTransaction const& owner);

    // A read-only transaction's cursor is closed here and counted until then.
    // A write transaction disposes of its cursors itself, so they carry no count.
    struct MdbCursorDeleter final
    {
      std::size_t* openCursorCount = nullptr;
      void operator()(MDB_cursor* cursor) const noexcept;
    };

    using CursorPtr = std::unique_ptr<MDB_cursor, MdbCursorDeleter>;
    static CursorPtr create(MDB_txn* transaction, ReadTransaction const& owner, DbiHandle dbi);
    void ensureActive() const;

    DbiHandle _dbi;
    MDB_txn* _txn;
    ReadTransaction const* _owner;
    std::uint64_t _bindingGeneration;

    friend class IntegerKeyDatabase;
    friend class Writer;
  };

  class IntegerKeyDatabase::Reader::Iterator final
  {
  public:
    using iterator_category = std::input_iterator_tag;
    using value_type = Reader::Value;
    using difference_type = std::ptrdiff_t;
    using pointer = value_type const*;
    using reference = value_type const&;

    Iterator() = default;
    ~Iterator() noexcept;
    Iterator(Iterator&& other) noexcept;
    Iterator& operator=(Iterator&& other) noexcept;

    Iterator(Iterator const&) = delete;
    Iterator& operator=(Iterator const&) = delete;

    reference operator*() const;
    pointer operator->() const;

    Iterator& operator++();
    void operator++(std::int32_t) { ++*this; }
    bool operator==(Iterator const& other) const;
    bool operator==(EndSentinel /*unused*/) const { return *this == Iterator{}; }

  private:
    Iterator(MDB_txn* transaction, ReadTransaction const& owner, DbiHandle dbi);
    Iterator(MDB_txn* transaction,
             ReadTransaction const& owner,
             DbiHandle dbi,
             std::optional<std::uint32_t> optLowerBoundKey);

    void ensureActive() const;
    void next();

    Reader::CursorPtr _cursorPtr;
    Reader::Value _value{Reader::KeyView{std::span<std::byte const>{}}, std::span<std::byte const>{}};
    MDB_txn* _txn = nullptr;
    ReadTransaction const* _owner = nullptr;
    std::uint64_t _bindingGeneration = 0;

    friend class Reader;
  };

  /**
   * ByteKeyDatabase::Reader - Read-only byte-key access within a transaction.
   *
   * The referenced owner must outlive operations on its borrowers and remain
   * active. Moving or replacing the owner invalidates existing bindings, even
   * if its native handle returns; self-move preserves them. Reader destruction
   * remains safe after the transaction ends; an iterator from a read-only
   * transaction must be destroyed before that transaction ends.
   */
  class ByteKeyDatabase::Reader final
  {
  public:
    using KeyView = std::span<std::byte const>;
    struct EndSentinel
    {};
    using Value = std::pair<KeyView, std::span<std::byte const>>;
    class Iterator;

    Iterator begin() const;
    /**
     * Returns the first record whose key is not less than `key`.
     *
     * `key` must not be empty; use `begin()` to seek the first record.
     */
    Iterator lowerBound(std::span<std::byte const> key) const;
    EndSentinel end() const { return {}; }

    std::optional<std::span<std::byte const>> get(std::span<std::byte const> key) const;
    std::size_t entryCount() const;

    ~Reader() = default;
    Reader(Reader const&) = default;
    Reader& operator=(Reader const&) = default;
    Reader(Reader&&) = default;
    Reader& operator=(Reader&&) = default;

  private:
    Reader(DbiHandle dbi, MDB_txn* transaction, ReadTransaction const& owner);

    // A read-only transaction's cursor is closed here and counted until then.
    // A write transaction disposes of its cursors itself, so they carry no count.
    struct MdbCursorDeleter final
    {
      std::size_t* openCursorCount = nullptr;
      void operator()(MDB_cursor* cursor) const noexcept;
    };

    using CursorPtr = std::unique_ptr<MDB_cursor, MdbCursorDeleter>;
    static CursorPtr create(MDB_txn* transaction, ReadTransaction const& owner, DbiHandle dbi);
    void ensureActive() const;

    DbiHandle _dbi;
    MDB_txn* _txn;
    ReadTransaction const* _owner;
    std::uint64_t _bindingGeneration;

    friend class ByteKeyDatabase;
    friend class Writer;
  };

  class ByteKeyDatabase::Reader::Iterator final
  {
  public:
    using iterator_category = std::input_iterator_tag;
    using value_type = Reader::Value;
    using difference_type = std::ptrdiff_t;
    using pointer = value_type const*;
    using reference = value_type const&;

    Iterator() = default;
    ~Iterator() noexcept;
    Iterator(Iterator&& other) noexcept;
    Iterator& operator=(Iterator&& other) noexcept;

    Iterator(Iterator const&) = delete;
    Iterator& operator=(Iterator const&) = delete;

    reference operator*() const;
    pointer operator->() const;

    Iterator& operator++();
    void operator++(std::int32_t) { ++*this; }
    bool operator==(Iterator const& other) const;
    bool operator==(EndSentinel /*unused*/) const { return *this == Iterator{}; }

  private:
    Iterator(MDB_txn* transaction, ReadTransaction const& owner, DbiHandle dbi);
    Iterator(MDB_txn* transaction,
             ReadTransaction const& owner,
             DbiHandle dbi,
             std::span<std::byte const> lowerBoundKey);

    void ensureActive() const;
    void next();

    Reader::CursorPtr _cursorPtr;
    Reader::Value _value;
    MDB_txn* _txn = nullptr;
    ReadTransaction const* _owner = nullptr;
    std::uint64_t _bindingGeneration = 0;

    friend class Reader;
  };

  /**
   * IntegerKeyDatabase::Writer - Integer-key write access within a transaction.
   *
   * The referenced owner must outlive operations and remain active. Moving or
   * replacing it invalidates existing bindings, even if its native handle
   * returns; self-move preserves them. Destruction is safe after owner teardown.
   */
  class [[nodiscard]] IntegerKeyDatabase::Writer final
  {
  public:
    ~Writer() noexcept;

    Writer(Writer const&) = delete;
    Writer& operator=(Writer const&) = delete;
    Writer(Writer&& other) noexcept;
    Writer& operator=(Writer&& other) noexcept;

    Result<> create(std::uint32_t id, std::span<std::byte const> data);

    // The cached allocation value: the highest key stored at open, appended,
    // or raised since. It can exceed every stored key.
    std::uint32_t maxKey() const noexcept;
    // Raises the cached allocation value to at least `key`, so later appends
    // allocate above it even when no row with that key exists.
    void raiseMaxKey(std::uint32_t key) noexcept;
    Result<std::uint32_t> append(std::span<std::byte const> data);

    Result<> update(std::uint32_t id, std::span<std::byte const> data);

    bool tryDelete(std::uint32_t id);
    std::optional<std::span<std::byte const>> get(std::uint32_t id) const;
    Result<> clear();

  private:
    Writer(DbiHandle dbi, WriteTransaction& transaction);

    void ensureActive() const;

    Result<std::span<std::byte>> reserveCreate(std::uint32_t id, std::size_t size);
    Result<std::pair<std::uint32_t, std::span<std::byte>>> reserveAppend(std::size_t size);
    Result<std::span<std::byte>> reserveUpdate(std::uint32_t id, std::size_t size);

    DbiHandle _dbi;
    WriteTransaction* _txn;
    MDB_txn* _nativeTxn;
    std::uint64_t _bindingGeneration;
    Reader::CursorPtr _cursorPtr;
    std::uint32_t _lastId = 0;

    friend class IntegerKeyDatabase;
    friend class detail::ReservationWriterAccess;
  };

  /**
   * ByteKeyDatabase::Writer - Copied-value byte-key write access within a transaction.
   *
   * The referenced owner must outlive operations and remain active. Moving or
   * replacing it invalidates existing bindings, even if its native handle
   * returns; self-move preserves them. Destruction is safe after owner teardown.
   */
  class [[nodiscard]] ByteKeyDatabase::Writer final
  {
  public:
    ~Writer() noexcept;

    Writer(Writer const&) = delete;
    Writer& operator=(Writer const&) = delete;
    Writer(Writer&& other) noexcept;
    Writer& operator=(Writer&& other) noexcept;

    Result<> create(std::span<std::byte const> key, std::span<std::byte const> data);
    Result<> update(std::span<std::byte const> key, std::span<std::byte const> data);
    bool tryDelete(std::span<std::byte const> key);
    std::optional<std::span<std::byte const>> get(std::span<std::byte const> key) const;
    Result<> clear();

  private:
    Writer(DbiHandle dbi, WriteTransaction& transaction);

    void ensureActive() const;

    DbiHandle _dbi;
    WriteTransaction* _txn;
    MDB_txn* _nativeTxn;
    std::uint64_t _bindingGeneration;
    Reader::CursorPtr _cursorPtr;

    friend class ByteKeyDatabase;
  };
} // namespace ao::lmdb
