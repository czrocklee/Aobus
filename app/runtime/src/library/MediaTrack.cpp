// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/library/MediaTrack.h"

#include <ao/AudioCodec.h>
#include <ao/AudioScalars.h>
#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/PictureType.h>
#include <ao/library/Credits.h>
#include <ao/library/TrackBuilder.h>
#include <ao/media/file/File.h>
#include <ao/media/file/Visitor.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    class TrackBuilderVisitor final : public media::file::Visitor
    {
    public:
      explicit TrackBuilderVisitor(library::TrackBuilder& builder)
        : _builder{builder}
      {
      }

      void text(media::file::TextField field, std::string_view value) override
      {
        switch (auto& metadata = _builder.metadata(); field)
        {
          case media::file::TextField::Title: metadata.title(value); break;
          case media::file::TextField::Artist: metadata.artist(value); break;
          case media::file::TextField::Album: metadata.album(value); break;
          case media::file::TextField::AlbumArtist: metadata.albumArtist(value); break;
          case media::file::TextField::Composer: metadata.composer(value); break;
          case media::file::TextField::Genre: metadata.genre(value); break;
          case media::file::TextField::Work: metadata.work(value); break;
          case media::file::TextField::Movement: metadata.movement(value); break;
        }
      }

      void number(media::file::NumberField field, std::uint16_t value) override
      {
        switch (auto& metadata = _builder.metadata(); field)
        {
          case media::file::NumberField::Year: metadata.year(value); break;
          case media::file::NumberField::TrackNumber: metadata.trackNumber(value); break;
          case media::file::NumberField::TrackTotal: metadata.trackTotal(value); break;
          case media::file::NumberField::DiscNumber: metadata.discNumber(value); break;
          case media::file::NumberField::DiscTotal: metadata.discTotal(value); break;
          case media::file::NumberField::MovementNumber: metadata.movementNumber(value); break;
          case media::file::NumberField::MovementTotal: metadata.movementTotal(value); break;
        }
      }

      void exactFrameCount(std::uint64_t value) override { _optTotalFrames = value; }
      void cueSheet(std::string_view value) override { _embeddedCueSheets.push_back(value); }

      std::optional<std::uint64_t> optTotalFrames() const noexcept { return _optTotalFrames; }
      std::vector<std::string_view> takeEmbeddedCueSheets() noexcept { return std::move(_embeddedCueSheets); }

      void codec(AudioCodec value) override { _builder.property().codec(value); }
      void duration(std::chrono::milliseconds duration) override { _builder.property().duration(duration); }
      void bitrate(Bitrate value) override { _builder.property().bitrate(value); }
      void sampleRate(SampleRate value) override { _builder.property().sampleRate(value); }
      void channels(Channels value) override { _builder.property().channels(value); }
      void bitDepth(BitDepth value) override { _builder.property().bitDepth(value); }

      void picture(PictureType type, std::span<std::byte const> bytes) override
      {
        _builder.coverArt().add(type, bytes);
      }

      void visitCredits(std::span<media::file::CreditView const> entries) override
      {
        // The adapted entries stay borrowed views: MediaTrack keeps the file,
        // and with it the backing content, alive.
        auto adapted = std::vector<library::CreditView>{};
        adapted.reserve(entries.size());

        for (auto const& entry : entries)
        {
          adapted.push_back(
            library::CreditView{.name = entry.name, .kind = libraryKind(entry.kind), .role = entry.role});
        }

        _builder.metadata().credits(adapted);
      }

    private:
      static library::CreditKind libraryKind(media::file::CreditKind kind)
      {
        switch (kind)
        {
          case media::file::CreditKind::Conductor: return library::CreditKind::Conductor;
          case media::file::CreditKind::Ensemble: return library::CreditKind::Ensemble;
          case media::file::CreditKind::Soloist: return library::CreditKind::Soloist;
          case media::file::CreditKind::Performer: return library::CreditKind::Performer;
          case media::file::CreditKind::Lyricist: return library::CreditKind::Lyricist;
          case media::file::CreditKind::Arranger: return library::CreditKind::Arranger;
          case media::file::CreditKind::Writer: return library::CreditKind::Writer;
          case media::file::CreditKind::Producer: return library::CreditKind::Producer;
          case media::file::CreditKind::Engineer: return library::CreditKind::Engineer;
          case media::file::CreditKind::Mixer: return library::CreditKind::Mixer;
          case media::file::CreditKind::DjMixer: return library::CreditKind::DjMixer;
          case media::file::CreditKind::Remixer: return library::CreditKind::Remixer;
        }

        AO_FATAL("Unknown media credit kind");
      }

      library::TrackBuilder& _builder;
      std::optional<std::uint64_t> _optTotalFrames;
      std::vector<std::string_view> _embeddedCueSheets;
    };
  } // namespace

  MediaTrack::MediaTrack(media::file::File file,
                         library::TrackBuilder builder,
                         std::optional<std::uint64_t> optTotalFrames,
                         std::vector<std::string_view> cueSheets)
    : _file{std::move(file)}
    , _builder{std::move(builder)}
    , _optTotalFrames{optTotalFrames}
    , _cueSheets{std::move(cueSheets)}
  {
  }

  Result<MediaTrack> readMediaTrack(std::filesystem::path const& path)
  {
    auto fileRes = media::file::File::open(path);

    if (!fileRes)
    {
      return std::unexpected{fileRes.error()};
    }

    auto builder = library::TrackBuilder::makeEmpty();
    auto visitor = TrackBuilderVisitor{builder};

    if (auto const visitRes = fileRes->visit(visitor); !visitRes)
    {
      return std::unexpected{visitRes.error()};
    }

    return MediaTrack{
      std::move(*fileRes), std::move(builder), visitor.optTotalFrames(), visitor.takeEmbeddedCueSheets()};
  }
} // namespace ao::rt
