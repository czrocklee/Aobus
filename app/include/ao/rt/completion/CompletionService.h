// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "../TrackField.h"
#include <ao/CoreIds.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/library/Credits.h>
#include <ao/utility/TransparentStringHash.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ao::async
{
  class Runtime;
}

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  class CompletionAliasPolicy;
  class LibraryChanges;
  class QuickFilterPreparation;
  class TextOrderingPolicy;

  struct VocabularyEntry final
  {
    std::string value;
    std::uint32_t frequency = 0;
    std::span<std::string const> aliases{};
  };

  struct TrackValueVocabularySpec final
  {
    std::span<TrackField const> fields{};
    bool includeTags = false;
  };

  class CompletionService final
  {
  public:
    /// The music library, its LibraryChanges and any borrowed completion alias policy must outlive this service.
    CompletionService(library::MusicLibrary const& library,
                      LibraryChanges const& changes,
                      TextOrderingPolicy const* textOrderingPolicy = nullptr,
                      CompletionAliasPolicy const* completionAliasPolicy = nullptr);
    ~CompletionService();

    CompletionService(CompletionService const&) = delete;
    CompletionService& operator=(CompletionService const&) = delete;
    CompletionService(CompletionService&&) = delete;
    CompletionService& operator=(CompletionService&&) = delete;

    /// Opt in once on the owner thread before constructing clients. The borrowed runtime must deliver callbacks
    /// on that thread and remain live through stopQuickPreparation(). Use CoreRuntime::async() for its service.
    /// Pass null when the service has no alias policy; otherwise transfer an equivalent, independent policy
    /// that supports sequential use across workers and destruction after runtime and library teardown.
    void enableQuickPreparation(async::Runtime& runtime, std::unique_ptr<CompletionAliasPolicy> workerPolicyPtr);
    /// On the owner thread, re-query current input when pending results can change. This is not a library
    /// invalidation signal. The subscription is empty when preparation is disabled or stopped.
    async::Subscription onQuickReady(compat::MoveOnlyFunction<void()> observer);
    /// Track changes and resets invalidate even final results during owner-thread LibraryChanges publication.
    /// The subscription belongs to LibraryChanges, not preparation. Disconnect before releasing any borrowed
    /// callback state; stopping preparation or destroying this service does not disconnect it.
    async::Subscription onQuickInvalidated(compat::MoveOnlyFunction<void()> observer);
    /// Terminal for all clients. On the owner thread, stop preparation (or destroy the service) before
    /// runtime.requestStop(), then call runtime.join() before releasing the library. CoreRuntime does this
    /// for its own runtime. Individual clients disconnect their subscriptions instead.
    void stopQuickPreparation() noexcept;

    /// Returned entries and alias spans are borrowed until the next snapshot rebuild or service destruction.
    /// Replacing the ordering policy also invalidates ordered vocabularies; changing the aggregate spec
    /// invalidates the previous aggregate only.
    std::span<VocabularyEntry const> tags();
    std::span<VocabularyEntry const> customKeys();
    std::span<VocabularyEntry const> valuesFor(TrackField field);
    /// Ordered credit vocabularies, with frequency counted once per track in the selected scope.
    std::span<VocabularyEntry const> creditNames();
    std::span<VocabularyEntry const> creditNames(library::CreditKind kind);
    std::span<VocabularyEntry const> creditRoles();
    std::span<VocabularyEntry const> aggregateValues(TrackValueVocabularySpec spec);

    /// On the owner thread, sample after aggregateValues(spec) to key derived indexes. A different spec or
    /// a snapshot rebuild through any vocabulary (including tags()) advances the generation. Track changes
    /// only mark the snapshot dirty; locale changes preserve the unordered aggregate.
    std::uint64_t aggregateGeneration() const;

    /// Replaces the retained ordering policy on the owner thread and invalidates materialized vocabulary order.
    void setTextOrderingPolicy(std::shared_ptr<TextOrderingPolicy const> policyPtr);

  private:
    friend class QuickFilterMatcher;

    struct DictionaryFrequency final
    {
      DictionaryId id;
      std::uint32_t frequency = 0;
    };

    enum class Vocabulary : std::uint8_t
    {
      Tags,
      CustomKeys,
      CreditNames,
      CreditRoles,
      // One name vocabulary per CreditKind, in kind order.
      FirstKindNames,
    };

    static constexpr std::size_t kVocabularyCount =
      static_cast<std::size_t>(Vocabulary::FirstKindNames) + library::kCreditKindCount;

    struct AliasRecord final
    {
      std::vector<std::string> aliases;
      bool live = false;
    };

    struct VocabularyCache final
    {
      bool ready = false;
      std::vector<DictionaryFrequency> frequencies;
      std::vector<VocabularyEntry> entries;
    };

    static Vocabulary creditVocabulary(library::CreditKind kind);
    static std::optional<Vocabulary> categoryVocabulary(TrackField field);
    VocabularyCache& vocabularyCache(Vocabulary vocabulary);
    std::span<VocabularyEntry const> vocabularyEntries(Vocabulary vocabulary);
    std::span<DictionaryFrequency const> fieldFrequencies(TrackField field);

    // The cached vocabularies carry no synchronization: every access (lazy rebuilds and dirty
    // invalidation) must happen on the thread that constructed the service. This holds today because
    // every LibraryChanges delivery is marshalled onto the main thread before the subscription
    // fires. The always-active precondition turns a future off-thread delivery into a fatal
    // contract failure instead of a silent data race.
    void requireOwnerThread() const;
    void retireAggregate();
    void ensureSnapshot();
    void rebuildSnapshot();
    void pruneAliases(std::size_t unmatchedByTitle);
    std::vector<VocabularyEntry> sortedDictionaryVocabulary(std::span<DictionaryFrequency const> frequencies);
    std::span<std::string const> aliasesFor(std::string_view text);
    void materializeAggregateValues();

    library::MusicLibrary const& _library;
    LibraryChanges const& _changes;
    std::shared_ptr<QuickFilterPreparation> _quickPreparationPtr;
    TextOrderingPolicy const* _textOrderingPolicy = nullptr;
    std::shared_ptr<TextOrderingPolicy const> _updatedTextOrderingPolicyPtr;
    CompletionAliasPolicy const* _completionAliasPolicy = nullptr;
    std::thread::id _ownerThread;
    async::Subscription _libraryChangeSubscription;

    bool _snapshotDirty = true;
    bool _aggregateValuesReady = false;
    std::array<bool, kTrackFieldCount> _valuesReady{};

    std::vector<VocabularyEntry> _titleFrequencies;
    std::array<VocabularyCache, kVocabularyCount> _vocabularies;
    std::array<std::vector<DictionaryFrequency>, kTrackFieldCount> _valueFrequencies;
    // Materializing another vocabulary may grow this map while earlier entries still borrow its alias spans.
    std::unordered_map<std::string, AliasRecord, utility::TransparentStringHash, utility::TransparentStringEqual>
      _aliases;

    std::vector<TrackField> _aggregateFields;
    bool _aggregateIncludesTags = false;
    std::uint64_t _aggregateGeneration = 0;
    std::vector<VocabularyEntry> _aggregateValues;
    std::array<std::vector<VocabularyEntry>, kTrackFieldCount> _values;
  };
} // namespace ao::rt
