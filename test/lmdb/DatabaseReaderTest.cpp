// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "lmdb/testing/LmdbTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/lmdb/Database.h>
#include <ao/lmdb/Environment.h>
#include <ao/utility/ByteView.h>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

namespace ao::lmdb::test
{
  namespace
  {
    template<typename Reader>
    concept HasIntegerGet = requires(Reader const& reader) { reader.get(std::uint32_t{1}); };

    template<typename Reader>
    concept HasByteGet = requires(Reader const& reader) { reader.get(std::span<std::byte const>{}); };

    template<typename Reader>
    concept HasMaxKey = requires(Reader const& reader) { reader.maxKey(); };

    static_assert(HasIntegerGet<IntegerKeyDatabase::Reader>);
    static_assert(!HasByteGet<IntegerKeyDatabase::Reader>);
    static_assert(HasMaxKey<IntegerKeyDatabase::Reader>);
    static_assert(!HasIntegerGet<ByteKeyDatabase::Reader>);
    static_assert(HasByteGet<ByteKeyDatabase::Reader>);
    static_assert(!HasMaxKey<ByteKeyDatabase::Reader>);
  } // namespace

  TEST_CASE("IntegerKeyDatabase::Reader::Iterator - reaches end as normal state")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    auto writer = db.writer(wtxn);
    REQUIRE(writer.create(1, createStringData("one")));
    REQUIRE(writer.create(2, createStringData("two")));
    REQUIRE(wtxn.commit());

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);

    auto it = reader.begin();
    REQUIRE(it != reader.end());
    REQUIRE(static_cast<std::uint32_t>(it->first) == 1);

    REQUIRE_NOTHROW(++it);
    REQUIRE(it != reader.end());
    REQUIRE(static_cast<std::uint32_t>(it->first) == 2);

    REQUIRE_NOTHROW(++it);
    CHECK(it == reader.end());
  }

  TEST_CASE("IntegerKeyDatabase::Reader - iterates no records for empty databases")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    REQUIRE(wtxn.commit());

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);
    CHECK(reader.begin() == reader.end());
  }

  TEST_CASE("IntegerKeyDatabase::Reader - get returns records by integer key")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    auto writer = db.writer(wtxn);
    REQUIRE(writer.create(42, createStringData("answer")));
    REQUIRE(wtxn.commit());

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);

    SECTION("Existing key returns data")
    {
      auto const optData = reader.get(42);
      REQUIRE(optData);
      REQUIRE(utility::bytes::stringView(*optData) == "answer");
    }

    SECTION("Missing key returns nullopt")
    {
      auto const optData = reader.get(999);
      REQUIRE_FALSE(optData);
    }
  }

  TEST_CASE("IntegerKeyDatabase::Reader - lowerBound starts at the first key not less than the bound")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    // Keys whose native byte order differs from their numeric order prove the
    // seek uses integer-key comparison rather than lexicographic bytes.
    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    auto writer = db.writer(wtxn);
    REQUIRE(writer.create(1, createStringData("one")));
    REQUIRE(writer.create(256, createStringData("two-five-six")));
    REQUIRE(writer.create(70'000, createStringData("seventy-thousand")));
    REQUIRE(wtxn.commit());

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);

    SECTION("An existing key is the first record")
    {
      auto it = reader.lowerBound(256);
      REQUIRE(it != reader.end());
      CHECK(static_cast<std::uint32_t>(it->first) == 256);
      CHECK(utility::bytes::stringView(it->second) == "two-five-six");
      ++it;
      REQUIRE(it != reader.end());
      CHECK(static_cast<std::uint32_t>(it->first) == 70'000);
      ++it;
      CHECK(it == reader.end());
    }

    SECTION("A bound between keys starts at the next larger key")
    {
      auto const it = reader.lowerBound(257);
      REQUIRE(it != reader.end());
      CHECK(static_cast<std::uint32_t>(it->first) == 70'000);
    }

    SECTION("A bound below every key matches begin")
    {
      auto const it = reader.lowerBound(0);
      REQUIRE(it != reader.end());
      CHECK(static_cast<std::uint32_t>(it->first) == 1);
    }

    SECTION("A bound past the last key is end")
    {
      CHECK(reader.lowerBound(70'001) == reader.end());
    }
  }

  TEST_CASE("IntegerKeyDatabase::Reader - lowerBound reports end for an empty database")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    REQUIRE(wtxn.commit());

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);
    CHECK(reader.lowerBound(0) == reader.end());
    CHECK(reader.lowerBound(1'000'000) == reader.end());
  }

  TEST_CASE("IntegerKeyDatabase::Reader - lowerBound sees staged rows on a write-backed reader")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    auto writer = db.writer(wtxn);
    REQUIRE(writer.create(1, createStringData("one")));
    REQUIRE(writer.create(70'000, createStringData("seventy-thousand")));
    REQUIRE(wtxn.commit());

    // An uncommitted row is visible to a reader bound to the same write
    // transaction: the seek must land on it like any committed row.
    auto staging = beginWriteTransaction(env);
    auto stagingWriter = db.writer(staging);
    REQUIRE(stagingWriter.create(256, createStringData("two-five-six")));

    auto const& readBase = static_cast<ReadTransaction const&>(staging);
    auto const reader = db.reader(readBase);

    auto it = reader.lowerBound(2);
    REQUIRE(it != reader.end());
    CHECK(static_cast<std::uint32_t>(it->first) == 256);
    CHECK(utility::bytes::stringView(it->second) == "two-five-six");
    ++it;
    REQUIRE(it != reader.end());
    CHECK(static_cast<std::uint32_t>(it->first) == 70'000);
    ++it;
    CHECK(it == reader.end());
  }

  TEST_CASE("IntegerKeyDatabase::Reader - entryCount reports visible row cardinality")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");

    SECTION("empty database")
    {
      REQUIRE(wtxn.commit());

      auto const rtxn = beginReadTransaction(env);
      CHECK(db.reader(rtxn).entryCount() == 0);
    }

    SECTION("sparse integer keys")
    {
      auto writer = db.writer(wtxn);
      REQUIRE(writer.create(1, createStringData("one")));
      REQUIRE(writer.create(100, createStringData("one hundred")));
      REQUIRE(writer.create(1000, createStringData("one thousand")));
      REQUIRE(wtxn.commit());

      auto const rtxn = beginReadTransaction(env);
      auto const reader = db.reader(rtxn);
      CHECK(reader.entryCount() == 3);
      CHECK(reader.maxKey() == 1000);
    }
  }

  TEST_CASE("IntegerKeyDatabase::Reader::Iterator - default constructor")
  {
    auto const it = IntegerKeyDatabase::Reader::Iterator{};
    CHECK(it == IntegerKeyDatabase::Reader::Iterator{});
  }

  TEST_CASE("IntegerKeyDatabase::Reader::Iterator - compares equal to itself")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    REQUIRE(db.writer(wtxn).create(1, createStringData("data")));
    REQUIRE(wtxn.commit());

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);

    auto const it1 = reader.begin();
    auto const& it2 = it1;

    REQUIRE(it1 == it2);
  }

  TEST_CASE("IntegerKeyDatabase::Reader::Iterator - move constructor")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    REQUIRE(db.writer(wtxn).create(1, createStringData("data")));
    REQUIRE(wtxn.commit());

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);

    auto it1 = reader.begin();
    auto const it2 = IntegerKeyDatabase::Reader::Iterator{std::move(it1)};
    REQUIRE(it2 != reader.end());
    CHECK(static_cast<std::uint32_t>(it2->first) == 1);
    CHECK(utility::bytes::stringView(it2->second) == "data");
  }

  TEST_CASE("IntegerKeyDatabase::Reader::Iterator - dereference")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    auto writer = db.writer(wtxn);
    REQUIRE(writer.create(100, createStringData("value")));
    REQUIRE(wtxn.commit());

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);
    auto const it = reader.begin();
    REQUIRE(it != reader.end());
    CHECK(utility::bytes::stringView((*it).second) == "value");
  }

  TEST_CASE("IntegerKeyDatabase::Reader::Iterator - an open cursor stays counted by its move-assigned read transaction")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto seedTransaction = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(seedTransaction, "test");
    REQUIRE(db.writer(seedTransaction).create(1, createStringData("value")));
    REQUIRE(seedTransaction.commit());

    auto transaction = beginReadTransaction(env);
    auto iterator = db.reader(transaction).begin();
    REQUIRE(iterator != IntegerKeyDatabase::Reader::Iterator{});
    CHECK(static_cast<std::uint32_t>(iterator->first) == 1);

    // The replaced transaction has no open cursor, so it may end here.
    auto replacement = beginReadTransaction(env);
    replacement = std::move(transaction);
    iterator = {};
    CHECK(iterator == IntegerKeyDatabase::Reader::Iterator{});
    CHECK(replacement.isActive());
  }

  TEST_CASE("IntegerKeyDatabase::Writer - destruction remains safe after its transaction object is gone")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto createTransaction = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(createTransaction, "test");
    REQUIRE(createTransaction.commit());

    auto optWriter = std::optional<IntegerKeyDatabase::Writer>{};

    {
      auto transaction = beginWriteTransaction(env);
      optWriter.emplace(db.writer(transaction));
      REQUIRE(optWriter->create(7, createStringData("persisted")));
      REQUIRE(transaction.commit());
    }

    optWriter.reset();

    auto const transaction = beginReadTransaction(env);
    auto const optData = db.reader(transaction).get(7);
    REQUIRE(optData);
    CHECK(utility::bytes::stringView(*optData) == "persisted");
  }
} // namespace ao::lmdb::test
