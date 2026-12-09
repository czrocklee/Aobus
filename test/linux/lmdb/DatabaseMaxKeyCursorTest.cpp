// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "lib/lmdb/detail/ReadFaultInjection.h"
#include "lib/lmdb/detail/TransactionFailure.h"
#include "test/TestFixtureSupport.h"
#include "test/lmdb/LmdbTestSupport.h"
#include <ao/lmdb/Environment.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_test_macros.hpp>
#include <lmdb.h>

namespace ao::lmdb::test
{
  namespace
  {
    struct CursorObservation final
    {
      ::MDB_cursor* cursor = nullptr;
      bool opened = false;
      bool closed = false;
    };

    CursorObservation*& activeObservation()
    {
      static constinit thread_local CursorObservation* observation = nullptr;
      return observation;
    }
  } // namespace

  // Keep linker-reserved spellings in asm labels, not C++ identifiers.
  extern "C"
  {
    int nativeCursorOpen(::MDB_txn* transaction, ::MDB_dbi dbi, ::MDB_cursor** cursor) asm("__real_mdb_cursor_open");
    int observedCursorOpen(::MDB_txn* transaction, ::MDB_dbi dbi, ::MDB_cursor** cursor) asm("__wrap_mdb_cursor_open");
    void nativeCursorClose(::MDB_cursor* cursor) asm("__real_mdb_cursor_close");
    void observedCursorClose(::MDB_cursor* cursor) asm("__wrap_mdb_cursor_close");

    int observedCursorOpen(::MDB_txn* transaction, ::MDB_dbi dbi, ::MDB_cursor** cursor)
    {
      auto const result = nativeCursorOpen(transaction, dbi, cursor);

      if (auto* const observation = activeObservation();
          observation != nullptr && !observation->opened && result == MDB_SUCCESS)
      {
        observation->cursor = *cursor;
        observation->opened = true;
      }

      return result;
    }

    void observedCursorClose(::MDB_cursor* cursor)
    {
      auto* const observation = activeObservation();
      bool const matches = observation != nullptr && cursor != nullptr && cursor == observation->cursor;
      nativeCursorClose(cursor);

      if (matches)
      {
        observation->cursor = nullptr;
        observation->closed = true;
      }
    }
  }

  TEST_CASE("IntegerKeyDatabase::Reader - maxKey closes its temporary cursor before the write transaction ends")
  {
    auto const temp = ao::test::TempDir{};
    auto environment = openEnvironment(temp.path(), {.flags = kEnvNoTls, .maxDatabases = 2});
    auto transaction = beginWriteTransaction(environment);
    auto const database = openIntegerKeyDatabase(transaction, "records");
    REQUIRE(database.writer(transaction).create(42, createStringData("maximum")));
    auto const reader = database.reader(transaction);
    auto observation = CursorObservation{};
    auto const maxKey = [&]
    {
      // Exclude setup, assertions, and transaction teardown from observation.
      [[maybe_unused]] auto const clearObservation = utility::ScopedRegistration{[] { activeObservation() = nullptr; }};
      activeObservation() = &observation;
      return reader.maxKey();
    };

    SECTION("normal return")
    {
      CHECK(maxKey() == 42);
    }

    SECTION("exception after native open")
    {
      auto const injection = detail::ReadFaultInjection{MDB_PANIC};
      REQUIRE_THROWS_AS(maxKey(), detail::TransactionFailure);
      CHECK(injection.hasBeenConsumed());
    }

    // Native abort would dispose of a write-owned cursor left open by maxKey.
    REQUIRE(transaction.isActive());
    REQUIRE(observation.opened);
    CHECK(observation.closed);
    transaction.abort();
  }
} // namespace ao::lmdb::test
