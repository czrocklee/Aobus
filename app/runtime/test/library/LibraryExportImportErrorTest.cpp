// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "audio/testing/AudioFixtureSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/library/LibraryYamlExporter.h"
#include "runtime/library/LibraryYamlImporter.h"
#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/OperationCancelled.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/ListStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/rt/library/LibraryTransfer.h>
#ifdef _WIN32
#include <ao/utility/AtomicFile.h>
#endif
#include <ao/yaml/RymlAdapter.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <limits>
#include <stop_token>
#include <string>
#include <string_view>

namespace ao::rt::test
{
  using namespace ao::library;

  namespace
  {
    std::string readAll(std::filesystem::path const& path)
    {
      auto ifs = std::ifstream{path, std::ios::binary};
      auto const begin = std::istreambuf_iterator<char>{ifs};
      return std::string{begin, decltype(begin){}};
    }
  } // namespace

  TEST_CASE("LibraryYaml - a cancelled export leaves the file it was asked to replace", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    auto const yamlPath = std::filesystem::path{temp.path()} / "backup.yaml";
    auto const previous = std::string{"# the backup the user already has\n"};
    {
      auto ofs = std::ofstream{yamlPath, std::ios::binary};
      ofs << previous;
    }
    REQUIRE(readAll(yamlPath) == previous);

    auto stopSource = std::stop_source{};
    REQUIRE(stopSource.request_stop());
    auto exporter = LibraryYamlExporter{ml};
    auto const checkCancelledExport = [&]
    {
      CHECK_THROWS_AS(
        exporter.exportToYaml(yamlPath, ExportMode::Full, stopSource.get_token()), async::OperationCancelled);
      CHECK(readAll(yamlPath) == previous);
    };

    SECTION("with a track record")
    {
      library::test::addTrackWithUniqueFixtureUri(ml, library::test::makeTrackSpec("Exported"));
      checkCancelledExport();
    }

    SECTION("with no records")
    {
      // No record checkpoint runs; the final pre-write check must observe stop.
      checkCancelledExport();
      REQUIRE(exporter.exportToYaml(yamlPath, ExportMode::Full));
      auto state = yaml::ErrorCallbackState{};
      auto tree = ryml::Tree{yaml::callbacks()};
      REQUIRE(yaml::parseInArena(tree, readAll(yamlPath), state));
      CHECK(yaml::scalarView(tree.rootref()["export-mode"]) == "full");
    }
  }

  TEST_CASE("LibraryYaml - an export replaces its target with the complete new document")
  {
    auto const temp = ao::test::TempDir{};
    auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    library::test::addTrackWithUniqueFixtureUri(ml, library::test::makeTrackSpec("Exported"));

    auto const yamlPath = std::filesystem::path{temp.path()} / "backup.yaml";
    auto exporter = LibraryYamlExporter{ml};
    REQUIRE(exporter.exportToYaml(yamlPath, ExportMode::Full));
    CHECK_THAT(readAll(yamlPath), Catch::Matchers::ContainsSubstring("Exported"));

    // Replacement is by rename, so an export over an existing document must
    // leave exactly the bytes it would have written to a path that held nothing.
    library::test::addTrackWithUniqueFixtureUri(ml, library::test::makeTrackSpec("Second"));
    auto const freshPath = std::filesystem::path{temp.path()} / "fresh.yaml";
    REQUIRE(exporter.exportToYaml(yamlPath, ExportMode::Full));
    REQUIRE(exporter.exportToYaml(freshPath, ExportMode::Full));
    CHECK(readAll(yamlPath) == readAll(freshPath));
  }

