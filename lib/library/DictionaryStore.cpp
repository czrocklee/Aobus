// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/library/DictionaryStore.h>

#include "DictionaryTerms.h"
#include "TextAdmission.h"
#include "WriteTransactionAccess.h"
#include "detail/LibraryError.h"
#include "lmdb/detail/TransactionFailure.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/lmdb/Database.h>
#include <ao/lmdb/Transaction.h>
#include <ao/utility/ByteView.h>

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ao::library
{
  DictionaryStore::DictionaryStore(lmdb::IntegerKeyDatabase db,
                                   lmdb::ReadTransaction const& transaction,
                                   detail::LibraryIdentity const& identity)
    : _database{std::move(db)}, _identity{&identity}, _stringToId{0, DictHash{&_texts}, DictEqual{&_texts}}
  {
    auto const reader = _database.reader(transaction);
    _stringToId.reserve(reader.entryCount());

    for (auto const& [rawKey, buf] : reader)
    {
      if (rawKey.size() != sizeof(std::uint32_t))
      {
        detail::throwLibraryError(
          Error::Code::CorruptData, std::format("Dictionary database contains a {}-byte integer key", rawKey.size()));
      }

      std::uint32_t rawId = 0;
      std::memcpy(&rawId, rawKey.data(), sizeof(rawId));

      if (auto const expectedId = _texts.size() + 1U; static_cast<std::size_t>(rawId) != expectedId)
      {
        detail::throwLibraryError(
          Error::Code::CorruptData,
          std::format("Dictionary ids are not the dense range 1..N: expected {}, found {}", expectedId, rawId));
      }

      auto const text = utility::bytes::stringView(buf);

      if (auto validationRes = detail::validatePersistedLibraryText(text, "Dictionary entry"); !validationRes)
      {
        auto error = std::move(validationRes.error());
        error.message = std::format("Dictionary entry {} failed text validation: {}", rawId, error.message);
        detail::throwLibraryError(std::move(error));
      }

      _texts.append(std::string{text});

      if (!_stringToId.insert(DictionaryId{rawId}).second)
      {
        detail::throwLibraryError(Error::Code::CorruptData, "Dictionary database contains duplicate text values");
      }
    }

    _publishedSize.store(_texts.size(), std::memory_order_relaxed);
  }

  void DictionaryStore::refresh(lmdb::IntegerKeyDatabase::Reader const& reader)
  {
    auto const count = reader.entryCount();

    if (count <= _publishedSize.load(std::memory_order_acquire))
    {
      return;
    }

    // Only a snapshot that actually needs more ids takes this slow path.
    // If it observed the local native commit before publish(), wait for that
    // publication instead of appending its prepared tail a second time.
    auto const publicationLock = std::scoped_lock{_tailPublicationMutex};
    auto const lock = std::scoped_lock{_mutex};
    auto const previousSize = _publishedSize.load(std::memory_order_relaxed);

    if (count <= previousSize)
    {
      return;
    }

    _stringToId.reserve(count);

    try
    {
      for (auto index = previousSize; index < count; ++index)
      {
        auto const id = DictionaryId{static_cast<std::uint32_t>(index + 1U)};
        auto const optBytes = reader.get(id.raw());
        AO_INVARIANT(optBytes, "Committed dictionary tail is not dense");
        auto const text = utility::bytes::stringView(*optBytes);
        auto const validRes = detail::validatePersistedLibraryText(text, "Dictionary entry");
        AO_INVARIANT(validRes, "Committed dictionary tail contains invalid text");
        _texts.append(std::string{text});
        auto const inserted = _stringToId.insert(id).second;
        AO_INVARIANT(inserted, "Committed dictionary tail rebinds existing text");
      }
    }
    catch (...)
    {
      while (_texts.size() > previousSize)
      {
        _stringToId.erase(DictionaryId{static_cast<std::uint32_t>(_texts.size())});
        _texts.popBack();
      }

      throw;
    }

    _publishedSize.store(count, std::memory_order_release);
    ++_generation;
  }

  DictionaryStore::TextTable::Location DictionaryStore::TextTable::locate(std::size_t index) noexcept
  {
    auto const biased = index + (std::size_t{1} << kFirstBlockBits);
    auto const highBit = static_cast<std::size_t>(std::bit_width(biased)) - 1;
    return Location{.block = highBit - kFirstBlockBits, .offset = biased - (std::size_t{1} << highBit)};
  }

  std::size_t DictionaryStore::TextTable::blockCapacity(std::size_t const block) noexcept
  {
    return std::size_t{1} << (block + kFirstBlockBits);
  }

  DictionaryStore::TextTable::~TextTable()
  {
    while (_size != 0)
    {
      popBack();
    }
  }

  std::string const& DictionaryStore::TextTable::operator[](std::size_t index) const noexcept
  {
    auto const [block, offset] = locate(index);
    return _blocks[block][offset];
  }

  void DictionaryStore::TextTable::append(std::string text)
  {
    auto const [block, offset] = locate(_size);

    if (offset == 0)
    {
      _blocks[block] = std::allocator<std::string>{}.allocate(blockCapacity(block));
    }

    std::construct_at(_blocks[block] + offset, std::move(text));
    ++_size;
  }

  void DictionaryStore::TextTable::popBack() noexcept
  {
    AO_EXPECTS(_size != 0);
    --_size;
    auto const [block, offset] = locate(_size);
    std::destroy_at(_blocks[block] + offset);

    if (offset == 0)
    {
      std::allocator<std::string>{}.deallocate(std::exchange(_blocks[block], nullptr), blockCapacity(block));
    }
  }

  std::string_view DictionaryStore::get(DictionaryId id) const
  {
    auto const optText = findText(id);
    AO_EXPECTS(optText, "Invalid dictionary ID");
    return *optText;
  }

  std::string_view DictionaryStore::getOrDefault(DictionaryId id, std::string_view defaultValue) const
  {
    return findText(id).value_or(defaultValue);
  }

  std::optional<std::string_view> DictionaryStore::findText(DictionaryId id) const
  {
    // Acquiring the published size makes every entry below it, and the block
    // holding it, visible without _mutex. Entries never move or change once
    // published, so a concurrent append or rollback above it cannot race.
    if (id == kInvalidDictionaryId || id.raw() > _publishedSize.load(std::memory_order_acquire))
    {
      return std::nullopt;
    }

    return _texts[id.raw() - 1];
  }

  std::optional<DictionaryId> DictionaryStore::findId(std::string_view str) const
  {
    auto const lock = std::shared_lock{_mutex};
    return findPublishedId(str);
  }

  std::optional<DictionaryId> DictionaryStore::findPublishedId(std::string_view text) const
  {
    if (auto const it = _stringToId.find(text);
        it != _stringToId.end() && it->raw() <= _publishedSize.load(std::memory_order_relaxed))
    {
      return *it;
    }

    return std::nullopt;
  }

  std::uint64_t DictionaryStore::generation() const
  {
    auto const lock = std::shared_lock{_mutex};
    return _generation;
  }

  std::size_t DictionaryStore::size() const
  {
    return _publishedSize.load(std::memory_order_acquire);
  }

  std::uint64_t DictionaryStore::bindSymbols(std::span<std::string const> symbols, std::span<DictionaryId> ids) const
  {
    AO_EXPECTS(symbols.size() == ids.size());
    auto const lock = std::shared_lock{_mutex};

    for (std::size_t index = 0; index < symbols.size(); ++index)
    {
      ids[index] = findPublishedId(symbols[index]).value_or(kInvalidDictionaryId);
    }

    return _generation;
  }

  struct DictionaryStore::Writer::Impl final
  {
    Impl(DictionaryStore& owner, lmdb::WriteTransaction& writeTransaction)
      : dictionary{&owner}, transaction{&writeTransaction}
    {
      auto const committedSize = dictionary->_publishedSize.load(std::memory_order_acquire);
      nextId =
        committedSize < std::numeric_limits<std::uint32_t>::max() ? static_cast<std::uint32_t>(committedSize) + 1 : 0;
    }

    ~Impl() { rollbackPublication(); }

    Impl(Impl const&) = delete;
    Impl& operator=(Impl const&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    std::optional<std::string_view> findText(DictionaryId id) const
    {
      // Successful inserts append one iterator per dense ID in first-use order.
      if (!delta.empty() && id >= delta.front()->second)
      {
        auto const offset = id.raw() - delta.front()->second.raw();

        if (offset >= delta.size())
        {
          return std::nullopt;
        }

        return delta[offset]->first;
      }

      return dictionary->findText(id);
    }

    std::optional<DictionaryId> findExactId(std::string_view value) const
    {
      if (auto const optId = dictionary->findId(value); optId)
      {
        return optId;
      }

      if (auto const it = overlay.find(value); it != overlay.end())
      {
        return it->second;
      }

      return std::nullopt;
    }

    Result<DictionaryId> intern(std::string_view value)
    {
      AO_EXPECTS(transaction->isActive(), "Dictionary writer transaction is no longer active");

      // The exact fast path avoids Unicode work for repeated values already
      // admitted by this store. A match is necessarily valid NFC because the
      // persisted and publication boundaries enforce that invariant.
      if (auto const optId = findExactId(value); optId)
      {
        return *optId;
      }

      auto normalizedRes = detail::normalizeLibraryText(value, "Dictionary text");

      if (!normalizedRes)
      {
        return std::unexpected{std::move(normalizedRes.error())};
      }

      if (*normalizedRes != value)
      {
        if (auto const optId = findExactId(*normalizedRes); optId)
        {
          return *optId;
        }
      }

      auto const [it, inserted] = overlay.try_emplace(std::move(*normalizedRes));
      AO_INVARIANT(inserted);
      return writeNew(it);
    }

    // Both ordinary intern and capture handoff supply a newly admitted overlay node.
    // Only a successful LMDB create consumes its ID and keeps its publication slot.
    Result<DictionaryId> writeNew(detail::DictionaryEntries::iterator entry)
    {
      if (nextId == 0)
      {
        overlay.erase(entry);
        return makeError(Error::Code::ResourceExhausted, "Dictionary ID space exhausted");
      }

      auto const id = DictionaryId{nextId};
      auto const previousSize = delta.size();
      auto res = Result<>{};

      try
      {
        if (!optWriter)
        {
          optWriter.emplace(dictionary->_database.writer(*transaction));
        }

        delta.push_back(entry);
        res = optWriter->create(id.raw(), utility::bytes::view(entry->first));
      }
      catch (...)
      {
        delta.resize(previousSize);
        overlay.erase(entry);
        throw;
      }

      if (!res)
      {
        delta.pop_back();
        overlay.erase(entry);
        return std::unexpected{std::move(res.error())};
      }

      entry->second = id;
      nextId = nextId == std::numeric_limits<std::uint32_t>::max() ? 0 : nextId + 1;
      return id;
    }

    void preparePublication()
    {
      if (delta.empty())
      {
        return;
      }

      publicationLock = std::unique_lock{dictionary->_tailPublicationMutex};
      auto const lock = std::scoped_lock{dictionary->_mutex};
      auto const expectedFirstId =
        static_cast<std::uint32_t>(dictionary->_publishedSize.load(std::memory_order_relaxed)) + 1;

      AO_INVARIANT(
        delta.front()->second.raw() == expectedFirstId, "Dictionary publication order changed during a library write");

      // Perform every allocation before native commit. Readers filter both
      // indices by _publishedSize, including if preparation throws partway.
      // WriteTransaction rolls that hidden tail back before releasing the gate.
      dictionary->_stringToId.reserve(dictionary->_stringToId.size() + delta.size());

      for (auto const& entry : delta)
      {
        auto node = overlay.extract(entry);
        dictionary->_texts.append(std::move(node.key()));
        auto const inserted = dictionary->_stringToId.insert(node.mapped()).second;
        AO_INVARIANT(inserted, "Dictionary publication would rebind an existing string");
        ++insertedCount;
      }

      delta.clear();
    }

    void publish() noexcept
    {
      if (!publicationLock.owns_lock())
      {
        return;
      }

      {
        auto const lock = std::scoped_lock{dictionary->_mutex};
        dictionary->_publishedSize.store(dictionary->_texts.size(), std::memory_order_release);
        dictionary->_generation++;
      }
      publicationLock.unlock();
    }

    void rollbackPublication() noexcept
    {
      if (!publicationLock.owns_lock())
      {
        return;
      }

      {
        auto const lock = std::scoped_lock{dictionary->_mutex};

        auto const publishedSize = dictionary->_publishedSize.load(std::memory_order_relaxed);

        // Extracted iterators are no longer valid. The indexed tail is exactly the
        // dense prefix of hidden rows whose reverse-index insertion succeeded.
        while (insertedCount != 0)
        {
          auto const id = DictionaryId{static_cast<std::uint32_t>(publishedSize + insertedCount)};
          dictionary->_stringToId.erase(id);
          --insertedCount;
        }

        while (dictionary->_texts.size() > publishedSize)
        {
          dictionary->_texts.popBack();
        }
      }
      publicationLock.unlock();
    }

    DictionaryStore* dictionary;
    lmdb::WriteTransaction* transaction;
    std::optional<lmdb::IntegerKeyDatabase::Writer> optWriter;
    detail::DictionaryEntries overlay;
    std::vector<detail::DictionaryEntries::iterator> delta;
    std::unique_lock<std::mutex> publicationLock;
    std::uint32_t nextId = 1;
    std::size_t insertedCount = 0;
  };

  DictionaryStore::Writer::Writer(DictionaryStore& dictionary, lmdb::WriteTransaction& transaction)
    : _implPtr{std::make_unique<Impl>(dictionary, transaction)}
  {
  }

  DictionaryStore::Writer::~Writer() = default;
  DictionaryStore::Writer::Writer(Writer&&) noexcept = default;
  DictionaryStore::Writer& DictionaryStore::Writer::operator=(Writer&&) noexcept = default;

  Result<DictionaryId> DictionaryStore::Writer::intern(std::string_view value)
  {
    return _implPtr->intern(value);
  }

  std::optional<std::string_view> DictionaryStore::Writer::findText(DictionaryId id) const
  {
    return _implPtr->findText(id);
  }

  void DictionaryStore::Writer::preparePublication()
  {
    _implPtr->preparePublication();
  }

  void DictionaryStore::Writer::publish() noexcept
  {
    _implPtr->publish();
  }

  void DictionaryStore::Writer::rollbackPublication() noexcept
  {
    _implPtr->rollbackPublication();
  }

  DictionaryReadCache::DictionaryReadCache(DictionaryStore const& dictionary)
    : _dictionary{&dictionary}
  {
  }

  std::string_view DictionaryReadCache::get(DictionaryId id)
  {
    auto const slot = id.raw() % detail::kDictionaryReadCacheCapacity;

    if (_entriesPtr != nullptr && id != kInvalidDictionaryId)
    {
      if (auto const& entry = (*_entriesPtr)[slot]; entry.id == id)
      {
        return entry.value;
      }
    }

    auto const value = _dictionary->get(id);

    if (!value.empty())
    {
      if (_entriesPtr == nullptr)
      {
        _entriesPtr = std::make_unique<std::array<Entry, detail::kDictionaryReadCacheCapacity>>();
      }

      (*_entriesPtr)[slot] = Entry{.id = id, .value = value};
    }

    return value;
  }

  DictionaryStore const& DictionaryReadCache::dictionary() const noexcept
  {
    return *_dictionary;
  }

  DictionaryReadContext::DictionaryReadContext(DictionaryStore const& dictionary)
    : _dictionary{&dictionary}
  {
  }

  DictionaryReadContext::DictionaryReadContext(DictionaryReadCache& cache)
    : _dictionary{&cache.dictionary()}, _cache{&cache}
  {
  }

  std::uint64_t DictionaryReadContext::bind(std::span<std::string const> symbols, std::span<DictionaryId> ids) const
  {
    return _dictionary->bindSymbols(symbols, ids);
  }

  std::string_view DictionaryReadContext::get(DictionaryId id)
  {
    return _cache != nullptr ? _cache->get(id) : _dictionary->get(id);
  }
} // namespace ao::library

namespace ao::library::detail
{
  DictionaryTerms::Symbol DictionaryTerms::Capture::rememberSource(std::string_view text, Symbol symbol)
  {
    if (!_optFirstSource)
    {
      _optFirstSource.emplace(text, symbol);
    }
    else
    {
      if (!_optOtherSources)
      {
        _optOtherSources.emplace();
      }

      _optOtherSources->emplace(text, symbol);
    }

    return symbol;
  }

  DictionaryTerms::Symbol DictionaryTerms::Capture::stage(std::string_view text)
  {
    auto const& writer = *WriteTransactionAccess::dictionary(_terms._transaction)._implPtr;

    if (auto const optId = writer.findExactId(text); optId)
    {
      return *optId;
    }

    // Check raw spellings first: admitting an alias must never turn an earlier
    // failed admission of these exact bytes into a trusted canonical node.
    if (_optFirstSource && _optFirstSource->first == text)
    {
      return _optFirstSource->second;
    }

    if (_optOtherSources)
    {
      if (auto const it = _optOtherSources->find(text); it != _optOtherSources->end())
      {
        return it->second;
      }
    }

    auto& optPending = _terms._optPending;

    if (optPending)
    {
      if (auto const it = optPending->find(text); it != optPending->end())
      {
        return &*it;
      }
    }

    auto normalizedRes = normalizeLibraryText(text, "Dictionary text");

    if (!normalizedRes)
    {
      return rememberSource(text, &_terms._retries.emplace_front(text));
    }

    bool const changed = *normalizedRes != text;

    if (changed)
    {
      if (auto const optId = writer.findExactId(*normalizedRes); optId)
      {
        return rememberSource(text, *optId);
      }
    }

    if (!optPending)
    {
      optPending.emplace();
    }

    auto* const entry = &*optPending->try_emplace(std::move(*normalizedRes)).first;
    return changed ? rememberSource(text, entry) : Symbol{entry};
  }

  DictionaryId DictionaryTerms::resolve(Symbol const& symbol)
  {
    if (auto const* id = std::get_if<DictionaryId>(&symbol); id != nullptr)
    {
      return *id;
    }

    auto& writer = WriteTransactionAccess::dictionary(_transaction);

    if (auto const* retry = std::get_if<std::string const*>(&symbol); retry != nullptr)
    {
      auto idRes = writer.intern(**retry);

      if (!idRes)
      {
        lmdb::detail::throwTransactionFailure(std::move(idRes.error()));
      }

      return *idRes;
    }

    auto* const entry = std::get<DictionaryEntries::value_type*>(symbol);

    if (entry->second != kInvalidDictionaryId)
    {
      return entry->second;
    }

    auto& impl = *writer._implPtr;

    if (auto const optId = impl.findExactId(entry->first); optId)
    {
      entry->second = *optId;
      return *optId;
    }

    AO_INVARIANT(_optPending);
    auto inserted = impl.overlay.insert(_optPending->extract(entry->first));
    AO_INVARIANT(inserted.inserted);
    auto idRes = impl.writeNew(inserted.position);

    if (!idRes)
    {
      lmdb::detail::throwTransactionFailure(std::move(idRes.error()));
    }

    return *idRes;
  }
} // namespace ao::library::detail
