// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/test/CliTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "testing/FilesystemTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/yaml/RymlAdapter.h>

#include <CLI/Error.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <ios>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>

namespace ao::cli::test
{
  namespace
  {
    std::size_t countJsonLinesWithField(std::string_view lines, std::string_view field, std::string_view value)
    {
      std::size_t count = 0;
      std::size_t lineStart = 0;

      while (lineStart < lines.size())
      {
        auto const end = lines.find('\n', lineStart);
        auto const line =
          lines.substr(lineStart, end == std::string_view::npos ? std::string_view::npos : end - lineStart);

        if (!line.empty())
        {
          auto tree = parseYaml(line);
          REQUIRE(tree.rootref().is_map());

          if (yaml::scalarView(yaml::findChild(tree.rootref(), field)) == value)
          {
            ++count;
          }
        }

        if (end == std::string_view::npos)
        {
          break;
        }

        lineStart = end + 1;
      }

      return count;
    }
  } // namespace

  TEST_CASE("CLI - invalid track numbers fail conversion before library access")
  {
    auto const fixture = CliFixture{};
    auto const check = [&](std::initializer_list<std::string_view> args)
    {
      CAPTURE(args);
      auto const result = fixture.run(args);
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::ConversionError));
      CHECK(result.out.empty());
      CHECK(contains(result.err, "bad"));
    };

    auto const checkNumbers = [&]
    {
      check({"track", "show", "bad"});
      check({"track", "show", "--limit", "bad"});
      check({"track", "show", "--offset", "bad"});
      check({"track", "dump", "--id", "bad"});
    };

    checkNumbers();
    REQUIRE(std::filesystem::is_empty(fixture.root()));
    fixture.initialize();
    checkNumbers();
  }

  TEST_CASE("CLI - invalid track selectors and formats fail before library access")
  {
    auto const fixture = CliFixture{};
    checkDomainFailure(fixture.run({"track", "show", "1", "--filter", "$year = 2000"}),
                       "track show accepts either explicit ids or --filter");
    checkDomainFailure(
      fixture.run({"track", "show", "--filter", ""}), "track show requires a non-empty --filter expression");
    checkDomainFailure(fixture.run({"track", "show", "--filter", "("}), "filter error:");
    checkDomainFailure(
      fixture.run({"track", "update", "--filter", R"($year = "x")", "--title", "Changed"}), "filter error:");
    checkDomainFailure(fixture.run({"track", "show", "--format", "#fav"}), "format error:");
    CHECK(std::filesystem::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - track show format expression streams formatted rows")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.copyAudio("hires.flac", "hires.flac");
    fixture.initializeAndScan();

    auto result = fixture.run({
      "track",
      "show",
      "--filter",
      "$title ~ \"Test\"",
      "--format",
      R"format($artist + " - " + $title + " (" + @codec + ")")format",
    });
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(result.out == "Test Artist - Test Title (FLAC)\n");

    auto const omittedFormat = fixture.run({"-O", "json", "track", "show", "--limit", "1"});
    REQUIRE(omittedFormat.status == 0);
    requireJsonLineParses(omittedFormat.out);
    auto const emptyFormat = fixture.run({"-O", "json", "track", "show", "--limit", "1", "--format", ""});
    REQUIRE(emptyFormat.status == 0);
    CHECK(emptyFormat.out == omittedFormat.out);

    auto constexpr kEmptyStringExpression = R"("")";
    result = fixture.run({"track", "show", "--limit", "1", "--format", kEmptyStringExpression});
    REQUIRE(result.status == 0);
    CHECK(result.out == "\n");

    checkDomainFailure(fixture.run({"track", "show", "--format", "#fav"}), "format error:");

    for (std::string_view const format : {"json", "yaml"})
    {
      CAPTURE(format);
      checkDomainFailure(fixture.run({"-O", format, "track", "show", "--format", kEmptyStringExpression}),
                         "track show --format supports only plain output");
    }
  }

  TEST_CASE("CLI - track show validates format expressions for an empty page")
  {
    auto const fixture = CliFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Solo", .uri = "solo.flac"});

    auto const valid = fixture.run({"track", "show", "--offset", "1", "--format", "$title"});
    REQUIRE(valid.status == 0);
    CHECK(valid.out.empty());
    CHECK(valid.err.empty());

    auto const malformed = fixture.run({"track", "show", "--offset", "1", "--format", "$artist ="});
    checkDomainFailure(malformed, "format error:");
    CHECK(contains(malformed.err, "hint: format expressions"));

    auto const predicate = fixture.run({"track", "show", "--offset", "1", "--format", "$year > 2000"});
    checkDomainFailure(predicate, "format error:");
    CHECK(contains(predicate.err, "'+' concatenation"));
    CHECK(contains(predicate.err, "hint: format expressions"));
  }

  TEST_CASE("CLI - track show resolves explicit id batches directly")
  {
    auto const fixture = CliFixture{};
    auto const first = fixture.addTrack(library::test::TrackSpec{.title = "First", .uri = "first.flac"});
    fixture.addTrack(library::test::TrackSpec{.title = "Second", .uri = "second.flac"});
    auto const third = fixture.addTrack(library::test::TrackSpec{.title = "Third", .uri = "third.flac"});

    auto const result = fixture.run(
      {"track", "show", std::to_string(third.raw()), std::to_string(first.raw()), std::to_string(third.raw())});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(countOccurrences(result.out, "\n") == 2);

    auto const thirdOffset = result.out.find("Third");
    auto const firstOffset = result.out.find("First");
    REQUIRE(thirdOffset != std::string::npos);
    REQUIRE(firstOffset != std::string::npos);
    CHECK(thirdOffset < firstOffset);
    CHECK_FALSE(contains(result.out, "Second"));
  }

  TEST_CASE("CLI - track show pages only the matches after the offset")
  {
    auto fixture = CliFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "First", .uri = "first.flac"});
    fixture.addTrack(library::test::TrackSpec{.title = "Second", .uri = "second.flac"});
    struct Row
    {
      TrackId id;
      std::string_view title;
    };
    auto const third = Row{fixture.addTrack(library::test::TrackSpec{.title = "Third", .uri = "third.flac"}), "Third"};
    auto const fourth =
      Row{fixture.addTrack(library::test::TrackSpec{.title = "Fourth", .uri = "fourth.flac"}), "Fourth"};

    auto const checkPage =
      [&](std::size_t offset, std::size_t limit, std::initializer_list<Row> rows, std::string_view footer)
    {
      CAPTURE(offset, limit);
      auto const skip = std::to_string(offset);
      auto const take = std::to_string(limit);
      auto constexpr kFilter = std::string_view{"$title != First"};
      auto const plain = fixture.run({"track", "show", "--filter", kFilter, "--offset", skip, "--limit", take});
      auto const formatted =
        fixture.run({"track", "show", "--filter", kFilter, "--offset", skip, "--limit", take, "--format", "$title"});
      auto const yamlPage =
        fixture.run({"-O", "yaml", "track", "show", "--filter", kFilter, "--offset", skip, "--limit", take});
      auto const jsonPage =
        fixture.run({"-O", "json", "track", "show", "--filter", kFilter, "--offset", skip, "--limit", take});
      REQUIRE(plain.status == 0);
      REQUIRE(formatted.status == 0);
      REQUIRE(yamlPage.status == 0);
      REQUIRE(jsonPage.status == 0);

      auto const tree = parseYaml(yamlPage.out);
      auto const tracks = yaml::findChild(tree.rootref(), "tracks");
      REQUIRE(tracks.readable());
      REQUIRE(tracks.is_seq());
      REQUIRE(tracks.num_children() == rows.size());
      auto jsonLines = std::istringstream{jsonPage.out};
      auto line = std::string{};
      auto expectedPlain = std::string{};
      auto expectedFormatted = std::string{};
      std::size_t index = 0;

      for (auto const& [id, title] : rows)
      {
        expectedPlain += std::format("{:>5} {}\n", id.raw(), title);
        expectedFormatted += std::format("{}\n", title);
        CHECK(yaml::scalarView(yaml::findChild(tracks[index], "title")) == title);
        ++index;
        REQUIRE(std::getline(jsonLines, line));
        auto const record = parseYaml(line);
        REQUIRE(record.rootref().is_map());
        CHECK(yaml::scalarView(yaml::findChild(record.rootref(), "title")) == title);
      }

      CHECK(plain.out == expectedPlain + std::string{footer});
      CHECK(formatted.out == expectedFormatted);
      CHECK_FALSE(contains(yamlPage.out, "... ("));
      CHECK_FALSE(std::getline(jsonLines, line));
    };

    auto constexpr kMax = std::numeric_limits<std::size_t>::max();
    checkPage(1, 1, {third}, "... (1 more)\n");
    checkPage(1, 0, {third, fourth}, "");
    checkPage(1, kMax, {third, fourth}, "");
    checkPage(kMax, 0, {}, "");
  }

  TEST_CASE("CLI - track create and its preview leave a fresh root uninitialized")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");

    checkDomainFailure(fixture.run({"track", "create", "track.flac", "--dry-run"}), "no existing library");
    REQUIRE_FALSE(std::filesystem::exists(fixture.root() / ".aobus"));
    checkDomainFailure(fixture.run({"track", "create", "track.flac"}), "no existing library");
    CHECK_FALSE(std::filesystem::exists(fixture.root() / ".aobus"));
  }

  TEST_CASE("CLI - track create follows the literal doubled-bracket link to the requested recording")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    fixture.copyAudio("basic_metadata.flac", "wanted.flac");
    fixture.copyAudio("hires.flac", "other.flac");
    auto const& root = fixture.root();
    auto const wanted = ao::test::SymlinkFixture{root / "wanted.flac", root / "[[aabb]]", ao::test::SymlinkType::File};
    auto const other = ao::test::SymlinkFixture{root / "other.flac", root / "[ab]", ao::test::SymlinkType::File};

    auto const result = fixture.run({"-Ojson", "track", "create", "[[aabb]]"});
    REQUIRE(result.status == 0);
    auto const tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["uri"]) == "wanted.flac");
    CHECK(contains(fixture.run({"track", "show"}).out, "Test Title"));
  }

  TEST_CASE("CLI - track create imports one file")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();

    fixture.copyAudio("basic_metadata.flac", "created.flac");
    auto result = fixture.run({"track", "create", (fixture.root() / "created.flac").string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "added track:"));

    result = fixture.run({"track", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Test Title"));
  }

  TEST_CASE("CLI - track create reports every CUE segment id and show retains sparse ordinals")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    fixture.copyAudio("basic_metadata.flac", "image.flac");

    {
      auto sheet = std::ofstream{fixture.root() / "image.cue", std::ios::binary};
      sheet << "FILE ignored.wav WAVE\nTRACK 03 AUDIO\nTITLE First\nINDEX 01 00:00:00\n"
               "TRACK 09 AUDIO\nTITLE Second\nINDEX 01 00:00:01\n";
      REQUIRE(sheet.good());
    }

    SECTION("plain output lists each id")
    {
      auto const created = fixture.run({"track", "create", (fixture.root() / "image.flac").string()});
      REQUIRE(created.status == 0);
      CHECK(countOccurrences(created.out, "added track:") == 2);
    }

    SECTION("JSON output retains the first compatibility id and all created ids")
    {
      auto const created = fixture.run({"-O", "json", "track", "create", (fixture.root() / "image.flac").string()});
      REQUIRE(created.status == 0);
      auto tree = parseYaml(created.out);
      auto const ids = yaml::findChild(tree.rootref(), "trackIds");
      REQUIRE(ids.is_seq());
      REQUIRE(ids.num_children() == 2);
      CHECK(yaml::scalarView(yaml::findChild(tree.rootref(), "trackId")) == yaml::scalarView(ids[0]));
      CHECK(yaml::scalarView(ids[0]) != yaml::scalarView(ids[1]));
    }

    SECTION("YAML output lists all created ids")
    {
      auto const created = fixture.run({"-O", "yaml", "track", "create", (fixture.root() / "image.flac").string()});
      REQUIRE(created.status == 0);
      auto tree = parseYaml(created.out);
      auto const ids = yaml::findChild(tree.rootref(), "trackIds");
      REQUIRE(ids.is_seq());
      CHECK(ids.num_children() == 2);
    }

    auto const shown = fixture.run({"track", "show"});
    REQUIRE(shown.status == 0);
    CHECK(contains(shown.out, "Carrier File: image.flac"));
    CHECK(contains(shown.out, "CUE Track Number: 3"));
    CHECK(contains(shown.out, "CUE Track Number: 9"));
    CHECK(contains(shown.out, "Start Time: 0:00.013 (frame 588)"));
    CHECK_FALSE(contains(shown.out, "9 of"));

    auto const structured = fixture.run({"-O", "yaml", "track", "show"});
    REQUIRE(structured.status == 0);
    auto tree = parseYaml(structured.out);
    auto const tracks = yaml::findChild(tree.rootref(), "tracks");
    REQUIRE(tracks.num_children() == 2);
    CHECK(yaml::scalarView(yaml::findChild(yaml::findChild(tracks[1], "segment"), "ordinal")) == "9");
    CHECK(yaml::scalarView(yaml::findChild(yaml::findChild(tracks[1], "segment"), "startFrame")) == "588");
  }

  TEST_CASE("CLI - track delete removes the track from subsequent output")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    fixture.initializeAndScan();

    auto result = fixture.run({"track", "delete", "1"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "deleted track: 1"));

    result = fixture.run({"-O", "yaml", "track", "show"});
    REQUIRE(result.status == 0);
    CHECK_FALSE(contains(result.out, "Test Title"));

    result = fixture.run({"scan"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "new 1"));

    result = fixture.run({"track", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Test Title"));
  }

  TEST_CASE("CLI - track update edits metadata and reports no-op patches")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    fixture.initializeAndScan();

    auto result = fixture.run({"track", "update", "1", "--title", "Renamed"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "updated 1 of 1 matched track(s)"));

    result = fixture.run({"track", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Renamed"));
    CHECK_FALSE(contains(result.out, "Test Title"));

    result = fixture.run({"track", "update", "1", "--title", "Renamed"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "updated 0 of 1 matched track(s)"));
  }

  TEST_CASE("CLI - track update treats a lone zero year as an explicit clear")
  {
    auto const fixture = CliFixture{};
    auto const id = fixture.addTrack(library::test::TrackSpec{.uri = "dated.flac", .year = 1984});
    auto const trackArg = std::to_string(id.raw());
    auto result = fixture.run({"track", "update", trackArg, "--year", "0"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "updated 1 of 1 matched track(s)"));

    result = fixture.run({"-O", "json", "track", "show", trackArg});
    REQUIRE(result.status == 0);
    auto const tree = parseYaml(result.out);
    CHECK_FALSE(tree.rootref().has_child("year"));

    result = fixture.run({"track", "update", trackArg, "--year", "0"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "updated 0 of 1 matched track(s)"));
  }

  TEST_CASE("CLI - track update reports explicit title clears without exposing the marker to queries")
  {
    auto const fixture = CliFixture{};
    auto const blank = fixture.addTrack(library::test::makeEmptyTrackSpec("blank.flac"));
    auto const titled = fixture.addTrack(library::test::TrackSpec{.title = "Before", .uri = "titled.flac"});
    auto const blankArg = std::to_string(blank.raw());
    auto const titledArg = std::to_string(titled.raw());
    auto const requireMember = [](ryml::ConstNodeRef object, std::string_view key)
    {
      REQUIRE(object.is_map());
      auto const member = yaml::findChild(object, key);
      REQUIRE(member.readable());
      return member;
    };
    auto const checkReport = [&](CliResult const& result, bool dryRun)
    {
      REQUIRE(result.status == 0);
      CHECK(result.err.empty());
      auto tree = parseYaml(result.out);
      auto const root = tree.rootref();
      CHECK(yaml::scalarView(requireMember(root, "dryRun")) == (dryRun ? "true" : "false"));
      CHECK(yaml::scalarView(requireMember(root, "matched")) == "2");
      CHECK(yaml::scalarView(requireMember(root, "updated")) == "2");
      auto const trackIds = requireMember(root, "trackIds");
      REQUIRE(trackIds.is_seq());
      REQUIRE(trackIds.num_children() == 2);
      CHECK(yaml::scalarView(trackIds[0]) == blankArg);
      CHECK(yaml::scalarView(trackIds[1]) == titledArg);
      auto const changes = requireMember(root, "changes");
      REQUIRE(changes.is_seq());
      REQUIRE(changes.num_children() == 2);
      CHECK(yaml::scalarView(requireMember(changes[0], "trackId")) == blankArg);
      CHECK(yaml::scalarView(requireMember(changes[1], "trackId")) == titledArg);
      auto const markerFields = requireMember(changes[0], "fields");
      auto const textFields = requireMember(changes[1], "fields");
      REQUIRE(markerFields.is_seq());
      REQUIRE(markerFields.num_children() == 1);
      REQUIRE(textFields.is_seq());
      REQUIRE(textFields.num_children() == 1);
      auto const marker = markerFields[0];
      auto const oldValue = requireMember(marker, "oldValue");
      auto const newValue = requireMember(marker, "newValue");
      CHECK(yaml::scalarView(requireMember(marker, "field")) == "title");
      REQUIRE(oldValue.has_val());
      REQUIRE(newValue.has_val());
      CHECK(yaml::scalarView(oldValue).empty());
      CHECK(yaml::scalarView(newValue).empty());
      CHECK(yaml::scalarView(requireMember(marker, "reason")) == "explicitClearRecorded");
      REQUIRE(textFields[0].is_map());
      CHECK_FALSE(textFields[0].has_child("reason"));

      if (!dryRun)
      {
        auto const tagChanges = requireMember(root, "tagChanges");
        REQUIRE(tagChanges.is_seq());
        CHECK(tagChanges.num_children() == 2);
      }
    };

    checkReport(
      fixture.run({"-O", "json", "track", "update", "--dry-run", blankArg, titledArg, blankArg, "--title", ""}), true);
    auto result = fixture.run({"-O", "yaml", "track", "show", "--filter", "not $title?"});
    REQUIRE(result.status == 0);
    {
      auto tree = parseYaml(result.out);
      auto const tracks = requireMember(tree.rootref(), "tracks");
      REQUIRE(tracks.is_seq());
      REQUIRE(tracks.num_children() == 1);
      CHECK(yaml::scalarView(requireMember(tracks[0], "id")) == blankArg);
    }

    checkReport(
      fixture.run({"-O", "yaml", "track", "update", blankArg, titledArg, blankArg, "--title", "", "--add-tag", "fav"}),
      false);

    result = fixture.run({"-O", "yaml", "track", "show", "--filter", "not $title?"});
    REQUIRE(result.status == 0);
    {
      auto tree = parseYaml(result.out);
      auto const tracks = requireMember(tree.rootref(), "tracks");
      REQUIRE(tracks.is_seq());
      REQUIRE(tracks.num_children() == 2);

      for (auto const track : tracks.children())
      {
        REQUIRE(track.is_map());
        CHECK_FALSE(track.has_child("title"));
        CHECK_FALSE(track.has_child("titleExplicitlyCleared"));
      }
    }

    result = fixture.run({"-O", "json", "track", "update", blankArg, titledArg, blankArg, "--title", ""});
    REQUIRE(result.status == 0);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(requireMember(tree.rootref(), "matched")) == "2");
    CHECK(yaml::scalarView(requireMember(tree.rootref(), "updated")) == "0");
    auto const changes = requireMember(tree.rootref(), "changes");
    REQUIRE(changes.is_seq());
    CHECK(changes.num_children() == 0);
  }

  TEST_CASE("CLI - track update edits explicit id batches")
  {
    auto const fixture = CliFixture{};
    auto const firstId = fixture.addTrack(library::test::makeEmptyTrackSpec("first.flac"));
    auto const secondId = fixture.addTrack(library::test::makeEmptyTrackSpec("second.flac"));
    auto const thirdId = fixture.addTrack(library::test::makeEmptyTrackSpec("third.flac"));

    auto result = fixture.run(
      {"track", "update", std::to_string(firstId.raw()), std::to_string(secondId.raw()), "--genre", "Classical"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "updated 2 of 2 matched track(s)"));

    result = fixture.run({"-O", "json", "track", "show", "--filter", "$genre = \"Classical\""});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(countJsonLinesWithField(result.out, "id", std::to_string(firstId.raw())) == 1);
    CHECK(countJsonLinesWithField(result.out, "id", std::to_string(secondId.raw())) == 1);
    CHECK(countJsonLinesWithField(result.out, "id", std::to_string(thirdId.raw())) == 0);
  }

  TEST_CASE("CLI - track update edits filtered batches with structured output")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.copyAudio("hires.flac", "hires.flac");
    fixture.initializeAndScan();

    auto result =
      fixture.run({"-O", "json", "track", "update", "--filter", "$title ~ \"Title\"", "--artist", "Unified"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    requireJsonLineParses(result.out);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["matched"]) == "2");
    CHECK(yaml::scalarView(tree.rootref()["updated"]) == "2");
    REQUIRE(tree.rootref()["trackIds"].is_seq());
    CHECK(tree.rootref()["trackIds"].num_children() == 2);
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["fields"][0]["field"]) == "artist");

    result = fixture.run({"-O", "json", "track", "show"});
    REQUIRE(result.status == 0);
    CHECK(countJsonLinesWithField(result.out, "artist", "Unified") == 2);

    result = fixture.run({"track", "update", "--filter", "$artist = \"Unified\"", "--artist", "Unified"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "updated 0 of 2 matched track(s)"));
  }

  TEST_CASE("CLI - track show exposes writable metadata fields")
  {
    auto const fixture = CliFixture{};
    auto const trackId = fixture.addTrack(library::test::makeEmptyTrackSpec("track.flac"));

    auto result = fixture.run({
      "track",
      "update",
      std::to_string(trackId.raw()),
      "--album-artist",
      "Album Artist",
      "--genre",
      "Jazz",
      "--composer",
      "Composer",
      "--work",
      "Work",
      "--movement",
      "Finale",
      "--year",
      "1984",
      "--track-number",
      "7",
      "--track-total",
      "11",
      "--disc-number",
      "2",
      "--disc-total",
      "3",
      "--movement-number",
      "4",
      "--movement-total",
      "5",
    });
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());

    result = fixture.run({"-O", "json", "track", "show"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    auto tree = parseYaml(result.out);
    auto root = tree.rootref();
    CHECK(yaml::scalarView(root["albumArtist"]) == "Album Artist");
    CHECK(yaml::scalarView(root["genre"]) == "Jazz");
    CHECK(yaml::scalarView(root["composer"]) == "Composer");
    CHECK(yaml::scalarView(root["work"]) == "Work");
    CHECK(yaml::scalarView(root["movement"]) == "Finale");
    CHECK(yaml::scalarView(root["year"]) == "1984");
    CHECK(yaml::scalarView(root["trackNumber"]) == "7");
    CHECK(yaml::scalarView(root["trackTotal"]) == "11");
    CHECK(yaml::scalarView(root["discNumber"]) == "2");
    CHECK(yaml::scalarView(root["discTotal"]) == "3");
    CHECK(yaml::scalarView(root["movementNumber"]) == "4");
    CHECK(yaml::scalarView(root["movementTotal"]) == "5");

    result = fixture.run({"-O", "json", "track", "show", "--filter", "$movement = \"Finale\""});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["movement"]) == "Finale");

    result = fixture.run({"-O", "json", "track", "show", std::to_string(trackId.raw())});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["id"]) == std::to_string(trackId.raw()));

    result = fixture.run({"track", "show", std::to_string(trackId.raw()), "--format", "$genre + \": \" + $movement"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "Jazz: Finale"));

    result = fixture.run({"track", "show", std::to_string(trackId.raw()), "--filter", "$genre = \"Jazz\""});
    checkDomainFailure(result, "track show accepts either explicit ids or --filter");
  }

  TEST_CASE("CLI - missing field filters agree with structured omissions")
  {
    auto const fixture = CliFixture{};
    fixture.addTrack(library::test::makeEmptyTrackSpec("missing.flac"));
    fixture.addTrack(library::test::TrackSpec{.title = "Known", .genre = "Known", .uri = "known.flac"});

    auto const result = fixture.run({"-O", "json", "track", "show", "--filter", "not $genre?"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(countOccurrences(result.out, "\n") == 1);

    auto tree = parseYaml(result.out);
    auto root = tree.rootref();
    CHECK(yaml::scalarView(root["uri"]) == "missing.flac");
    CHECK_FALSE(root["genre"].readable());
    CHECK_FALSE(root["year"].readable());
    CHECK_FALSE(root["trackNumber"].readable());
  }

  TEST_CASE("CLI - genre repair loop converges through filters and structured output")
  {
    auto const fixture = CliFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Missing One", .genre = "", .uri = "missing-one.flac"});
    fixture.addTrack(library::test::TrackSpec{.title = "Missing Two", .genre = "", .uri = "missing-two.flac"});
    fixture.addTrack(library::test::TrackSpec{.title = "Known", .genre = "Known", .uri = "known.flac"});

    auto result = fixture.run({"-O", "json", "track", "show", "--filter", "not $genre?"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(countOccurrences(result.out, "\n") == 2);
    CHECK(contains(result.out, "Missing One"));
    CHECK(contains(result.out, "Missing Two"));

    result =
      fixture.run({"-O", "json", "track", "update", "--dry-run", "--filter", "not $genre?", "--genre", "Inferred"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["matched"]) == "2");
    CHECK(yaml::scalarView(tree.rootref()["updated"]) == "2");
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["fields"][0]["newValue"]) == "Inferred");

    result = fixture.run({"-O", "json", "track", "show", "--filter", "not $genre?"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(countOccurrences(result.out, "\n") == 2);

    result = fixture.run({"-O", "json", "track", "update", "--filter", "not $genre?", "--genre", "Inferred"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "false");
    CHECK(yaml::scalarView(tree.rootref()["matched"]) == "2");
    CHECK(yaml::scalarView(tree.rootref()["updated"]) == "2");

    result = fixture.run({"-O", "json", "track", "show", "--filter", "not $genre?"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(result.out.empty());

    result = fixture.run({"-O", "json", "track", "show", "--filter", "$genre = \"Inferred\""});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(countJsonLinesWithField(result.out, "genre", "Inferred") == 2);
  }

  TEST_CASE("CLI - track update sets and unsets custom metadata")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    fixture.initializeAndScan();

    auto result = fixture.run({"track", "update", "1", "--set", "mood=bright", "--set", "energy=high"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "updated 1 of 1 matched track(s)"));

    result = fixture.run({"-O", "json", "track", "show"});
    REQUIRE(result.status == 0);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["custom"]["mood"]) == "bright");
    CHECK(yaml::scalarView(tree.rootref()["custom"]["energy"]) == "high");

    result = fixture.run({"track", "update", "1", "--unset", "mood"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "updated 1 of 1 matched track(s)"));

    result = fixture.run({"-O", "json", "track", "show"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK_FALSE(tree.rootref()["custom"]["mood"].readable());
    CHECK(yaml::scalarView(tree.rootref()["custom"]["energy"]) == "high");
  }

  TEST_CASE("CLI - track update commits metadata and tag changes as one edit")
  {
    auto const fixture = CliFixture{};
    auto const firstId =
      fixture.addTrack(library::test::TrackSpec{.title = "First", .uri = "first.flac", .tags = {"old"}});
    auto const secondId = fixture.addTrack(library::test::TrackSpec{.title = "Second", .uri = "second.flac"});

    auto result = fixture.run({
      "track",
      "update",
      std::to_string(firstId.raw()),
      "--title",
      "Renamed",
      "--add-tag",
      "fav",
      "--remove-tag",
      "old",
    });
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "updated 1 of 1 matched track(s)"));
    CHECK(contains(result.out, "added tag: fav to 1 track(s)"));
    CHECK(contains(result.out, "removed tag: old from 1 track(s)"));

    result = fixture.run({"tag", "show", std::to_string(firstId.raw())});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "fav"));
    CHECK_FALSE(contains(result.out, "old"));

    result = fixture.run({"-O", "json", "track", "show", std::to_string(firstId.raw())});
    REQUIRE(result.status == 0);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["title"]) == "Renamed");

    result = fixture.run(
      {"-O", "json", "track", "update", std::to_string(secondId.raw()), "--genre", "Jazz", "--add-tag", "fav"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    requireJsonLineParses(result.out);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["matched"]) == "1");
    CHECK(yaml::scalarView(tree.rootref()["updated"]) == "1");
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["fields"][0]["field"]) == "genre");
    REQUIRE(tree.rootref()["tagChanges"].is_seq());
    REQUIRE(tree.rootref()["tagChanges"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["tagChanges"][0]["trackId"]) == std::to_string(secondId.raw()));
    CHECK(yaml::scalarView(tree.rootref()["tagChanges"][0]["addedTags"][0]) == "fav");

    result = fixture.run({"track", "update", std::to_string(secondId.raw()), "--genre", "Rock"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "updated 1 of 1 matched track(s)"));

    result = fixture.run({"-O", "json", "track", "update", std::to_string(secondId.raw()), "--genre", "Fusion"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["updated"]) == "1");
    CHECK_FALSE(tree.rootref()["tagChanges"].readable());

    result = fixture.run({"track", "update", std::to_string(secondId.raw()), "--remove-tag", "fav"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "updated 1 of 1 matched track(s)"));
    CHECK(contains(result.out, "removed tag: fav from 1 track(s)"));

    result = fixture.run({"tag", "show", std::to_string(secondId.raw())});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "no tags"));

    // A tag-only edit reports the union of mutated tracks: updated is 1,
    // trackIds lists the track, changes stays empty, and tagChanges is non-empty.
    result = fixture.run({"-O", "json", "track", "update", std::to_string(secondId.raw()), "--add-tag", "fav"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    requireJsonLineParses(result.out);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["matched"]) == "1");
    CHECK(yaml::scalarView(tree.rootref()["updated"]) == "1");
    REQUIRE(tree.rootref()["trackIds"].is_seq());
    CHECK(tree.rootref()["trackIds"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["trackIds"][0]) == std::to_string(secondId.raw()));
    REQUIRE(tree.rootref()["changes"].is_seq());
    CHECK(tree.rootref()["changes"].num_children() == 0);
    REQUIRE(tree.rootref()["tagChanges"].is_seq());
    REQUIRE(tree.rootref()["tagChanges"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["tagChanges"][0]["trackId"]) == std::to_string(secondId.raw()));
    CHECK(yaml::scalarView(tree.rootref()["tagChanges"][0]["addedTags"][0]) == "fav");
  }

  TEST_CASE("CLI - track update applies combined metadata and tag edits through a filter")
  {
    auto const fixture = CliFixture{};
    auto const firstId =
      fixture.addTrack(library::test::TrackSpec{.title = "First", .genre = "Jazz", .uri = "first.flac"});
    auto const secondId =
      fixture.addTrack(library::test::TrackSpec{.title = "Second", .genre = "Rock", .uri = "second.flac"});

    auto result = fixture.run(
      {"-O", "json", "track", "update", "--filter", "$genre = \"Jazz\"", "--genre", "Soul", "--add-tag", "fav"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    requireJsonLineParses(result.out);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["matched"]) == "1");
    CHECK(yaml::scalarView(tree.rootref()["updated"]) == "1");
    REQUIRE(tree.rootref()["trackIds"].is_seq());
    CHECK(tree.rootref()["trackIds"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["trackIds"][0]) == std::to_string(firstId.raw()));
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["fields"][0]["field"]) == "genre");
    REQUIRE(tree.rootref()["tagChanges"].is_seq());
    REQUIRE(tree.rootref()["tagChanges"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["tagChanges"][0]["trackId"]) == std::to_string(firstId.raw()));
    CHECK(yaml::scalarView(tree.rootref()["tagChanges"][0]["addedTags"][0]) == "fav");

    result = fixture.run({"tag", "show", std::to_string(firstId.raw())});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "fav"));

    result = fixture.run({"tag", "show", std::to_string(secondId.raw())});
    REQUIRE(result.status == 0);
    CHECK_FALSE(contains(result.out, "fav"));
  }

  TEST_CASE("CLI - track update unions diverging metadata and tag changes")
  {
    auto const fixture = CliFixture{};
    auto const firstId = fixture.addTrack(library::test::TrackSpec{.title = "One", .uri = "one.flac", .tags = {"fav"}});
    auto const secondId =
      fixture.addTrack(library::test::TrackSpec{.title = "Two", .uri = "two.flac", .tags = {"fav"}});
    auto const thirdId = fixture.addTrack(library::test::TrackSpec{.title = "Three", .uri = "three.flac"});

    // Third already carries the target genre and lacks the tag, so the shared
    // metadata patch only changes First and Second while the tag change only
    // touches Third: the two change sets diverge across the same selection.
    auto result = fixture.run({"track", "update", std::to_string(thirdId.raw()), "--genre", "Rock"});
    REQUIRE(result.status == 0);

    result = fixture.run({
      "-O",
      "json",
      "track",
      "update",
      std::to_string(firstId.raw()),
      std::to_string(secondId.raw()),
      std::to_string(thirdId.raw()),
      "--genre",
      "Rock",
      "--add-tag",
      "fav",
    });
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    requireJsonLineParses(result.out);
    auto tree = parseYaml(result.out);

    CHECK(yaml::scalarView(tree.rootref()["matched"]) == "3");

    // updated and trackIds report the sorted union of metadata- or
    // tag-mutated tracks, which is every selected track here.
    CHECK(yaml::scalarView(tree.rootref()["updated"]) == "3");
    REQUIRE(tree.rootref()["trackIds"].is_seq());
    REQUIRE(tree.rootref()["trackIds"].num_children() == 3);
    CHECK(yaml::scalarView(tree.rootref()["trackIds"][0]) == std::to_string(firstId.raw()));
    CHECK(yaml::scalarView(tree.rootref()["trackIds"][1]) == std::to_string(secondId.raw()));
    CHECK(yaml::scalarView(tree.rootref()["trackIds"][2]) == std::to_string(thirdId.raw()));

    REQUIRE(tree.rootref()["changes"].is_seq());
    REQUIRE(tree.rootref()["changes"].num_children() == 2);
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["trackId"]) == std::to_string(firstId.raw()));
    CHECK(yaml::scalarView(tree.rootref()["changes"][1]["trackId"]) == std::to_string(secondId.raw()));

    REQUIRE(tree.rootref()["tagChanges"].is_seq());
    REQUIRE(tree.rootref()["tagChanges"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["tagChanges"][0]["trackId"]) == std::to_string(thirdId.raw()));
  }

  TEST_CASE("CLI - track update rejects an ill-typed filter without changing either track")
  {
    auto const fixture = CliFixture{};
    auto const missingYear = fixture.addTrack(library::test::TrackSpec{.title = "007", .uri = "007.flac", .year = 0});
    auto const dated = fixture.addTrack(library::test::TrackSpec{.title = "Dated", .uri = "dated.flac", .year = 2024});
    constexpr auto kFilter = std::string_view{R"($year = "x")"};

    SECTION("preview")
    {
      checkDomainFailure(
        fixture.run({"track", "update", "--dry-run", "--filter", kFilter, "--title", "Changed"}), "filter error:");
    }

    SECTION("commit")
    {
      checkDomainFailure(fixture.run({"track", "update", "--filter", kFilter, "--title", "Changed"}), "filter error:");
    }

    auto const first = fixture.run({"track", "show", std::to_string(missingYear.raw()), "--format", "$title"});
    REQUIRE(first.status == 0);
    CHECK(first.out == "007\n");
    auto const second = fixture.run({"track", "show", std::to_string(dated.raw()), "--format", "$title"});
    REQUIRE(second.status == 0);
    CHECK(second.out == "Dated\n");
  }

  TEST_CASE("CLI - track update reports a zero-match filter as a no-op")
  {
    auto const fixture = CliFixture{};
    auto const trackId =
      fixture.addTrack(library::test::TrackSpec{.title = "Solo", .uri = "solo.flac", .tags = {"live"}});
    auto const noMatch = std::string{"$year > 2030"};

    auto result = fixture.run({"track", "update", "--filter", noMatch, "--genre", "Jazz"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "updated 0 of 0 matched track(s)"));

    result = fixture.run({"track", "update", "--filter", noMatch, "--genre", "Jazz", "--dry-run"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "updated 0 of 0 matched track(s) (dry-run)"));

    // Disjoint add/remove options are valid with no matches and keep tagChanges present-but-empty.
    result =
      fixture.run({"-O", "json", "track", "update", "--filter", noMatch, "--add-tag", "fav", "--remove-tag", "live"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    requireJsonLineParses(result.out);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["matched"]) == "0");
    CHECK(yaml::scalarView(tree.rootref()["updated"]) == "0");
    REQUIRE(tree.rootref()["trackIds"].is_seq());
    CHECK(tree.rootref()["trackIds"].num_children() == 0);
    REQUIRE(tree.rootref()["changes"].is_seq());
    CHECK(tree.rootref()["changes"].num_children() == 0);
    REQUIRE(tree.rootref()["tagChanges"].is_seq());
    CHECK(tree.rootref()["tagChanges"].num_children() == 0);

    result = fixture.run({"-O", "json", "track", "show", std::to_string(trackId.raw())});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK_FALSE(tree.rootref().has_child("genre"));
    auto const tags = tree.rootref()["tags"];
    REQUIRE(tags.is_seq());
    REQUIRE(tags.num_children() == 1);
    CHECK(yaml::scalarView(tags[0]) == "live");
  }

  TEST_CASE("CLI - track update rejects conflicting normalized tags regardless of filter matches")
  {
    auto const fixture = CliFixture{};
    auto const trackId = fixture.addTrack(library::test::TrackSpec{.title = "Before", .uri = "track.flac"});
    auto filter = std::string_view{};

    SECTION("matching filter")
    {
      filter = R"($title = "Before")";
    }

    SECTION("nonmatching filter")
    {
      filter = R"($title = "Missing")";
    }

    checkDomainFailure(fixture.run({
                         "track",
                         "update",
                         "--filter",
                         filter,
                         "--title",
                         "Renamed",
                         "--add-tag",
                         "Caf\u00e9",
                         "--remove-tag",
                         "Cafe\u0301",
                       }),
                       "A tag cannot be both added and removed");

    auto const result = fixture.run({"-O", "json", "track", "show", std::to_string(trackId.raw())});
    REQUIRE(result.status == 0);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["title"]) == "Before");
    auto const tags = tree.rootref()["tags"];
    REQUIRE(tags.is_seq());
    CHECK(tags.num_children() == 0);
  }

  TEST_CASE("CLI - track update rejects NFC-colliding custom keys regardless of filter matches")
  {
    auto fixture = CliFixture{};
    auto const trackId = fixture.addTrack(library::test::TrackSpec{
      .title = "Before",
      .uri = "track.flac",
      .tags = {"live"},
      .customMetadata = {{"mood", "bright"}},
    });
    auto const id = std::to_string(trackId.raw());

    auto const checkFilters = [&](auto... options)
    {
      for (auto const* const filter : {R"($title = "Before")", R"($title = "Missing")"})
      {
        CAPTURE(filter);
        checkDomainFailure(fixture.run({"track",
                                        "update",
                                        "--filter",
                                        filter,
                                        "--title",
                                        "Renamed",
                                        "--set",
                                        "Caf\u00e9=first",
                                        "--set",
                                        "Cafe\u0301=second",
                                        options...}),
                           "unique after NFC normalization");

        auto const result = fixture.run({"-O", "json", "track", "show", id});
        REQUIRE(result.status == 0);
        auto const tree = parseYaml(result.out);
        CHECK(yaml::scalarView(tree.rootref()["title"]) == "Before");
        auto const custom = tree.rootref()["custom"];
        REQUIRE(custom.is_map());
        CHECK(custom.num_children() == 1);
        CHECK(yaml::scalarView(yaml::findChild(custom, "mood")) == "bright");
        auto const tags = tree.rootref()["tags"];
        REQUIRE(tags.is_seq());
        REQUIRE(tags.num_children() == 1);
        CHECK(yaml::scalarView(tags[0]) == "live");
      }
    };

    SECTION("metadata only")
    {
      checkFilters();
    }

    SECTION("metadata preview")
    {
      checkFilters("--dry-run");
    }

    SECTION("metadata and tags")
    {
      checkFilters("--add-tag", "fav", "--remove-tag", "live");
    }
  }

  TEST_CASE("CLI - track update rejects dry-run when adding or removing tags")
  {
    auto const fixture = CliFixture{};
    auto const trackId = fixture.addTrack(library::test::makeEmptyTrackSpec("track.flac"));

    checkDomainFailure(
      fixture.run(
        {"track", "update", std::to_string(trackId.raw()), "--title", "Renamed", "--add-tag", "fav", "--dry-run"}),
      "--dry-run does not support tag changes yet");
    checkDomainFailure(
      fixture.run({"track", "update", std::to_string(trackId.raw()), "--remove-tag", "fav", "--dry-run"}),
      "--dry-run does not support tag changes yet");
  }

  TEST_CASE("CLI - track mutations support dry-run reports")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    fixture.initialize();

    auto result = fixture.run({"-O", "json", "track", "create", "--dry-run", "track.flac"});
    REQUIRE(result.status == 0);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["action"]) == "create");
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK_FALSE(tree.rootref()["trackId"].readable());
    CHECK(yaml::scalarView(tree.rootref()["uri"]) == "track.flac");

    result = fixture.run({"track", "show"});
    REQUIRE(result.status == 0);
    CHECK(result.out.empty());

    result = fixture.run({"-O", "json", "track", "create", "track.flac"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "false");
    CHECK(yaml::scalarView(tree.rootref()["trackId"]) == "1");

    result = fixture.run({"-O", "json", "track", "update", "--dry-run", "1", "--title", "Renamed"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["matched"]) == "1");
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["fields"][0]["oldValue"]) == "Test Title");
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["fields"][0]["newValue"]) == "Renamed");

    result = fixture.run({"track", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Test Title"));
    CHECK_FALSE(contains(result.out, "Renamed"));

    result = fixture.run({"-O", "json", "track", "update", "1", "--title", "Renamed"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "false");

    result = fixture.run({"track", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Renamed"));

    result = fixture.run({"-O", "json", "track", "delete", "--dry-run", "1"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["title"]) == "Renamed");

    result = fixture.run({"track", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Renamed"));

    result = fixture.run({"-O", "json", "track", "delete", "1"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "false");

    result = fixture.run({"track", "show"});
    REQUIRE(result.status == 0);
    CHECK(result.out.empty());
  }

  TEST_CASE("CLI - track dump distinguishes a missing --id option from an explicit zero")
  {
    auto const fixture = CliFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Solo", .uri = "solo.flac"});

    SECTION("plain")
    {
      auto const all = fixture.run({"track", "dump"});
      REQUIRE(all.status == 0);
      CHECK(all.err.empty());
      CHECK(contains(all.out, "Title: Solo"));
      checkDomainFailure(fixture.run({"track", "dump", "--id", "0"}), "track not found: 0");
    }

    SECTION("raw")
    {
      auto const all = fixture.run({"track", "dump", "--raw"});
      REQUIRE(all.status == 0);
      CHECK(all.err.empty());
      CHECK(contains(all.out, "Hot Header:"));
      checkDomainFailure(fixture.run({"track", "dump", "--raw", "--id", "0"}), "track not found: 0");
    }
  }

  TEST_CASE("CLI - missing track dump id reports an error for every dump format")
  {
    auto const fixture = CliFixture{};
    fixture.addTrack(library::test::TrackSpec{.uri = "track.flac"});

    checkDomainFailure(fixture.run({"track", "dump", "--id", "999"}), "track not found: 999");
    checkDomainFailure(fixture.run({"track", "dump", "--id", "999", "--raw"}), "track not found: 999");
    checkDomainFailure(fixture.run({"-O", "yaml", "track", "dump", "--id", "999"}), "track dump supports only plain");
  }

  TEST_CASE("CLI - structured track output quotes strings and parses")
  {
    auto const fixture = CliFixture{};
    auto title = std::string{"Quote \"Title\"\nSecond Line"};
    fixture.addTrack(library::test::TrackSpec{
      .title = title,
      .artist = "Artist \\ Name",
      .album = "Album",
      .uri = "special.flac",
      .tags = {"fav"},
      .customMetadata = {{"mood", "bright\nsharp"}},
    });

    auto result = fixture.run({"-O", "yaml", "track", "show"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    auto tree = parseYaml(result.out);
    auto tracks = tree.rootref()["tracks"];
    REQUIRE(tracks.is_seq());
    REQUIRE(tracks.num_children() == 1);
    CHECK(yaml::scalarView(tracks[0]["title"]) == title);
    CHECK(yaml::scalarView(tracks[0]["custom"]["mood"]) == "bright\nsharp");

    result = fixture.run({"-O", "json", "track", "show"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    requireJsonLineParses(result.out);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["title"]) == title);
    CHECK(yaml::scalarView(tree.rootref()["custom"]["mood"]) == "bright\nsharp");
  }

  TEST_CASE("CLI - track domain failures use stderr and exit non-zero")
  {
    auto const fixture = CliFixture{};
    fixture.addTrack(library::test::TrackSpec{.uri = "track.flac"});

    checkDomainFailure(fixture.run({"track", "show", "--filter", "("}), "filter error:");
    checkDomainFailure(fixture.run({"track", "show", "--filter", "$missingField = 1"}), "filter error:");
    checkDomainFailure(
      fixture.run({"track", "create", (fixture.root() / "missing.flac").string()}), "error adding track from:");
    checkDomainFailure(fixture.run({"track", "delete", "999"}), "track not found: 999");
    checkDomainFailure(fixture.run({"track", "update", "999", "--title", "Missing"}), "track not found: 999");
    checkDomainFailure(fixture.run({"track", "update", "1"}), "track update requires at least one field or tag option");
    checkDomainFailure(fixture.run({"track", "update", "999", "--filter", "", "--title", "Missing"}),
                       "track update accepts either explicit ids or --filter, not both");
    checkDomainFailure(fixture.run({"track", "update", "999", "--add-tag", "fav", "--dry-run"}),
                       "--dry-run does not support tag changes yet");
    checkDomainFailure(fixture.run({"track", "update", "1", "--recording-date", "bad", "--credit-scope", "soloist"}),
                       "invalid --recording-date value");
    checkDomainFailure(fixture.run({"track", "update", "1", "--credit-scope", "soloist", "--set", "invalid"}),
                       "--credit-scope requires --credit or --clear-credits");
    checkDomainFailure(fixture.run({"track", "update", "--title", "Missing"}), "track update requires track ids");
    checkDomainFailure(
      fixture.run({"track", "show", "--filter", ""}), "track show requires a non-empty --filter expression");
    checkDomainFailure(fixture.run({"track", "update", "--filter", "", "--title", "Missing"}),
                       "track update requires a non-empty --filter expression");
  }
} // namespace ao::cli::test