  TEST_CASE("LibraryYaml - exports refuse audio filenames even outside the library and before creation")
  {
    auto const temp = ao::test::TempDir{};
    auto const root = temp.path() / "music";
    auto const ml = library::test::makeTestMusicLibrary(root, root / "db");
    auto exporter = LibraryYamlExporter{ml};

    auto const missing = temp.path() / "album.WaV";
    auto const missingRes = exporter.exportToYaml(missing);
    REQUIRE_FALSE(missingRes);
    CHECK(missingRes.error().code == Error::Code::InvalidInput);
    CHECK_FALSE(std::filesystem::exists(missing));

    auto const existing = temp.path() / "unscanned.flac";
    REQUIRE(std::ofstream{existing} << "original");
    auto const res = exporter.exportToYaml(existing, ExportMode::ListOnly);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(readAll(existing) == "original");
    CHECK(exporter.exportToYaml(temp.path() / "unscanned.flac.yaml"));
  }

#ifdef _WIN32
  TEST_CASE("LibraryYaml - a trailing dot cannot hide the audio extension of the Windows replacement target")
  {
    auto const temp = ao::test::TempDir{};
    auto const ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    auto const recording = temp.path() / "track.flac";
    REQUIRE(std::ofstream{recording} << "original");
    auto const requested = temp.path() / "track.flac.";
    REQUIRE(requested.extension() == ".");
    auto const targetRes = utility::atomicReplacementPath(requested);
    REQUIRE(targetRes);
    REQUIRE(targetRes->filename() == recording.filename());
    REQUIRE(std::filesystem::equivalent(*targetRes, recording));

    auto const res = LibraryYamlExporter{ml}.exportToYaml(requested);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(readAll(recording) == "original");
  }

  TEST_CASE("LibraryYaml - replacing a named backup needs no directory listing")
  {
    auto const temp = ao::test::TempDir{};
    auto const database = temp.path() / "custom";
    auto const ml = library::test::makeTestMusicLibrary(temp.path(), database);
    auto const backup = database / "backup.yaml";
    REQUIRE(std::ofstream{backup} << "old");
    auto const guard = ao::test::ScopedDirectoryAccessGuard{database, ao::test::DeniedDirectoryAccess::List};

    if (!guard.isEffective())
    {
      SKIP("The process can bypass the directory listing restriction");
    }

    REQUIRE(LibraryYamlExporter{ml}.exportToYaml(backup));
    CHECK(readAll(backup).contains("export-mode:"));
  }
#endif

  TEST_CASE("LibraryYaml - an output link is checked by its referent but replaced by name")
  {
    auto const temp = ao::test::TempDir{};
    auto const ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    auto const backup = temp.path() / "backup.yaml";
    auto const other = temp.path() / "unrelated";
    auto exporter = LibraryYamlExporter{ml};

    SECTION("a backup link to an audio file replaces only the link")
    {
      auto const recording =
        temp.path() / audio::test::installAudioFixture(temp.path(), "with_cover.flac", "track.flac");
      auto const original = readAll(recording);
      REQUIRE_FALSE(original.empty());
      auto const link = ao::test::SymlinkFixture{recording, backup, ao::test::SymlinkType::File};
      REQUIRE(std::filesystem::equivalent(backup, recording));
      REQUIRE(exporter.exportToYaml(backup));
      CHECK_FALSE(std::filesystem::is_symlink(backup));
      CHECK(readAll(backup).contains("export-mode:"));
      CHECK((readAll(recording) == original));
    }

    SECTION("a dangling link")
    {
      auto const link = ao::test::SymlinkFixture{other, backup, ao::test::SymlinkType::File};
      REQUIRE(exporter.exportToYaml(backup));
      CHECK_FALSE(std::filesystem::is_symlink(backup));
      CHECK_FALSE(std::filesystem::exists(other));
      CHECK(readAll(backup).contains("export-mode:"));
    }

#ifndef _WIN32
    SECTION("a dangling link whose referent traverses a regular file")
    {
      REQUIRE(std::ofstream{other} << "original");
      auto const link = ao::test::SymlinkFixture{other / "child", backup, ao::test::SymlinkType::File};
      REQUIRE(exporter.exportToYaml(backup));
      CHECK_FALSE(std::filesystem::is_symlink(backup));
      CHECK(readAll(backup).contains("export-mode:"));
      CHECK(readAll(other) == "original");
    }
#endif

    SECTION("an unrelated directory")
    {
      REQUIRE(std::filesystem::create_directory(other));
      auto const link = ao::test::SymlinkFixture{other, backup, ao::test::SymlinkType::Directory};

      for (auto const& target : {other, backup})
      {
        CAPTURE(target);
        auto const res = exporter.exportToYaml(target);
        REQUIRE_FALSE(res);
        CHECK(res.error().code == Error::Code::InvalidInput);
      }

      CHECK(std::filesystem::equivalent(backup, other));
    }

    SECTION("a loop is not a missing file")
    {
      auto const link = ao::test::SymlinkFixture{backup, backup, ao::test::SymlinkType::File};
      auto const res = exporter.exportToYaml(backup);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::IoError);
      CHECK(std::filesystem::is_symlink(backup));
    }
  }

