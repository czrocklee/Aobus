// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "lmdb/testing/LmdbTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/lmdb/Environment.h>

#include <catch2/catch_test_macros.hpp>

namespace ao::lmdb::test
{
  TEST_CASE("IntegerKeyDatabase::Reader - maxKey returns zero for empty databases")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    REQUIRE(wtxn.commit());

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);
    CHECK(reader.maxKey() == 0);
  }

  TEST_CASE("IntegerKeyDatabase::Reader - maxKey tracks explicitly created keys")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    auto writer = db.writer(wtxn);

    REQUIRE(writer.create(5, createStringData("five")));
    REQUIRE(writer.create(10, createStringData("ten")));
    REQUIRE(writer.create(3, createStringData("three")));
    REQUIRE(wtxn.commit());

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);
    CHECK(reader.maxKey() == 10);
  }

  TEST_CASE("IntegerKeyDatabase::Reader - maxKey follows staged keys and their transaction outcome")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto setup = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(setup, "test");
    auto initialWriter = db.writer(setup);
    REQUIRE(initialWriter.create(10, createStringData("ten")));
    REQUIRE(setup.commit());

    {
      auto txn = beginWriteTransaction(env);
      auto writer = db.writer(txn);
      auto const reader = db.reader(txn);
      CHECK(reader.maxKey() == 10);
      REQUIRE(writer.create(256, createStringData("high")));
      CHECK(reader.maxKey() == 256);
      REQUIRE(writer.create(255, createStringData("lower")));
      CHECK(reader.maxKey() == 256);
      REQUIRE(writer.tryDelete(256));
      CHECK(reader.maxKey() == 255);
      REQUIRE(writer.clear());
      CHECK(reader.maxKey() == 0);
      REQUIRE(writer.create(42, createStringData("committed")));
      CHECK(reader.maxKey() == 42);
      REQUIRE(txn.commit());
    }

    {
      auto const txn = beginReadTransaction(env);
      auto const reader = db.reader(txn);
      CHECK(reader.maxKey() == 42);
      CHECK_FALSE(reader.get(10));
      CHECK(reader.get(42));
    }

    {
      auto txn = beginWriteTransaction(env);
      auto writer = db.writer(txn);
      auto const reader = db.reader(txn);
      REQUIRE(writer.tryDelete(42));
      CHECK(reader.maxKey() == 0);
      REQUIRE(writer.create(99, createStringData("aborted")));
      CHECK(reader.maxKey() == 99);
      txn.abort();
    }

    {
      auto const txn = beginReadTransaction(env);
      auto const reader = db.reader(txn);
      CHECK(reader.maxKey() == 42);
      CHECK(reader.get(42));
      CHECK_FALSE(reader.get(99));
    }

    {
      auto txn = beginWriteTransaction(env);
      auto writer = db.writer(txn);
      REQUIRE(writer.tryDelete(42));
      REQUIRE(txn.commit());
    }
    auto const txn = beginReadTransaction(env);
    CHECK(db.reader(txn).maxKey() == 0);
  }

  TEST_CASE("IntegerKeyDatabase::Reader - maxKey after delete")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    auto writer = db.writer(wtxn);

    REQUIRE(writer.create(1, createStringData("one")));
    REQUIRE(writer.create(2, createStringData("two")));
    REQUIRE(writer.create(3, createStringData("three")));
    REQUIRE(wtxn.commit());

    {
      auto wtxn2 = beginWriteTransaction(env);
      auto writer2 = db.writer(wtxn2);
      REQUIRE(writer2.tryDelete(3));
      REQUIRE(wtxn2.commit());
    }

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);
    CHECK(reader.maxKey() == 2);
  }

  TEST_CASE("IntegerKeyDatabase::Reader - maxKey after deleting middle element")
  {
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 20});

    auto wtxn = beginWriteTransaction(env);
    auto const db = openIntegerKeyDatabase(wtxn, "test");
    auto writer = db.writer(wtxn);

    REQUIRE(writer.create(1, createStringData("one")));
    REQUIRE(writer.create(2, createStringData("two")));
    REQUIRE(writer.create(3, createStringData("three")));
    REQUIRE(wtxn.commit());

    {
      auto wtxn2 = beginWriteTransaction(env);
      auto writer2 = db.writer(wtxn2);
      REQUIRE(writer2.tryDelete(2));
      REQUIRE(wtxn2.commit());
    }

    auto const rtxn = beginReadTransaction(env);
    auto const reader = db.reader(rtxn);
    CHECK(reader.maxKey() == 3);
  }
} // namespace ao::lmdb::test
