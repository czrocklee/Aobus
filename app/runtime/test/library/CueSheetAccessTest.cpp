// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "runtime/library/CueBinding.h"
#include "runtime/library/ScanApplyOperation.h"
#include "runtime/test/library/ScanApplyTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/FilesystemTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/AudioCodec.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/FileStatus.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibraryScan.h>
#include <ao/rt/library/ScanPlan.h>
#include <ao/utility/Hash128.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <istream>
#include <sstream>
#include <streambuf>
#include <string>
#include <string_view>
#include <utility>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace ao::rt::test
{
  namespace
  {
    constexpr std::size_t kMaximumCueBytes = 4'194'304;
    constexpr auto kSheet = "FILE ignored.wav WAVE\nTRACK 01 AUDIO\nTITLE First\nINDEX 01 00:00:00\n"
                            "TRACK 02 AUDIO\nTITLE Second\nINDEX 01 00:00:01\n";

    void writeCueSource(std::filesystem::path const& path, std::string_view text)
    {
      std::filesystem::create_directories(path.parent_path());
      auto output = std::ofstream{path, std::ios::binary | std::ios::trunc};
      output << text;
      REQUIRE(output.good());
    }

    struct CueAccessFixture final
    {
      ao::test::TempDir temp;
      std::filesystem::path root = temp.path() / "music";
      library::MusicLibrary library = library::test::makeTestMusicLibrary(root, temp.path() / "db");

      CueAccessFixture()
      {
        std::filesystem::create_directories(root);
        writeScanFlacMetadataFixture(root / "disc.flac", {"TITLE=Carrier", "CUESHEET=" + std::string{kSheet}}, 88200);
      }

      ScanPlan plan() const
      {
        auto res = LibraryScan{library}.buildPlan();
        REQUIRE(res);
        return std::move(*res);
      }

      void requireEmpty() const
      {
        auto const transaction = library.readTransaction();
        CHECK(library.tracks().reader(transaction).entryCount() == 0);
        auto const manifests = library.manifest().reader(transaction);
        CHECK(manifests.begin() == manifests.end());
        CHECK(library.libraryRevision(transaction) == 0);
      }
    };
  } // namespace

  TEST_CASE("readCueDirectory - rejected symlinks remain blocking and valid in-root symlinks bind")
  {
    auto const temp = ao::test::TempDir{};
    auto const root = temp.path() / "music";
    std::filesystem::create_directories(root);
    auto target = temp.path() / "outside.txt";
    bool isValid = false;
    bool isDangling = false;

    SECTION("external target")
    {
    }

    SECTION("unresolved target")
    {
      isDangling = true;
    }

    SECTION("valid target below root")
    {
      target = root / "sheets" / "inside.txt";
      isValid = true;
    }

    if (!isDangling)
    {
      writeCueSource(target, kSheet);
    }

    auto const alias = ao::test::SymlinkFixture{target, root / "disc.cue", ao::test::SymlinkType::File};
    auto sheetsRes = readCueDirectory(root, root);
    REQUIRE(sheetsRes);
    REQUIRE(sheetsRes->size() == 1);
    auto const& sheet = sheetsRes->front();
    CHECK(sheet.evidence.name == "disc.cue");
    CHECK(sheet.optSheet.has_value() == isValid);
    CHECK(sheet.evidence.cueDiagnostic ==
          (isValid ? ScanCueDiagnostic::None : ScanCueDiagnostic::SheetUnreadableOrMalformed));
    auto const embeddedSheets = std::array{std::string_view{kSheet}};
    auto const binding = bindCueSheet(cueEvidenceFor("disc.flac", *sheetsRes),
                                      CueMediaFacts{
                                        .codec = AudioCodec::Flac,
                                        .sampleRate = 44100,
                                        .optTotalFrames = 88200,
                                        .embeddedSheets = embeddedSheets,
                                      },
                                      *sheetsRes);
    CHECK(binding.state == (isValid ? CueBindingState::Bound : CueBindingState::Undetermined));
    CHECK(binding.layout.size() == (isValid ? 2 : 0));
    REQUIRE(binding.evidence.general.size() == 1);
    CHECK(binding.evidence.general.front().name == "disc.cue");

    if (!isValid)
    {
      CHECK_FALSE(sheet.evidence.errorMessage.empty());
      CHECK_FALSE(sheet.evidence.errorMessage.contains("UTF-8"));
      CHECK(sheet.evidence.digest == utility::Hash128{});
    }
  }

  TEST_CASE("readCueDirectory - an entry named like a sheet blocks binding whatever its type")
  {
    auto const temp = ao::test::TempDir{};
    auto const root = temp.path() / "music";
    std::filesystem::create_directories(root);

    SECTION("directory")
    {
      std::filesystem::create_directories(root / "disc.cue");
    }

#ifndef _WIN32
    SECTION("FIFO")
    {
      // A FIFO is never opened: a read would block until a writer appears.
      REQUIRE(::mkfifo((root / "disc.cue").c_str(), 0600) == 0);
    }
#endif

    auto sheetsRes = readCueDirectory(root, root);
    REQUIRE(sheetsRes);
    REQUIRE(sheetsRes->size() == 1);
    auto const& sheet = sheetsRes->front();
    CHECK(sheet.evidence.name == "disc.cue");
    CHECK_FALSE(sheet.optSheet);
    CHECK(sheet.evidence.cueDiagnostic == ScanCueDiagnostic::SheetUnreadableOrMalformed);
    CHECK(sheet.evidence.errorMessage.contains("not an accessible regular file"));
    // Dropping the candidate would expose the embedded sheet; it blocks it instead.
    auto const embeddedSheets = std::array{std::string_view{kSheet}};
    auto const binding = bindCueSheet(cueEvidenceFor("disc.flac", *sheetsRes),
                                      CueMediaFacts{
                                        .codec = AudioCodec::Flac,
                                        .sampleRate = 44100,
                                        .optTotalFrames = 88200,
                                        .embeddedSheets = embeddedSheets,
                                      },
                                      *sheetsRes);
    CHECK(binding.state == CueBindingState::Undetermined);
    CHECK(binding.layout.empty());
  }

  TEST_CASE("CUE access - a file symlink into an unlistable folder fails only that item")
  {
    auto fixture = CueAccessFixture{};
    auto const hidden = fixture.root / "hidden";
    std::filesystem::create_directories(hidden);
    std::filesystem::create_directories(fixture.root / "album");
    writeScanFlacMetadataFixture(hidden / "inner.flac", {"TITLE=Inner"}, 88200);
    auto const alias = ao::test::SymlinkFixture{
      hidden / "inner.flac", fixture.root / "album" / "link.flac", ao::test::SymlinkType::File};
    auto const access = ao::test::ScopedDirectoryAccessGuard{hidden, ao::test::DeniedDirectoryAccess::List};

    if (!access.isEffective())
    {
      SKIP("The current process can bypass directory access restrictions");
    }

    // The link's item takes its target's canonical URI and path. The planner
    // cannot prove that the unlistable target folder holds no sheet, so it
    // fails that one file instead of importing it whole or failing the plan.
    auto plan = fixture.plan();
    auto const link = std::ranges::find(plan.items(), std::string_view{"hidden/inner.flac"}, &ScanItem::uri);
    REQUIRE(link != plan.items().end());
    CHECK(link->classification == ScanClassification::Error);
    CHECK(link->errorMessage.contains("Cannot list CUE directory"));
    auto const disc = std::ranges::find(plan.items(), std::string_view{"disc.flac"}, &ScanItem::uri);
    REQUIRE(disc != plan.items().end());
    CHECK(disc->classification == ScanClassification::New);
    auto res = ScanApplyOperation{fixture.library, std::move(plan), {}, {}}.run();
    REQUIRE(res);
    CHECK(res->insertedIds.size() == 2);
    auto const transaction = fixture.library.readTransaction();
    CHECK_FALSE(fixture.library.manifest().reader(transaction).get("hidden/inner.flac"));
    CHECK(fixture.library.manifest().reader(transaction).get("disc.flac"));
  }

  TEST_CASE("CUE access - an unchanged file whose folder becomes unlistable is only reported")
  {
    auto fixture = CueAccessFixture{};
    auto const hidden = fixture.root / "hidden";
    std::filesystem::create_directories(hidden);
    std::filesystem::create_directories(fixture.root / "album");
    writeScanFlacMetadataFixture(hidden / "inner.flac", {"TITLE=Inner"}, 88200);
    auto const alias = ao::test::SymlinkFixture{
      hidden / "inner.flac", fixture.root / "album" / "link.flac", ao::test::SymlinkType::File};
    auto importedRes = ScanApplyOperation{fixture.library, fixture.plan(), {}, {}}.run();
    REQUIRE(importedRes);
    REQUIRE(importedRes->insertedIds.size() == 3);
    auto const access = ao::test::ScopedDirectoryAccessGuard{hidden, ao::test::DeniedDirectoryAccess::List};

    if (!access.isEffective())
    {
      SKIP("The current process can bypass directory access restrictions");
    }

    // The walk fails the folder itself. The file it reaches through the link
    // applies nothing, so unknown sheet state is reported on it, not failed.
    auto plan = fixture.plan();
    auto const folder = std::ranges::find(plan.items(), std::string_view{"hidden"}, &ScanItem::uri);
    REQUIRE(folder != plan.items().end());
    CHECK(folder->classification == ScanClassification::Error);
    auto const link = std::ranges::find(plan.items(), std::string_view{"hidden/inner.flac"}, &ScanItem::uri);
    REQUIRE(link != plan.items().end());
    CHECK(link->classification == ScanClassification::Unchanged);
    CHECK(isScanNotice(*link));
    CHECK(link->cueDiagnostic == ScanCueDiagnostic::SheetUnreadableOrMalformed);
    CHECK(link->errorMessage.contains("Cannot list CUE directory"));
    auto const revision = fixture.library.libraryRevision(fixture.library.readTransaction());
    auto res = ScanApplyOperation{fixture.library, std::move(plan), {}, {}}.run();
    REQUIRE(res);
    CHECK(res->failureCount == 1);
    CHECK(res->mutatedIds.empty());
    auto const transaction = fixture.library.readTransaction();
    CHECK(fixture.library.libraryRevision(transaction) == revision);
    CHECK(fixture.library.manifest().reader(transaction).get("hidden/inner.flac"));
  }

  TEST_CASE("CUE access - a move into an unlistable folder leaves its source missing")
  {
    auto fixture = CueAccessFixture{};
    auto const hidden = fixture.root / "hidden";
    std::filesystem::create_directories(hidden);
    std::filesystem::create_directories(fixture.root / "album");
    std::filesystem::copy_file(audio::test::requireAudioFixture("basic_metadata.flac"), fixture.root / "song.flac");
    auto importedRes = ScanApplyOperation{fixture.library, fixture.plan(), {}, {}}.run();
    REQUIRE(importedRes);
    REQUIRE(importedRes->insertedIds.size() == 3);
    auto songId = kInvalidTrackId;

    {
      auto const transaction = fixture.library.readTransaction();
      auto const optImported = fixture.library.manifest().reader(transaction).get("song.flac");
      REQUIRE(optImported);
      songId = optImported->trackId();
    }

    std::filesystem::rename(fixture.root / "song.flac", hidden / "song.flac");
    auto const alias =
      ao::test::SymlinkFixture{hidden / "song.flac", fixture.root / "album" / "link.flac", ao::test::SymlinkType::File};
    auto const access = ao::test::ScopedDirectoryAccessGuard{hidden, ao::test::DeniedDirectoryAccess::List};

    if (!access.isEffective())
    {
      SKIP("The current process can bypass directory access restrictions");
    }

    // Identity pairs the files, but unknown sheet state refuses the move. The
    // source must then read as missing instead of leaving the plan.
    auto plan = fixture.plan();
    CHECK(plan.count(ScanClassification::Moved) == 0);
    auto const destination = std::ranges::find(plan.items(), std::string_view{"hidden/song.flac"}, &ScanItem::uri);
    REQUIRE(destination != plan.items().end());
    CHECK(destination->classification == ScanClassification::Error);
    CHECK(destination->oldUri.empty());
    CHECK_FALSE(destination->optManifestEvidence);
    auto const source = std::ranges::find(plan.items(), std::string_view{"song.flac"}, &ScanItem::uri);
    REQUIRE(source != plan.items().end());
    CHECK(source->classification == ScanClassification::Missing);
    auto res = ScanApplyOperation{fixture.library, std::move(plan), {}, {}}.run();
    REQUIRE(res);
    CHECK(res->failureCount == 2);
    CHECK(res->missingCount == 1);
    CHECK(res->relinkedIds.empty());
    auto const transaction = fixture.library.readTransaction();
    auto const optSource = fixture.library.manifest().reader(transaction).get("song.flac");
    REQUIRE(optSource);
    CHECK(optSource->status() == library::FileStatus::Missing);
    CHECK(optSource->trackId() == songId);
    CHECK_FALSE(fixture.library.manifest().reader(transaction).get("hidden/song.flac"));
  }

  TEST_CASE("CUE access - scan and add-file never import an out-of-root sheet or embedded fallback")
  {
    auto fixture = CueAccessFixture{};
    auto const outside = fixture.temp.path() / "outside.txt";
    writeCueSource(outside, kSheet);
    auto const alias = ao::test::SymlinkFixture{outside, fixture.root / "disc.cue", ao::test::SymlinkType::File};

    SECTION("scan reports the rejected candidate without importing")
    {
      auto plan = fixture.plan();
      auto const found = std::ranges::find(plan.items(), std::string_view{"disc.flac"}, &ScanItem::uri);
      REQUIRE(found != plan.items().end());
      CHECK(found->classification == ScanClassification::Error);
      CHECK(found->cueDiagnostic == ScanCueDiagnostic::SheetUnreadableOrMalformed);
      CHECK(found->errorMessage.contains("outside the library root"));
      REQUIRE(found->cueEvidence.general.size() == 1);
      CHECK(found->cueLayout.empty());
      auto res = ScanApplyOperation{fixture.library, std::move(plan), {}, {}}.run();
      REQUIRE(res);
      CHECK(res->insertedIds.empty());
      CHECK(res->failureCount >= 1);
    }

    SECTION("add-file rejects before writing or publishing")
    {
      auto executor = QueuedExecutor{};
      auto changes = makeLibraryChanges(executor, fixture.library);
      auto commands = LibraryCommandsFixture{fixture.library, changes, executor};
      std::size_t publicationCount = 0;
      auto const subscription =
        changes.onChanged([&publicationCount](LibraryChangeSet const&) noexcept { ++publicationCount; });
      auto res = commands.runTask(commands.commands().createTrackFromFileAsync("disc.flac"));
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
      CHECK(res.error().message.contains("outside the library root"));
      CHECK(publicationCount == 0);
    }

    fixture.requireEmpty();
  }

  TEST_CASE("CUE access - sheet retargeting outside root invalidates preparation and final proof", "[concurrency]")
  {
    auto fixture = CueAccessFixture{};
    auto const inside = fixture.root / "sheets" / "inside.txt";
    auto const outside = fixture.temp.path() / "outside.txt";
    writeCueSource(inside, kSheet);
    writeCueSource(outside, kSheet);
    auto const path = fixture.root / "disc.cue";
    auto const alias = ao::test::SymlinkFixture{inside, path, ao::test::SymlinkType::File};
    auto plan = fixture.plan();
    REQUIRE(plan.count(ScanClassification::New) == 1);
    auto operation = ScanApplyOperation{fixture.library, std::move(plan), {}, {}};
    bool retargetBeforePreparation = false;

    SECTION("before preparation")
    {
      retargetBeforePreparation = true;
    }

    SECTION("after preparation before final proof")
    {
    }

    if (!retargetBeforePreparation)
    {
      requirePrepared(operation);
    }

    REQUIRE(std::filesystem::remove(path));
    auto const retargeted = ao::test::SymlinkFixture{outside, path, ao::test::SymlinkType::File};

    if (retargetBeforePreparation)
    {
      auto const preparedRes = operation.prepare();
      REQUIRE(preparedRes);
      CHECK(preparedRes->staleCount == 1);
    }

    auto res = operation.run();
    REQUIRE(res);
    CHECK(res->insertedIds.empty());
    CHECK(res->staleCount == 1);
    CHECK(res->failureCount == 0);
    fixture.requireEmpty();
  }

  TEST_CASE("CUE access - escaped moved-carrier sheet aborts the complete plan without sibling writes", "[concurrency]")
  {
    auto fixture = CueAccessFixture{};
    auto const inside = fixture.root / "sheets" / "inside.txt";
    auto const outside = fixture.temp.path() / "outside.txt";
    writeCueSource(inside, kSheet);
    writeCueSource(outside, kSheet);
    auto const oldAlias = ao::test::SymlinkFixture{inside, fixture.root / "disc.cue", ao::test::SymlinkType::File};
    auto importedRes = ScanApplyOperation{fixture.library, fixture.plan(), {}, {}}.run();
    REQUIRE(importedRes);
    REQUIRE(importedRes->insertedIds.size() == 2);
    REQUIRE(importedRes->failureCount == 0);
    auto const revision = fixture.library.libraryRevision(fixture.library.readTransaction());
    REQUIRE(std::filesystem::remove(fixture.root / "disc.cue"));
    std::filesystem::rename(fixture.root / "disc.flac", fixture.root / "renamed.flac");
    audio::test::installAudioFixture(fixture.root, "basic_metadata.wav", "sibling.wav");
    auto const path = fixture.root / "renamed.cue";
    auto const plannedAlias = ao::test::SymlinkFixture{inside, path, ao::test::SymlinkType::File};
    auto plan = fixture.plan();
    REQUIRE(plan.count(ScanClassification::Moved) == 1);
    REQUIRE(plan.count(ScanClassification::New) == 1);
    auto operation = ScanApplyOperation{fixture.library, std::move(plan), {}, {}};
    bool retargetBeforePreparation = false;

    SECTION("before preparation")
    {
      retargetBeforePreparation = true;
    }

    SECTION("after preparation before final proof")
    {
    }

    if (!retargetBeforePreparation)
    {
      requirePrepared(operation);
    }

    REQUIRE(std::filesystem::remove(path));
    auto const retargeted = ao::test::SymlinkFixture{outside, path, ao::test::SymlinkType::File};
    auto res = operation.run();
    REQUIRE(res);
    CHECK(res->failureCount == 1);
    CHECK(res->insertedIds.empty());
    CHECK(res->mutatedIds.empty());
    CHECK(res->relinkedIds.empty());
    CHECK(res->relinkedFileCount == 0);
    CHECK_FALSE(operation.shouldCommitTransaction());
    auto const transaction = fixture.library.readTransaction();
    CHECK(fixture.library.libraryRevision(transaction) == revision);
    auto const manifests = fixture.library.manifest().reader(transaction);
    CHECK_FALSE(manifests.get("renamed.flac"));
    CHECK_FALSE(manifests.get("sibling.wav"));
    auto const optOld = manifests.get("disc.flac");
    REQUIRE(optOld);
    CHECK(optOld->segmentCount() == 2);
    auto const tracks = fixture.library.tracks().reader(transaction);
    CHECK(tracks.entryCount() == 2);

    for (auto const id : importedRes->insertedIds)
    {
      auto const optTrack = tracks.get(id);
      REQUIRE(optTrack);
      CHECK(optTrack->property().uri() == "disc.flac");
      REQUIRE(optTrack->property().segment());
    }
  }

  TEST_CASE("readCueDirectory - external source byte limit accepts its boundary and blocks larger sheets")
  {
    auto const temp = ao::test::TempDir{};
    auto const root = temp.path() / "music";
    std::filesystem::create_directories(root);
    bool acceptsSheet = false;

    SECTION("exact limit remains accepted")
    {
      auto text = std::string{kSheet};
      text.resize(kMaximumCueBytes, ' ');
      writeCueSource(root / "disc.cue", text);
      acceptsSheet = true;
    }

    SECTION("oversized source remains a blocking candidate")
    {
      writeCueSource(root / "disc.cue", std::string(kMaximumCueBytes + 1, 'X'));
    }

    auto sheetsRes = readCueDirectory(root, root);
    REQUIRE(sheetsRes);
    REQUIRE(sheetsRes->size() == 1);
    CHECK(sheetsRes->front().optSheet.has_value() == acceptsSheet);

    if (!acceptsSheet)
    {
      CHECK(sheetsRes->front().evidence.errorMessage == "CUE sheet exceeds the maximum of 4194304 bytes");
      CHECK(sheetsRes->front().evidence.cueDiagnostic == ScanCueDiagnostic::SheetUnreadableOrMalformed);
    }
  }

  TEST_CASE("CUE access - growth after stat is rejected without reading past the byte limit")
  {
    // Keep the front buffer's get area empty: even when the filebuf prefetched
    // the next byte, peek() and get() must still pass through the budget check.
    class BudgetedInput final : public std::streambuf
    {
    public:
      explicit BudgetedInput(std::streambuf& source)
        : _source{source}
      {
      }

      bool hasExceededBudget() const noexcept { return _exceededBudget; }

    protected:
      std::streamsize xsgetn(char* destination, std::streamsize count) override
      {
        _exceededBudget = _exceededBudget || count > _remaining;
        auto const received = _source.sgetn(destination, count);
        _remaining -= received;
        return received;
      }

      int_type underflow() override
      {
        _exceededBudget = _exceededBudget || _remaining < 1;
        return _source.sgetc();
      }

      int_type uflow() override
      {
        char byte = 0;
        return xsgetn(&byte, 1) == 1 ? traits_type::to_int_type(byte) : traits_type::eof();
      }

      pos_type seekoff(off_type offset, std::ios::seekdir direction, std::ios::openmode mode) override
      {
        return _source.pubseekoff(offset, direction, mode);
      }

    private:
      std::streambuf& _source;
      std::streamsize _remaining = kMaximumCueBytes;
      bool _exceededBudget = false;
    };

    auto const temp = ao::test::TempDir{};
    auto const path = temp.path() / "disc.cue";
    writeCueSource(path, kSheet);
    auto const observedSize = std::filesystem::file_size(path);
    std::filesystem::resize_file(path, kMaximumCueBytes + 1);
    auto const file = std::ifstream{path, std::ios::binary};
    REQUIRE(file.is_open());
    auto buffer = BudgetedInput{*file.rdbuf()};
    auto stream = std::istream{&buffer};
    auto res = readExternalCueBytes(stream, static_cast<std::size_t>(observedSize));
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::ValueTooLarge);
    CHECK_FALSE(buffer.hasExceededBudget());
  }

  TEST_CASE("CUE access - an exact-limit read is rejected when its extent cannot be confirmed")
  {
    class ExtentBuffer final : public std::stringbuf
    {
    public:
      ExtentBuffer(off_type seekEnd, off_type tell)
        : std::stringbuf{std::string(kMaximumCueBytes, ' ')}, _seekEnd{seekEnd}, _tell{tell}
      {
      }

    protected:
      pos_type seekoff(off_type /*offset*/, std::ios::seekdir direction, std::ios::openmode /*mode*/) override
      {
        return direction == std::ios::end ? _seekEnd : _tell;
      }

    private:
      off_type _seekEnd;
      off_type _tell;
    };

    std::streamoff seekEnd = kMaximumCueBytes;
    auto tell = seekEnd;

    SECTION("end seek fails")
    {
      seekEnd = -1;
    }

    SECTION("tell fails after a successful seek")
    {
      tell = -1;
    }

    SECTION("the file has shortened since the last read")
    {
      seekEnd = kMaximumCueBytes - 1;
      tell = seekEnd;
    }

    auto buffer = ExtentBuffer{seekEnd, tell};
    auto stream = std::istream{&buffer};
    auto res = readExternalCueBytes(stream, kMaximumCueBytes);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
  }

  TEST_CASE("readCueDirectory - directory symlink is nonregular and gets no encoding advice")
  {
    auto const temp = ao::test::TempDir{};
    auto const root = temp.path() / "music";
    auto const target = root / "directory";
    std::filesystem::create_directories(target);
    auto const alias = ao::test::SymlinkFixture{target, root / "disc.cue", ao::test::SymlinkType::Directory};
    auto sheetsRes = readCueDirectory(root, root);
    REQUIRE(sheetsRes);
    REQUIRE(sheetsRes->size() == 1);
    CHECK_FALSE(sheetsRes->front().optSheet);
    CHECK(sheetsRes->front().evidence.errorMessage == "CUE sheet is not an accessible regular file");
    CHECK(sheetsRes->front().evidence.cueDiagnostic == ScanCueDiagnostic::SheetUnreadableOrMalformed);
  }
} // namespace ao::rt::test
