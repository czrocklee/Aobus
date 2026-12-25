// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/AudioCodec.h>
#include <ao/AudioScalars.h>
#include <ao/PictureType.h>
#include <ao/media/file/Visitor.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace ao::media::file::detail
{
  inline constexpr std::size_t kTextFieldCount = static_cast<std::size_t>(TextField::Movement) + 1;
  inline constexpr std::size_t kNumberFieldCount = static_cast<std::size_t>(NumberField::MovementTotal) + 1;

  // Precedence ranks for the work/grouping source forms, ascending with
  // precedence. Distinct forms within one reader never share a rank, so the
  // extracted work is independent of tag traversal order:
  // - Vorbis: WORK > GROUPING
  // - ID3: TXXX:WORK > TIT1 > TXXX:GROUPING
  // - MP4: ©wrk > mdta work > ©grp > mdta grouping
  // These chains are Aobus compatibility policy, not a source-format rule.
  enum class WorkSource : std::uint8_t
  {
    GroupingAlias = 0, // Vorbis GROUPING, ID3 TXXX:GROUPING, MP4 mdta grouping
    Grouping = 1,      // ID3 TIT1, MP4 ©grp
    Work = 2,          // Vorbis WORK, ID3 TXXX:WORK, MP4 mdta work
    WorkAtom = 3,      // MP4 ©wrk
  };

  struct PictureView final
  {
    PictureType type = PictureType::FrontCover;
    std::span<std::byte const> bytes;
  };

  struct Content final
  {
    Content() = default;
    ~Content() = default;
    Content(Content&&) noexcept = default;
    Content& operator=(Content&&) noexcept = default;

    Content(Content const&) = delete;
    Content& operator=(Content const&) = delete;

    void visit(Visitor& visitor) const;

    std::array<std::string_view, kTextFieldCount> texts;
    std::array<std::uint16_t, kNumberFieldCount> numbers{};
    std::chrono::milliseconds duration{};
    Bitrate bitrate{};
    SampleRate sampleRate{};
    AudioCodec codec = AudioCodec::Unknown;
    Channels channels{};
    BitDepth bitDepth{};
    std::optional<std::uint64_t> optExactFrameCount{};
    // Distinct nonempty embedded CUE sheets in source order. A repeated identical
    // comment adds nothing; differing comments stay visible to binding.
    std::vector<std::string_view> cueSheets{};
    std::vector<PictureView> pictures;
    std::vector<CreditView> credits;
    std::deque<std::string> ownedStrings;
  };

  class ContentBuilder final
  {
  public:
    static ContentBuilder makeEmpty();

    class MetadataBuilder final
    {
    public:
      // Text setters keep views of their values rather than copies, so every
      // value must stay valid as long as the Content.
      MetadataBuilder& title(std::string_view value);
      // The library keeps one scalar per descriptor, so repeated source
      // values fold: Artist, AlbumArtist, and Composer join in source order
      // with "; ", and Genre keeps its first value. A blank value is absent,
      // and a value equal to one already joined is not joined again; values
      // compare whole, never split at a separator they contain.
      MetadataBuilder& artist(std::string_view value);
      MetadataBuilder& album(std::string_view value);
      MetadataBuilder& albumArtist(std::string_view value);
      MetadataBuilder& composer(std::string_view value);
      MetadataBuilder& conductor(std::string_view value);
      MetadataBuilder& ensemble(std::string_view value);
      MetadataBuilder& orchestra(std::string_view value);
      MetadataBuilder& genre(std::string_view value);
      // Replaces a text field instead of folding into it, so one WAVE tag
      // chunk supersedes an earlier chunk's value rather than adding to it.
      // It admits any value, a blank one included, so a reader that replaces
      // a folded field applies that field's blank rule itself.
      MetadataBuilder& replace(TextField field, std::string_view value);
      // Admits one ranked work/grouping candidate: a blank candidate is
      // absent, and a candidate wins only at or above the stored rank, so
      // precedence is order-independent and repeats keep the last nonempty.
      MetadataBuilder& work(WorkSource source, std::string_view value);
      MetadataBuilder& movement(std::string_view value);
      MetadataBuilder& soloist(std::string_view value);

      // Copies text, trims ASCII boundaries, and skips blank source names.
      MetadataBuilder& credit(std::string_view name, CreditKind kind, std::string_view role = {});
      // Copies from a distinct builder; only finish() resolves whole-file Ensemble precedence.
      MetadataBuilder& appendCredits(MetadataBuilder const& source);

      MetadataBuilder& year(std::uint16_t value);
      MetadataBuilder& trackNumber(std::uint16_t value);
      MetadataBuilder& trackTotal(std::uint16_t value);
      MetadataBuilder& discNumber(std::uint16_t value);
      MetadataBuilder& discTotal(std::uint16_t value);
      MetadataBuilder& movementNumber(std::uint16_t value);
      MetadataBuilder& movementTotal(std::uint16_t value);

      std::string_view title() const { return get(TextField::Title); }
      std::string_view artist() const { return get(TextField::Artist); }
      std::string_view album() const { return get(TextField::Album); }
      std::string_view albumArtist() const { return get(TextField::AlbumArtist); }
      std::string_view composer() const { return get(TextField::Composer); }
      std::string_view genre() const { return get(TextField::Genre); }
      std::string_view work() const { return get(TextField::Work); }
      std::optional<WorkSource> workSource() const { return _state.optWorkSource; }
      std::string_view movement() const { return get(TextField::Movement); }
      std::span<CreditView const> credits() const { return _content.credits; }

      std::uint16_t year() const { return get(NumberField::Year); }
      std::uint16_t trackNumber() const { return get(NumberField::TrackNumber); }
      std::uint16_t trackTotal() const { return get(NumberField::TrackTotal); }
      std::uint16_t discNumber() const { return get(NumberField::DiscNumber); }
      std::uint16_t discTotal() const { return get(NumberField::DiscTotal); }
      std::uint16_t movementNumber() const { return get(NumberField::MovementNumber); }
      std::uint16_t movementTotal() const { return get(NumberField::MovementTotal); }

    private:
      friend class ContentBuilder;

      struct JoinedText final
      {
        // Every value joined so far, compared exactly as the source wrote it.
        std::unordered_set<std::string_view> values;
        // The deque keeps the string object stable; a later join may invalidate earlier views of its bytes.
        std::string* text = nullptr;
      };

      struct OrchestraCandidate final
      {
        std::string_view name{};
        std::size_t precedingCredits = 0;
      };

      struct BuildState final
      {
        std::optional<WorkSource> optWorkSource;
        // Candidates stay separate until whole-file Ensemble precedence resolves.
        std::vector<OrchestraCandidate> orchestraCandidates;
        std::array<JoinedText, kTextFieldCount> joinedTexts;
        // Content::cueSheets retains first-seen visitation order.
        std::unordered_set<std::string_view> cueSheetValues;
      };

      MetadataBuilder(Content& content, BuildState& state);

      void storeCredit(CreditView entry);
      void storeOrchestra(std::string_view name, std::size_t precedingCredits);
      MetadataBuilder& join(TextField field, std::string_view value);
      MetadataBuilder& number(NumberField field, std::uint16_t value);

      std::string_view get(TextField field) const { return _content.texts[static_cast<std::size_t>(field)]; }
      std::uint16_t get(NumberField field) const { return _content.numbers[static_cast<std::size_t>(field)]; }

      Content& _content;
      BuildState& _state;
    };

    class PropertyBuilder final
    {
    public:
      PropertyBuilder& duration(std::chrono::milliseconds duration);
      PropertyBuilder& bitrate(Bitrate value);
      PropertyBuilder& sampleRate(SampleRate value);
      PropertyBuilder& codec(AudioCodec value);
      PropertyBuilder& channels(Channels value);
      PropertyBuilder& bitDepth(BitDepth value);
      PropertyBuilder& exactFrameCount(std::uint64_t value);

      std::chrono::milliseconds duration() const { return _content.duration; }
      Bitrate bitrate() const { return _content.bitrate; }
      SampleRate sampleRate() const { return _content.sampleRate; }
      AudioCodec codec() const { return _content.codec; }
      Channels channels() const { return _content.channels; }
      BitDepth bitDepth() const { return _content.bitDepth; }

    private:
      friend class ContentBuilder;

      explicit PropertyBuilder(Content& content);

      Content& _content;
    };

    class CoverArtBuilder final
    {
    public:
      CoverArtBuilder& add(PictureType type, std::span<std::byte const> bytes);

      std::vector<PictureView> const& entries() const { return _content.pictures; }

    private:
      friend class ContentBuilder;

      explicit CoverArtBuilder(Content& content);

      Content& _content;
    };

    ContentBuilder();

    ~ContentBuilder() = default;

    ContentBuilder(ContentBuilder&& other) noexcept;
    ContentBuilder& operator=(ContentBuilder&& other) noexcept;

    ContentBuilder(ContentBuilder const&) = delete;
    ContentBuilder& operator=(ContentBuilder const&) = delete;

    MetadataBuilder& metadata() { return _metadata; }
    MetadataBuilder const& metadata() const { return _metadata; }
    PropertyBuilder& property() { return _property; }
    PropertyBuilder const& property() const { return _property; }
    CoverArtBuilder& coverArt() { return _coverArt; }
    CoverArtBuilder const& coverArt() const { return _coverArt; }

    std::string_view own(std::string value);
    // Borrows source bytes through the Content lifetime, like the text setters.
    void cueSheet(std::string_view value);

    Content finish() &&;

  private:
    Content _content;
    MetadataBuilder::BuildState _state;
    MetadataBuilder _metadata;
    PropertyBuilder _property;
    CoverArtBuilder _coverArt;
  };
} // namespace ao::media::file::detail
