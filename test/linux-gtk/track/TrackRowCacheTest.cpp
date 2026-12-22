// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/track/TrackRowCache.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/track/TrackRowObject.h"
#include "linux-gtk/track/TrackRowPathDemand.h"
#include "testing/TestFixtureSupport.h"
#include <ao/AudioScalars.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/Credits.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackStore.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>

#include <catch2/catch_test_macros.hpp>
#include <glibmm/refptr.h>
#include <glibmm/ustring.h>
#include <sigc++/scoped_connection.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace ao::gtk::test
{
  namespace
  {
    constexpr auto kBindFields = std::array{
      rt::TrackField::Title,
      rt::TrackField::Artist,
      rt::TrackField::Album,
      rt::TrackField::AlbumArtist,
      rt::TrackField::Genre,
      rt::TrackField::Year,
      rt::TrackField::Duration,
      rt::TrackField::TrackNumber,
      rt::TrackField::Bitrate,
      rt::TrackField::SampleRate,
    };

    std::vector<TrackId> seedLibrary(library::MusicLibrary& library, std::size_t count)
    {
      auto ids = std::vector<TrackId>{};
      ids.reserve(count);
      auto transaction = library::test::writeTransaction(library);
      REQUIRE(transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          auto writer = write.tracks();
          for (std::size_t const i : std::views::iota(std::size_t{0}, count))
          {
            auto const title = std::format("Track {}", i);
            auto const artist = std::format("Artist {}", i % 500);
            auto const album = std::format("Album {}", i % 1000);
            auto const albumArtist = std::format("AlbumArtist {}", i % 400);
            auto const genre = std::format("Genre {}", i % 40);
            auto const uri = std::format("music/track_{}.flac", i);
            auto builder = library::TrackBuilder::makeEmpty();
            builder.metadata()
              .title(title)
              .artist(artist)
              .album(album)
              .albumArtist(albumArtist)
              .genre(genre)
              .year(static_cast<std::uint16_t>(1950 + (i % 70)))
              .trackNumber(static_cast<std::uint16_t>(1 + (i % 30)));
            builder.property()
              .uri(uri)
              .duration(std::chrono::milliseconds{120000 + static_cast<std::ptrdiff_t>(i % 200000)})
              .bitrate(Bitrate{320000})
              .sampleRate(SampleRate{44100})
              .channels(Channels{2})
              .bitDepth(BitDepth{16});
            ids.push_back(ao::test::requireValue(writer.create(builder, library::FileManifestBuilder::makeEmpty())));
          }
          return {};
        }));
      REQUIRE(transaction.commit());
      return ids;
    }
  } // namespace

  TEST_CASE("TrackRowCache - loads cached rows from runtime track data")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto basicId1 = kInvalidTrackId;
    auto basicId2 = kInvalidTrackId;
    auto utf8Id = kInvalidTrackId;
    auto helperId = kInvalidTrackId;
    auto cachingId = kInvalidTrackId;
    auto fixture = GtkRuntimeFixture{[&](library::MusicLibrary& musicLibrary)
                                     {
                                       auto spec1 = library::test::TrackSpec{};
                                       spec1.artist = "Artist 1";
                                       spec1.album = "Album 1";
                                       spec1.title = "Track 1";
                                       spec1.genre = "Genre 1";
                                       spec1.uri = "track-1.flac";
                                       spec1.year = 2021;
                                       spec1.recordingDate = {.year = 1955, .month = 6};
                                       spec1.trackNumber = 1;
                                       spec1.duration = std::chrono::minutes{3};
                                       basicId1 = library::test::addTrackWithUniqueFixtureUri(musicLibrary, spec1);

                                       auto spec2 = library::test::TrackSpec{};
                                       spec2.title = "Track 2";
                                       spec2.uri = "track-2.flac";
                                       spec2.duration = std::chrono::minutes{4};
                                       basicId2 = library::test::addTrackWithUniqueFixtureUri(musicLibrary, spec2);

                                       auto utf8Spec = library::test::TrackSpec{};
                                       utf8Spec.title = "東京の歌";
                                       utf8Spec.artist = "Björk";
                                       utf8Spec.album = "Álbum del Niño";
                                       utf8Spec.albumArtist = "Sigur Rós";
                                       utf8Spec.genre = "Électronique";
                                       utf8Spec.composer = "久石譲";
                                       utf8Spec.credits = {
                                         {"指揮者", library::CreditKind::Conductor, ""},
                                         {"東京交響楽団", library::CreditKind::Ensemble, ""},
                                         {"独奏者", library::CreditKind::Soloist, ""},
                                       };
                                       utf8Spec.work = "作品一";
                                       utf8Spec.movement = "第一楽章";
                                       utf8Spec.uri = "utf8.flac";
                                       utf8Spec.tags = {"夜", "ライブ"};
                                       utf8Id = library::test::addTrackWithUniqueFixtureUri(musicLibrary, utf8Spec);

                                       auto helperSpec = library::test::TrackSpec{};
                                       helperSpec.uri = "test.flac";
                                       helperSpec.duration = std::chrono::minutes{2};
                                       helperId = library::test::addTrackWithUniqueFixtureUri(musicLibrary, helperSpec);
                                       cachingId = library::test::addTrackWithUniqueFixtureUri(
                                         musicLibrary, library::test::TrackSpec{.uri = "cache.flac"});
                                     }};
    auto const& runtime = fixture.runtime();

    SECTION("Basic data loading")
    {
      auto const provider = TrackRowCache{runtime.library(), ao::test::englishMessageCatalog()};

      Glib::RefPtr<TrackRowObject> const row1Ptr = provider.trackRow(basicId1);
      REQUIRE(row1Ptr);
      CHECK(row1Ptr->fieldText(rt::TrackField::Artist) == "Artist 1");
      CHECK(row1Ptr->fieldText(rt::TrackField::Album) == "Album 1");
      CHECK(row1Ptr->fieldText(rt::TrackField::Title) == "Track 1");
      CHECK(row1Ptr->fieldText(rt::TrackField::Genre) == "Genre 1");
      CHECK(row1Ptr->year() == 2021);
      CHECK(row1Ptr->fieldText(rt::TrackField::RecordingDate) == "1955-06");
      CHECK(row1Ptr->trackNumber() == 1);
      CHECK(row1Ptr->duration() == std::chrono::minutes{3});

      auto const row2Ptr = provider.trackRow(basicId2);
      REQUIRE(row2Ptr);
      CHECK(row2Ptr->fieldText(rt::TrackField::Title) == "Track 2");
      CHECK(row2Ptr->duration() == std::chrono::minutes{4});

      CHECK(row1Ptr->sampleRate() == 44100);
      CHECK(row1Ptr->channels() == 2);
      CHECK(row1Ptr->bitDepth() == 16);
    }

    SECTION("UTF-8 metadata survives row materialization")
    {
      auto const provider = TrackRowCache{runtime.library(), ao::test::englishMessageCatalog()};

      auto const rowPtr = provider.trackRow(utf8Id);
      REQUIRE(rowPtr);

      CHECK(rowPtr->fieldText(rt::TrackField::Title) == "東京の歌");
      CHECK(rowPtr->fieldText(rt::TrackField::Artist) == "Björk");
      CHECK(rowPtr->fieldText(rt::TrackField::Album) == "Álbum del Niño");
      CHECK(rowPtr->fieldText(rt::TrackField::AlbumArtist) == "Sigur Rós");
      CHECK(rowPtr->fieldText(rt::TrackField::Genre) == "Électronique");
      CHECK(rowPtr->fieldText(rt::TrackField::Composer) == "久石譲");
      CHECK(rowPtr->fieldText(rt::TrackField::Conductor) == "指揮者");
      CHECK(rowPtr->fieldText(rt::TrackField::Ensemble) == "東京交響楽団");
      CHECK(rowPtr->fieldText(rt::TrackField::Work) == "作品一");
      CHECK(rowPtr->fieldText(rt::TrackField::Movement) == "第一楽章");
      CHECK(rowPtr->fieldText(rt::TrackField::Soloist) == "独奏者");
      CHECK(rowPtr->tags() == "夜, ライブ");
    }

    SECTION("Lookup retains and shares cached rows")
    {
      auto const provider = TrackRowCache{runtime.library(), ao::test::englishMessageCatalog()};
      auto const ids = std::array{helperId, cachingId};
      auto rows = std::array<Glib::RefPtr<TrackRowObject>, 2>{};
      CHECK(provider.cachedRowCount() == 0);

      for (std::size_t index = 0; index < ids.size(); ++index)
      {
        rows[index] = provider.trackRow(ids[index]);
        REQUIRE(rows[index]);
        CHECK(rows[index]->trackId() == ids[index]);
        CHECK(provider.cachedRowCount() == index + 1);
        CHECK(provider.trackRow(ids[index]) == rows[index]);
        CHECK(provider.cachedRowCount() == index + 1);
      }
    }

    SECTION("A path request upgrades the shared row without replacing its metadata")
    {
      auto const provider = TrackRowCache{runtime.library(), ao::test::englishMessageCatalog()};
      auto const rowPtr = provider.trackRow(helperId);
      REQUIRE(rowPtr);
      CHECK(rowPtr->fieldText(rt::TrackField::FilePath).empty());
      CHECK(provider.trackRow(helperId, TrackRowPathDemand::OnLoad) == rowPtr);
      CHECK(rowPtr->fieldText(rt::TrackField::FilePath).empty());
      CHECK(provider.rowLoadCount() == 1);

      bool fieldsChanged = false;
      auto const connection =
        sigc::scoped_connection{rowPtr->signalFieldsChanged().connect([&fieldsChanged] { fieldsChanged = true; })};
      auto const expected = Glib::ustring{(runtime.musicRoot() / "test.flac").string()};

      REQUIRE(provider.trackRow(helperId, TrackRowPathDemand::Required) == rowPtr);
      CHECK(rowPtr->fieldText(rt::TrackField::FilePath) == expected);
      CHECK_FALSE(fieldsChanged);
      CHECK(provider.trackRow(helperId) == rowPtr);
      CHECK(provider.trackRow(helperId, TrackRowPathDemand::Required) == rowPtr);
      CHECK(provider.rowLoadCount() == 2);
    }

    SECTION("Non-existent track")
    {
      auto const provider = TrackRowCache{runtime.library(), ao::test::englishMessageCatalog()};
      auto const rowPtr = provider.trackRow(TrackId{999});
      CHECK_FALSE(rowPtr);
    }
  }

  TEST_CASE("TrackRowCache - remembers an unavailable path until the row refreshes")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto const& runtime = fixture.runtime();
    auto const trackId = addRuntimeTrack(fixture.owner(), {.title = "Track with relocated media"});
    auto const optUri = runtime.library().snapshot().trackUri(trackId);
    REQUIRE(optUri);
    auto const path = runtime.musicRoot() / *optUri;
    auto const outside = ao::test::TempDir{};
    auto const outsidePath = std::filesystem::path{outside.path()} / path.filename();
    std::filesystem::copy_file(path, outsidePath);
    REQUIRE(std::filesystem::remove(path));
    std::filesystem::create_symlink(outsidePath, path);
    auto const cache = TrackRowCache{runtime.library(), ao::test::englishMessageCatalog()};

    auto const rowPtr = cache.trackRow(trackId, TrackRowPathDemand::Required);
    REQUIRE(rowPtr);
    CHECK(rowPtr->fieldText(rt::TrackField::FilePath).empty());
    REQUIRE(std::filesystem::remove(path));
    std::filesystem::copy_file(outsidePath, path);

    REQUIRE(cache.trackRow(trackId, TrackRowPathDemand::Required) == rowPtr);
    CHECK(rowPtr->fieldText(rt::TrackField::FilePath).empty());
    CHECK(cache.rowLoadCount() == 1);

    updateRuntimeTrack(fixture.owner(), trackId, [](library::test::TrackSpec& spec) { spec.title = "Media restored"; });

    REQUIRE(cache.trackRow(trackId, TrackRowPathDemand::Required) == rowPtr);
    CHECK(rowPtr->fieldText(rt::TrackField::FilePath) == path.string());
    CHECK(rowPtr->fieldText(rt::TrackField::Title) == "Media restored");
    CHECK(cache.rowLoadCount() == 2);
  }

  TEST_CASE("TrackRowCache - library changes refresh edited rows and drop deleted rows")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    auto const cache = TrackRowCache{runtime.library(), ao::test::englishMessageCatalog()};
    auto const trackId = addRuntimeTrack(fixture.owner(), {.title = "Original title", .year = 2020});
    auto const rowPtr = cache.trackRow(trackId);
    REQUIRE(rowPtr);

    SECTION("The next lookup refreshes an unbound row in place")
    {
      REQUIRE(rowPtr->fieldText(rt::TrackField::Title) == "Original title");
      REQUIRE(rowPtr->fieldText(rt::TrackField::Year) == "2020");
      updateRuntimeTrack(fixture.owner(),
                         trackId,
                         [](library::test::TrackSpec& spec)
                         {
                           spec.title = "Edited title";
                           spec.year = 2025;
                         });

      CHECK(rowPtr->fieldText(rt::TrackField::Title) == "Original title");
      CHECK(cache.rowLoadCount() == 1);
      CHECK(cache.trackRow(trackId) == rowPtr);
      CHECK(cache.rowLoadCount() == 2);
      CHECK(rowPtr->fieldText(rt::TrackField::Title) == "Edited title");
      CHECK(rowPtr->fieldText(rt::TrackField::Year) == "2025");
    }

    SECTION("Deleting a track drops its cache entry despite an external row reference")
    {
      REQUIRE(cache.cachedRowCount() == 1);
      REQUIRE(runGtkTask(runtime, fixture.owner().libraryCommands().deleteTrackAsync(trackId)));
      drainGtkEvents();

      CHECK(cache.cachedRowCount() == 0);
      CHECK_FALSE(cache.trackRow(trackId));
    }
  }

  TEST_CASE("TrackRowCache - retained rows preserve bind text across repeated lookup")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    constexpr std::size_t kRowCount = 5000;
    constexpr std::size_t kReScrollPasses = 20;
    auto ids = std::vector<TrackId>{};
    auto fixture = GtkRuntimeFixture{[&](library::MusicLibrary& library) { ids = seedLibrary(library, kRowCount); }};
    REQUIRE(ids.size() == kRowCount);
    auto const cache = TrackRowCache{fixture.runtime().library(), ao::test::englishMessageCatalog()};

    struct RetainedRow final
    {
      Glib::RefPtr<TrackRowObject> rowPtr;
      std::array<Glib::ustring const*, kBindFields.size()> texts{};
      std::array<Glib::ustring, kBindFields.size()> values{};
    };
    auto retained = std::vector<RetainedRow>{};
    retained.reserve(ids.size());
    std::size_t missingRows = 0;
    std::size_t wrongIds = 0;
    std::size_t missingTexts = 0;
    std::size_t coldCharacters = 0;

    // Keep both row ownership and independent text copies across the complete cold walk.
    for (auto const id : ids)
    {
      auto row = RetainedRow{.rowPtr = cache.trackRow(id)};

      if (!row.rowPtr)
      {
        ++missingRows;
        continue;
      }

      wrongIds += static_cast<std::size_t>(row.rowPtr->trackId() != id);

      for (std::size_t column = 0; column < kBindFields.size(); ++column)
      {
        row.texts[column] = row.rowPtr->displayText(kBindFields[column]);

        if (row.texts[column] == nullptr)
        {
          ++missingTexts;
          continue;
        }

        row.values[column] = *row.texts[column];
        coldCharacters += row.texts[column]->size();
      }

      retained.push_back(std::move(row));
    }

    REQUIRE(missingRows == 0);
    REQUIRE(wrongIds == 0);
    REQUIRE(missingTexts == 0);
    REQUIRE(retained.size() == ids.size());
    CHECK(coldCharacters > 0);
    CHECK(cache.cachedRowCount() == kRowCount);

    std::size_t changedRows = 0;
    std::size_t changedTextPointers = 0;
    std::size_t changedTextValues = 0;
    std::size_t warmCharacters = 0;

    for (std::size_t pass = 0; pass < kReScrollPasses; ++pass)
    {
      for (std::size_t index = 0; index < ids.size(); ++index)
      {
        auto const rowPtr = cache.trackRow(ids[index]);

        if (!rowPtr)
        {
          ++missingRows;
          continue;
        }

        wrongIds += static_cast<std::size_t>(rowPtr->trackId() != ids[index]);
        changedRows += static_cast<std::size_t>(rowPtr != retained[index].rowPtr);

        for (std::size_t column = 0; column < kBindFields.size(); ++column)
        {
          auto const* text = rowPtr->displayText(kBindFields[column]);

          if (text == nullptr)
          {
            ++missingTexts;
            continue;
          }

          changedTextPointers += static_cast<std::size_t>(text != retained[index].texts[column]);
          changedTextValues += static_cast<std::size_t>(*text != retained[index].values[column]);
          warmCharacters += text->size();
        }
      }
    }

    CHECK(missingRows == 0);
    CHECK(wrongIds == 0);
    CHECK(missingTexts == 0);
    CHECK(changedRows == 0);
    CHECK(changedTextPointers == 0);
    CHECK(changedTextValues == 0);
    CHECK(warmCharacters == coldCharacters * kReScrollPasses);
    CHECK(cache.cachedRowCount() == kRowCount);
  }

  TEST_CASE("TrackRowCache - credit columns retain first text and count duplicate entries")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto id = kInvalidTrackId;
    auto fixture = GtkRuntimeFixture{[&](library::MusicLibrary& storage)
                                     {
                                       id = library::test::addTrackWithUniqueFixtureUri(
                                         storage,
                                         {
                                           .credits =
                                             {
                                               {"First", library::CreditKind::Conductor, "Lead"},
                                               {"First", library::CreditKind::Conductor, "Lead"},
                                               {"Second", library::CreditKind::Conductor, "Guest"},
                                             },
                                         });
                                     }};
    auto const cache = TrackRowCache{fixture.runtime().library(), ao::test::englishMessageCatalog()};
    auto rowPtr = cache.trackRow(id);
    REQUIRE(rowPtr);
    CHECK(rowPtr->stringField(rt::TrackField::Conductor)->raw() == "First");
    CHECK(rowPtr->fieldText(rt::TrackField::Conductor) == "First +2");
    CHECK(rowPtr->fieldText(rt::TrackField::Ensemble).empty());
  }
} // namespace ao::gtk::test
