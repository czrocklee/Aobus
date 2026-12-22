// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/async/Runtime.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/rt/completion/QuickFilterMatcher.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string_view>

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  class CompletionAliasPolicy;
  class LibraryChanges;
  struct LibraryChangeSet;

  /// Confined to the callback executor. Stop before shutting down the runtime and join before releasing storage.
  class QuickFilterPreparation final : public std::enable_shared_from_this<QuickFilterPreparation>
  {
  public:
    QuickFilterPreparation(library::MusicLibrary const& library,
                           LibraryChanges const& changes,
                           async::Runtime& runtime,
                           std::unique_ptr<CompletionAliasPolicy> workerPolicyPtr);
    ~QuickFilterPreparation();
    QuickFilterPreparation(QuickFilterPreparation const&) = delete;
    QuickFilterPreparation& operator=(QuickFilterPreparation const&) = delete;
    QuickFilterPreparation(QuickFilterPreparation&&) = delete;
    QuickFilterPreparation& operator=(QuickFilterPreparation&&) = delete;

    QuickFilterMatches query(std::string_view prefix, std::size_t limit);
    void handleChange(LibraryChangeSet const& changeSet);
    void stop() noexcept;
    async::Subscription onReady(async::Signal<>::Handler observer);

  private:
    enum class Phase : std::uint8_t
    {
      Idle,
      Requested,
      Literal,
      Ready,
      Stopped,
    };

    struct Snapshot;
    struct Worker;
    void startIfNeeded();
    void finish(std::unique_ptr<Worker> workerPtr);

    library::MusicLibrary const& _library;
    LibraryChanges const& _changes;
    async::Runtime& _runtime;
    async::Signal<> _ready;
    async::TaskHandle _task;
    std::stop_source _cancellation;
    std::unique_ptr<Snapshot> _snapshotPtr;
    std::unique_ptr<Worker> _workerPtr;
    std::uint64_t _observedRevision;
    Phase _phase = Phase::Idle;
    bool _queriedDuringDelivery = false;
  };
} // namespace ao::rt