#ifdef __linux__
  TEST_CASE("LibraryYaml - replacing a backup tolerates a lock path whose expanded spelling exceeds PATH_MAX")
  {
    auto const temp = ao::test::TempDir{};
    auto const child = std::filesystem::path{std::string(200, 'd')};
    REQUIRE(std::filesystem::create_directory(temp.path() / child));
    auto const lock = temp.path() / ".aobus-open.lock";
    auto const link = ao::test::SymlinkFixture{"first", lock, ao::test::SymlinkType::File};
    auto backing = temp.path() / "first";

    for (std::size_t i = 0; i < 22; ++i)
    {
      auto const next = "hop" + std::to_string(i);
      std::filesystem::create_symlink(child / ".." / next, backing);
      backing = temp.path() / next;
    }

    REQUIRE(std::ofstream{backing});
    REQUIRE(std::filesystem::equivalent(lock, backing));
    auto const ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    auto const backup = temp.path() / "backup.yaml";
    auto exporter = LibraryYamlExporter{ml};
    REQUIRE(exporter.exportToYaml(backup));
    REQUIRE(exporter.exportToYaml(backup));

    auto const res = exporter.exportToYaml(backing);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(std::filesystem::equivalent(lock, backing));
    CHECK(std::filesystem::file_size(backing) == 0);
  }
