// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/query/PlanEvaluator.h>

#include "query/detail/CreditField.h"
#include <ao/AudioCodec.h>
#include <ao/AudioScalars.h>
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/library/CoverArt.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/RecordingDate.h>
#include <ao/library/TrackView.h>
#include <ao/query/ExecutionPlan.h>
#include <ao/query/Field.h>
#include <ao/query/FieldIds.h>
#include <ao/query/detail/Bytecode.h>
#include <ao/utility/UnicodeText.h>

#include <algorithm>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::query
{
  namespace
  {
    constexpr std::size_t kReservedRegisters = 16;
    constexpr std::uint32_t kBloomBitMask = 31;
    constexpr std::size_t kCaselessDictionaryCacheSlots = 256;

    class CaselessTextCache final
    {
    public:
      std::string_view keyFor(std::string_view text)
      {
        if (_entry.occupied && _entry.source == text)
        {
          return _entry.key;
        }

        auto key = makeKey(text);
        _entry.source.assign(text);
        _entry.key = std::move(key);
        _entry.occupied = true;
        return _entry.key;
      }

      std::string_view keyFor(DictionaryId id, std::string_view text)
      {
        AO_EXPECTS(id != kInvalidDictionaryId);

        if (_dictionaryEntries.empty())
        {
          _dictionaryEntries.resize(kCaselessDictionaryCacheSlots);
        }

        auto& entry = _dictionaryEntries[id.raw() % _dictionaryEntries.size()];

        if (entry.id == id)
        {
          return entry.key;
        }

        entry = DictionaryEntry{.id = id, .key = makeKey(text)};
        return entry.key;
      }

    private:
      static std::string makeKey(std::string_view text)
      {
        auto keyRes = utility::makeUtf8CaselessKey(text);
        // Evaluation receives admitted NFC library text and has no recoverable
        // error channel; an ICU failure here is a process-level invariant.
        AO_INVARIANT(
          keyRes.has_value(), "Admitted library text failed Unicode case folding: {}", keyRes.error().message);
        return std::move(*keyRes);
      }

      struct Entry final
      {
        std::string source;
        std::string key;
        bool occupied = false;
      };

      struct DictionaryEntry final
      {
        DictionaryId id{kInvalidDictionaryId};
        std::string key;
      };

      Entry _entry;
      std::vector<DictionaryEntry> _dictionaryEntries;
    };

    DictionaryId boundDictionaryId(std::span<DictionaryId const> ids, std::uint32_t symbol)
    {
      if (symbol == kNoDictionarySymbol || symbol >= ids.size())
      {
        return kInvalidDictionaryId;
      }

      return ids[symbol];
    }

    std::string_view stringConstant(ExecutionPlan const& plan, std::int64_t stringIndex)
    {
      if (stringIndex < 0)
      {
        return {};
      }

      auto const index = static_cast<std::size_t>(stringIndex);
      return index < plan.stringConstants.size() ? std::string_view{plan.stringConstants[index]} : std::string_view{};
    }

    std::string_view readDictionaryFieldValue(library::TrackView const& track,
                                              Field field,
                                              library::DictionaryReadContext const* dictionary)
    {
      if (dictionary == nullptr)
      {
        return {};
      }

      auto const dictionaryId = dictionaryFieldId(track, field);
      return dictionaryId == kInvalidDictionaryId ? std::string_view{} : dictionary->get(dictionaryId);
    }

    std::optional<std::string_view> readStringFieldValue(library::TrackView const& track,
                                                         Field field,
                                                         std::span<DictionaryId const> dictionaryIds,
                                                         std::uint32_t symbol) noexcept
    {
      switch (field)
      {
        case Field::Title: return track.metadata().title();
        case Field::Uri: return track.property().uri();
        case Field::Custom:
        {
          auto const customKey = boundDictionaryId(dictionaryIds, symbol);
          return customKey == kInvalidDictionaryId ? std::nullopt : track.customMetadata().get(customKey);
        }
        default: return std::string_view{};
      }
    }

    std::int64_t readFieldValue(library::TrackView const& track, Field field)
    {
      switch (field)
      {
        case Field::Duration: return static_cast<std::int64_t>(track.property().duration().count());
        case Field::Bitrate: return static_cast<std::int64_t>(track.property().bitrate().raw());
        case Field::SampleRate: return static_cast<std::int64_t>(track.property().sampleRate().raw());
        case Field::Channels: return static_cast<std::int64_t>(track.property().channels().raw());
        case Field::BitDepth: return static_cast<std::int64_t>(track.property().bitDepth().raw());
        case Field::Codec: return static_cast<std::int64_t>(audioCodecStorageValue(track.property().codec()));

        case Field::ArtistId: return static_cast<std::int64_t>(track.metadata().artistId().raw());
        case Field::AlbumId: return static_cast<std::int64_t>(track.metadata().albumId().raw());
        case Field::GenreId: return static_cast<std::int64_t>(track.metadata().genreId().raw());
        case Field::AlbumArtistId: return static_cast<std::int64_t>(track.metadata().albumArtistId().raw());
        case Field::ComposerId: return static_cast<std::int64_t>(track.metadata().composerId().raw());
        case Field::WorkId: return static_cast<std::int64_t>(track.work().workId().raw());
        case Field::MovementId: return static_cast<std::int64_t>(track.work().movementId().raw());
        case Field::CoverArtId:
          return static_cast<std::int64_t>(track.coverArt().primary().value_or(library::CoverArt{}).resourceId.raw());

        case Field::Year: return static_cast<std::int64_t>(track.metadata().year());
        case Field::TrackNumber: return static_cast<std::int64_t>(track.metadata().trackNumber());
        case Field::TrackTotal: return static_cast<std::int64_t>(track.metadata().trackTotal());
        case Field::DiscNumber: return static_cast<std::int64_t>(track.metadata().discNumber());
        case Field::DiscTotal: return static_cast<std::int64_t>(track.metadata().discTotal());
        case Field::MovementNumber: return static_cast<std::int64_t>(track.work().movementNumber());
        case Field::MovementTotal: return static_cast<std::int64_t>(track.work().movementTotal());

        case Field::TagBloom: return static_cast<std::int64_t>(track.tags().bloom());
        case Field::TagCount: return static_cast<std::int64_t>(track.tags().count());

        case Field::Custom:
        default: return 0;
      }
    }

    std::int64_t& reg(std::vector<std::int64_t>& registers, std::int32_t index)
    {
      AO_INVARIANT(index >= 0);
      return registers[static_cast<std::size_t>(index)];
    }

    bool matchesCreditName(library::TrackView const& track, Field field, DictionaryId nameId)
    {
      return nameId != kInvalidDictionaryId &&
             std::ranges::any_of(detail::creditFieldEntries(track, field),
                                 [nameId](auto const& entry) { return entry.nameId == nameId; });
    }

    bool matchesRecordingDateComparison(library::TrackView const& track,
                                        ExecutionPlan const& plan,
                                        std::int64_t literalIndex,
                                        OpCode op)
    {
      AO_INVARIANT(literalIndex >= 0 && static_cast<std::size_t>(literalIndex) < plan.recordingDateConstants.size());
      auto const literal = plan.recordingDateConstants[static_cast<std::size_t>(literalIndex)];
      auto const optComparison =
        library::compareRecordingDateAtLiteralPrecision(track.performance().recordingDate(), literal);

      if (!optComparison)
      {
        return op == OpCode::Ne;
      }

      switch (op)
      {
        case OpCode::Eq: return std::is_eq(*optComparison);
        case OpCode::Ne: return std::is_neq(*optComparison);
        case OpCode::Lt: return std::is_lt(*optComparison);
        case OpCode::Le: return std::is_lteq(*optComparison);
        case OpCode::Gt: return std::is_gt(*optComparison);
        case OpCode::Ge: return std::is_gteq(*optComparison);
        default: return false;
      }
    }

    void executeTextComparison(std::vector<std::int64_t>& registers,
                               library::TrackView const& track,
                               ExecutionPlan const& plan,
                               library::DictionaryReadContext const* dictionary,
                               std::span<DictionaryId const> dictionaryIds,
                               Instruction const& instr)
    {
      auto const readOperand =
        [&](Field field, std::uint32_t symbol, std::int32_t operand) -> std::optional<std::string_view>
      {
        switch (field)
        {
          case kTextLiteralField: return stringConstant(plan, reg(registers, operand));
          case Field::Title:
          case Field::Uri:
          case Field::Custom: return readStringFieldValue(track, field, dictionaryIds, symbol);
          default: break;
        }

        AO_INVARIANT(dictionary != nullptr);
        auto const dictionaryId = dictionaryFieldId(track, field);

        if (dictionaryId == kInvalidDictionaryId)
        {
          if (isOrderedComparison(instr.textRelation))
          {
            return std::string_view{};
          }

          return std::nullopt;
        }

        return dictionary->get(dictionaryId);
      };

      auto const optLhs = readOperand(static_cast<Field>(instr.field), instr.dictionarySymbol, instr.operand - 1);
      auto const optRhs = readOperand(instr.rightTextField, instr.rightDictionarySymbol, instr.operand);

      // Missing operands match only inequality; a stored empty value is present.
      bool matches = instr.textRelation == OpCode::Ne;

      if (optLhs && optRhs)
      {
        switch (instr.textRelation)
        {
          case OpCode::Eq: matches = *optLhs == *optRhs; break;
          case OpCode::Ne: matches = *optLhs != *optRhs; break;
          case OpCode::Lt: matches = *optLhs < *optRhs; break;
          case OpCode::Le: matches = *optLhs <= *optRhs; break;
          case OpCode::Gt: matches = *optLhs > *optRhs; break;
          case OpCode::Ge: matches = *optLhs >= *optRhs; break;
          default: break;
        }
      }

      reg(registers, instr.operand - 1) = matches ? 1 : 0;
    }

    template<typename Op>
    void executeComparison(std::vector<std::int64_t>& registers,
                           library::TrackView const& track,
                           ExecutionPlan const& plan,
                           library::DictionaryReadContext const* dictionary,
                           std::span<DictionaryId const> dictionaryIds,
                           Instruction const& instr,
                           bool unresolvedResult,
                           Op&& op)
    {
      auto const field = static_cast<Field>(instr.field);
      auto const rhs = reg(registers, instr.operand);

      if (field == Field::RecordingDate)
      {
        reg(registers, instr.operand - 1) = matchesRecordingDateComparison(track, plan, rhs, instr.op) ? 1 : 0;
        return;
      }

      if (isCreditField(field))
      {
        AO_INVARIANT(instr.op == OpCode::Ne);
        auto const matches = matchesCreditName(track, field, boundDictionaryId(dictionaryIds, instr.dictionarySymbol));
        reg(registers, instr.operand - 1) = !matches ? 1 : 0;
        return;
      }

      if (isStringField(field))
      {
        auto const optFieldText = readStringFieldValue(track, field, dictionaryIds, instr.dictionarySymbol);
        bool const matches =
          optFieldText ? std::invoke(std::forward<Op>(op), *optFieldText, stringConstant(plan, rhs)) : unresolvedResult;
        reg(registers, instr.operand - 1) = matches ? 1 : 0;
        return;
      }

      if (isDictionaryField(field) && isOrderedComparison(instr.op))
      {
        auto const fieldText = readDictionaryFieldValue(track, field, dictionary);
        auto const constantText = stringConstant(plan, rhs);
        reg(registers, instr.operand - 1) = std::invoke(std::forward<Op>(op), fieldText, constantText) ? 1 : 0;
        return;
      }

      if (isDictionaryField(field) && instr.dictionarySymbol != kNoDictionarySymbol)
      {
        auto const boundId = boundDictionaryId(dictionaryIds, instr.dictionarySymbol);

        if (boundId == kInvalidDictionaryId)
        {
          reg(registers, instr.operand - 1) = unresolvedResult ? 1 : 0;
          return;
        }

        auto const lhs = reg(registers, instr.operand - 1);
        reg(registers, instr.operand - 1) =
          std::invoke(std::forward<Op>(op), lhs, static_cast<std::int64_t>(boundId.raw())) ? 1 : 0;
        return;
      }

      auto const lhs = reg(registers, instr.operand - 1);
      reg(registers, instr.operand - 1) = std::invoke(std::forward<Op>(op), lhs, rhs) ? 1 : 0;
    }

    void executeEq(std::vector<std::int64_t>& registers,
                   library::TrackView const& track,
                   ExecutionPlan const& plan,
                   std::span<DictionaryId const> dictionaryIds,
                   Instruction const& instr)
    {
      auto const field = static_cast<Field>(instr.field);

      if (field == Field::RecordingDate)
      {
        reg(registers, instr.operand - 1) =
          matchesRecordingDateComparison(track, plan, reg(registers, instr.operand), instr.op) ? 1 : 0;
        return;
      }

      if (isCreditField(field))
      {
        reg(registers, instr.operand - 1) =
          matchesCreditName(track, field, boundDictionaryId(dictionaryIds, instr.dictionarySymbol)) ? 1 : 0;
        return;
      }

      if (field == Field::Tag)
      {
        auto const tagId = boundDictionaryId(dictionaryIds, instr.dictionarySymbol);
        reg(registers, instr.operand - 1) = tagId != kInvalidDictionaryId && track.tags().has(tagId) ? 1 : 0;
        return;
      }

      if (isStringField(field))
      {
        auto const optFieldText = readStringFieldValue(track, field, dictionaryIds, instr.dictionarySymbol);
        reg(registers, instr.operand - 1) =
          optFieldText && *optFieldText == stringConstant(plan, reg(registers, instr.operand)) ? 1 : 0;
        return;
      }

      if (isDictionaryField(field) && instr.dictionarySymbol != kNoDictionarySymbol)
      {
        auto const boundId = boundDictionaryId(dictionaryIds, instr.dictionarySymbol);
        reg(registers, instr.operand - 1) =
          boundId != kInvalidDictionaryId && std::cmp_equal(reg(registers, instr.operand - 1), boundId.raw()) ? 1 : 0;
        return;
      }

      auto const rhs = reg(registers, instr.operand);
      auto const lhs = reg(registers, instr.operand - 1);
      reg(registers, instr.operand - 1) = lhs == rhs ? 1 : 0;
    }

    void executeLike(std::vector<std::int64_t>& registers,
                     library::TrackView const& track,
                     ExecutionPlan const& plan,
                     library::DictionaryReadContext const* dictionary,
                     std::span<DictionaryId const> dictionaryIds,
                     CaselessTextCache& cache,
                     Instruction const& instr)
    {
      auto const field = static_cast<Field>(instr.field);
      auto const constantText = stringConstant(plan, reg(registers, instr.operand));
      auto fieldText = std::string_view{};

      if (isCreditField(field))
      {
        AO_INVARIANT(dictionary != nullptr);
        auto const matches = std::ranges::any_of(
          detail::creditFieldEntries(track, field),
          [&](auto const& entry)
          { return cache.keyFor(entry.nameId, dictionary->get(entry.nameId)).contains(constantText); });
        reg(registers, instr.operand - 1) = matches ? 1 : 0;
        return;
      }

      if (field == Field::Uri)
      {
        reg(registers, instr.operand - 1) = track.property().uri().contains(constantText) ? 1 : 0;
        return;
      }

      if (isStringField(field))
      {
        auto const optFieldText = readStringFieldValue(track, field, dictionaryIds, instr.dictionarySymbol);

        if (!optFieldText)
        {
          reg(registers, instr.operand - 1) = 0;
          return;
        }

        fieldText = *optFieldText;
      }
      else if (isDictionaryField(field))
      {
        auto const dictionaryId = dictionaryFieldId(track, field);

        if (dictionaryId == kInvalidDictionaryId || dictionary == nullptr)
        {
          reg(registers, instr.operand - 1) = std::string_view{}.contains(constantText) ? 1 : 0;
          return;
        }

        auto const fieldKey = cache.keyFor(dictionaryId, dictionary->get(dictionaryId));
        reg(registers, instr.operand - 1) = fieldKey.contains(constantText) ? 1 : 0;
        return;
      }

      auto const fieldKey = cache.keyFor(fieldText);
      reg(registers, instr.operand - 1) = fieldKey.contains(constantText) ? 1 : 0;
    }

    bool matchesExistsInstruction(library::TrackView const& track,
                                  std::span<DictionaryId const> dictionaryIds,
                                  Instruction const& instr)
    {
      switch (auto const field = static_cast<Field>(instr.field); field)
      {
        case Field::Title: return !track.metadata().title().empty();
        case Field::Uri: return !track.property().uri().empty();

        case Field::ArtistId:
        case Field::AlbumId:
        case Field::GenreId:
        case Field::AlbumArtistId:
        case Field::ComposerId:
        case Field::WorkId:
        case Field::MovementId:
          return readFieldValue(track, field) != static_cast<std::int64_t>(kInvalidDictionaryId.raw());

        case Field::CoverArtId:
          return track.coverArt().primary().value_or(library::CoverArt{}).resourceId != kInvalidResourceId;

        case Field::Year:
        case Field::TrackNumber:
        case Field::TrackTotal:
        case Field::DiscNumber:
        case Field::DiscTotal:
        case Field::MovementNumber:
        case Field::MovementTotal:
        case Field::Duration:
        case Field::Bitrate:
        case Field::SampleRate:
        case Field::Channels:
        case Field::BitDepth: return readFieldValue(track, field) > 0;

        case Field::RecordingDate: return track.performance().recordingDate().isPresent();
        case Field::Conductor:
        case Field::Ensemble:
        case Field::Soloist:
        case Field::Performer:
        case Field::Credit: return !detail::creditFieldEntries(track, field).empty();

        case Field::Codec: return track.property().codec() != AudioCodec::Unknown;

        case Field::Tag:
        {
          auto const tagId = boundDictionaryId(dictionaryIds, instr.dictionarySymbol);
          return tagId != kInvalidDictionaryId && track.tags().has(tagId);
        }
        case Field::Custom:
        {
          auto const customKey = boundDictionaryId(dictionaryIds, instr.dictionarySymbol);
          return customKey != kInvalidDictionaryId && track.customMetadata().contains(customKey);
        }
        case Field::TagBloom:
        case Field::TagCount: return readFieldValue(track, field) > 0;

        default: return false;
      }
    }

    bool containsString(InSet const& set, std::string_view value)
    {
      auto const less = [](std::string_view lhs, std::string_view rhs) { return lhs < rhs; };
      return std::ranges::binary_search(
        set.strings, value, less, [](std::string const& item) { return std::string_view{item}; });
    }

    void executeInSet(std::vector<std::int64_t>& registers,
                      library::TrackView const& track,
                      ExecutionPlan const& plan,
                      std::span<DictionaryId const> dictionaryIds,
                      std::span<boost::unordered_flat_set<std::int64_t> const> dictionarySets,
                      Instruction const& instr)
    {
      if (instr.constValue < 0)
      {
        reg(registers, instr.operand) = 0;
        return;
      }

      auto const setIndex = static_cast<std::size_t>(instr.constValue);

      if (setIndex >= plan.inSets.size())
      {
        reg(registers, instr.operand) = 0;
        return;
      }

      auto const& set = plan.inSets[setIndex];

      if (set.valueKind == InSetValueKind::String)
      {
        auto const field = static_cast<Field>(instr.field);
        auto const optFieldText = readStringFieldValue(track, field, dictionaryIds, instr.dictionarySymbol);
        reg(registers, instr.operand) = optFieldText && containsString(set, *optFieldText) ? 1 : 0;
        return;
      }

      if (set.valueKind == InSetValueKind::Dictionary)
      {
        AO_INVARIANT(setIndex < dictionarySets.size());
      }

      auto const& values = set.valueKind == InSetValueKind::Dictionary ? dictionarySets[setIndex] : set.numericValues;

      if (auto const field = static_cast<Field>(instr.field); isCreditField(field))
      {
        auto const matches = std::ranges::any_of(
          detail::creditFieldEntries(track, field),
          [&](auto const& entry) { return values.contains(static_cast<std::int64_t>(entry.nameId.raw())); });
        reg(registers, instr.operand) = matches ? 1 : 0;
        return;
      }

      reg(registers, instr.operand) = values.contains(reg(registers, instr.operand)) ? 1 : 0;
    }
  } // namespace

  struct PlanBinding::Impl final
  {
    explicit Impl(ExecutionPlan const& sourcePlan, library::DictionaryReadContext const* readContext)
      : plan{&sourcePlan}, dictionary{readContext}, dictionarySets{sourcePlan.inSets.size()}
    {
      AO_EXPECTS(!sourcePlan.requiresDictionary || readContext != nullptr);

      dictionaryIds.resize(sourcePlan.dictionarySymbols.size(), kInvalidDictionaryId);

      if (readContext == nullptr)
      {
        return;
      }

      readContext->bind(sourcePlan.dictionarySymbols, dictionaryIds);

      for (std::size_t index = 0; index < sourcePlan.inSets.size(); ++index)
      {
        auto const& sourceSet = sourcePlan.inSets[index];

        if (sourceSet.valueKind != InSetValueKind::Dictionary)
        {
          continue;
        }

        auto& boundSet = dictionarySets[index];
        boundSet.reserve(sourceSet.dictionarySymbols.size());

        for (auto const symbol : sourceSet.dictionarySymbols)
        {
          if (auto const id = boundDictionaryId(dictionaryIds, symbol); id != kInvalidDictionaryId)
          {
            boundSet.insert(static_cast<std::int64_t>(id.raw()));
          }
        }
      }

      bool allRequiredTagsBound = true;

      for (auto const symbol : sourcePlan.requiredTagSymbols)
      {
        auto const id = boundDictionaryId(dictionaryIds, symbol);

        if (id == kInvalidDictionaryId)
        {
          allRequiredTagsBound = false;
          break;
        }

        tagBloomMask |= std::uint32_t{1} << (id.raw() & kBloomBitMask);
      }

      if (!allRequiredTagsBound)
      {
        // The bloom shortcut is sound only when every required symbol has a
        // stable ID. The full evaluator owns unresolved-symbol semantics.
        tagBloomMask = 0;
      }
    }

    ExecutionPlan const* plan;
    library::DictionaryReadContext const* dictionary;
    std::vector<DictionaryId> dictionaryIds;
    std::vector<boost::unordered_flat_set<std::int64_t>> dictionarySets;
    mutable CaselessTextCache caselessTextCache;
    std::uint32_t tagBloomMask = 0;
  };

  PlanBinding::PlanBinding(ExecutionPlan const& plan)
    : _implPtr{std::make_unique<Impl>(plan, nullptr)}
  {
  }

  PlanBinding::PlanBinding(ExecutionPlan const& plan, library::DictionaryReadContext const& dictionary)
    : _implPtr{std::make_unique<Impl>(plan, &dictionary)}
  {
  }

  PlanBinding::~PlanBinding() = default;
  PlanBinding::PlanBinding(PlanBinding&&) noexcept = default;
  PlanBinding& PlanBinding::operator=(PlanBinding&&) noexcept = default;

  bool PlanEvaluator::matches(PlanBinding const& binding, library::TrackView const& track) const
  {
    auto const& state = *binding._implPtr;
    auto const& plan = *state.plan;
    AO_EXPECTS(hasRequiredTrackData(plan.accessProfile, track));

    if (plan.matchesAll)
    {
      return true;
    }

    if (state.tagBloomMask != 0 && (track.tags().bloom() & state.tagBloomMask) != state.tagBloomMask)
    {
      return false;
    }

    return matchesFullPlan(binding, track);
  }

  bool PlanEvaluator::matches(ExecutionPlan const& plan, library::TrackView const& track) const
  {
    AO_EXPECTS(!plan.requiresDictionary);
    auto const binding = PlanBinding{plan};
    return matches(binding, track);
  }

  bool PlanEvaluator::matchesFullPlan(PlanBinding const& binding, library::TrackView const& track) const
  {
    auto const& state = *binding._implPtr;
    auto const& plan = *state.plan;
    AO_EXPECTS(hasRequiredTrackData(plan.accessProfile, track));

    if (plan.matchesAll)
    {
      return true;
    }

    // Each row runs the whole plan straight through, with no instruction
    // skipped, and every register an instruction reads was written earlier in
    // that run. A same-sized plan therefore needs no clearing between rows; only
    // a resize zero-initializes.
    auto const neededRegisters = plan.instructions.size() + kReservedRegisters;

    if (_registers.size() != neededRegisters)
    {
      _registers.assign(neededRegisters, 0);
    }

    for (auto const& instr : plan.instructions)
    {
      switch (instr.op)
      {
        case OpCode::LoadField:
          reg(_registers, instr.operand) = readFieldValue(track, static_cast<Field>(instr.field));
          break;

        case OpCode::LoadConstant: reg(_registers, instr.operand) = instr.constValue; break;

        case OpCode::Eq: executeEq(_registers, track, plan, state.dictionaryIds, instr); break;
        case OpCode::CompareText:
          executeTextComparison(_registers, track, plan, state.dictionary, state.dictionaryIds, instr);
          break;

        case OpCode::Ne:
          executeComparison(_registers,
                            track,
                            plan,
                            state.dictionary,
                            state.dictionaryIds,
                            instr,
                            true,
                            [](auto lhs, auto rhs) { return lhs != rhs; });
          break;

        case OpCode::Lt:
          executeComparison(_registers,
                            track,
                            plan,
                            state.dictionary,
                            state.dictionaryIds,
                            instr,
                            false,
                            [](auto lhs, auto rhs) { return lhs < rhs; });
          break;

        case OpCode::Le:
          executeComparison(_registers,
                            track,
                            plan,
                            state.dictionary,
                            state.dictionaryIds,
                            instr,
                            false,
                            [](auto lhs, auto rhs) { return lhs <= rhs; });
          break;

        case OpCode::Gt:
          executeComparison(_registers,
                            track,
                            plan,
                            state.dictionary,
                            state.dictionaryIds,
                            instr,
                            false,
                            [](auto lhs, auto rhs) { return lhs > rhs; });
          break;

        case OpCode::Ge:
          executeComparison(_registers,
                            track,
                            plan,
                            state.dictionary,
                            state.dictionaryIds,
                            instr,
                            false,
                            [](auto lhs, auto rhs) { return lhs >= rhs; });
          break;

        case OpCode::And:
        {
          auto const rhs = reg(_registers, instr.operand);
          auto const lhs = reg(_registers, instr.operand - 1);
          reg(_registers, instr.operand - 1) = lhs != 0 && rhs != 0 ? 1 : 0;
          break;
        }

        case OpCode::Or:
        {
          auto const rhs = reg(_registers, instr.operand);
          auto const lhs = reg(_registers, instr.operand - 1);
          reg(_registers, instr.operand - 1) = lhs != 0 || rhs != 0 ? 1 : 0;
          break;
        }

        case OpCode::Not: reg(_registers, instr.operand) = reg(_registers, instr.operand) == 0 ? 1 : 0; break;

        case OpCode::Like:
          executeLike(_registers, track, plan, state.dictionary, state.dictionaryIds, state.caselessTextCache, instr);
          break;

        case OpCode::Exists:
          reg(_registers, instr.operand) = matchesExistsInstruction(track, state.dictionaryIds, instr) ? 1 : 0;
          break;

        case OpCode::InSet:
          executeInSet(_registers, track, plan, state.dictionaryIds, state.dictionarySets, instr);
          break;

        case OpCode::Nop:
        default: break;
      }
    }

    return _registers.empty() || _registers[0] != 0;
  }

  bool PlanEvaluator::matchesFullPlan(ExecutionPlan const& plan, library::TrackView const& track) const
  {
    AO_EXPECTS(!plan.requiresDictionary);
    auto const binding = PlanBinding{plan};
    return matchesFullPlan(binding, track);
  }
} // namespace ao::query
