// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/ListCommand.h"

#include "cli/test/CliTestSupport.h"
#include <ao/Error.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/yaml/RymlAdapter.h>

#include <CLI/Error.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <set>
#include <string>
#include <string_view>

namespace ao::cli::test
{
  namespace
  {
    std::uint32_t parseFirstTrackId(std::string_view output)
    {
      auto const idStart = output.find_first_of("0123456789");
      REQUIRE(idStart != std::string_view::npos);
      auto const idEnd = output.find(' ', idStart);
      REQUIRE(idEnd != std::string_view::npos);
      return static_cast<std::uint32_t>(std::stoul(std::string{output.substr(idStart, idEnd - idStart)}));
    }

    std::uint32_t parseJsonUintField(std::string_view output, std::string_view field)
    {
      auto tree = parseYaml(output);
      auto const value = yaml::scalarView(yaml::findChild(tree.rootref(), field));
      REQUIRE_FALSE(value.empty());
      return static_cast<std::uint32_t>(std::stoul(std::string{value}));
    }

    std::multiset<std::string> storedListNames(CliFixture const& fixture)
    {
      auto const result = fixture.run({"-O", "json", "list", "show"});
      REQUIRE(result.status == 0);
      auto tree = parseYaml(result.out);
      auto const lists = tree.rootref()["lists"];
      REQUIRE(lists.is_seq());
      auto names = std::multiset<std::string>{};

      for (auto const list : lists.children())
      {
        names.emplace(yaml::scalarView(list["name"]));
      }

      return names;
    }
  } // namespace

  TEST_CASE("CLI - List order authoring statuses preserve command failure semantics")
  {
    CHECK(validateListOrderCommandStatus(rt::AuthoringStatus::Applied));
    CHECK(validateListOrderCommandStatus(rt::AuthoringStatus::NoOp));

    auto const staleRes = validateListOrderCommandStatus(rt::AuthoringStatus::Stale);
    REQUIRE_FALSE(staleRes);
    CHECK(staleRes.error().code == Error::Code::Conflict);
    CHECK(staleRes.error().message == "List order target became stale");

    auto const unavailableRes = validateListOrderCommandStatus(rt::AuthoringStatus::Unavailable);
    REQUIRE_FALSE(unavailableRes);
    CHECK(unavailableRes.error().code == Error::Code::InvalidState);
    CHECK(unavailableRes.error().message == "Library is busy");
  }

  TEST_CASE("CLI - list create and its preview leave a fresh root uninitialized")
  {
    auto const fixture = CliFixture{};

    checkDomainFailure(fixture.run({"list", "create", "--name", "Playlist", "--dry-run"}), "no existing library");
    REQUIRE(std::filesystem::is_empty(fixture.root()));
    checkDomainFailure(fixture.run({"list", "create", "--name", "Playlist"}), "no existing library");
    CHECK(std::filesystem::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - list create runs once for plain and dotted spellings")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();

    auto const checkCreate = [](CliResult const& result, std::string_view name, bool dryRun)
    {
      CAPTURE(name, result.out);
      REQUIRE(result.status == 0);
      CHECK(result.err.empty());
      auto tree = parseYaml(result.out);
      REQUIRE(tree.rootref().is_map());
      CHECK(yaml::scalarView(tree.rootref()["name"]) == name);
      CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == (dryRun ? "true" : "false"));
    };

    checkCreate(fixture.run({"-O", "json", "list", "create", "--name=Normal", "--dry-run"}), "Normal", true);
    checkCreate(fixture.run({"-O", "json", "list.create", "--name=Command", "--dry-run"}), "Command", true);
    checkCreate(
      fixture.run({"-O", "json", "list.create", "--dry-run", "--name", "--scan.dry-run"}), "--scan.dry-run", true);
    checkCreate(
      fixture.run({"-Ojson", "list.create", "--name", "--database-notes", "--dry-run"}), "--database-notes", true);
#ifdef _WIN32
    checkCreate(
      fixture.run({"-Ojson", "list.create", "/list.create.n:/database:db", "--dry-run"}), "/database:db", true);
#else
    checkCreate(fixture.run({"-Ojson", "list.create", "--name", "/database:db", "--dry-run"}), "/database:db", true);
#endif
    checkCreate(fixture.run({"-O", "json", "list", "create", "--create.name=OneLevel", "--dry-run"}), "OneLevel", true);
    checkCreate(fixture.run({"-O", "json", "list", "create", "--list.create.name=Full", "--dry-run"}), "Full", true);
    auto const preview = fixture.run(
      {"-Ojson", "list", "create", "--list.create.name=Preview", "--list.create.desc=two", "--list.create.dry-run"});
    checkCreate(preview, "Preview", true);

    auto const rejected = fixture.run({"-O", "json", "list", "create", "--list.create.name=Rejected", "show"});
    CHECK(rejected.status == static_cast<int>(CLI::ExitCodes::ExtrasError));
    CHECK(rejected.out.empty());
    CHECK(contains(rejected.err, "show"));
    auto const beforeWrites = storedListNames(fixture);
    CHECK(beforeWrites.empty());

    checkCreate(fixture.run({"-O", "json", "list", "create", "--list.create.name=Alpha"}), "Alpha", false);
    checkCreate(fixture.run({"-O", "json", "list", "create", "--name=Beta"}), "Beta", false);
    auto const afterWrites = storedListNames(fixture);
    CHECK(afterWrites == std::multiset<std::string>{"Alpha", "Beta"});
  }

