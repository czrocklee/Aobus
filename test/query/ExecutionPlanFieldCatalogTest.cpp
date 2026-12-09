// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include "test/query/ExecutionPlanTestSupport.h"
#include <ao/query/FieldIds.h>
#include <ao/query/detail/Bytecode.h>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>

namespace ao::query::test
{
  TEST_CASE("ExecutionPlan - maps property aliases to bitrate fields")
  {
    auto const expr = parseOk("@br >= 320k");
    auto plan = compileOk(expr);

    REQUIRE_FALSE(plan.instructions.empty());
    CHECK(plan.instructions[0].op == OpCode::LoadField);
    CHECK(plan.instructions[0].field == static_cast<std::uint8_t>(Field::Bitrate));
  }

  TEST_CASE("ExecutionPlan - maps metadata aliases to album artist fields")
  {
    auto const expr = parseOk("$aa = Bach");
    auto plan = compileOk(expr);

    REQUIRE_FALSE(plan.instructions.empty());
    CHECK(plan.instructions[0].op == OpCode::LoadField);
    CHECK(plan.instructions[0].field == static_cast<std::uint8_t>(Field::AlbumArtistId));
  }

  TEST_CASE("ExecutionPlan - rejects unknown metadata fields")
  {
    auto const expr = parseOk("$gerne = 'x'");
    auto const error = compileError(expr);
    CHECK(error.message.contains("did you mean '$genre'?"));
    CHECK(error.message.contains("available metadata fields:"));
    CHECK(error.message.contains("$movement ($m)"));
  }

  TEST_CASE("ExecutionPlan - rejects unknown property fields")
  {
    auto const expr = parseOk("@samplerate > 0");
    auto const error = compileError(expr);
    CHECK(error.message.contains("did you mean '@sampleRate'?"));
    CHECK(error.message.contains("available property fields:"));
  }

  TEST_CASE("ExecutionPlan - rejects track ids as query fields")
  {
    auto const expr = parseOk("$id = 1");
    auto const error = compileError(expr);
    CHECK(error.message.contains("unknown metadata field '$id'"));
  }

  TEST_CASE("ExecutionPlan - maps every supported metadata catalog name")
  {
    struct Case final
    {
      std::string name;
      Field expected;
      std::string literal = "'x'";
    };
    auto const cases = {Case{.name = "year", .expected = Field::Year, .literal = "0"},
                        Case{.name = "y", .expected = Field::Year, .literal = "0"},
                        Case{.name = "trackNumber", .expected = Field::TrackNumber, .literal = "0"},
                        Case{.name = "tn", .expected = Field::TrackNumber, .literal = "0"},
                        Case{.name = "trackTotal", .expected = Field::TrackTotal, .literal = "0"},
                        Case{.name = "tt", .expected = Field::TrackTotal, .literal = "0"},
                        Case{.name = "discNumber", .expected = Field::DiscNumber, .literal = "0"},
                        Case{.name = "dn", .expected = Field::DiscNumber, .literal = "0"},
                        Case{.name = "discTotal", .expected = Field::DiscTotal, .literal = "0"},
                        Case{.name = "td", .expected = Field::DiscTotal, .literal = "0"},
                        Case{.name = "movementNumber", .expected = Field::MovementNumber, .literal = "0"},
                        Case{.name = "mn", .expected = Field::MovementNumber, .literal = "0"},
                        Case{.name = "movementTotal", .expected = Field::MovementTotal, .literal = "0"},
                        Case{.name = "mt", .expected = Field::MovementTotal, .literal = "0"},
                        Case{.name = "artist", .expected = Field::ArtistId},
                        Case{.name = "a", .expected = Field::ArtistId},
                        Case{.name = "album", .expected = Field::AlbumId},
                        Case{.name = "al", .expected = Field::AlbumId},
                        Case{.name = "genre", .expected = Field::GenreId},
                        Case{.name = "g", .expected = Field::GenreId},
                        Case{.name = "composer", .expected = Field::ComposerId},
                        Case{.name = "c", .expected = Field::ComposerId},
                        Case{.name = "conductor", .expected = Field::Conductor},
                        Case{.name = "ensemble", .expected = Field::Ensemble},
                        Case{.name = "albumArtist", .expected = Field::AlbumArtistId},
                        Case{.name = "aa", .expected = Field::AlbumArtistId},
                        Case{.name = "coverArt", .expected = Field::CoverArtId, .literal = "0"},
                        Case{.name = "ca", .expected = Field::CoverArtId, .literal = "0"},
                        Case{.name = "title", .expected = Field::Title},
                        Case{.name = "t", .expected = Field::Title},
                        Case{.name = "work", .expected = Field::WorkId},
                        Case{.name = "w", .expected = Field::WorkId},
                        Case{.name = "movement", .expected = Field::MovementId},
                        Case{.name = "m", .expected = Field::MovementId},
                        Case{.name = "soloist", .expected = Field::Soloist},
                        Case{.name = "performer", .expected = Field::Performer},
                        Case{.name = "credit", .expected = Field::Credit}};

    for (auto const& c : cases)
    {
      DYNAMIC_SECTION("Field: " << c.name)
      {
        auto const expr = parseOk("$" + c.name + " = " + c.literal);
        auto plan = compileOk(expr);
        REQUIRE_FALSE(plan.instructions.empty());
        CHECK(plan.instructions[0].op == OpCode::LoadField);
        CHECK(plan.instructions[0].field == static_cast<std::uint8_t>(c.expected));
      }
    }
  }

  TEST_CASE("ExecutionPlan - maps every supported property catalog name")
  {
    struct Case final
    {
      std::string name;
      Field expected;
    };
    auto const cases = {Case{.name = "duration", .expected = Field::Duration},
                        Case{.name = "l", .expected = Field::Duration},
                        Case{.name = "bitrate", .expected = Field::Bitrate},
                        Case{.name = "br", .expected = Field::Bitrate},
                        Case{.name = "sampleRate", .expected = Field::SampleRate},
                        Case{.name = "sr", .expected = Field::SampleRate},
                        Case{.name = "channels", .expected = Field::Channels},
                        Case{.name = "bitDepth", .expected = Field::BitDepth},
                        Case{.name = "bd", .expected = Field::BitDepth},
                        Case{.name = "codec", .expected = Field::Codec}};

    for (auto const& c : cases)
    {
      DYNAMIC_SECTION("Field: " << c.name)
      {
        auto const expr = parseOk("@" + c.name + " >= 0");
        auto plan = compileOk(expr);
        REQUIRE_FALSE(plan.instructions.empty());
        CHECK(plan.instructions[0].op == OpCode::LoadField);
        CHECK(plan.instructions[0].field == static_cast<std::uint8_t>(c.expected));
      }
    }
  }
} // namespace ao::query::test
