// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/winui/MemoryRandomAccessStream.h>

#include <catch2/catch_test_macros.hpp>
#include <objidl.h>
#include <shcore.h>
#include <winrt/base.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <utility>

namespace ao::winui::test
{
  namespace
  {
    class Apartment final
    {
    public:
      Apartment() { winrt::init_apartment(winrt::apartment_type::multi_threaded); }

      ~Apartment() { winrt::uninit_apartment(); }

      Apartment(Apartment const&) = delete;
      Apartment& operator=(Apartment const&) = delete;
      Apartment(Apartment&&) = delete;
      Apartment& operator=(Apartment&&) = delete;
    };
  } // namespace

  TEST_CASE("MemoryRandomAccessStream - prepared storage wraps exact bytes without another payload write")
  {
    auto const apartment = Apartment{};
    auto const expected = std::array{std::byte{0x10}, std::byte{0x20}, std::byte{0x30}};
    auto prepared = prepareMemoryRandomAccessStream(expected);

    REQUIRE(prepared);
    auto randomAccessStream = makeMemoryRandomAccessStream(std::move(prepared));
    REQUIRE(randomAccessStream);
    CHECK(randomAccessStream.Size() == expected.size());

    auto stream = winrt::com_ptr<IStream>{};
    winrt::check_hresult(::CreateStreamOverRandomAccessStream(
      winrt::get_unknown(randomAccessStream), __uuidof(IStream), stream.put_void()));
    // One spare byte shows that the stream ends at the last prepared byte.
    auto actual = std::array<std::byte, expected.size() + 1>{};
    ULONG readCount = 0;
    winrt::check_hresult(stream->Read(actual.data(), static_cast<ULONG>(actual.size()), &readCount));

    REQUIRE(readCount == expected.size());
    CHECK(std::ranges::equal(std::span{actual}.first(expected.size()), expected));
    winrt::check_hresult(stream->Read(actual.data(), static_cast<ULONG>(actual.size()), &readCount));
    CHECK(readCount == 0);
  }
} // namespace ao::winui::test
