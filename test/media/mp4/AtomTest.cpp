// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/media/mp4/Atom.h>

#include "media/testing/mp4/TestAtoms.h"
#include <ao/Error.h>
#include <ao/media/mp4/AtomLayout.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace ao::media::mp4::test
{
  namespace
  {
    std::vector<std::byte> toBytes(std::vector<std::uint8_t> const& bytes)
    {
      auto result = std::vector<std::byte>{};
      result.reserve(bytes.size());

      for (auto const byte : bytes)
      {
        result.push_back(static_cast<std::byte>(byte));
      }

      return result;
    }
  } // namespace

  TEST_CASE("MP4 AtomCursor - visits immediate children in file order")
  {
    auto data = std::vector<std::uint8_t>{};
    ao::test::mp4::addAtom(data, "ftyp", {1, 2});
    ao::test::mp4::addAtom(data, "free", {3});
    auto const bytes = toBytes(data);
    auto cursor = AtomView::root(bytes).children();

    auto firstRes = cursor.next();
    REQUIRE(firstRes);
    REQUIRE(*firstRes);
    CHECK((*firstRes)->type() == "ftyp");
    CHECK((*firstRes)->bytes().size() == 10);

    auto secondRes = cursor.next();
    REQUIRE(secondRes);
    REQUIRE(*secondRes);
    CHECK((*secondRes)->type() == "free");
    CHECK((*secondRes)->bytes().size() == 9);

    auto endRes = cursor.next();
    REQUIRE(endRes);
    CHECK_FALSE(*endRes);
  }

  TEST_CASE("MP4 AtomCursor - accepts extended and end-of-file atom sizes")
  {
    auto data = ao::test::mp4::makeExtendedAtom("free", {1, 2});
    auto const endOfFileAtom = ao::test::mp4::makeEndOfFileAtom("mdat", {3, 4, 5});
    data.insert(data.end(), endOfFileAtom.begin(), endOfFileAtom.end());
    auto const bytes = toBytes(data);
    auto cursor = AtomView::root(bytes).children();

    auto const extendedRes = cursor.next();
    REQUIRE(extendedRes);
    REQUIRE(*extendedRes);
    CHECK((*extendedRes)->type() == "free");
    CHECK((*extendedRes)->bytes().size() == 18);
    CHECK((*extendedRes)->payload().size() == 2);

    auto const endOfFileRes = cursor.next();
    REQUIRE(endOfFileRes);
    REQUIRE(*endOfFileRes);
    CHECK((*endOfFileRes)->type() == "mdat");
    CHECK((*endOfFileRes)->bytes().size() == 11);
    CHECK((*endOfFileRes)->payload().size() == 3);

    auto const endRes = cursor.next();
    REQUIRE(endRes);
    CHECK_FALSE(*endRes);
  }

  TEST_CASE("MP4 AtomCursor - rejects malformed extended atom sizes")
  {
    SECTION("Truncated extended header")
    {
      auto data = std::vector<std::uint8_t>{};
      ao::test::mp4::appendBe32(data, 1);
      data.insert(data.end(), {'m', 'd', 'a', 't'});
      auto const bytes = toBytes(data);
      auto cursor = AtomView::root(bytes).children();

      auto const res = cursor.next();

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::CorruptData);
    }

    SECTION("Extended size smaller than its header")
    {
      auto data = std::vector<std::uint8_t>{};
      ao::test::mp4::appendBe32(data, 1);
      data.insert(data.end(), {'m', 'd', 'a', 't'});
      ao::test::mp4::appendBe64(data, 15);
      auto const bytes = toBytes(data);
      auto cursor = AtomView::root(bytes).children();

      auto const res = cursor.next();

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::CorruptData);
    }

    SECTION("Extended size exceeds the remaining container")
    {
      auto data = std::vector<std::uint8_t>{};
      ao::test::mp4::appendBe32(data, 1);
      data.insert(data.end(), {'m', 'd', 'a', 't'});
      ao::test::mp4::appendBe64(data, 17);
      auto const bytes = toBytes(data);
      auto cursor = AtomView::root(bytes).children();

      auto const res = cursor.next();

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::CorruptData);
    }
  }

  TEST_CASE("MP4 AtomCursor - rejects end-of-file size inside a container")
  {
    auto const child = ao::test::mp4::makeEndOfFileAtom("free", {1});
    auto const bytes = toBytes(ao::test::mp4::makeAtom("moov", child));
    auto rootCursor = AtomView::root(bytes).children();
    auto const movieRes = rootCursor.next();
    REQUIRE(movieRes);
    REQUIRE(*movieRes);

    auto childCursor = (*movieRes)->children();
    auto const childRes = childCursor.next();

    REQUIRE_FALSE(childRes);
    CHECK(childRes.error().code == Error::Code::FormatRejected);
  }

  TEST_CASE("MP4 AtomView - an atom read as a container visits its payload as children")
  {
    // The container table does not list this type, so only asContainer() exposes its children.
    auto const child = ao::test::mp4::makeAtom("data", {1, 2});
    auto const bytes = toBytes(ao::test::mp4::makeAtom("item", child));
    auto rootCursor = AtomView::root(bytes).children();
    auto const itemRes = rootCursor.next();
    REQUIRE(itemRes);
    REQUIRE(*itemRes);

    auto listedCursor = (*itemRes)->children();
    auto const listedRes = listedCursor.next();
    REQUIRE(listedRes);
    CHECK_FALSE(*listedRes);

    auto const container = (*itemRes)->asContainer();
    CHECK(container.type() == "item");
    auto childCursor = container.children();
    auto const childRes = childCursor.next();
    REQUIRE(childRes);
    REQUIRE(*childRes);
    CHECK((*childRes)->type() == "data");
    CHECK((*childRes)->payload().size() == 2);

    auto const endRes = childCursor.next();
    REQUIRE(endRes);
    CHECK_FALSE(*endRes);
  }

  TEST_CASE("MP4 AtomCursor - only the synthetic root accepts an end-of-file child size")
  {
    auto const child = ao::test::mp4::makeEndOfFileAtom("data", {1});
    auto const childBytes = toBytes(child);
    auto fileCursor = AtomView::root(childBytes).children();
    auto const topLevelRes = fileCursor.next();
    REQUIRE(topLevelRes);
    REQUIRE(*topLevelRes);
    CHECK((*topLevelRes)->type() == "data");
    CHECK((*topLevelRes)->bytes().size() == childBytes.size());

    auto const nestedBytes = toBytes(ao::test::mp4::makeAtom("root", child));
    auto rootCursor = AtomView::root(nestedBytes).children();
    auto const parentRes = rootCursor.next();
    REQUIRE(parentRes);
    REQUIRE(*parentRes);
    CHECK((*parentRes)->type() == "root");

    auto childCursor = (*parentRes)->asContainer().children();
    auto const childRes = childCursor.next();
    REQUIRE_FALSE(childRes);
    CHECK(childRes.error().code == Error::Code::FormatRejected);
  }

  TEST_CASE("MP4 AtomView - short typed layout returns no view")
  {
    auto const bytes = toBytes(ao::test::mp4::makeAtom("stsd", {}));
    auto cursor = AtomView::root(bytes).children();
    auto atomRes = cursor.next();

    REQUIRE(atomRes);
    REQUIRE(*atomRes);
    CHECK((*atomRes)->tryLayout<StsdAtomLayout>() == nullptr);
  }

  TEST_CASE("MP4 findAtom - returns a non-owning nested path view")
  {
    auto const stsd = ao::test::mp4::makeStsdAtom("alac");
    auto const stbl = ao::test::mp4::makeAtom("stbl", stsd);
    auto const track = ao::test::mp4::makeTrackAtom("soun", stbl);
    auto const bytes = toBytes(ao::test::mp4::makeAtom("moov", track));
    auto const path = std::to_array<std::string_view>({"root", "moov", "trak", "mdia", "minf", "stbl", "stsd"});

    auto res = findAtom(AtomView::root(bytes), path);

    REQUIRE(res);
    REQUIRE(*res);
    CHECK((*res)->type() == "stsd");
    CHECK((*res)->bytes().data() >= bytes.data());
    CHECK((*res)->bytes().data() + (*res)->bytes().size() <= bytes.data() + bytes.size());
  }

  TEST_CASE("MP4 AtomCursor - reports malformed trailing child boundaries")
  {
    auto data = ao::test::mp4::makeAtom("free", {1});
    ao::test::mp4::appendBe32(data, 100);
    data.insert(data.end(), {'b', 'a', 'd', '!'});
    auto const bytes = toBytes(data);
    auto cursor = AtomView::root(bytes).children();

    auto firstRes = cursor.next();
    REQUIRE(firstRes);
    REQUIRE(*firstRes);
    CHECK((*firstRes)->type() == "free");

    auto malformedRes = cursor.next();
    REQUIRE_FALSE(malformedRes);
    CHECK(malformedRes.error().code == Error::Code::CorruptData);
    CHECK(malformedRes.error().message == "mp4 atom size exceeds its container boundary");
  }

  TEST_CASE("MP4 findAtom - stops before unrelated siblings after the matched path")
  {
    auto data = ao::test::mp4::makeAtom("moov", {});
    ao::test::mp4::appendBe32(data, 100);
    data.insert(data.end(), {'b', 'a', 'd', '!'});
    auto const bytes = toBytes(data);
    auto const path = std::to_array<std::string_view>({"root", "moov"});

    auto res = findAtom(AtomView::root(bytes), path);

    REQUIRE(res);
    REQUIRE(*res);
    CHECK((*res)->type() == "moov");
  }
} // namespace ao::media::mp4::test
