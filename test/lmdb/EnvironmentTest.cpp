// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include <ao/lmdb/Environment.h>

#include "lmdb/testing/LmdbTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/lmdb/Database.h>
#include <ao/lmdb/Transaction.h>
#include <ao/utility/ByteView.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace ao::lmdb::test
{
  namespace
  {
    template<typename T>
    concept HasPublicEnvironmentHandle = requires(T const& environment) { environment.handle(); };

    // Commit durability is independent of every rule here, and a flush per fill
    // commit would dominate these tests on Windows and macOS.
    constexpr auto kTestEnvFlags = kEnvNoTls | kEnvNoSync;

    // Small enough that filling past half of one is quick, large enough that a
    // doubling is unambiguous against LMDB's own 1 MiB starting size.
    constexpr auto kFloor = std::uint64_t{16} * 1024 * 1024;
    constexpr auto kCeiling = std::uint64_t{1024} * 1024 * 1024;
    constexpr auto kWideMap = std::size_t{64} * 1024 * 1024;
    constexpr std::size_t kFillRecordSize = 4096;
    constexpr std::uint32_t kFillBatchSize = 64;
    // Every batch adds pages, so a bound this loose only catches a map that has
    // stopped growing at all.
    constexpr std::int32_t kFillBatchLimit = 4096;
    // Past half of the floor, which is where the growth rule starts asking for a
    // larger map.
    constexpr auto kPastHalfOfFloor = (kFloor / 2) + (kFloor / 8);

    Environment::Options managedOptions(std::uint64_t const floorBytes, std::uint64_t const ceilingBytes)
    {
      return Environment::Options{
        .flags = kTestEnvFlags,
        .maxDatabases = 4,
        .capacity = {.minimumMapBytes = floorBytes, .maximumMapBytes = ceilingBytes},
      };
    }

    /// Commits batches until the environment's recorded peak reaches @p targetBytes.
    void fillPastHighWater(Environment& env, std::uint64_t const targetBytes)
    {
      auto const data = createTestData(kFillRecordSize);
      std::int32_t batches = 0;

      while (env.capacity().highWaterBytes < targetBytes)
      {
        REQUIRE(batches < kFillBatchLimit);
        ++batches;

        auto txn = beginWriteTransaction(env);
        auto const database = openIntegerKeyDatabase(txn, "records");
        auto writer = database.writer(txn);

        for (std::uint32_t index = 0; index < kFillBatchSize; ++index)
        {
          REQUIRE(writer.append(data));
        }

        REQUIRE(txn.commit());
      }
    }
  } // namespace

  TEST_CASE("Environment - open returns IoError for missing directory")
  {
    auto const temp = ao::test::TempDir{};
    auto const res = Environment::open(temp.path() / "missing", {.flags = kTestEnvFlags, .maxDatabases = 20});

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
  }

  TEST_CASE("Environment - unflushed commits stay readable after the environment closes")
  {
    auto const temp = ao::test::TempDir{};

    {
      auto env = openEnvironment(temp.path(), {.flags = kEnvNoTls | kEnvNoSync, .maxDatabases = 4});
      auto txn = beginWriteTransaction(env);
      auto const database = openIntegerKeyDatabase(txn, "records");
      REQUIRE(database.writer(txn).create(1, createStringData("kept")));
      REQUIRE(txn.commit());
    }

    // Skipping the flush gives up only machine-crash durability, not the commit.
    auto const optValue = readExistingIntegerKeyRecord(temp.path(), "records", 1);
    REQUIRE(optValue);
    CHECK(utility::bytes::stringView(*optValue) == "kept");
  }

  TEST_CASE("Environment - move constructor transfers ownership")
  {
    auto const temp = ao::test::TempDir{};
    auto env1 = openEnvironment(temp.path(), {.flags = kTestEnvFlags, .maxDatabases = 20});
    auto const env2 = Environment{std::move(env1)};
    auto const transaction = beginReadTransaction(env2);
    CHECK(transaction.isActive());
  }

  TEST_CASE("Environment - move assignment transfers ownership")
  {
    auto const firstTemp = ao::test::TempDir{};
    auto const secondTemp = ao::test::TempDir{};
    auto env1 = openEnvironment(firstTemp.path(), {.flags = kTestEnvFlags, .maxDatabases = 20});
    auto env2 = openEnvironment(secondTemp.path(), {.flags = kTestEnvFlags, .maxDatabases = 20});

    env2 = std::move(env1);
    auto const transaction = beginReadTransaction(env2);
    CHECK(transaction.isActive());
  }

  TEST_CASE("Environment - exposes move-only ownership and a private native handle")
  {
    STATIC_REQUIRE(std::is_move_constructible_v<Environment>);
    STATIC_REQUIRE(std::is_move_assignable_v<Environment>);
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<Environment>);
    STATIC_REQUIRE_FALSE(std::is_copy_assignable_v<Environment>);
    STATIC_REQUIRE_FALSE(HasPublicEnvironmentHandle<Environment>);
  }

  TEST_CASE("Environment - opens a readable snapshot with default options")
  {
    auto const temp = ao::test::TempDir{};
    auto envRes = Environment::open(temp.path());
    REQUIRE(envRes);
    auto const transaction = beginReadTransaction(*envRes);
    CHECK(transaction.isActive());
  }

  TEST_CASE("Environment - capacity reports the configured map and a growing high water")
  {
    constexpr std::size_t kMapSize = std::size_t{64} * 1024 * 1024;
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kTestEnvFlags, .maxDatabases = 4, .pinnedMapBytes = kMapSize});

    auto const empty = env.capacity();
    CHECK(empty.mapBytes == kMapSize);
    CHECK(empty.pageBytes > 0);
    CHECK(empty.highWaterBytes > 0);
    CHECK(empty.highWaterBytes < kMapSize);

    {
      auto const data = createTestData(4096);
      auto txn = beginWriteTransaction(env);
      auto const database = openIntegerKeyDatabase(txn, "records");
      auto writer = database.writer(txn);

      for (std::uint32_t index = 0; index < 256; ++index)
      {
        REQUIRE(writer.append(data));
      }

      REQUIRE(txn.commit());
    }

    auto const filled = env.capacity();
    CHECK(filled.mapBytes == kMapSize);
    CHECK(filled.highWaterBytes > empty.highWaterBytes);
    CHECK(filled.highWaterBytes < kMapSize);
  }

  TEST_CASE("Environment - capacity high water is a peak rather than live data")
  {
    constexpr std::size_t kMapSize = std::size_t{64} * 1024 * 1024;
    auto const temp = ao::test::TempDir{};
    auto env = openEnvironment(temp.path(), {.flags = kTestEnvFlags, .maxDatabases = 4, .pinnedMapBytes = kMapSize});

    auto transaction = beginWriteTransaction(env);
    auto const database = openIntegerKeyDatabase(transaction, "records");
    auto writer = database.writer(transaction);
    auto const data = createTestData(4096);

    for (std::uint32_t index = 0; index < 256; ++index)
    {
      REQUIRE(writer.append(data));
    }

    REQUIRE(transaction.commit());
    auto const filled = env.capacity();
    auto clearTransaction = beginWriteTransaction(env);
    REQUIRE(database.writer(clearTransaction).clear());
    REQUIRE(clearTransaction.commit());

    // Prove that clear committed before observing the unchanged (or increased) peak.
    auto const snapshot = beginReadTransaction(env);
    CHECK(database.reader(snapshot).entryCount() == 0);
    CHECK(env.capacity().highWaterBytes >= filled.highWaterBytes);
  }

  TEST_CASE("Environment - a managed map opens at the policy floor")
  {
    auto const temp = ao::test::TempDir{};
    auto const env = openEnvironment(temp.path(), managedOptions(kFloor, kCeiling));

    // Without a floor LMDB would start this database at its own 1 MiB default,
    // which the first real body of work passes.
    CHECK(env.capacity().mapBytes == kFloor);
  }

  TEST_CASE("Environment - a map larger than the floor survives reopening")
  {
    auto const temp = ao::test::TempDir{};

    {
      auto env = openEnvironment(temp.path(), {.flags = kTestEnvFlags, .maxDatabases = 4, .pinnedMapBytes = kWideMap});
      fillPastHighWater(env, kFloor / 4);
    }

    // Reopening under a policy whose floor is lower must not take back capacity
    // the database already recorded, or a session would find itself with less
    // room than the one before it had.
    auto const env = openEnvironment(temp.path(), managedOptions(kFloor, kCeiling));
    CHECK(env.capacity().mapBytes == kWideMap);
  }

  TEST_CASE("Environment - a peak past half the map raises it at the next open")
  {
    auto const temp = ao::test::TempDir{};

    {
      auto env = openEnvironment(temp.path(), managedOptions(kFloor, kCeiling));
      REQUIRE(env.capacity().mapBytes == kFloor);
      fillPastHighWater(env, kPastHalfOfFloor);
    }

    auto const env = openEnvironment(temp.path(), managedOptions(kFloor, kCeiling));
    CHECK(env.capacity().mapBytes == kFloor * 2);
  }

  TEST_CASE("Environment - growth stops at the policy ceiling")
  {
    auto const temp = ao::test::TempDir{};

    {
      auto env = openEnvironment(temp.path(), managedOptions(kFloor, kFloor));
      fillPastHighWater(env, kPastHalfOfFloor);
    }

    auto const env = openEnvironment(temp.path(), managedOptions(kFloor, kFloor));
    CHECK(env.capacity().mapBytes == kFloor);
  }

  TEST_CASE("Environment - a pinned map bypasses the policy floor and growth on reopen")
  {
    auto const temp = ao::test::TempDir{};
    auto pinnedOptions = Environment::Options{.flags = kTestEnvFlags, .maxDatabases = 4, .pinnedMapBytes = kFloor};

    {
      auto env = openEnvironment(temp.path(), pinnedOptions);
      fillPastHighWater(env, kPastHalfOfFloor);
    }

    SECTION("a higher policy floor cannot raise the pin")
    {
      pinnedOptions.capacity = {.minimumMapBytes = kWideMap};
    }

    SECTION("a high water past half the pin cannot trigger policy doubling")
    {
      pinnedOptions.capacity = {.maximumMapBytes = kCeiling};
    }

    auto const env = openEnvironment(temp.path(), pinnedOptions);
    CHECK(env.capacity().mapBytes == kFloor);
  }

  TEST_CASE("Environment - a smaller pin on reopen preserves committed data")
  {
    constexpr auto kPinBelowExtent = std::uint64_t{1} * 1024 * 1024;
    constexpr auto kPinAboveExtent = std::uint64_t{8} * 1024 * 1024;
    auto const temp = ao::test::TempDir{};
    auto const data = createTestData(std::size_t{2} * 1024 * 1024);
    auto const committed = [&]
    {
      auto env = openEnvironment(temp.path(), {.flags = kTestEnvFlags, .maxDatabases = 4, .pinnedMapBytes = kWideMap});
      auto txn = beginWriteTransaction(env);
      auto const database = openIntegerKeyDatabase(txn, "records");
      REQUIRE(database.writer(txn).create(1, data));
      REQUIRE(txn.commit());
      return env.capacity();
    }();
    REQUIRE(kPinBelowExtent < committed.highWaterBytes);
    REQUIRE(committed.highWaterBytes < kPinAboveExtent);
    REQUIRE(kPinAboveExtent < committed.mapBytes);

    auto const reopenAndRead = [&](std::uint64_t const pin)
    {
      auto env = openEnvironment(temp.path(), {.flags = kTestEnvFlags, .maxDatabases = 4, .pinnedMapBytes = pin});
      auto const capacity = env.capacity();
      CHECK(capacity.highWaterBytes == committed.highWaterBytes);

      // Opening the existing DBI needs a write transaction, but reading it needs no new pages.
      auto txn = beginWriteTransaction(env);
      auto const databaseRes = IntegerKeyDatabase::openExisting(txn, "records");
      REQUIRE(databaseRes);
      auto const optValue = databaseRes->reader(txn).get(1);
      REQUIRE(optValue);
      CHECK(std::ranges::equal(*optValue, data));
      return capacity.mapBytes;
    };

    SECTION("a pin above the committed extent overrides the recorded map")
    {
      auto const mapBytes = reopenAndRead(kPinAboveExtent);
      CHECK(mapBytes == kPinAboveExtent);
    }

    SECTION("a pin below the committed extent is raised to fit")
    {
      auto const mapBytes = reopenAndRead(kPinBelowExtent);
      CHECK(mapBytes >= committed.highWaterBytes);
      CHECK(mapBytes < committed.mapBytes);
    }
  }
} // namespace ao::lmdb::test
