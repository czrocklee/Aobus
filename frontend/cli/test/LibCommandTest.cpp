// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/test/CliTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/resource/ResourceByteDiskCache.h"
#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/MetadataLayout.h>
#include <ao/lmdb/Database.h>
#include <ao/lmdb/Environment.h>
#include <ao/lmdb/Transaction.h>
#include <ao/rt/library/LibraryDurability.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/utility/ByteView.h>
#include <ao/utility/FileAllocation.h>
#include <ao/utility/FilesystemInspection.h>
#include <ao/utility/Path.h>
#include <ao/utility/Sha256.h>
#include <ao/yaml/RymlAdapter.h>

#include <CLI/Error.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <ios>
#include <iterator>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::cli::test
{
  namespace
  {
    namespace fs = std::filesystem;

    void writeCueSheet(fs::path const& path, bool const isMalformed = false)
    {
      auto sheet = std::ofstream{path, std::ios::binary};
      sheet << (isMalformed ? "FILE ignored.wav WAVE\nTRACK invalid AUDIO\n"
                            : "FILE ignored.wav WAVE\nTRACK 03 AUDIO\nINDEX 01 00:00:00\n"
                              "TRACK 09 AUDIO\nINDEX 01 00:00:01\n");
      REQUIRE(sheet.good());
    }
  } // namespace

  TEST_CASE("CLI - lib show distinguishes databases at the same revision and reports committed changes")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    auto const initial = fixture.run({"-Ojson", "lib", "show"});
    REQUIRE(initial.status == 0);
    auto const first = parseYaml(initial.out);
    auto const original = first.rootref();
    REQUIRE(original.has_child("libraryRevision"));
    CHECK(yaml::scalarView(original["libraryRevision"]) == "0");
    CHECK(yaml::scalarView(original["databasePath"]) ==
          utility::pathToUtf8(rt::LibraryPaths{fixture.root()}.databasePath()));

    auto const other = ao::test::TempDir{};
    auto const database = other.path() / "Second Library";
    auto const path = utility::pathToUtf8(database);
    auto const preview = fixture.run({"--database", path, "init", "--dry-run"});
    REQUIRE(preview.status == 0);
    CHECK(preview.out == "Would initialize library.\n");
    REQUIRE_FALSE(fs::exists(database));
    REQUIRE(fixture.run({"--database", path, "init"}).status == 0);
    auto const selected = fixture.run({"--database", path, "-Oyaml", "lib", "show"});
    REQUIRE(selected.status == 0);
    auto const second = parseYaml(selected.out);
    auto const custom = second.rootref();
    CHECK(yaml::scalarView(custom["musicRoot"]) == utility::pathToUtf8(fixture.root()));
    CHECK(yaml::scalarView(custom["databasePath"]) == path);
    CHECK(yaml::scalarView(custom["libraryId"]) != yaml::scalarView(original["libraryId"]));
    CHECK(yaml::scalarView(custom["libraryVersion"]) == std::to_string(library::kLibraryVersion));
    CHECK(yaml::scalarView(custom["libraryRevision"]) == "0");
    CHECK_FALSE(custom["libraryRevision"].is_val_quoted());

    REQUIRE(fixture.run({"--database", path, "list", "create", "--name", "New"}).status == 0);
    auto const changed = fixture.run({"--database", path, "-Ojson", "lib", "show"});
    REQUIRE(changed.status == 0);
    auto const updated = parseYaml(changed.out);
    CHECK(yaml::scalarView(updated.rootref()["libraryId"]) == yaml::scalarView(custom["libraryId"]));
    CHECK(yaml::scalarView(updated.rootref()["libraryRevision"]) == "1");
    CHECK(yaml::scalarView(updated.rootref()["libraryVersion"]) == yaml::scalarView(custom["libraryVersion"]));
    CHECK(fixture.run({"-Ojson", "lib", "show"}).out == initial.out);

    auto const plain = fixture.run({"--database", path, "lib", "show"});
    REQUIRE(plain.status == 0);
    CHECK(contains(plain.out, "Music root: " + utility::quoteDiagnosticPath(fixture.root()) + '\n'));
    CHECK(contains(plain.out, "Database path: " + utility::quoteDiagnosticPath(database) + '\n'));
    CHECK(contains(plain.out, "Library revision: 1\n"));

    auto const plainDump = fixture.run({"--database", path, "lib", "dump", "--meta"});
    REQUIRE(plainDump.status == 0);
    CHECK(contains(plainDump.out, "Library ID:"));
    CHECK(contains(plainDump.out, "Library Version:"));
    CHECK(contains(plainDump.out, "Flags:"));
    CHECK(contains(plainDump.out, "Created:"));
    CHECK_FALSE(contains(plainDump.out, "Music root:"));
    CHECK_FALSE(contains(plainDump.out, "Database path:"));
    CHECK_FALSE(contains(plainDump.out, "Library revision:"));

    auto const dump = fixture.run({"--database", path, "-Ojson", "lib", "dump", "--meta"});
    REQUIRE(dump.status == 0);
    auto const meta = parseYaml(dump.out);
    CHECK(meta.rootref()["meta"].num_children() == 4);

    for (auto const field : std::array<ryml::csubstr, 4>{"libraryId", "libraryVersion", "flags", "createdTime"})
    {
      REQUIRE(meta.rootref()["meta"].has_child(field));
      REQUIRE(custom.has_child(field));
      CHECK(yaml::scalarView(meta.rootref()["meta"][field]) == yaml::scalarView(custom[field]));
    }
  }

#ifndef _WIN32
  TEST_CASE("CLI - database selection and reporting follow a directory link before resolving its parent")
  {
    auto const fixture = CliFixture{};
    auto const& root = fixture.root();
    auto const child = root / "actual" / "child";
    REQUIRE(fs::create_directories(child));
    auto const link = ao::test::SymlinkFixture{child, root / "link", ao::test::SymlinkType::Directory};
    auto const path = (root / "link/./../db").string();
    REQUIRE(fixture.run({"--database", path, "init"}).status == 0);
    REQUIRE_FALSE(fs::exists(root / "db"));
    auto const database = root / "actual/db";
    auto const data = database / "data.mdb";
    REQUIRE(fs::is_regular_file(data));
    auto const result = fixture.run({"--database", path, "-Ojson", "lib", "show"});
    REQUIRE(result.status == 0);
    auto const info = parseYaml(result.out);
    auto const displayed = utility::pathFromUtf8(yaml::scalarView(info.rootref()["databasePath"]));
    CHECK(displayed == root / "link/../db");
    CHECK(fs::equivalent(displayed, database));
    auto const dataBefore = ao::test::readFile(data);
    REQUIRE_FALSE(dataBefore.empty());
    checkDomainFailure(fixture.run({"--database", path, "lib", "export", data.string()}), "open library file");
    CHECK((ao::test::readFile(data) == dataBefore));
  }
