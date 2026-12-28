// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/library/LibraryYamlExporter.h"

#include "audio/testing/AudioFixtureSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/test/library/ScanApplyTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/library/Credits.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListWriter.h>
#include <ao/library/RecordingDate.h>
#include <ao/library/TrackBuilder.h>
#include <ao/rt/library/LibraryTransfer.h>
#include <ao/yaml/RymlAdapter.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#ifndef _WIN32
#include <ao/Error.h>

#include <format>
#endif

#include <cstddef>
#include <filesystem>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  using namespace ao::library;

  namespace
  {
    // Creates one track carrying the supplied performance credits, so export
    // fixtures do not depend on a scanned media file.
    TrackId addPerformanceTrack(MusicLibrary& ml, RecordingDate date, std::vector<CreditView> credits)
    {
      auto const trackId =
        library::test::addTrackWithUniqueFixtureUri(ml, library::test::makeEmptyTrackSpec("song.flac"));

      library::test::mutateTrack(
        ml, trackId, [&](library::TrackBuilder& builder) { builder.metadata().recordingDate(date).credits(credits); });

      return trackId;
    }

    void addRankedList(MusicLibrary& ml, TrackId trackId)
    {
      auto transaction = library::test::writeTransaction(ml);
      auto list = ListBuilder::makeEmpty().name("<<").description("true").filter("0123");
      list.orderTrackIds().add(trackId);
      REQUIRE(transaction.apply([&](LibraryWrite& write) { return write.lists().create(list); }));
      REQUIRE(transaction.commit());
    }

    ryml::Tree exportTree(MusicLibrary const& ml, ExportMode mode)
    {
      auto const temp = ao::test::TempDir{};
      auto const yamlPath = temp.path() / "export.yaml";
      REQUIRE(LibraryYamlExporter{ml}.exportToYaml(yamlPath, mode));
      auto state = yaml::ErrorCallbackState{};
      auto tree = ryml::Tree{yaml::callbacks()};
      REQUIRE(yaml::parseInArena(tree, ao::test::readFile(yamlPath), state));
      return tree;
    }

    void checkText(ryml::ConstNodeRef node, std::string_view expected)
    {
      REQUIRE(node.readable());
      CHECK(yaml::scalarView(node) == expected);
      CHECK(node.is_val_quoted());
    }

    // A library whose root carries one readable media file, so a delta export
    // builds a real file-derived baseline.
    MusicLibrary makeFileBackedLibrary(std::filesystem::path const& root, std::filesystem::path const& databasePath)
    {
      std::filesystem::copy_file(audio::test::requireAudioFixture("basic_metadata.flac"), root / "song.flac");
      return library::test::makeTestMusicLibrary(root, databasePath);
    }
  } // namespace

  TEST_CASE("LibraryYamlExporter - implicit YAML types remain text only in string fields")
  {
    auto const temp = ao::test::TempDir{};
    auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    auto const trackId = library::test::addTrack(ml,
                                                 library::test::TrackSpec{
                                                   .title = "null",
                                                   .artist = "0123",
                                                   .credits = {{.name = "yes", .role = "~"}},
                                                   .tags = {"="},
                                                   .customMetadata = {{"<<", "false"}},
                                                   .year = 1981,
                                                 });
    addRankedList(ml, trackId);

    auto const tree = exportTree(ml, ExportMode::Full);
    auto const contents = tree.rootref()["library"];
    auto const track = contents["tracks"][0];
    checkText(track["title"], "null");
    checkText(track["artist"], "0123");
    checkText(track["credits"][0]["name"], "yes");
    checkText(track["credits"][0]["role"], "~");
    checkText(track["tags"][0], "=");
    auto const custom = track["custom"]["<<"];
    checkText(custom, "false");
    CHECK(custom.is_key_quoted());
    CHECK(track["mtime"].val_is_null());
    CHECK_FALSE(track["year"].is_val_quoted());
    CHECK(yaml::asInt<int>(track["year"]) == 1981);

    auto const exportedList = contents["lists"][0];
    checkText(exportedList["name"], "<<");
    checkText(exportedList["description"], "true");
    checkText(exportedList["filter"], "0123");
    CHECK_FALSE(exportedList["order"][0].is_val_quoted());
    CHECK(yaml::asInt(exportedList["order"][0], 0U) == trackId.raw());

    library::test::mutateTrack(ml, trackId, [](TrackBuilder& builder) { builder.metadata().clearTitleExplicitly(); });
    auto const cleared = exportTree(ml, ExportMode::Metadata);
    auto const flag = cleared.rootref()["library"]["tracks"][0]["title"]["clear"];
    CHECK_FALSE(flag.is_val_quoted());
    CHECK(yaml::scalarView(flag) == "true");
  }