  TEST_CASE("CLI - conflicting command paths fail before any list is saved")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();

    auto const checkRejected = [&fixture](std::initializer_list<std::string_view> args)
    {
      auto const result = fixture.run(args);
      CAPTURE(args, result.err);
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
      CHECK(result.out.empty());
      CHECK(contains(result.err, "exactly one command"));
    };

    auto const database = rt::LibraryPaths{fixture.root()}.databasePath().string();
    checkRejected({"--scan.dry-run", "list.create", "--name=Mixed"});
    checkRejected({"--", "list", "create", "--list.create.name=Hidden"});
    checkRejected(
      {"--database", database, "--", "init", "--help", "++", "list", "create", "--list.create.name=Hidden"});
    checkRejected({"--database", database, "list", "create", "--name=Top", "++", "++", "lib.verify"});
    checkRejected({"list", "create", "--name=Nested", "++", "order.reset", "999"});

    auto const names = storedListNames(fixture);
    CAPTURE(names);
    CHECK(names.empty());
  }

  TEST_CASE("CLI - list create and delete round-trip through the library")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();

    auto result = fixture.run({"list", "create", "--name", "My List"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "add list:"));
    CHECK(contains(result.out, "My List"));
    auto const listId = parseCreatedListId(result.out);

    result = fixture.run({"list", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "My List"));

    result = fixture.run({"list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "List ID:"));
    CHECK(contains(result.out, "My List"));
    CHECK(contains(result.out, "Tracks: 0"));

    result = fixture.run({"list", "dump"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Name: My List"));
    CHECK_FALSE(contains(result.out, "0000  "));

    result = fixture.run({"list", "dump", "--raw"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "0000  "));
    CHECK_FALSE(contains(result.out, "Name: My List"));

    result = fixture.run({"-O", "json", "list", "show"});
    REQUIRE(result.status == 0);
    requireJsonLineParses(result.out);
    auto tree = parseYaml(result.out);
    bool foundList = false;

    for (auto const listNode : tree.rootref()["lists"].children())
    {
      foundList = foundList || yaml::scalarView(listNode["name"]) == "My List";
    }

    CHECK(foundList);

    result = fixture.run({"list", "delete", std::to_string(listId)});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "deleted list:"));

    result = fixture.run({"list", "show"});
    REQUIRE(result.status == 0);
    CHECK_FALSE(contains(result.out, "My List"));
  }

  TEST_CASE("CLI - writable-tag membership and saved order round-trip")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.copyAudio("hires.flac", "hires.flac");
    fixture.initializeAndScan();

    auto result = fixture.run({"list", "create", "--name", "Playlist", "--filter", "#playlist"});
    REQUIRE(result.status == 0);
    auto const listId = parseCreatedListId(result.out);

    result = fixture.run({"list", "add", std::to_string(listId), "2"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Added #playlist to 1 track"));

    result = fixture.run({"-O", "json", "list", "add", std::to_string(listId), "1", "2", "1"});
    REQUIRE(result.status == 0);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["tag"]) == "playlist");
    CHECK(yaml::scalarView(tree.rootref()["changed"]) == "true");
    REQUIRE(tree.rootref()["targetTrackIds"].num_children() == 2);
    CHECK(yaml::scalarView(tree.rootref()["targetTrackIds"][0]) == "1");
    CHECK(yaml::scalarView(tree.rootref()["targetTrackIds"][1]) == "2");
    REQUIRE(tree.rootref()["changes"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["trackId"]) == "1");

    result = fixture.run({"list", "order", "move", std::to_string(listId), "2", "--before", "1"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "moved tracks in list:"));

    result = fixture.run({"-O", "json", "list", "dump"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    REQUIRE(tree.rootref()["lists"].is_seq());
    REQUIRE(tree.rootref()["lists"].num_children() == 1);
    auto const order = tree.rootref()["lists"][0]["order"];
    REQUIRE(order.is_seq());
    REQUIRE(order.num_children() == 2);
    CHECK(yaml::scalarView(order[0]) == "2");
    CHECK(yaml::scalarView(order[1]) == "1");

    result = fixture.run({"list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Tracks: 2"));
    CHECK(contains(result.out, "Test Title"));
    CHECK(contains(result.out, "HiRes Title"));

    result = fixture.run({"list", "remove", std::to_string(listId), "2"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Removed #playlist from 1 track"));
    CHECK(contains(result.out, "forgot 1 saved position"));

    result = fixture.run({"-O", "json", "list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    requireJsonLineParses(result.out);
    tree = parseYaml(result.out);
    REQUIRE(tree.rootref()["list"]["tracks"].is_seq());
    CHECK(tree.rootref()["list"]["tracks"].num_children() == 1);

    result = fixture.run({"list", "update", std::to_string(listId), "--name", "Pinned", "--desc", "Pinned songs"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "updated list:"));

    result = fixture.run({"list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Pinned"));
    CHECK(contains(result.out, "Pinned songs"));
  }

  TEST_CASE("CLI - list membership counts tag changes separately from forgotten positions")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.copyAudio("hires.flac", "hires.flac");
    fixture.initializeAndScan();

    auto const created = fixture.run({"list", "create", "--name", "Playlist", "--filter", "#playlist"});
    REQUIRE(created.status == 0);
    auto const listId = std::to_string(parseCreatedListId(created.out));

    auto const checkMembership =
      [&](
        std::string_view action, std::string const& message, std::size_t changedTracks, std::size_t forgottenPositions)
    {
      CAPTURE(action, message);
      auto const report = fixture.run({"-O", "json", "list", action, "--dry-run", listId, "1", "2"});
      REQUIRE(report.status == 0);
      auto const tree = parseYaml(report.out);
      CHECK(tree.rootref()["changes"].num_children() == changedTracks);
      CHECK(tree.rootref()["forgottenPositionTrackIds"].num_children() == forgottenPositions);

      auto const preview = fixture.run({"list", action, "--dry-run", listId, "1", "2"});
      REQUIRE(preview.status == 0);
      CHECK(preview.out == message + " (dry-run)\n");
      auto const commit = fixture.run({"list", action, listId, "1", "2"});
      REQUIRE(commit.status == 0);
      CHECK(commit.out == message + "\n");
    };

    SECTION("mixed and repeated adds followed by removal with one tag left")
    {
      REQUIRE(fixture.run({"list", "add", listId, "1"}).status == 0);
      checkMembership("add", "Added #playlist to 1 track for Playlist.", 1, 0);
      checkMembership("add", "Added #playlist to 0 tracks for Playlist.", 0, 0);
      REQUIRE(fixture.run({"list", "order", "move", listId, "2", "--before", "1"}).status == 0);
      REQUIRE(fixture.run({"tag", "remove", "playlist", "1"}).status == 0);
      checkMembership("remove", "Removed #playlist from 1 track and forgot 2 saved positions in Playlist.", 1, 2);
    }

    SECTION("neither ranked track still has the tag")
    {
      REQUIRE(fixture.run({"list", "add", listId, "1", "2"}).status == 0);
      REQUIRE(fixture.run({"list", "order", "move", listId, "2", "--before", "1"}).status == 0);
      REQUIRE(fixture.run({"tag", "remove", "playlist", "1", "2"}).status == 0);
      checkMembership("remove", "Removed #playlist from 0 tracks and forgot 2 saved positions in Playlist.", 0, 2);
    }

    checkMembership(
      "remove", "Removed #playlist from 0 tracks and confirmed no saved position remains in Playlist.", 0, 0);
  }

  TEST_CASE("CLI - list show resolves filtered List tracks")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.copyAudio("hires.flac", "hires.flac");
    fixture.initializeAndScan();

    auto result = fixture.run({"list", "create", "--name", "Smart", "--filter", "$title ~ \"Test\""});
    REQUIRE(result.status == 0);
    auto const listId = parseCreatedListId(result.out);

    result = fixture.run({"list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Filter: $title ~ \"Test\""));
    CHECK(contains(result.out, "Tracks: 1"));
    CHECK(contains(result.out, "Test Title"));
    CHECK_FALSE(contains(result.out, "HiRes Title"));

    result = fixture.run({"list", "update", std::to_string(listId), "--filter", "$title ~ \"Title\""});
    REQUIRE(result.status == 0);

    result = fixture.run({"list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Tracks: 2"));
    CHECK(contains(result.out, "Test Title"));
    CHECK(contains(result.out, "HiRes Title"));

    checkDomainFailure(fixture.run({"list", "add", std::to_string(listId), "1"}), "membership is computed");
  }

  TEST_CASE("CLI - list show detail emits one document shape for YAML and JSON")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.initializeAndScan();

    auto result = fixture.run({"list", "create", "--name", "Playlist", "--filter", "#playlist"});
    REQUIRE(result.status == 0);
    auto const listId = parseCreatedListId(result.out);

    result = fixture.run({"list", "add", std::to_string(listId), "1"});
    REQUIRE(result.status == 0);

    auto const requireDetailDocument = [](std::string_view output)
    {
      auto tree = parseYaml(output);
      REQUIRE(tree.rootref().has_child("list"));
      auto const list = tree.rootref()["list"];
      REQUIRE(list.is_map());
      CHECK(yaml::scalarView(list["name"]) == "Playlist");
      CHECK(yaml::scalarView(list["filter"]) == "#playlist");
      REQUIRE(list["order"].is_seq());
      REQUIRE(list["tracks"].is_seq());
      REQUIRE(list["tracks"].num_children() == 1);
      CHECK(yaml::scalarView(list["tracks"][0]["title"]) == "Test Title");
    };

    result = fixture.run({"-O", "yaml", "list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    requireDetailDocument(result.out);

    result = fixture.run({"-O", "json", "list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    requireJsonLineParses(result.out);
    requireDetailDocument(result.out);
  }

  TEST_CASE("CLI - child List detail honors parent membership")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.copyAudio("hires.flac", "hires.flac");
    fixture.initializeAndScan();

    auto result = fixture.run({"track", "show", "--filter", "$title ~ \"Test\""});
    REQUIRE(result.status == 0);
    auto const testTrackId = parseFirstTrackId(result.out);

    result = fixture.run({"list", "create", "--name", "Parent", "--filter", "#parent"});
    REQUIRE(result.status == 0);
    auto const parentId = parseCreatedListId(result.out);

    result = fixture.run({"list", "add", std::to_string(parentId), std::to_string(testTrackId)});
    REQUIRE(result.status == 0);

    result = fixture.run(
      {"list", "create", "--name", "Child", "--parent", std::to_string(parentId), "--filter", "$title ~ \"Title\""});
    REQUIRE(result.status == 0);
    auto const smartId = parseCreatedListId(result.out);

    result = fixture.run({"list", "show", std::to_string(smartId)});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Tracks: 1"));
    CHECK(contains(result.out, "Test Title"));
    CHECK_FALSE(contains(result.out, "HiRes Title"));
  }

  TEST_CASE("CLI - list mutations support dry-run reports")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.initializeAndScan();

    auto result =
      fixture.run({"-O", "json", "list", "create", "--dry-run", "--name", "Playlist", "--filter", "#pinned"});
    REQUIRE(result.status == 0);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK_FALSE(tree.rootref()["listId"].readable());
    CHECK(yaml::scalarView(tree.rootref()["name"]) == "Playlist");

    result = fixture.run({"list", "show"});
    REQUIRE(result.status == 0);
    CHECK_FALSE(contains(result.out, "Playlist"));

    result = fixture.run({"-O", "json", "list", "create", "--name", "Playlist", "--filter", "#pinned"});
    REQUIRE(result.status == 0);
    auto const listId = parseJsonUintField(result.out, "listId");
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "false");

    result = fixture.run({"-O", "json", "list", "update", "--dry-run", std::to_string(listId), "--name", "Pinned"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["fields"][0]["field"]) == "name");
    CHECK(yaml::scalarView(tree.rootref()["fields"][0]["newValue"]) == "Pinned");

    result = fixture.run({"list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Playlist"));
    CHECK_FALSE(contains(result.out, "Pinned"));

    result = fixture.run({"list", "update", std::to_string(listId), "--name", "Pinned"});
    REQUIRE(result.status == 0);

    result = fixture.run({"-O", "json", "list", "add", "--dry-run", std::to_string(listId), "1", "1"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["action"]) == "add");
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["changed"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["tag"]) == "pinned");
    REQUIRE(tree.rootref()["targetTrackIds"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["targetTrackIds"][0]) == "1");
    REQUIRE(tree.rootref()["changes"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["trackId"]) == "1");

    result = fixture.run({"list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Tracks: 0"));

    checkDomainFailure(
      fixture.run({"list", "add", "--dry-run", std::to_string(listId), "1", "9999"}), "track not found: 9999");

    result = fixture.run({"list", "add", std::to_string(listId), "1", "1"});
    REQUIRE(result.status == 0);

    result = fixture.run({"-O", "json", "list", "remove", "--dry-run", std::to_string(listId), "1", "1"});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["action"]) == "remove");
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["changed"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["tag"]) == "pinned");
    REQUIRE(tree.rootref()["targetTrackIds"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["targetTrackIds"][0]) == "1");
    REQUIRE(tree.rootref()["changes"].num_children() == 1);
    CHECK(yaml::scalarView(tree.rootref()["changes"][0]["trackId"]) == "1");
    CHECK(tree.rootref()["forgottenPositionTrackIds"].num_children() == 0);

    result = fixture.run({"list", "show", std::to_string(listId)});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Tracks: 1"));

    result = fixture.run({"list", "remove", std::to_string(listId), "1", "1"});
    REQUIRE(result.status == 0);

    result = fixture.run({"-O", "json", "list", "delete", "--dry-run", std::to_string(listId)});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["name"]) == "Pinned");

    result = fixture.run({"list", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Pinned"));

    result = fixture.run({"-O", "json", "list", "delete", std::to_string(listId)});
    REQUIRE(result.status == 0);
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "false");

    result = fixture.run({"list", "show"});
    REQUIRE(result.status == 0);
    CHECK_FALSE(contains(result.out, "Pinned"));
  }

  TEST_CASE("CLI - list domain failures use stderr and exit non-zero")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();

    checkDomainFailure(fixture.run({"list", "delete", "999"}), "list not found: 999");
    checkDomainFailure(fixture.run({"list", "update", "999", "--name", "Missing"}), "list not found: 999");
    checkDomainFailure(fixture.run({"list", "create", "--name", "Bad", "--filter", "("}), "invalid list filter");
    checkDomainFailure(
      fixture.run({"list", "create", "--name", "Bad Parent", "--parent", "999"}), "list parent not found");

    auto const result = fixture.run({"list", "create", "--name", "Parent"});
    REQUIRE(result.status == 0);
    auto const parentId = parseCreatedListId(result.out);
    checkDomainFailure(fixture.run({"list", "update", std::to_string(parentId), "--parent", std::to_string(parentId)}),
                       "list parent cannot be the list itself");
    checkDomainFailure(
      fixture.run({"-O", "json", "list", "dump", "--raw"}), "list dump --raw supports only plain output");
  }
} // namespace ao::cli::test
