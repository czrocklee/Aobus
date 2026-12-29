// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/test/CliTestSupport.h"

#include "audio/testing/AudioFixtureDirectory.h"
#include "cli/Run.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/ResourceStoreTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/ResourceStore.h>
#include <ao/rt/library/LibraryDurability.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/yaml/RymlAdapter.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <ostream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::cli::test
{
  ryml::Tree parseYaml(std::string_view text)
  {
    auto state = yaml::ErrorCallbackState{};
    auto tree = ryml::Tree{yaml::callbacks()};
    REQUIRE(yaml::parseInArena(tree, text, state));
    return tree;
  }

  std::uint32_t parseCreatedListId(std::string_view output)
  {
    auto constexpr kPrefix = std::string_view{"add list: "};
    auto const start = output.find(kPrefix);
    REQUIRE(start != std::string_view::npos);

    auto const idStart = start + kPrefix.size();
    auto const idEnd = output.find(' ', idStart);
    REQUIRE(idEnd != std::string_view::npos);

    return static_cast<std::uint32_t>(std::stoul(std::string{output.substr(idStart, idEnd - idStart)}));
  }

  void requireJsonLineParses(std::string_view line)
  {
    auto tree = parseYaml(line);
    REQUIRE(tree.rootref().is_map());
  }

  bool contains(std::string_view text, std::string_view expected)
  {
    return text.contains(expected);
  }

  CliResult runArgs(std::vector<std::string> args,
                    std::optional<std::filesystem::path> optCacheDirectory,
                    rt::LibraryDurability const durability,
                    std::stringbuf* output)
  {
    auto capture = std::stringbuf{};
    auto& buffer = output == nullptr ? capture : *output;
    auto out = std::ostream{&buffer};
    auto err = std::ostringstream{};
    auto const status = run(args,
                            out,
                            err,
                            CliRunOptions{
                              .musicLibraryPinnedMapBytes = library::test::kTestMusicLibraryMapBytes,
                              .musicLibraryDurability = durability,
                              .optCacheDirectory = std::move(optCacheDirectory),
                            });
    return {.status = status, .out = buffer.str(), .err = err.str()};
  }

  void checkDomainFailure(CliResult const& result, std::string_view expectedError)
  {
    CHECK(result.status == 1);
    CHECK(result.out.empty());
    CHECK(contains(result.err, expectedError));
  }

  std::size_t countOccurrences(std::string_view text, std::string_view needle)
  {
    std::size_t count = 0;
    std::size_t searchPosition = 0;

    while ((searchPosition = text.find(needle, searchPosition)) != std::string_view::npos)
    {
      ++count;
      searchPosition += needle.size();
    }

    return count;
  }

  CliFixture::CliFixture(rt::LibraryDurability const durability)
    : _durability{durability}
  {
  }

  std::filesystem::path const& CliFixture::root() const
  {
    return _temp.path();
  }

  std::filesystem::path CliFixture::cacheDirectory() const
  {
    return root() / "cache";
  }

  void CliFixture::copyAudio(std::string_view sourceName, std::string_view targetName) const
  {
    std::filesystem::copy_file(audio::test::audioFixtureDirectory() / sourceName,
                               root() / targetName,
                               std::filesystem::copy_options::overwrite_existing);
  }

  void CliFixture::initialize() const
  {
    REQUIRE(run({"init"}).status == 0);
  }

  void CliFixture::initializeAndScan() const
  {
    initialize();
    REQUIRE(run({"scan"}).status == 0);
  }

  TrackId CliFixture::addTrack(library::test::TrackSpec const& spec) const
  {
    auto musicLibrary = library::test::makeTestMusicLibrary(root(), rt::LibraryPaths{root()}.databasePath());
    return library::test::addTrackWithUniqueFixtureUri(musicLibrary, spec);
  }

  ResourceId CliFixture::addResource(std::span<std::byte const> bytes) const
  {
    auto musicLibrary = library::test::makeTestMusicLibrary(root(), rt::LibraryPaths{root()}.databasePath());
    auto transaction = library::test::writeTransaction(musicLibrary);
    auto idRes = library::test::physicalWriter(musicLibrary.resources(), transaction).create(bytes);
    REQUIRE(idRes);
    REQUIRE(transaction.commit());
    return *idRes;
  }

  CliResult CliFixture::run(std::initializer_list<std::string_view> args, std::stringbuf* output) const
  {
    auto argv = std::vector<std::string>{"aobus", "-C", root().string()};
    argv.reserve(argv.size() + args.size());

    for (auto const argument : args)
    {
      argv.emplace_back(argument);
    }

    auto result = runArgs(std::move(argv), cacheDirectory(), _durability, output);

    if (result.status != 0)
    {
      UNSCOPED_INFO("CLI stderr: " << result.err);
    }

    return result;
  }
} // namespace ao::cli::test