#endif

  TEST_CASE("LibraryYaml - an export does not create a missing destination directory")
  {
    auto const temp = ao::test::TempDir{};
    auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    library::test::addTrackWithUniqueFixtureUri(ml, library::test::makeTrackSpec("Exported"));
    library::test::addTrackWithUniqueFixtureUri(ml, library::test::makeTrackSpec("Second"));
    auto exporter = LibraryYamlExporter{ml};

    // A temporary output file must not create an unsolicited directory tree.
    auto const missingDirectory = std::filesystem::path{temp.path()} / "missing";
    auto const belowMissing = missingDirectory / "backup.yaml";
    auto const res = exporter.exportToYaml(belowMissing, ExportMode::Full);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
    CHECK(res.error().message.contains("missing"));
#ifdef _WIN32
    CHECK_FALSE(res.error().message.contains(R"(\\?)"));
#endif
    CHECK_FALSE(std::filesystem::exists(missingDirectory));
  }

  TEST_CASE("LibraryYaml - import reports invalid input errors")
  {
    auto const temp = ao::test::TempDir{};
    auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    auto importer = LibraryYamlImporter{ml};
    auto const yamlPath = std::filesystem::path{temp.path()} / "bad.yaml";

    auto const testError =
      [&](std::string_view yamlContent, Error::Code expectedCode, std::string_view expectedErrorFragment)
    {
      {
        auto yaml = std::ofstream{yamlPath};
        yaml << yamlContent;
      }
      auto const res = importer.importFromYamlOffline(yamlPath);
      REQUIRE(!res);
      CHECK(res.error().code == expectedCode);
      CHECK_THAT(res.error().message, Catch::Matchers::ContainsSubstring(std::string{expectedErrorFragment}));
    };

    SECTION("IO Error: File not found")
    {
      auto const nonExistentPath = std::filesystem::path{temp.path()} / "ghost.yaml";
      auto const res = importer.importFromYamlOffline(nonExistentPath);
      REQUIRE(!res);
      CHECK(res.error().code == Error::Code::IoError);
    }

    SECTION("Missing version")
    {
      testError(R"(
library:
  tracks: []
  lists: []
)",
                Error::Code::FormatRejected,
                "Missing 'version'");
    }

    SECTION("Unsupported versions")
    {
      testError(R"(
version: 0
export-mode: full
library:
  resources: []
  tracks: []
)",
                Error::Code::FormatRejected,
                "Unsupported YAML version 0, which no Aobus build writes");

      // A newer document is rejected without a fallback or a conversion path.
      testError(R"(
version: 2
export-mode: full
library:
  resources: []
  tracks: []
)",
                Error::Code::FormatRejected,
                "Unsupported YAML version 2");
    }

    SECTION("Missing library section")
    {
      testError(R"(
version: 1
export-mode: full
)",
                Error::Code::FormatRejected,
                "Missing 'library' section");
    }

    SECTION("Track missing URI")
    {
      testError(R"(
version: 1
export-mode: full
library:
  resources: []
  tracks:
    - id: 1
      title: "No URI"
  lists: []
)",
                Error::Code::FormatRejected,
                "missing required 'uri'");
    }

    SECTION("Track empty URI")
    {
      testError(R"(
version: 1
export-mode: full
library:
  resources: []
  tracks:
    - id: 1
      uri: ""
  lists: []
)",
                Error::Code::FormatRejected,
                "non-empty path");
    }

    SECTION("Duplicate track ID")
    {
      testError(R"(
version: 1
export-mode: full
library:
  resources: []
  tracks:
    - id: 1
      uri: "song1.flac"
    - id: 1
      uri: "song2.flac"
  lists: []
)",
                Error::Code::FormatRejected,
                "Duplicate track YAML id");
    }

    SECTION("Malformed UTF-8 track metadata")
    {
      auto yaml = std::string{R"(
version: 1
export-mode: full
library:
  resources: []
  tracks:
    - id: 1
      uri: "song.flac"
      title: ")"};
      yaml.append("\xC0\xAF", 2);
      yaml.append(R"("
  lists: []
)");

      testError(yaml, Error::Code::FormatRejected, "Track title");
    }

    SECTION("Canonically duplicate custom metadata keys")
    {
      auto yaml = std::string{R"(
version: 1
export-mode: full
library:
  resources: []
  tracks:
    - id: 1
      uri: "song.flac"
      custom:
        résumé: first
        )"};
      yaml.append("re\u0301sume\u0301");
      yaml.append(R"(: second
  lists: []
)");

      testError(yaml, Error::Code::FormatRejected, "unique after NFC normalization");
    }

    SECTION("List missing ID")
    {
      testError(R"(
version: 1
export-mode: full
library:
  resources: []
  tracks: []
  lists:
    - name: "No ID"
)",
                Error::Code::FormatRejected,
                "missing required 'id'");
    }

    SECTION("List ID 0 (Reserved)")
    {
      testError(R"(
version: 1
export-mode: full
library:
  resources: []
  tracks: []
  lists:
    - id: 0
      name: "Root List"
)",
                Error::Code::FormatRejected,
                "List id 0 is reserved");
    }

    SECTION("Duplicate list ID")
    {
      testError(R"(
version: 1
export-mode: full
library:
  resources: []
  tracks: []
  lists:
    - id: 1
      name: "List 1"
    - id: 1
      name: "List 2"
)",
                Error::Code::FormatRejected,
                "Duplicate list YAML id");
    }

    SECTION("List missing name")
    {
      testError(R"(
version: 1
export-mode: full
library:
  resources: []
  tracks: []
  lists:
    - id: 1
)",
                Error::Code::FormatRejected,
                "missing required 'name'");
    }

    SECTION("A cover reference the table does not declare rejects the import")
    {
      testError(R"(
version: 1
export-mode: full
library:
  resources: []
  tracks:
    - uri: "song1.flac"
      covers:
        - type: 3
          resource: 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08
  lists: []
)",
                Error::Code::FormatRejected,
                "library.resources does not declare");
    }

    SECTION("A resource row no track references rejects the import")
    {
      testError(R"(
version: 1
export-mode: full
library:
  resources:
    - digest: 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08
      length: 3
  tracks:
    - uri: "song1.flac"
  lists: []
)",
                Error::Code::FormatRejected,
                "which no track references");
    }

    SECTION("Unknown export mode is rejected")
    {
      testError(R"(
version: 1
export-mode: mystery
library:
  tracks: []
  lists: []
)",
                Error::Code::FormatRejected,
                "Unknown export-mode");
    }

    SECTION("Malformed numeric version is rejected")
    {
      testError(R"(
version: 5x
library:
  tracks: []
  lists: []
)",
                Error::Code::FormatRejected,
                "version");
    }

    SECTION("Malformed track ID is rejected")
    {
      testError(R"(
version: 1
export-mode: full
library:
  resources: []
  tracks:
    - id: 1x
      uri: "song1.flac"
  lists: []
)",
                Error::Code::FormatRejected,
                "Track record.id");
    }
  }

  TEST_CASE("LibraryYaml - import handles structural corruption cases")
  {
    auto const temp = ao::test::TempDir{};
    auto ml = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    auto importer = LibraryYamlImporter{ml};
    auto const yamlPath = std::filesystem::path{temp.path()} / "corrupt.yaml";

    SECTION("Tracks is scalar instead of sequence")
    {
      {
        auto yaml = std::ofstream{yamlPath};
        yaml << R"(
version: 1
export-mode: full
library:
  resources: []
  tracks: "not-a-sequence"
  lists: []
)";
      }
      auto const res = importer.importFromYamlOffline(yamlPath);
      REQUIRE(!res);
      CHECK(res.error().code == Error::Code::FormatRejected);
      CHECK(res.error().message.contains("library.tracks must be a sequence"));
    }

    SECTION("List entry points to non-existent track")
    {
      {
        auto yaml = std::ofstream{yamlPath};
        yaml << R"(
version: 1
export-mode: full
library:
  resources: []
  tracks: []
  lists:
    - id: 1
      name: "Ghost List"
      order:
        - 999
)";
      }
      auto const res = importer.importFromYamlOffline(yamlPath);
      REQUIRE(res);

      auto const transaction = ml.readTransaction();
      auto const optList = ml.lists().reader(transaction).get(ListId{1});
      REQUIRE(optList);
      CHECK(optList->orderTrackIds().empty());
    }
  }

  TEST_CASE("LibraryYaml - full transfer preserves duration boundaries")
  {
    auto const temp = ao::test::TempDir{};
    auto source = library::test::makeTestMusicLibrary(temp.path(), temp.path() / "source");
    library::test::addTrack(
      source, library::test::TrackSpec{.uri = "unknown.flac", .duration = std::chrono::milliseconds{0}});
    library::test::addTrack(
      source, library::test::TrackSpec{.uri = "maximum.flac", .duration = std::chrono::milliseconds{2147483647}});
    auto const yamlPath = temp.path() / "durations.yaml";
    REQUIRE(LibraryYamlExporter{source}.exportToYaml(yamlPath, ExportMode::Full));
    CHECK(readAll(yamlPath).contains("duration: 2147483647"));

    auto target = library::test::makeTestMusicLibrary(temp.path(), temp.path() / "target");
    auto const res = LibraryYamlImporter{target}.importFromYamlOffline(yamlPath, ImportMode::Restore);
    REQUIRE(res);
    CHECK(res->tracksCreated == 2);
    CHECK(res->tracksUpdated == 0);

    auto const transaction = target.readTransaction();
    auto const tracks = target.tracks().reader(transaction);
    auto const manifest = target.manifest().reader(transaction);
    REQUIRE(tracks.entryCount() == 2);
    auto const optUnknown = manifest.get("unknown.flac");
    auto const optMaximum = manifest.get("maximum.flac");
    REQUIRE(optUnknown);
    REQUIRE(optMaximum);
    auto const optUnknownTrack = tracks.get(optUnknown->trackId(), TrackStore::Reader::LoadMode::Both);
    auto const optMaximumTrack = tracks.get(optMaximum->trackId(), TrackStore::Reader::LoadMode::Both);
    REQUIRE(optUnknownTrack);
    REQUIRE(optMaximumTrack);
    CHECK(optUnknownTrack->property().duration() == std::chrono::milliseconds{0});
    CHECK(optMaximumTrack->property().duration() == std::chrono::milliseconds{2147483647});
  }

  TEST_CASE("LibraryYaml - restore rolls back every mutation when a later track fails")
  {
    auto const temp = ao::test::TempDir{};
    auto library = library::test::makeTestMusicLibrary(temp.path(), temp.path());
    auto const originalTrackId = library::test::addTrackWithUniqueFixtureUri(
      library,
      library::test::TrackSpec{.title = "Original Track", .artist = "Original Artist", .uri = "original.flac"});
    auto const originalDictionaryGeneration = library.dictionary().generation();
    std::uint64_t originalRevision = 0;

    {
      auto const transaction = library.readTransaction();
      originalRevision = library.libraryRevision(transaction);
    }

    constexpr auto kUint16Overflow = std::size_t{std::numeric_limits<std::uint16_t>::max()} + 1;
    auto rejectedField = std::string{};
    auto expectedError = std::string_view{"cannot be represented in the library"};

    SECTION("Oversized title")
    {
      rejectedField = "title: \"" + std::string(kUint16Overflow, 'x') + "\"";
    }

    SECTION("Duration just above the stored maximum")
    {
      rejectedField = "duration: 2147483648";
      expectedError = "Track duration";
    }

    SECTION("Duration at the unsigned YAML maximum")
    {
      rejectedField = "duration: 4294967295";
      expectedError = "Track duration";
    }

    SECTION("Negative duration")
    {
      rejectedField = "duration: -1";
      expectedError = "Track record.duration";
    }

    auto const yamlPath = temp.path() / "rollback.yaml";

    {
      auto yaml = std::ofstream{yamlPath};
      yaml << R"(version: 1
export-mode: full
library:
  resources: []
  tracks:
    - id: 1
      uri: "transient.flac"
      title: "Transient Track"
      artist: "Transient Artist"
    - id: 2
      uri: "oversized.flac"
      )" << rejectedField
           << R"(
  lists: []
)";
    }

    auto importer = LibraryYamlImporter{library};
    auto const previewRes = importer.previewImportFromYamlOffline(yamlPath, ImportMode::Restore);
    REQUIRE_FALSE(previewRes);
    CHECK(previewRes.error().code == Error::Code::FormatRejected);
    CHECK(previewRes.error().message.contains(expectedError));

    auto const res = importer.importFromYamlOffline(yamlPath, ImportMode::Restore);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::FormatRejected);
    CHECK(res.error().message.contains(expectedError));
    CHECK(library.dictionary().generation() == originalDictionaryGeneration);
    CHECK_FALSE(library.dictionary().findId("Transient Artist"));

    auto const transaction = library.readTransaction();
    CHECK(library.libraryRevision(transaction) == originalRevision);
    std::size_t trackCount = 0;

    for (auto const& [trackId, view] : library.tracks().reader(transaction))
    {
      ++trackCount;
      CHECK(trackId == originalTrackId);
      CHECK(view.metadata().title() == "Original Track");
      CHECK(view.property().uri() == "original.flac");
    }

    CHECK(trackCount == 1);
    CHECK_FALSE(library.manifest().reader(transaction).get("transient.flac"));
  }
} // namespace ao::rt::test