#endif

  TEST_CASE("CLI - commands at the wrong root leave a backup intact until explicit initialization")
  {
    auto const source = CliFixture{};
    source.copyAudio("basic_metadata.flac", "saved.flac");
    source.initializeAndScan();
    auto const path = source.root() / "backup.yaml";
    REQUIRE(source.run({"lib", "export", path.string()}).status == 0);
    auto const original = ao::test::readFile(path);
    REQUIRE(contains(original, "saved.flac"));

    auto const target = CliFixture{};
    target.copyAudio("hires.flac", "other.flac");
    auto const paths = rt::LibraryPaths{target.root()};
    auto const database = paths.databasePath();
    auto const data = database / "data.mdb";
    auto const checkMissing = [&](std::initializer_list<std::string_view> args)
    {
      CAPTURE(args);
      auto const result = target.run(args);
      checkDomainFailure(result, "no existing library");
      CHECK(contains(result.err, "aobus -C . init"));
    };
    auto const checkBackup = [&]
    {
      checkMissing({"-Ojson", "lib", "export", path.string()});
      REQUIRE(ao::test::readFile(path) == original);
      auto const preview = target.run({"init", "--dry-run"});
      REQUIRE(preview.status == 0);
      CHECK(preview.out == "Would initialize library.\n");
    };

    checkBackup();
    checkMissing({"scan", "--dry-run"});
    checkMissing({"scan"});
    checkMissing({"lib", "import", "--dry-run", path.string()});
    checkMissing({"lib", "import", path.string()});
    checkMissing({"lib", "import", "--mode", "restore", "--dry-run", path.string()});
    checkMissing({"lib", "import", "--mode", "restore", "--confirm-destructive-restore", path.string()});
    checkMissing({"-Ojson", "lib", "verify"});
    checkMissing({"track", "show"});
    checkDomainFailure(target.run({"lib", "import", "--mode", "restore", path.string()}),
                       "restore requires --confirm-destructive-restore");
    REQUIRE_FALSE(fs::exists(paths.managedDataPath()));

    REQUIRE(fs::create_directories(database));
    REQUIRE(std::ofstream{data});
    checkBackup();
    REQUIRE(fs::file_size(data) == 0);
    CHECK_FALSE(fs::exists(database / ".aobus-open.lock"));
    CHECK_FALSE(fs::exists(database / ".aobus-writer.lock"));
    CHECK_FALSE(fs::exists(database / "lock.mdb"));

    REQUIRE(lmdb::Environment::open(
      database,
      {.flags = lmdb::kEnvNoTls, .maxDatabases = 8, .pinnedMapBytes = library::test::kTestMusicLibraryMapBytes}));
    REQUIRE(fs::file_size(data) > 0);
    checkBackup();

    auto const initialized = target.run({"init"});
    REQUIRE(initialized.status == 0);
    CHECK(initialized.out == "Library initialized.\n");
    auto const verified = target.run({"lib", "verify"});
    REQUIRE(verified.status == 0);
    CHECK(verified.out == "ok\n");
    REQUIRE(ao::test::readFile(path) == original);
    REQUIRE(target.run({"lib", "export", path.string()}).status == 0);
    auto const backup = parseYaml(ao::test::readFile(path));
    auto const tracks = backup.rootref()["library"]["tracks"];
    REQUIRE(tracks.is_seq());
    CHECK(tracks.num_children() == 0);
  }

  TEST_CASE("CLI - corrupt persisted manifest rejects the command before payload output")
  {
    auto const fixture = CliFixture{};
    auto const databasePath = rt::LibraryPaths{fixture.root()}.databasePath();

    {
      std::ignore = library::test::makeTestMusicLibrary(fixture.root(), databasePath);
    }

    {
      auto environmentRes = lmdb::Environment::open(
        databasePath,
        {.flags = lmdb::kEnvNoTls, .maxDatabases = 8, .pinnedMapBytes = library::test::kTestMusicLibraryMapBytes});
      REQUIRE(environmentRes);
      auto environment = std::move(*environmentRes);
      auto transactionRes = lmdb::WriteTransaction::begin(environment);
      REQUIRE(transactionRes);
      auto transaction = std::move(*transactionRes);
      auto manifestRes = lmdb::ByteKeyDatabase::open(transaction, "file_manifest");
      REQUIRE(manifestRes);
      auto const& manifest = *manifestRes;
      auto const malformedKey = utility::bytes::view(std::string_view{"bad"});
      auto const payload = library::FileManifestBuilder::makeEmpty().trackId(TrackId{1}).serialize();
      REQUIRE(manifest.writer(transaction).create(malformedKey, payload));
      REQUIRE(transaction.commit());
    }

    auto const result = fixture.run({"lib", "dump", "--manifest"});
    CHECK(result.status == 1);
    CHECK(result.out.empty());
    CHECK(contains(result.err, "failed to open library"));
    CHECK(contains(result.err, "File manifest key has an invalid size"));
  }

  TEST_CASE("CLI - lib dump --manifest prints a scanned modification time as exact seconds and nanoseconds")
  {
    auto const fixture = CliFixture{};
    auto const trackPath = fixture.root() / "track.flac";
    fixture.copyAudio("basic_metadata.flac", trackPath.filename().string());

    // The stamped instant is 2024-07-01T12:00:59.5Z: the scan stores it as the
    // exact Unix instant, and the plain dump maps both halves verbatim.
    auto const modificationTime =
      std::chrono::sys_days{std::chrono::year{2024} / std::chrono::July / std::chrono::day{1}} +
      std::chrono::hours{12} + std::chrono::seconds{59} + std::chrono::milliseconds{500};
    auto const stampedTime = ao::test::fileTimeFromSystemTime(modificationTime);
    fs::last_write_time(trackPath, stampedTime);
    REQUIRE(fs::last_write_time(trackPath) == stampedTime);

    fixture.initializeAndScan();

    auto const result = fixture.run({"lib", "dump", "--manifest"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "URI: track.flac"));
    CHECK(contains(result.out, "MTime: seconds=1719835259 nanoseconds=500000000"));
  }

  TEST_CASE("CLI - lib dump --manifest reports an imported mtime verbatim and unknown for a stored null")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    // Both files exist, so a filesystem stat cannot explain either row: the
    // document's explicit `mtime` is the only source the dump reflects.
    fixture.copyAudio("basic_metadata.flac", "mapped.flac");
    fixture.copyAudio("basic_metadata.flac", "song.flac");

    auto const documentPath = fixture.root() / "mtime-overlay.yaml";
    {
      auto document = std::ofstream{documentPath};
      document << R"yaml(version: 1
export-mode: full
library:
  resources: []
  tracks:
    - uri: mapped.flac
      title: Mapped Mtime
      mtime:
        seconds: 1719835259
        nanoseconds: 500000000
    - uri: song.flac
      title: Unknown Mtime
      mtime: null
  lists: []
)yaml";
    }

    auto result = fixture.run({"lib", "import", documentPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());

    result = fixture.run({"lib", "dump", "--manifest"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "URI: mapped.flac"));
    CHECK(contains(result.out, "MTime: seconds=1719835259 nanoseconds=500000000"));
    CHECK(contains(result.out, "URI: song.flac"));
    CHECK(contains(result.out, "MTime: unknown"));
  }

  TEST_CASE("CLI - lib dump --manifest machine output nests a known mtime and omits an absent one")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    // Both files exist, so a filesystem stat cannot explain either row: the
    // document's explicit `mtime` values are the only source the dump reflects.
    fixture.copyAudio("basic_metadata.flac", "mapped.flac");
    fixture.copyAudio("basic_metadata.flac", "song.flac");

    auto const documentPath = fixture.root() / "mtime-overlay.yaml";
    {
      auto document = std::ofstream{documentPath};
      document << R"yaml(version: 1
export-mode: full
library:
  resources: []
  tracks:
    - uri: mapped.flac
      title: Mapped Mtime
      mtime:
        seconds: 1719835259
        nanoseconds: 500000000
    - uri: song.flac
      title: Unknown Mtime
      mtime: null
  lists: []
)yaml";
    }

    auto result = fixture.run({"lib", "import", documentPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());

    auto const assertManifestRecords = [](ryml::ConstNodeRef const& manifest)
    {
      REQUIRE(manifest.is_seq());
      REQUIRE(manifest.num_children() == 2);

      // The manifest reader iterates in URI byte order, so the records appear
      // in the order the import document named them.
      auto const& mapped = manifest[0];
      REQUIRE(yaml::scalarView(mapped["uri"]) == "mapped.flac");
      CHECK(yaml::scalarView(mapped["mtime"]["seconds"]) == "1719835259");
      CHECK(yaml::scalarView(mapped["mtime"]["nanoseconds"]) == "500000000");
      // The persisted key is `mtime`, not the DTO member name.
      CHECK_FALSE(mapped.has_child("optMtime"));

      // An absent modification time omits the key entirely rather than
      // serializing a null.
      auto const& unknown = manifest[1];
      REQUIRE(yaml::scalarView(unknown["uri"]) == "song.flac");
      CHECK_FALSE(unknown.has_child("mtime"));
    };

    result = fixture.run({"-O", "yaml", "lib", "dump", "--manifest"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    auto tree = parseYaml(result.out);
    assertManifestRecords(tree.rootref()["manifest"]);

    result = fixture.run({"-O", "json", "lib", "dump", "--manifest"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    requireJsonLineParses(result.out);
    auto jsonTree = parseYaml(result.out);
    assertManifestRecords(jsonTree.rootref()["manifest"]);
  }

  TEST_CASE("CLI - lib stats reports known fixture counts")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "basic_metadata.flac");
    fixture.copyAudio("hires.flac", "hires.flac");
    fixture.copyAudio("with_cover.flac", "cover.flac");

    fixture.initializeAndScan();

    auto result = fixture.run({"tag", "add", "fav", "1", "2"});
    REQUIRE(result.status == 0);

    result = fixture.run({"list", "create", "--name", "Pinned"});
    REQUIRE(result.status == 0);

    // The scanned cover is the only resource, and its described length is what
    // the resource listing reports for it.
    result = fixture.run({"-O", "yaml", "lib", "resource", "list"});
    REQUIRE(result.status == 0);
    auto const listing = parseYaml(result.out);
    REQUIRE(listing.rootref()["resources"].num_children() == 1);
    auto const coverBytes = std::string{yaml::scalarView(listing.rootref()["resources"][0]["size"])};

    result = fixture.run({"lib", "stats"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "tracks: 3"));
    CHECK(contains(result.out, "lists: 1"));
    CHECK(contains(result.out, "resources: 1"));
    CHECK(contains(result.out, std::format("resourceBytes: {}", coverBytes)));
    CHECK(contains(result.out, "manifest: 3"));
    CHECK(contains(result.out, "dictionary: "));
    CHECK(contains(result.out, "tags: 1"));
    CHECK(contains(result.out, "diskBytes: "));
    CHECK(contains(result.out, "highWaterBytes: "));
    CHECK(contains(result.out, std::format("mapBytes: {}", library::test::kTestMusicLibraryMapBytes)));

    result = fixture.run({"-O", "json", "lib", "stats"});
    REQUIRE(result.status == 0);
    requireJsonLineParses(result.out);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["tracks"]) == "3");
    CHECK(yaml::scalarView(tree.rootref()["resources"]) == "1");
    CHECK(tree.rootref()["dictionary"].readable());
    CHECK(tree.rootref()["diskBytes"].readable());
    CHECK(tree.rootref()["highWaterBytes"].readable());
    CHECK(tree.rootref()["mapBytes"].readable());

    // Retagging the carrier to hold no art and rescanning drops the reference.
    // The described bytes fall with it, while the row stays: a descriptor is
    // append-only, and another library may still name the same content.
    fixture.copyAudio("basic_metadata.flac", "cover.flac");
    result = fixture.run({"scan"});
    REQUIRE(result.status == 0);

    result = fixture.run({"lib", "stats"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "resources: 1"));
    CHECK(contains(result.out, "resourceBytes: 0"));
  }

  TEST_CASE("CLI - database allocation excludes workspace and unrelated descendants")
  {
    auto const fixture = CliFixture{rt::LibraryDurability::Durable};
    fixture.initialize();
    auto const databasePath = rt::LibraryPaths{fixture.root()}.databasePath();
    auto const lockPaths = std::array{databasePath / ".aobus-open.lock", databasePath / ".aobus-writer.lock"};
    // The lock files hold no payload, so each gets bytes that the sum below
    // can observe.
    for (auto const& lockPath : lockPaths)
    {
      auto lock = std::ofstream{lockPath, std::ios::app};
      lock << std::string(65536, 'l');
      lock.close();
      REQUIRE_FALSE(lock.fail());
    }

    auto const before = fixture.run({"-O", "json", "lib", "stats"});
    REQUIRE(before.status == 0);
    auto const beforeTree = parseYaml(before.out);
    auto const expected = std::string{yaml::scalarView(beforeTree.rootref()["diskBytes"])};
    REQUIRE(std::stoull(expected) > 0);

    // Opening a lock file must not truncate it, or the sum would not observe it.
    for (auto const& lockPath : lockPaths)
    {
      CHECK(utility::allocatedFileBytes(lockPath) > 0);
    }

    CHECK(std::stoull(expected) == utility::allocatedFileBytes(databasePath / "data.mdb") +
                                     utility::allocatedFileBytes(databasePath / "lock.mdb") +
                                     utility::allocatedFileBytes(databasePath / ".aobus-writer.lock") +
                                     utility::allocatedFileBytes(databasePath / ".aobus-open.lock"));
    std::filesystem::create_directories(databasePath / "unrelated");
    {
      auto workspace = std::ofstream{databasePath / "workspace.yaml"};
      workspace << std::string(65536, 'x');
      auto descendant = std::ofstream{databasePath / "unrelated" / "data.mdb"};
      descendant << std::string(65536, 'y');
    }
    auto const after = fixture.run({"-O", "json", "lib", "stats"});
    REQUIRE(after.status == 0);
    auto const afterTree = parseYaml(after.out);
    CHECK(yaml::scalarView(afterTree.rootref()["diskBytes"]) == expected);
  }

  TEST_CASE("CLI - lib verify reports missing files with failing exit")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");

    fixture.initializeAndScan();

    auto result = fixture.run({"lib", "verify"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "ok"));

    auto const trackPath = fixture.root() / "track.flac";
    auto const oldMtimeTime = fs::last_write_time(trackPath);
    fs::last_write_time(trackPath, oldMtimeTime + std::chrono::seconds{5});

    result = fixture.run({"lib", "verify"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "changed track.flac"));

    fs::remove(trackPath);

    result = fixture.run({"lib", "verify"});
    CHECK(result.status == 1);
    CHECK(contains(result.out, "missing track.flac"));
    CHECK(contains(result.err, "library verification failed"));
  }

  TEST_CASE("CLI - lib verify reports moved files without failing")
  {
    auto const fixture = CliFixture{};
    auto const originalPath = fixture.root() / "track.flac";
    auto const movedPath = fixture.root() / "renamed.flac";
    fixture.copyAudio("basic_metadata.flac", originalPath.filename().string());

    fixture.initializeAndScan();

    fs::rename(originalPath, movedPath);

    auto const result = fixture.run({"lib", "verify"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "moved renamed.flac"));
  }

  TEST_CASE("CLI - lib verify lists accompanying CUE warnings without failing or replacing classifications")
  {
    auto const fixture = CliFixture{};
    auto const path = fixture.root() / "track.flac";
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    fixture.initializeAndScan();
    auto const healthy = fixture.run({"lib", "verify"});
    REQUIRE(healthy.status == 0);
    CHECK(healthy.out == "ok\n");
    writeCueSheet(fixture.root() / "track.cue");

    auto const unchanged = fixture.run({"lib", "verify"});
    CHECK(unchanged.status == 0);
    CHECK(contains(unchanged.out, "unchanged track.flac Imported as a whole file"));
    CHECK(unchanged.err.empty());
    auto const structured = fixture.run({"-O", "json", "lib", "verify"});
    CHECK(structured.status == 0);
    auto tree = parseYaml(structured.out);
    CHECK(yaml::scalarView(tree.rootref()["ok"]) == "true");
    auto const issues = tree.rootref()["issues"];
    REQUIRE(issues.num_children() == 1);
    CHECK(yaml::scalarView(issues[0]["type"]) == "unchanged");
    CHECK(yaml::scalarView(issues[0]["uri"]) == "track.flac");
    CHECK(contains(yaml::scalarView(issues[0]["message"]), "Imported as a whole file"));

    fs::last_write_time(path, fs::last_write_time(path) + std::chrono::seconds{5});
    auto const changed = fixture.run({"lib", "verify"});
    CHECK(changed.status == 0);
    CHECK(contains(changed.out, "changed track.flac Imported as a whole file"));

    fs::rename(path, fixture.root() / "renamed.flac");
    fs::rename(fixture.root() / "track.cue", fixture.root() / "renamed.cue");
    auto const moved = fixture.run({"lib", "verify"});
    CHECK(moved.status == 0);
    CHECK(contains(moved.out, "moved renamed.flac Imported as a whole file"));
  }

  TEST_CASE("CLI - lib verify retains unchanged carrier diagnostics when its sheet is missing")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "image.flac");
    writeCueSheet(fixture.root() / "image.cue");
    fixture.initializeAndScan();
    auto const healthy = fixture.run({"lib", "verify"});
    REQUIRE(healthy.status == 0);
    CHECK(healthy.out == "ok\n");
    fs::remove(fixture.root() / "image.cue");

    auto const report = fixture.run({"-O", "yaml", "lib", "verify"});
    CHECK(report.status == 0);
    CHECK(report.err.empty());
    auto tree = parseYaml(report.out);
    CHECK(yaml::scalarView(tree.rootref()["ok"]) == "true");
    auto const issues = tree.rootref()["issues"];
    REQUIRE(issues.num_children() == 1);
    CHECK(yaml::scalarView(issues[0]["type"]) == "unchanged");
    CHECK(yaml::scalarView(issues[0]["uri"]) == "image.flac");
    CHECK(contains(yaml::scalarView(issues[0]["message"]), "No sheet divides this file"));
    auto const shown = fixture.run({"track", "show"});
    REQUIRE(shown.status == 0);
    CHECK(contains(shown.out, "CUE Track Number: 3"));
    CHECK(contains(shown.out, "CUE Track Number: 9"));
  }

  TEST_CASE("CLI - lib relink exposes fingerprinted malformed-sheet destinations and preserves explicit identity")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "first.flac");
    fixture.copyAudio("basic_metadata.flac", "second.flac");
    fixture.initializeAndScan();
    auto const original = fixture.run({"-O", "yaml", "track", "show"});
    REQUIRE(original.status == 0);
    auto originalTree = parseYaml(original.out);
    auto originalId = std::string{};

    for (auto const track : originalTree.rootref()["tracks"].children())
    {
      if (yaml::scalarView(track["uri"]) == "first.flac")
      {
        originalId = yaml::scalarView(track["id"]);
        break;
      }
    }

    REQUIRE_FALSE(originalId.empty());
    fs::rename(fixture.root() / "first.flac", fixture.root() / "moved-first.flac");
    fs::rename(fixture.root() / "second.flac", fixture.root() / "moved-second.flac");
    writeCueSheet(fixture.root() / "moved-first.cue", true);
    writeCueSheet(fixture.root() / "orphan.cue");
    writeCueSheet(fixture.root() / "broken.cue");

    {
      auto broken = std::ofstream{fixture.root() / "broken.flac", std::ios::binary};
      broken << "not an audio file";
      REQUIRE(broken.good());
    }

    auto const listed = fixture.run({"lib", "relink"});
    REQUIRE(listed.status == 0);
    CHECK(contains(listed.out, "new moved-first.flac"));
    CHECK(contains(listed.out, "candidate first.flac -> moved-first.flac"));
    CHECK_FALSE(contains(listed.out, "new orphan.cue"));
    CHECK_FALSE(contains(listed.out, "new broken.flac"));
    auto const structured = fixture.run({"-O", "json", "lib", "relink"});
    REQUIRE(structured.status == 0);
    auto listingTree = parseYaml(structured.out);
    CHECK(listingTree.rootref()["newFiles"].num_children() == 2);
    CHECK(listingTree.rootref()["candidates"].num_children() == 4);
    checkDomainFailure(fixture.run({"lib", "relink", "--from", "first.flac", "--to", "broken.flac"}),
                       "new file is not unresolved: broken.flac");
    checkDomainFailure(fixture.run({"lib", "relink", "--from", "first.flac", "--to", "orphan.cue"}),
                       "new file is not unresolved: orphan.cue");

    auto const preview =
      fixture.run({"lib", "relink", "--dry-run", "--from", "first.flac", "--to", "moved-first.flac"});
    REQUIRE(preview.status == 0);
    CHECK(contains(preview.out, "relinked first.flac -> moved-first.flac (dry-run)"));
    auto const beforeApply = fixture.run({"-O", "yaml", "track", "show", originalId});
    REQUIRE(beforeApply.status == 0);
    auto beforeTree = parseYaml(beforeApply.out);
    REQUIRE(beforeTree.rootref()["tracks"].num_children() == 1);
    CHECK(yaml::scalarView(beforeTree.rootref()["tracks"][0]["id"]) == originalId);
    CHECK(yaml::scalarView(beforeTree.rootref()["tracks"][0]["uri"]) == "first.flac");

    auto const applied = fixture.run({"lib", "relink", "--from", "first.flac", "--to", "moved-first.flac"});
    // The move commits, and the malformed sheet beside the whole file is a warning, not a failure.
    CHECK(applied.status == 0);
    CHECK(contains(applied.err, "warning: moved-first.flac: "));
    CHECK_FALSE(contains(applied.err, "relink failed"));
    auto const afterApply = fixture.run({"-O", "yaml", "track", "show", originalId});
    REQUIRE(afterApply.status == 0);
    auto afterTree = parseYaml(afterApply.out);
    REQUIRE(afterTree.rootref()["tracks"].num_children() == 1);
    CHECK(yaml::scalarView(afterTree.rootref()["tracks"][0]["id"]) == originalId);
    CHECK(yaml::scalarView(afterTree.rootref()["tracks"][0]["uri"]) == "moved-first.flac");
  }

  TEST_CASE("CLI - lib relink applies an explicit two-member carrier when the sheet matches")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "first.flac");
    fixture.copyAudio("basic_metadata.flac", "second.flac");
    writeCueSheet(fixture.root() / "first.cue");
    fixture.initializeAndScan();

    auto const original = fixture.run({"-O", "yaml", "track", "show"});
    REQUIRE(original.status == 0);
    auto originalTree = parseYaml(original.out);
    auto memberIds = std::vector<std::string>{};

    for (auto const track : originalTree.rootref()["tracks"].children())
    {
      if (yaml::scalarView(track["uri"]) == "first.flac")
      {
        memberIds.emplace_back(yaml::scalarView(track["id"]));
      }
    }

    REQUIRE(memberIds.size() == 2);
    REQUIRE(memberIds[0] != memberIds[1]);

    // Two missing copies of the same audio leave the move ambiguous, so only
    // the explicit source may be selected. The destination sheet is the stored one.
    fs::remove(fixture.root() / "second.flac");
    fs::rename(fixture.root() / "first.flac", fixture.root() / "moved-first.flac");
    fs::rename(fixture.root() / "first.cue", fixture.root() / "moved-first.cue");

    auto const applied = fixture.run({"lib", "relink", "--from", "first.flac", "--to", "moved-first.flac"});
    REQUIRE(applied.status == 0);
    CHECK(applied.err.empty());
    CHECK(contains(applied.out, "relinked first.flac -> moved-first.flac"));

    auto const after = fixture.run({"-O", "yaml", "track", "show"});
    REQUIRE(after.status == 0);
    auto afterTree = parseYaml(after.out);
    auto preserved = std::vector<std::string>{};

    for (auto const track : afterTree.rootref()["tracks"].children())
    {
      auto const id = std::string{yaml::scalarView(track["id"])};

      if (id != memberIds[0] && id != memberIds[1])
      {
        continue;
      }

      preserved.push_back(id);
      CHECK(yaml::scalarView(track["uri"]) == "moved-first.flac");
    }

    REQUIRE(preserved.size() == 2);
    CHECK(preserved[0] != preserved[1]);
  }

  TEST_CASE("CLI - lib relink lists, previews, and applies explicit moved-file bindings")
  {
    auto const fixture = CliFixture{};
    auto const firstPath = fixture.root() / "first.flac";
    auto const secondPath = fixture.root() / "second.flac";
    auto const movedFirstPath = fixture.root() / "moved-first.flac";
    auto const movedSecondPath = fixture.root() / "moved-second.flac";
    fixture.copyAudio("basic_metadata.flac", firstPath.filename().string());
    fixture.copyAudio("basic_metadata.flac", secondPath.filename().string());

    fixture.initializeAndScan();

    fs::rename(firstPath, movedFirstPath);
    fs::rename(secondPath, movedSecondPath);

    auto result = fixture.run({"lib", "relink"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "missing first.flac"));
    CHECK(contains(result.out, "new moved-first.flac"));
    CHECK(contains(result.out, "candidate first.flac -> moved-first.flac"));

    auto const from = utility::pathToUtf8(firstPath);
    auto const to = utility::pathToUtf8(movedFirstPath);
    auto const outside = ao::test::TempDir{};
    auto const outsidePath = utility::pathToUtf8(outside.path() / movedFirstPath.filename());
    checkDomainFailure(
      fixture.run({"lib", "relink", "--dry-run", "--from", from, "--to", outsidePath}), "outside music root");

    result = fixture.run({"lib", "relink", "--dry-run", "--from", from, "--to", to});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "relinked first.flac -> moved-first.flac (dry-run)"));

    result = fixture.run({"-O", "json", "track", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, R"("uri": "first.flac")"));
    CHECK_FALSE(contains(result.out, R"("uri": "moved-first.flac")"));

    result = fixture.run({"lib", "relink", "--from", "first.flac", "--to", "moved-first.flac"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "relinked first.flac -> moved-first.flac"));

    result = fixture.run({"-O", "json", "track", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, R"("uri": "moved-first.flac")"));
  }

  TEST_CASE("CLI - lib relink explains how to recover a moved file with pending audio identity")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "original.flac");
    fixture.copyAudio("hires.flac", "other.flac");
    fixture.initialize();
    REQUIRE(fixture.run({"scan", "--defer-fingerprint"}).status == 0);
    auto const initial = fixture.run({"-O", "yaml", "track", "show"});
    REQUIRE(initial.status == 0);
    auto const initialTree = parseYaml(initial.out);
    auto originalUris = std::map<std::string_view, std::string_view>{};

    for (auto const track : initialTree.rootref()["tracks"].children())
    {
      auto const id = yaml::scalarView(track["id"]);
      auto const uri = yaml::scalarView(track["uri"]);
      originalUris.emplace(id, uri);
      REQUIRE(fixture.run({"track", "update", id, "--title", uri}).status == 0);
    }

    REQUIRE(originalUris.size() == 2);
    auto const& root = fixture.root();
    auto const markedMissing = GENERATE(false, true);
    fs::rename(root / "original.flac", root / "original.tmp");
    fs::rename(root / "other.flac", root / "other.tmp");

    if (markedMissing)
    {
      REQUIRE(fixture.run({"scan"}).status == 0);
      auto const manifest = fixture.run({"lib", "dump", "--manifest"});
      REQUIRE(manifest.status == 0);
      REQUIRE(countOccurrences(manifest.out, "Status: Missing") == 2);
    }

    fs::rename(root / "original.tmp", root / "moved-original.flac");
    fs::rename(root / "other.tmp", root / "moved-other.flac");

    auto const result = fixture.run({"lib", "relink", "--from", "original.flac", "--to", "moved-original.flac"});
    checkDomainFailure(result, "missing manifest row has no audio signature: original.flac");
    CHECK(contains(result.err, "Confirm the original audio independently"));
    CHECK(contains(result.err, "original path under the same music root"));
    CHECK(contains(result.err, "Scan only if"));
    CHECK(contains(result.err, "restore all pending moves"));
    CHECK(contains(result.err, "other moved files outside the root"));
    CHECK(contains(result.err, "Stop on unexpected new/missing pairs"));
    CHECK(contains(result.err, "`aobus scan`"));
    CHECK(result.err.find("aobus scan --dry-run") < result.err.find("`aobus scan`"));
    CHECK(contains(result.err, "aobus lib fingerprint --pending"));
    CHECK(contains(result.err, "--verify"));

    fs::rename(root / "moved-original.flac", root / "original.flac");
    auto const partial = fixture.run({"scan", "--dry-run"});
    REQUIRE(partial.status == 0);
    CHECK(contains(partial.out, "new moved-other.flac"));
    CHECK(contains(partial.out, "missing other.flac"));
    fs::rename(root / "moved-other.flac", root / "other.flac");

    if (markedMissing)
    {
      auto const restored = fixture.run({"-O", "yaml", "scan", "--dry-run"});
      REQUIRE(restored.status == 0);
      auto const restoredTree = parseYaml(restored.out);
      REQUIRE(yaml::scalarView(restoredTree.rootref()["new"]) == "0");
      REQUIRE(fixture.run({"scan"}).status == 0);
    }

    REQUIRE(fixture.run({"lib", "fingerprint", "--pending"}).status == 0);
    fs::rename(root / "original.flac", root / "moved-original.flac");
    fs::rename(root / "other.flac", root / "moved-other.flac");
    auto const preview = fixture.run({"scan", "--dry-run"});
    REQUIRE(preview.status == 0);
    CHECK(contains(preview.out, "moved original.flac -> moved-original.flac"));
    CHECK(contains(preview.out, "moved other.flac -> moved-other.flac"));
    REQUIRE(fixture.run({"scan"}).status == 0);
    auto const reopened = fixture.run({"-O", "yaml", "track", "show"});
    REQUIRE(reopened.status == 0);
    auto const reopenedTree = parseYaml(reopened.out);
    auto const tracks = reopenedTree.rootref()["tracks"];
    REQUIRE(tracks.num_children() == 2);

    for (auto const track : tracks.children())
    {
      auto const originalUri = originalUris.at(yaml::scalarView(track["id"]));
      CHECK(yaml::scalarView(track["uri"]) == std::format("moved-{}", originalUri));
      CHECK(yaml::scalarView(track["title"]) == originalUri);
    }
  }

  TEST_CASE("CLI - lib relink rejects an already imported destination before suggesting fingerprint recovery")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "original.flac");
    fixture.initialize();
    REQUIRE(fixture.run({"scan", "--defer-fingerprint"}).status == 0);
    fs::rename(fixture.root() / "original.flac", fixture.root() / "moved.flac");
    REQUIRE(fixture.run({"scan"}).status == 0);
    auto const manifest = fixture.run({"lib", "dump", "--manifest"});
    REQUIRE(manifest.status == 0);
    REQUIRE(contains(manifest.out, "URI: moved.flac"));

    auto const result = fixture.run({"lib", "relink", "--from", "original.flac", "--to", "moved.flac"});
    checkDomainFailure(result, "relink destination already belongs to another manifest entry: moved.flac");
    CHECK_FALSE(contains(result.err, "restore all pending moves"));
    CHECK_FALSE(contains(result.err, "fingerprint --pending"));
  }

  TEST_CASE("CLI - lib relink rejects incomplete pairs and invalid relative URIs before library access")
  {
    auto const fixture = CliFixture{};

    for (auto const* option : {"--from", "--to"})
    {
      CAPTURE(option);
      auto const result = fixture.run({"lib", "relink", option, "missing.flac"});
      checkDomainFailure(result, "lib relink requires both --from and --to");
    }

    auto const absolute = utility::pathToUtf8(fixture.root() / "track.flac");
    checkDomainFailure(
      fixture.run({"lib", "relink", "--from", "../old.flac", "--to", "new.flac"}), "invalid library URI '../old.flac'");
    checkDomainFailure(fixture.run({"lib", "relink", "--from", absolute, "--to", "../new.flac", "--dry-run"}),
                       "invalid library URI '../new.flac'");
    CHECK(fs::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - doubled brackets in fingerprint and relink URIs select the literal manifest row")
  {
    auto const fixture = CliFixture{};
    fixture.addTrack(library::test::makeEmptyTrackSpec("[[aabb]]"));
    checkDomainFailure(fixture.run({"lib", "fingerprint", "--verify", "[[aabb]]"}), "with a recorded mtime");
    checkDomainFailure(
      fixture.run({"lib", "relink", "--from", "[[aabb]]", "--to=[[ccdd]]"}), "new file is not unresolved: [[ccdd]]");
  }

  TEST_CASE("CLI - lib relink rejects invalid bindings")
  {
    {
      auto const fixture = CliFixture{};
      fixture.copyAudio("basic_metadata.flac", "track.flac");

      fixture.initializeAndScan();

      auto const result = fixture.run({"lib", "relink", "--from", "track.flac", "--to", "track.flac"});
      checkDomainFailure(result, "missing manifest row is not unresolved: track.flac");
    }

    {
      auto const fixture = CliFixture{};
      auto const missingPath = fixture.root() / "missing.flac";
      auto const mismatchPath = fixture.root() / "mismatch.flac";
      fixture.copyAudio("basic_metadata.flac", missingPath.filename().string());

      fixture.initializeAndScan();

      fs::remove(missingPath);
      fixture.copyAudio("hires.flac", mismatchPath.filename().string());

      auto const result = fixture.run({"lib", "relink", "--from", "missing.flac", "--to", "mismatch.flac"});
      checkDomainFailure(result, "audio identity mismatch: missing.flac -> mismatch.flac");
    }
  }

  TEST_CASE("CLI - lib resource list and export read a cover by digest")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("with_cover.flac", "cover.flac");

    fixture.initializeAndScan();

    auto result = fixture.run({"-O", "yaml", "lib", "resource", "list"});
    REQUIRE(result.status == 0);
    auto const listing = parseYaml(result.out);
    REQUIRE(listing.rootref()["resources"].num_children() == 1);
    auto const idText = std::string{yaml::scalarView(listing.rootref()["resources"][0]["id"])};
    auto const sizeText = std::string{yaml::scalarView(listing.rootref()["resources"][0]["size"])};

    result = fixture.run({"lib", "resource", "list"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, idText));
    CHECK(contains(result.out, sizeText));

#ifdef _WIN32
    auto const invalid = (fixture.root() / "bad|name").string();
    auto const coverCache = rt::coverCacheDirectory(fixture.cacheDirectory());
    REQUIRE_FALSE(fs::exists(coverCache));
    checkDomainFailure(
      fixture.run({"lib", "resource", "export", idText, "-o", invalid}), "failed to open resource output:");
    CHECK_FALSE(fs::exists(coverCache));
    checkDomainFailure(
      fixture.run({"lib", "resource", "export", "999999", "-o", invalid}), "failed to open resource output:");
#endif

    // The row holds no bytes, so export reads them from the file that references
    // the resource.
    auto const outputPath = fixture.root() / "cover.bin";
    result = fixture.run({"lib", "resource", "export", idText, "--output-file", outputPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "exported resource:"));

    auto in = std::ifstream{outputPath, std::ios::binary};
    REQUIRE(in);
    auto const exported = std::vector<char>{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
    CHECK(std::to_string(exported.size()) == sizeText);

    // Those bytes are the resource because they hash to the digest the row
    // names, which the dump prints.
    auto const digest = utility::computeSha256(std::as_bytes(std::span<char const>{exported}));
    result = fixture.run({"lib", "dump", "--resources"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, utility::sha256Hex(digest)));

    // What the verified read returned it also installed, under the cache root this
    // invocation was given. Reading it back through the cache is how the test
    // states which directory that is: an entry in the machine's own cache would
    // both survive the fixture and evict a user's covers to hold its budget.
    auto const cache = rt::ResourceByteDiskCache{rt::ResourceByteDiskCache::Config{
      .directory = rt::coverCacheDirectory(fixture.cacheDirectory()),
      .maximumEntryBytes = exported.size(),
    }};
    auto const optCached = cache.read(digest);
    REQUIRE(optCached);
    CHECK(optCached->size() == exported.size());

    checkDomainFailure(
      fixture.run({"lib", "resource", "export", "999999", "--output-file", (fixture.root() / "missing.bin").string()}),
      "resource not found: 999999");

    // The bytes are installed through the same replacement the library export
    // uses, so a destination directory the user did not create stays an error
    // rather than becoming a tree the command invented.
    auto const missingDirectory = fixture.root() / "missing";
    checkDomainFailure(
      fixture.run({"lib", "resource", "export", idText, "--output-file", (missingDirectory / "cover.bin").string()}),
      "failed to open resource output:");
    CHECK_FALSE(fs::exists(missingDirectory));
  }

  TEST_CASE("CLI - YAML and cover exports refuse the open database and scanned audio without a success receipt")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("with_cover.flac", "song.FlAc");
    fixture.initializeAndScan();
    auto const listing = fixture.run({"-Ojson", "lib", "resource", "list"});
    REQUIRE(listing.status == 0);
    auto const data = rt::LibraryPaths{fixture.root()}.databasePath() / "data.mdb";
    auto const song = fixture.root() / "song.FlAc";
    auto const dataBefore = ao::test::readFile(data);
    auto const songBefore = ao::test::readFile(song);
    REQUIRE_FALSE(dataBefore.empty());
    REQUIRE_FALSE(songBefore.empty());
    auto const targets = std::array{
      std::pair{data, "open library file"},
      std::pair{song, "must not use an audio extension"},
      std::pair{fixture.root() / "missing-parent" / "song.FlAc", "Export directory does not exist"},
    };

    SECTION("YAML")
    {
      for (auto const& [target, diagnostic] : targets)
      {
        CAPTURE(target);
        checkDomainFailure(fixture.run({"-Ojson", "lib", "export", target.string()}), diagnostic);
      }
    }

    SECTION("cover")
    {
      auto const tree = parseYaml(listing.out);
      REQUIRE(tree.rootref()["resources"].num_children() == 1);
      auto const resource = tree.rootref()["resources"][0];
      auto const id = yaml::scalarView(resource["id"]);
      auto const coverCache = rt::coverCacheDirectory(fixture.cacheDirectory());
      REQUIRE_FALSE(fs::exists(coverCache));

      for (auto const& [target, diagnostic] : targets)
      {
        CAPTURE(target);
        checkDomainFailure(fixture.run({"-Ojson", "lib", "resource", "export", id, "-o", target.string()}), diagnostic);
        REQUIRE_FALSE(fs::exists(coverCache));
      }

      auto const other = fixture.root() / "data.mdb";
      std::ofstream{other} << "old cover";
      REQUIRE(ao::test::readFile(other) == "old cover");
      REQUIRE(fixture.run({"lib", "resource", "export", id, "-o", other.string()}).status == 0);
      CHECK(std::to_string(fs::file_size(other)) == yaml::scalarView(resource["size"]));
      CHECK(fs::is_directory(coverCache));
    }

    CHECK((ao::test::readFile(data) == dataBefore));
    CHECK((ao::test::readFile(song) == songBefore));
    auto const reopened = fixture.run({"-Ojson", "lib", "resource", "list"});
    REQUIRE(reopened.status == 0);
    CHECK(reopened.out == listing.out);
  }

  TEST_CASE("CLI - lib resource export reports absence when no source holds the content")
  {
    auto const fixture = CliFixture{};
    auto const orphanBytes = std::array{std::byte{0x10}, std::byte{0x20}, std::byte{0x30}, std::byte{0x40}};
    auto const resourceId = fixture.addResource(orphanBytes);

    // The row exists and describes four bytes, but nothing references it, so no
    // file can reproduce them. The fixture's own cache root is what makes that
    // absence this test's to arrange: against the machine's cache, an entry left
    // by anything else would answer for these bytes.
    auto const result = fixture.run({"lib", "resource", "list"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, std::to_string(resourceId.raw())));

    auto const outputPath = fixture.root() / "orphan.bin";
    checkDomainFailure(
      fixture.run(
        {"lib", "resource", "export", std::to_string(resourceId.raw()), "--output-file", outputPath.string()}),
      std::format("resource not available: {}", resourceId.raw()));
    CHECK_FALSE(fs::exists(outputPath));
  }

  TEST_CASE("CLI - lib export reserves --output for the global format option")
  {
    auto const source = CliFixture{};
    source.initialize();

    // --output-file names the destination; the short form keeps that meaning.
    auto const exportPath = source.root() / "library.yaml";
    auto result = source.run({"lib", "export", "--output-file", exportPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(fs::exists(exportPath));

    auto const shortPath = source.root() / "short.yaml";
    result = source.run({"lib", "export", "-o", shortPath.string()});
    REQUIRE(result.status == 0);
    CHECK(fs::exists(shortPath));

    // --output reaches the global format option and never names a file.
    result = source.run({"lib", "export", exportPath.string(), "--output", "json"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    requireJsonLineParses(result.out);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["action"]) == "export");
    CHECK(yaml::scalarView(tree.rootref()["path"]) == exportPath.string());
    CHECK_FALSE(fs::exists(source.root() / "json"));
  }

  TEST_CASE("CLI - lib resource export reserves --output for the global format option")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("with_cover.flac", "cover.flac");
    fixture.initializeAndScan();

    auto result = fixture.run({"-O", "yaml", "lib", "resource", "list"});
    REQUIRE(result.status == 0);
    auto const listing = parseYaml(result.out);
    REQUIRE(listing.rootref()["resources"].num_children() == 1);
    auto const idText = std::string{yaml::scalarView(listing.rootref()["resources"][0]["id"])};

    auto const outputPath = fixture.root() / "cover.bin";
    result = fixture.run({"lib", "resource", "export", idText, "--output-file", outputPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "exported resource:"));
    CHECK(fs::exists(outputPath));

    // The short form -o keeps the destination meaning.
    auto const shortPath = fixture.root() / "short.bin";
    result = fixture.run({"lib", "resource", "export", idText, "-o", shortPath.string()});
    REQUIRE(result.status == 0);
    CHECK(fs::exists(shortPath));

    // --output selects the report format; --output-file stays the destination.
    auto const againPath = fixture.root() / "again.bin";
    result =
      fixture.run({"lib", "resource", "export", idText, "--output-file", againPath.string(), "--output", "json"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    requireJsonLineParses(result.out);
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["id"]) == idText);
    CHECK(yaml::scalarView(tree.rootref()["output"]) == againPath.string());
    CHECK(fs::exists(againPath));
    CHECK_FALSE(fs::exists(fixture.root() / "json"));
  }

  TEST_CASE("CLI - lib export and import round-trip library data")
  {
    auto const source = CliFixture{};
    source.copyAudio("basic_metadata.flac", "track.flac");

    source.initializeAndScan();

    auto const exportPath = source.root() / "library.yaml";
    auto result = source.run({"lib", "export", exportPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(fs::exists(exportPath));

    auto const target = CliFixture{};
    target.initialize();
    result = target.run({"-O", "json", "lib", "import", "--dry-run", "--mode", "restore", exportPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["action"]) == "import");
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["payloadVersion"]) == "1");
    CHECK(yaml::scalarView(tree.rootref()["payloadMode"]) == "full");
    CHECK(yaml::scalarView(tree.rootref()["targetScope"]) == "library");
    CHECK(yaml::scalarView(tree.rootref()["tracksCreated"]) == "1");
    CHECK(yaml::scalarView(tree.rootref()["invalidFiltersKept"]) == "0");

    result = target.run({"lib", "import", "--dry-run", "--mode", "restore", exportPath.string()});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Payload: YAML v1, mode 'full', target scope 'library'."));
    CHECK(contains(
      result.out, "Changes: tracks +1/~0/-0, lists +0/-0, dangling references ignored 0, invalid filters kept 0."));

    result = target.run({"track", "show"});
    REQUIRE(result.status == 0);
    CHECK(result.out.empty());

    checkDomainFailure(target.run({"lib", "import", "--mode", "restore", exportPath.string()}),
                       "restore requires --confirm-destructive-restore");

    result = target.run(
      {"-O", "json", "lib", "import", "--mode", "restore", "--confirm-destructive-restore", exportPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "false");

    result = target.run({"track", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Test Title"));
  }

#ifndef _WIN32
  TEST_CASE("CLI - a non-UTF-8 URI stops structured output before the invalid record")
  {
    auto const fixture = CliFixture{};
    fixture.addTrack(library::test::TrackSpec{.uri = "first.flac"});
    fixture.addTrack(library::test::TrackSpec{.uri = "bad-\xff.flac"});
    fixture.addTrack(library::test::TrackSpec{.uri = "last.flac"});
    checkDomainFailure(fixture.run({"-Oyaml", "track", "show"}), R"(bad-\x{ff}.flac)");
    auto const lines = fixture.run({"-Ojson", "track", "show"});
    CHECK(lines.status == 1);
    CHECK(contains(lines.err, "UTF-8"));
    CHECK_FALSE(contains(lines.err, "failed to write stdout"));

    auto const first = fixture.run({"-Ojson", "track", "show", "1"});
    REQUIRE(first.status == 0);
    REQUIRE_FALSE(first.out.empty());
    CHECK(lines.out == first.out);

    for (auto const* format : {"-Ojson", "-Oyaml"})
    {
      CAPTURE(format);
      auto const result = fixture.run({format, "lib", "verify"});
      checkDomainFailure(result, "library verification failed");
      CHECK(contains(result.err, R"(bad-\x{ff}.flac)"));
    }
  }
#endif

  TEST_CASE("CLI - control characters survive structured output and full library restore")
  {
    auto const source = CliFixture{};
    source.copyAudio("basic_metadata.flac", "track.flac");
    source.initializeAndScan();
    constexpr auto kControls = std::string_view{"\x01\x02\x03\x1b"};
    auto const edit = source.run({
      "-Ojson",
      "track",
      "update",
      "1",
      "--title",
      "a\x01z",
      "--add-tag",
      "tag\x1b",
      "--set",
      "key\x02=value\x03",
      "--set",
      "true=007",
    });
    REQUIRE(edit.status == 0);
    CHECK(edit.out.find_first_of(kControls) == std::string::npos);
    auto const receipt = parseYaml(edit.out);
    auto newValues = std::map<std::string_view, std::string_view>{};

    for (auto const field : receipt.rootref()["changes"][0]["fields"].children())
    {
      newValues.emplace(yaml::scalarView(field["field"]), yaml::scalarView(field["newValue"]));
    }

    CHECK(newValues.at("title") == "a\x01z");
    CHECK(newValues.at("custom.key\x02") == "value\x03");
    CHECK(newValues.at("custom.true") == "007");
    CHECK(yaml::scalarView(receipt.rootref()["tagChanges"][0]["addedTags"][0]) == "tag\x1b");

    auto const path = source.root() / "full.yaml";
    REQUIRE(source.run({"lib", "export", path.string()}).status == 0);
    auto const backup = ao::test::readFile(path);
    CHECK(backup.find_first_of(kControls) == std::string::npos);
    auto const exported = parseYaml(backup);
    auto const custom = exported.rootref()["library"]["tracks"][0]["custom"]["true"];
    REQUIRE(custom.readable());
    CHECK(custom.is_key_quoted());
    CHECK(custom.is_val_quoted());

    auto const target = CliFixture{};
    target.initialize();
    REQUIRE(target.run({"lib", "import", "--mode", "restore", "--confirm-destructive-restore", path.string()}).status ==
            0);

    for (std::string_view const format : {"json", "yaml"})
    {
      CAPTURE(format);
      auto const result = target.run({"-O", format, "track", "show"});
      REQUIRE(result.status == 0);
      CHECK(result.out.find_first_of(kControls) == std::string::npos);
      auto const tree = parseYaml(result.out);
      auto const track = format == "json" ? tree.rootref() : tree.rootref()["tracks"][0];
      CHECK(yaml::scalarView(track["title"]) == "a\x01z");
      CHECK(yaml::scalarView(track["tags"][0]) == "tag\x1b");
      CHECK(yaml::scalarView(track["custom"]["key\x02"]) == "value\x03");
      auto const entry = track["custom"]["true"];
      CHECK(yaml::scalarView(entry) == "007");
      CHECK(entry.is_key_quoted());
      CHECK(entry.is_val_quoted());
    }
  }

  TEST_CASE("CLI - malformed restore confirmation does not replace the target lists")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    REQUIRE(fixture.run({"list", "create", "--name", "Exported list"}).status == 0);
    auto const exportPath = (fixture.root() / "lists.yaml").string();
    REQUIRE(fixture.run({"lib", "export", exportPath, "--mode", "list-only"}).status == 0);
    REQUIRE(fixture.run({"list", "create", "--name", "Target only"}).status == 0);

    for (auto const* spelling : {
           "--confirm-destructive-restore=",
           "--confirm-destructive-restore={}",
           "--lib.import.confirm-destructive-restore=",
           "-h-confirm-destructive-restore={}",
         })
    {
      CAPTURE(spelling);
      auto const result = fixture.run({"lib", "import", exportPath, "--mode", "restore", spelling});
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
      CHECK(result.out.empty());
    }

    auto result = fixture.run({
      "lib",
      "import",
      exportPath,
      "--mode",
      "restore",
      "--confirm-destructive-restore",
      "-h-lib.import.confirm-destructive-restore=true",
    });
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "OPTIONS:"));

    result = fixture.run({"list", "show"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Target only"));

    result = fixture.run({"lib", "import", exportPath, "--mode", "restore", "--confirm-destructive-restore=true"});
    REQUIRE(result.status == 0);
    result = fixture.run({"list", "show"});
    REQUIRE(result.status == 0);
    CHECK_FALSE(contains(result.out, "Target only"));
    CHECK(contains(result.out, "Exported list"));
  }

  TEST_CASE("CLI - lib export --mode delta writes an authored title clear as a map")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    fixture.initializeAndScan();
    REQUIRE(fixture.run({"track", "update", "1", "--title", ""}).status == 0);

    auto const exportPath = fixture.root() / "library.yaml";
    auto const result = fixture.run({"lib", "export", exportPath.string(), "--mode", "delta"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());

    auto const document = parseYaml(ao::test::readFile(exportPath));
    auto const root = document.rootref();
    REQUIRE(root.has_child("library"));
    REQUIRE(root["library"].has_child("tracks"));
    auto const tracks = root["library"]["tracks"];
    REQUIRE(tracks.is_seq());
    REQUIRE(tracks.num_children() == 1);
    auto const title = yaml::findChild(tracks[0], "title");
    REQUIRE(title.readable());
    REQUIRE(title.is_map());
    REQUIRE(title.num_children() == 1);
    auto const action = title.first_child();
    CHECK(yaml::keyView(action) == "clear");
    CHECK(yaml::scalarView(action) == "true");
  }

  TEST_CASE("CLI - lib export --mode list-only carries the hyphenated mode token through import")
  {
    auto const source = CliFixture{};
    source.copyAudio("basic_metadata.flac", "track.flac");
    source.initializeAndScan();
    REQUIRE(source.run({"list", "create", "--name", "Saved"}).status == 0);

    auto const exportPath = source.root() / "lists.yaml";
    // The camel-case token is not an alias for the YAML token.
    checkDomainFailure(source.run({"lib", "export", exportPath.string(), "--mode", "listOnly"}),
                       "invalid export mode 'listOnly'. Valid modes are: delta, metadata, full, list-only.");
    CHECK_FALSE(fs::exists(exportPath));

    auto result = source.run({"lib", "export", exportPath.string(), "--mode", "list-only"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    auto const document = parseYaml(ao::test::readFile(exportPath));
    CHECK(yaml::scalarView(document.rootref()["export-mode"]) == "list-only");

    auto const target = CliFixture{};
    target.initialize();
    result = target.run({"-O", "json", "lib", "import", "--dry-run", exportPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    auto const tree = parseYaml(result.out);
    // The report's mode value follows the YAML token; its own keys stay camel case.
    CHECK(yaml::scalarView(tree.rootref()["payloadMode"]) == "list-only");
    CHECK(yaml::scalarView(tree.rootref()["listsCreated"]) == "1");
    CHECK_FALSE(yaml::findChild(tree.rootref(), "payload-mode").readable());

    result = target.run({"lib", "import", "--dry-run", exportPath.string()});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Payload: YAML v1, mode 'list-only'"));
  }

  TEST_CASE("CLI - lib import counts kept invalid List filters in every output and phase")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    auto const documentPath = fixture.root() / "invalid-filter.yaml";
    {
      auto document = std::ofstream{documentPath};
      document << R"yaml(version: 1
export-mode: list-only
library:
  lists:
    - id: 1
      name: Invalid
      filter: "("
    - id: 2
      name: Valid
      filter: '$genre = "Rock"'
)yaml";
    }

    auto result = fixture.run({"-O", "json", "lib", "import", "--dry-run", documentPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    auto tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "true");
    CHECK(yaml::scalarView(tree.rootref()["listsCreated"]) == "2");
    CHECK(yaml::scalarView(tree.rootref()["invalidFiltersKept"]) == "1");

    result = fixture.run({"lib", "import", "--dry-run", documentPath.string()});
    REQUIRE(result.status == 0);
    CHECK(contains(
      result.out, "Changes: tracks +0/~0/-0, lists +2/-0, dangling references ignored 0, invalid filters kept 1."));

    result = fixture.run({"-O", "json", "lib", "import", documentPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    tree = parseYaml(result.out);
    CHECK(yaml::scalarView(tree.rootref()["dryRun"]) == "false");
    CHECK(yaml::scalarView(tree.rootref()["invalidFiltersKept"]) == "1");

    result =
      fixture.run({"lib", "import", "--mode", "restore", "--confirm-destructive-restore", documentPath.string()});
    REQUIRE(result.status == 0);
    CHECK(contains(
      result.out, "Changes: tracks +0/~0/-0, lists +2/-2, dangling references ignored 0, invalid filters kept 1."));
  }

  TEST_CASE("CLI - lib import defaults to merge and preserves absent target tracks")
  {
    auto const source = CliFixture{};
    source.copyAudio("basic_metadata.flac", "imported.flac");
    source.initializeAndScan();

    auto const exportPath = source.root() / "library.yaml";
    REQUIRE(source.run({"lib", "export", exportPath.string()}).status == 0);

    auto const target = CliFixture{};
    target.copyAudio("hires.flac", "kept.flac");
    target.initializeAndScan();

    auto result = target.run({"lib", "import", exportPath.string()});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());

    result = target.run({"lib", "stats"});
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "tracks: 2"));
  }

  TEST_CASE("CLI - scan relinks a curated track after merge while its file is missing")
  {
    auto const* const mode = GENERATE("metadata", "full", "delta");
    CAPTURE(mode);
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    fixture.initializeAndScan();

    auto const initial = fixture.run({"-O", "yaml", "track", "show"});
    REQUIRE(initial.status == 0);
    auto const initialTree = parseYaml(initial.out);
    auto const initialTracks = initialTree.rootref()["tracks"];
    REQUIRE(initialTracks.num_children() == 1);
    auto const trackId = std::string{yaml::scalarView(initialTracks[0]["id"])};
    REQUIRE_FALSE(trackId.empty());
    auto const curated =
      fixture.run({"track", "update", trackId, "--title", "Curated Title", "--album", "Merged Album"});
    REQUIRE(curated.status == 0);

    // Export from the same row so full carries matching file facts. The later tag exists only in the target.
    auto const documentPath = fixture.root() / "backup.yaml";
    REQUIRE(fixture.run({"lib", "export", documentPath.string(), "--mode", mode}).status == 0);
    REQUIRE(fixture.run({"track", "update", trackId, "--album", "Local Album", "--add-tag", "fav"}).status == 0);
    auto const local = fixture.run({"-O", "json", "track", "show", trackId});
    REQUIRE(local.status == 0);
    auto const localTree = parseYaml(local.out);
    REQUIRE(yaml::scalarView(localTree.rootref()["album"]) == "Local Album");

    REQUIRE(fs::remove(fixture.root() / "track.flac"));
    auto const missing = fixture.run({"-O", "yaml", "scan"});
    REQUIRE(missing.status == 0);
    auto const missingTree = parseYaml(missing.out);
    REQUIRE(yaml::scalarView(missingTree.rootref()["missing"]) == "1");

    auto const merged = fixture.run({"-O", "yaml", "lib", "import", "--mode", "merge", documentPath.string()});
    REQUIRE(merged.status == 0);
    auto const mergeTree = parseYaml(merged.out);
    CHECK(yaml::scalarView(mergeTree.rootref()["payloadMode"]) == mode);
    REQUIRE(yaml::scalarView(mergeTree.rootref()["tracksUpdated"]) == "1");

    auto const manifest = fixture.run({"-O", "yaml", "lib", "dump", "--manifest"});
    REQUIRE(manifest.status == 0);
    auto const manifestTree = parseYaml(manifest.out);
    auto const rows = manifestTree.rootref()["manifest"];
    REQUIRE(rows.num_children() == 1);
    CHECK(yaml::scalarView(rows[0]["status"]) == "Missing");

    fixture.copyAudio("basic_metadata.flac", "renamed.flac");
    auto const moved = fixture.run({"-O", "yaml", "scan"});
    REQUIRE(moved.status == 0);
    auto const movedTree = parseYaml(moved.out);
    CHECK(yaml::scalarView(movedTree.rootref()["moved"]) == "1");

    // A separate invocation reopens the library and reads every track.
    auto const reopened = fixture.run({"-O", "yaml", "track", "show"});
    REQUIRE(reopened.status == 0);
    auto const reopenedTree = parseYaml(reopened.out);
    auto const tracks = reopenedTree.rootref()["tracks"];
    REQUIRE(tracks.num_children() == 1);
    auto const track = tracks[0];
    CHECK(yaml::scalarView(track["id"]) == trackId);
    CHECK(yaml::scalarView(track["uri"]) == "renamed.flac");
    CHECK(yaml::scalarView(track["title"]) == "Curated Title");
    CHECK(yaml::scalarView(track["album"]) == "Merged Album");
    auto const tags = track["tags"];
    REQUIRE(tags.num_children() == 1);
    CHECK(yaml::scalarView(tags[0]) == "fav");
  }

  TEST_CASE("CLI - lib domain failures use stderr and exit non-zero")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();

    checkDomainFailure(fixture.run({"lib", "export", (fixture.root() / "export.yaml").string(), "--mode", "bad"}),
                       "invalid export mode");
    checkDomainFailure(
      fixture.run({"lib", "export", (fixture.root() / "missing" / "export.yaml").string()}), "export failed");
    checkDomainFailure(fixture.run({"lib", "import", (fixture.root() / "import.yaml").string(), "--mode", "bad"}),
                       "invalid import mode");
    checkDomainFailure(fixture.run({"lib", "import", (fixture.root() / "missing.yaml").string()}), "import failed");
  }
} // namespace ao::cli::test
