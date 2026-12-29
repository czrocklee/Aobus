// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/test/CliTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include <ao/yaml/RymlAdapter.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace ao::cli::test
{
  TEST_CASE("CLI - tag commands mutate track tags")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");

    auto result = fixture.run({"init"});
    REQUIRE(result.status == 0);

    result = fixture.run({"tag", "add", "fav", "1"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "added tag: fav to 1 track(s)"));

    result = fixture.run({"tag", "show", "1"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "fav"));

    result = fixture.run({"-O", "json", "tag", "show", "1"});
    REQUIRE(result.status == 0);
    requireJsonLineParses(result.out);
    auto tree = parseYaml(result.out);
    REQUIRE(tree.rootref()["tags"].is_seq());
    REQUIRE(tree.rootref()["tags"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["tags"][0]) == "fav");

    result = fixture.run({"tag", "remove", "fav", "1"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "removed tag: fav from 1 track(s)"));

    result = fixture.run({"tag", "show", "1"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "no tags"));

    result = fixture.run({"tag", "remove", "missing", "1"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "removed tag: missing from 0 track(s)"));
  }

  TEST_CASE("CLI - tag list and batch targets use reader and writer contracts")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.copyAudio("hires.flac", "hires.flac");

    auto result = fixture.run({"init"});
    REQUIRE(result.status == 0);

    result = fixture.run({"tag", "add", "fav", "1", "2"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "added tag: fav to 2 track(s)"));

    result = fixture.run({"tag", "add", "chill", "1"});
    REQUIRE(result.status == 0);

    result = fixture.run({"tag", "list"});
    REQUIRE(result.status == 0);
    auto const favOffset = result.out.find("fav  2");
    auto const chillOffset = result.out.find("chill  1");
    REQUIRE(favOffset != std::string::npos);
    REQUIRE(chillOffset != std::string::npos);
    CHECK(favOffset < chillOffset);

    result = fixture.run({"tag", "show", "1", "2"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "fav"));
    CHECK_FALSE(contains(result.out, "chill"));

    result = fixture.run({"-O", "json", "tag", "show", "2", "1", "2"});
    REQUIRE(result.status == 0);
    auto const selection = parseYaml(result.out);
    auto const ids = selection.rootref()["trackIds"];
    REQUIRE(ids.num_children() == 2);
    CHECK(yaml::scalarView(ids[0]) == "2");
    CHECK(yaml::scalarView(ids[1]) == "1");

    result = fixture.run({"tag", "add", "live", "--filter", "$title ~ \"Title\""});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "added tag: live to 2 track(s)"));

    result = fixture.run({"-O", "json", "tag", "list"});
    REQUIRE(result.status == 0);
    auto tree = parseYaml(result.out);
    bool foundFav = false;
    bool foundLive = false;

    for (auto const tagNode : tree.rootref()["tags"].children())
    {
      if (yaml::scalarView(tagNode["name"]) == "fav" && yaml::scalarView(tagNode["count"]) == "2")
      {
        foundFav = true;
      }
      else if (yaml::scalarView(tagNode["name"]) == "live" && yaml::scalarView(tagNode["count"]) == "2")
      {
        foundLive = true;
      }
    }

    CHECK(foundFav);
    CHECK(foundLive);
  }

  TEST_CASE("CLI - empty tags have a plain label and retain their structured value")
  {
    auto fixture = CliFixture{};
    auto const id = fixture.addTrack(library::test::TrackSpec{.uri = "mixed.flac", .tags = {"fav", R"(#"")"}});
    auto const trackArg = std::to_string(id.raw());
    auto constexpr kEmptyLabel = R"(#"")";
    auto constexpr kLiteralLabel = R"(#"#\"\"")";

    auto result = fixture.run({"tag", "add", "", trackArg});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "added tag: #\"\" to 1 track(s)"));

    auto const checkShownLabels = [&](std::initializer_list<std::string_view> expected)
    {
      auto const show = fixture.run({"tag", "show", trackArg});
      REQUIRE(show.status == 0);
      auto input = std::istringstream{show.out};
      auto heading = std::string{};
      input >> heading;
      REQUIRE(heading == "tags:");
      auto const labels = std::ranges::to<std::vector>(std::views::istream<std::string>(input));
      CHECK(std::ranges::is_permutation(labels, expected));
    };
    checkShownLabels({kEmptyLabel, kLiteralLabel, "fav"});

    result = fixture.run({"tag", "list"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "#\"\"  1"));
    CHECK(contains(result.out, "fav  1"));

    auto const dumpedTagIds = [&]
    {
      auto const dump = fixture.run({"track", "dump", "--id", trackArg});
      REQUIRE(dump.status == 0);
      auto lines = dump.out | std::views::split('\n');
      auto constexpr kPrefix = std::string_view{"  Tags: "};
      auto const found =
        std::ranges::find_if(lines, [kPrefix](auto line) { return std::string_view{line}.starts_with(kPrefix); });
      REQUIRE(found != lines.end());
      auto input = std::istringstream{std::string{std::string_view{*found}.substr(kPrefix.size())}};
      auto ids = std::map<std::string, std::uint32_t>{};
      auto label = std::string{};

      while (input >> label)
      {
        auto marker = std::string{};
        std::uint32_t tagId = 0;
        char close = '\0';
        REQUIRE(static_cast<bool>(input >> marker >> tagId >> close));
        REQUIRE(marker == "(ID:");
        REQUIRE(close == ')');
        REQUIRE(tagId != 0);
        REQUIRE(ids.emplace(label, tagId).second);
      }

      return ids;
    };
    auto beforeRemoval = dumpedTagIds();
    REQUIRE(std::ranges::is_permutation(
      beforeRemoval | std::views::keys, std::to_array<std::string_view>({kEmptyLabel, kLiteralLabel, "fav"})));
    CHECK(beforeRemoval.at(kEmptyLabel) != beforeRemoval.at(kLiteralLabel));

    result = fixture.run({"-O", "json", "tag", "show", trackArg});
    REQUIRE(result.status == 0);
    auto const selectionTree = parseYaml(result.out);
    auto const tags = selectionTree.rootref()["tags"];
    REQUIRE(tags.is_seq());
    auto names = std::vector<std::string_view>{};

    for (auto const node : tags.children())
    {
      auto const nameRes = yaml::scalarAs<std::string_view>(node, "tag name");
      REQUIRE(nameRes);
      names.push_back(*nameRes);
    }

    CHECK(std::ranges::is_permutation(names, std::to_array<std::string_view>({"", R"(#"")", "fav"})));

    result = fixture.run({"-O", "yaml", "tag", "list"});
    REQUIRE(result.status == 0);
    auto const inventoryTree = parseYaml(result.out);
    auto const inventory = inventoryTree.rootref()["tags"];
    REQUIRE(inventory.is_seq());
    REQUIRE(inventory.num_children() == 3);
    auto const emptyNameRes = yaml::scalarAs<std::string_view>(inventory[0]["name"], "empty tag name");
    REQUIRE(emptyNameRes);
    CHECK(emptyNameRes->empty());
    CHECK(yaml::scalarView(inventory[0]["count"]) == "1");
    CHECK(yaml::scalarView(inventory[1]["name"]) == R"(#"")");
    CHECK(yaml::scalarView(inventory[2]["name"]) == "fav");

    result = fixture.run({"tag", "remove", "", trackArg});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "removed tag: #\"\" from 1 track(s)"));

    checkShownLabels({kLiteralLabel, "fav"});
    beforeRemoval.erase(kEmptyLabel);
    CHECK(dumpedTagIds() == beforeRemoval);
  }

  TEST_CASE("CLI - tag mutations support dry-run reports")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");

    auto result = fixture.run({"init"});
    REQUIRE(result.status == 0);

    result = fixture.run({"-O", "json", "tag", "add", "--dry-run", "Favorite", "1"});
    REQUIRE(result.status == 0);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["addedTags"][0]) == "Favorite");

    result = fixture.run({"tag", "show", "1"});
    REQUIRE(result.status == 0);
    CHECK_FALSE(contains(result.out, "Favorite"));

    result = fixture.run({"-O", "json", "tag", "add", "Favorite", "1"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "false");

    result = fixture.run({"tag", "show", "1"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Favorite"));

    result = fixture.run({"-O", "json", "tag", "remove", "--dry-run", "Favorite", "1"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["removedTags"][0]) == "Favorite");

    result = fixture.run({"tag", "show", "1"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Favorite"));

    result = fixture.run({"-O", "json", "tag", "remove", "Favorite", "1"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "false");

    result = fixture.run({"tag", "show", "1"});
    REQUIRE(result.status == 0);
    CHECK_FALSE(contains(result.out, "Favorite"));
  }

  TEST_CASE("CLI - tag show resolves filter targets with add and remove semantics")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.copyAudio("hires.flac", "hires.flac");

    auto result = fixture.run({"init"});
    REQUIRE(result.status == 0);

    result = fixture.run({"-O", "json", "tag", "add", "fav", "--filter", "$title ~ \"Test\""});
    REQUIRE(result.status == 0);
    auto tree = parseYaml(result.out);
    REQUIRE(tree.rootref()["trackIds"].num_children() == 1);
    auto const favTrackId = std::string{yaml::scalarView(tree.rootref()["trackIds"][0])};

    result = fixture.run({"tag", "add", "chill", "--filter", "$title ~ \"HiRes\""});
    REQUIRE(result.status == 0);

    result = fixture.run({"tag", "show", "--filter", "$title ~ \"Test\""});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "fav"));
    CHECK_FALSE(contains(result.out, "chill"));

    result = fixture.run({"-O", "json", "tag", "show", "--filter", "$title ~ \"Test\""});
    REQUIRE(result.status == 0);
    requireJsonLineParses(result.out);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["trackId"]) == favTrackId);
    REQUIRE(tree.rootref()["tags"].is_seq());
    REQUIRE(tree.rootref()["tags"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["tags"][0]) == "fav");

    result = fixture.run({"-O", "json", "tag", "show", "--filter", "$title ~ \"Title\""});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    REQUIRE(tree.rootref()["trackIds"].is_seq());
    CHECK(tree.rootref()["trackIds"].num_children() == 2);
    REQUIRE(tree.rootref()["tags"].is_seq());
    CHECK(tree.rootref()["tags"].num_children() == 0);

    checkDomainFailure(fixture.run({"tag", "show", "1", "--filter", "$title ~ \"Test\""}),
                       "tag command accepts either explicit ids or --filter, not both");
    checkDomainFailure(fixture.run({"tag", "show"}), "tag command requires track ids or --filter");
  }

  TEST_CASE("CLI - tag mutations on a zero-match filter are no-ops")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");

    auto result = fixture.run({"init"});
    REQUIRE(result.status == 0);

    auto const noMatch = std::string{"$year > 2030"};

    result = fixture.run({"tag", "add", "fav", "--filter", noMatch});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "added tag: fav to 0 track(s)"));

    result = fixture.run({"tag", "remove", "fav", "--filter", noMatch, "--dry-run"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "removed tag: fav from 0 track(s) (dry-run)"));

    result = fixture.run({"tag", "show", "--filter", noMatch});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "no tags"));
  }

  TEST_CASE("CLI - invalid tag selectors fail before library access")
  {
    auto const fixture = CliFixture{};
    checkDomainFailure(fixture.run({"tag", "add", "fav"}), "tag command requires track ids");
    checkDomainFailure(fixture.run({"tag", "add", "fav", "--filter", "("}), "filter error:");
    checkDomainFailure(fixture.run({"tag", "show", "--filter", "("}), "filter error:");
    checkDomainFailure(
      fixture.run({"tag", "show", "--filter", ""}), "tag command requires a non-empty --filter expression");
    checkDomainFailure(
      fixture.run({"tag", "add", "fav", "--filter", ""}), "tag command requires a non-empty --filter expression");
    checkDomainFailure(fixture.run({"tag", "show", "1", "--filter", ""}),
                       "tag command accepts either explicit ids or --filter, not both");
    CHECK(std::filesystem::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - tag commands reject a missing track")
  {
    auto const fixture = CliFixture{};
    fixture.addTrack(library::test::TrackSpec{.uri = "track.flac"});
    checkDomainFailure(fixture.run({"tag", "add", "fav", "999"}), "track not found: 999");
    checkDomainFailure(fixture.run({"tag", "show", "999"}), "track not found: 999");
  }
} // namespace ao::cli::test