#ifndef _WIN32
  TEST_CASE("LibraryYamlExporter - an unencodable URI leaves the previous backup intact")
  {
    auto const temp = ao::test::TempDir{};
    auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    auto const path = temp.path() / "backup.yaml";
    auto exporter = LibraryYamlExporter{ml};
    auto const trackId = library::test::addTrack(ml, library::test::TrackSpec{.uri = "bad-\xff.flac"});
    REQUIRE(exporter.exportToYaml(path, ExportMode::ListOnly));
    auto const previous = ao::test::readFile(path);

    addRankedList(ml, trackId);

    for (auto const mode : {ExportMode::Full, ExportMode::ListOnly})
    {
      CAPTURE(mode);
      auto const res = exporter.exportToYaml(path, mode);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidState);
      CHECK(res.error().message.contains(std::format("Track {}", trackId.raw())));
      CHECK(res.error().message.contains("UTF-8"));
      CHECK(res.error().message.contains(R"(bad-\x{ff}.flac)"));
      CHECK_FALSE(res.error().message.contains('\xff'));
      CHECK(ao::test::readFile(path) == previous);
    }
  }
#endif

  TEST_CASE("LibraryYamlExporter - a present recording date is recorded, an absent one is omitted")
  {
    auto const temp = ao::test::TempDir{};
    auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    auto const trackId = addPerformanceTrack(ml, RecordingDate{}, {});

    auto const exported = exportTree(ml, ExportMode::Metadata);
    auto const track = exported.rootref()["library"]["tracks"][0];
    CHECK(yaml::scalarView(track["uri"]) == "song.flac");
    CHECK_FALSE(track.has_child("recording-date"));

    library::test::mutateTrack(
      ml,
      trackId,
      [](library::TrackBuilder& builder)
      { builder.metadata().recordingDate(RecordingDate{.year = 1981, .month = 5, .day = 12}); });

    auto const withDate = exportTree(ml, ExportMode::Metadata);
    checkText(withDate.rootref()["library"]["tracks"][0]["recording-date"], "1981-05-12");
  }

  TEST_CASE("LibraryYamlExporter - credits record stored names kinds roles and order")
  {
    SECTION("entries without a role omit the role key")
    {
      auto const temp = ao::test::TempDir{};
      auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
      addPerformanceTrack(ml, RecordingDate{}, {{.name = "Keith"}});

      auto const exported = exportTree(ml, ExportMode::Metadata);
      auto const credit = exported.rootref()["library"]["tracks"][0]["credits"][0];
      CHECK(yaml::scalarView(credit["name"]) == "Keith");
      CHECK_FALSE(credit.has_child("role"));
    }

    SECTION("entries with roles keep them beside their names")
    {
      auto const temp = ao::test::TempDir{};
      auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
      addPerformanceTrack(ml, RecordingDate{}, {{.name = "Keith", .role = "Guitar"}});

      auto const exported = exportTree(ml, ExportMode::Metadata);
      auto const credit = exported.rootref()["library"]["tracks"][0]["credits"][0];
      CHECK(yaml::scalarView(credit["name"]) == "Keith");
      CHECK(yaml::scalarView(credit["role"]) == "Guitar");
    }

    SECTION("repeated names and roles are emitted as stored")
    {
      auto const temp = ao::test::TempDir{};
      auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
      addPerformanceTrack(ml,
                          RecordingDate{},
                          {{.name = "Keith", .role = "Guitar"}, {.name = "Anne"}, {.name = "Keith", .role = "Violin"}});

      auto const exported = exportTree(ml, ExportMode::Metadata);
      auto const credits = exported.rootref()["library"]["tracks"][0]["credits"];
      REQUIRE(credits.num_children() == 3);
      CHECK(yaml::scalarView(credits[0]["name"]) == "Keith");
      CHECK(yaml::scalarView(credits[0]["role"]) == "Guitar");
      CHECK(yaml::scalarView(credits[1]["name"]) == "Anne");
      CHECK(yaml::scalarView(credits[2]["name"]) == "Keith");
      CHECK(yaml::scalarView(credits[2]["role"]) == "Violin");
    }

    SECTION("an empty list is explicit")
    {
      auto const temp = ao::test::TempDir{};
      auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
      addPerformanceTrack(ml, RecordingDate{.year = 1981}, {});

      auto const exported = exportTree(ml, ExportMode::Metadata);
      auto const track = exported.rootref()["library"]["tracks"][0];
      checkText(track["recording-date"], "1981");
      CHECK(track["credits"].is_seq());
      CHECK(track["credits"].num_children() == 0);
    }
  }

  TEST_CASE("LibraryYamlExporter - delta records a stored date against the file baseline")
  {
    // No media reader populates a recording date, so a delta baseline always
    // carries an absent date. The reachable delta paths are a stored date
    // against that absent baseline, and absence against absence; the clear
    // form (a baseline date versus a stored absent date) cannot be produced here
    // and is covered by the import-side clear tests.
    SECTION("a stored date and list are recorded against the absent baseline")
    {
      auto const temp = ao::test::TempDir{};
      auto ml = makeFileBackedLibrary(temp.path(), temp.path() / "db");
      addPerformanceTrack(
        ml, RecordingDate{.year = 1981, .month = 5, .day = 12}, {{.name = "Keith", .role = "Guitar"}});

      auto const exported = exportTree(ml, ExportMode::Delta);
      auto const track = exported.rootref()["library"]["tracks"][0];
      checkText(track["recording-date"], "1981-05-12");
      CHECK(yaml::scalarView(track["credits"][0]["name"]) == "Keith");
    }

    SECTION("an absent date emits no recording-date key")
    {
      auto const temp = ao::test::TempDir{};
      auto ml = makeFileBackedLibrary(temp.path(), temp.path() / "db");
      addPerformanceTrack(ml, RecordingDate{}, {});

      auto const exported = exportTree(ml, ExportMode::Delta);
      CHECK_FALSE(exported.rootref()["library"]["tracks"][0].has_child("recording-date"));
    }
  }

  TEST_CASE("LibraryYamlExporter - every mode carries the intended credits scope")
  {
    auto const temp = ao::test::TempDir{};
    auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const trackId = addPerformanceTrack(ml, RecordingDate{}, {});

    for (auto const mode : {ExportMode::Full, ExportMode::Metadata, ExportMode::Delta, ExportMode::ListOnly})
    {
      auto const tree = exportTree(ml, mode);
      CAPTURE(mode);
      auto const library = tree.rootref()["library"];

      if (mode == ExportMode::ListOnly)
      {
        CHECK_FALSE(library.has_child("tracks"));
        continue;
      }

      auto const track = library["tracks"][0];
      REQUIRE(track.has_child("credits") == (mode != ExportMode::Delta));

      if (mode != ExportMode::Delta)
      {
        CHECK(track["credits"].is_seq());
        CHECK(track["credits"].num_children() == 0);
      }
    }

    auto const credits = std::vector<Credit>{
      {.name = "Performer", .role = "role"},
      {.name = "Soloist", .kind = CreditKind::Soloist},
      {.name = "Conductor", .kind = CreditKind::Conductor},
      {.name = "Ensemble", .kind = CreditKind::Ensemble},
    };
    library::test::mutateTrack(ml, trackId, [&](TrackBuilder& builder) { builder.metadata().credits(credits); });

    for (auto const mode : {ExportMode::Full, ExportMode::Metadata, ExportMode::Delta, ExportMode::ListOnly})
    {
      auto const tree = exportTree(ml, mode);
      CAPTURE(mode);
      auto const library = tree.rootref()["library"];

      if (mode == ExportMode::ListOnly)
      {
        CHECK_FALSE(library.has_child("tracks"));
        continue;
      }

      auto const entries = library["tracks"][0]["credits"];
      REQUIRE(entries.num_children() == 4);
      CHECK(yaml::scalarView(entries[0]["kind"]) == "conductor");
      CHECK(yaml::scalarView(entries[1]["kind"]) == "ensemble");
      CHECK(yaml::scalarView(entries[2]["kind"]) == "soloist");
      CHECK(yaml::scalarView(entries[3]["kind"]) == "performer");
    }
  }

  TEST_CASE("LibraryYamlExporter - delta compares complete canonical credits with the media baseline")
  {
    auto const temp = ao::test::TempDir{};
    writeScanFlacMetadataFixture(
      temp.path() / "song.flac",
      {"PERFORMER=  Jose\xcc\x81 ( Guitar )  ", "CONDUCTOR= Leader ", "PERFORMER=Second", "PERFORMER=Second"});
    auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path() / "db");
    auto const canonical = std::vector<Credit>{
      {.name = "Leader", .kind = CreditKind::Conductor},
      {.name = "Jos\xc3\xa9", .role = "Guitar"},
      {.name = "Second"},
      {.name = "Second"},
    };
    auto const trackId =
      library::test::addTrack(ml, library::test::TrackSpec{.credits = canonical, .uri = "song.flac"});
    auto const unchanged = exportTree(ml, ExportMode::Delta);
    CHECK_FALSE(unchanged.rootref()["library"]["tracks"][0].has_child("credits"));

    auto changed = canonical;

    SECTION("role change")
    {
      changed[1].role = "Violin";
    }

    SECTION("kind change")
    {
      changed[1].kind = CreditKind::Soloist;
    }

    SECTION("within-kind order change")
    {
      std::swap(changed[1], changed[2]);
    }

    SECTION("duplicate multiplicity change")
    {
      changed.pop_back();
    }

    SECTION("explicit clear")
    {
      changed.clear();
    }

    library::test::mutateTrack(ml, trackId, [&](TrackBuilder& builder) { builder.metadata().credits(changed); });
    auto const exported = exportTree(ml, ExportMode::Delta);
    auto const track = exported.rootref()["library"]["tracks"][0];
    REQUIRE(track.has_child("credits"));
    auto const entries = track["credits"];
    REQUIRE(entries.is_seq());
    REQUIRE(entries.num_children() == changed.size());

    for (std::size_t i = 0; i < changed.size(); ++i)
    {
      CAPTURE(i);
      auto const entry = entries[i];
      auto const& expected = changed[i];
      CHECK(yaml::scalarView(entry["name"]) == expected.name);
      CHECK(yaml::scalarView(entry["kind"]) == creditKindToken(expected.kind));
      REQUIRE(entry.has_child("role") == !expected.role.empty());

      if (!expected.role.empty())
      {
        CHECK(yaml::scalarView(entry["role"]) == expected.role);
      }
    }
  }
} // namespace ao::rt::test
