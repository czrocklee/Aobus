// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "AudioIdentityIndexer.h"

#include <ao/Error.h>
#include <ao/FileTimestamp.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/library/AudioIdentity.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/FileManifestView.h>
#include <ao/library/FileStatus.h>
#include <ao/library/FileTimeConversion.h>
#include <ao/library/LibraryUri.h>
#include <ao/library/MusicLibrary.h>
#include <ao/media/file/File.h>
#include <ao/rt/library/AudioIdentityIndex.h>
#include <ao/utility/FileAccessPath.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    constexpr std::size_t kPendingIdentityBatchSize = 256;

    struct PendingIdentityRow final
    {
      std::string uri{};
      std::filesystem::path fullPath{};
      std::string pathError{};
      std::uint64_t fileSize = 0;
      std::optional<FileTimestamp> optMtime;
    };

    struct FileStatSnapshot final
    {
      std::uint64_t fileSize = 0;
      FileTimestamp mtime{};
    };

    bool matchesSnapshot(FileStatSnapshot const& stat, PendingIdentityRow const& row) noexcept
    {
      return stat.fileSize == row.fileSize && row.optMtime == stat.mtime;
    }

    bool isPending(library::FileManifestView const& view) noexcept
    {
      return view.status() == library::FileStatus::Available &&
             !library::hasAudioIdentity(view.audioPayloadLength(), view.audioSignature());
    }

    Result<FileStatSnapshot> readCurrentStat(std::filesystem::path const& path)
    {
      auto ec = std::error_code{};
      auto const fileSize = std::filesystem::file_size(path, ec);

      if (ec)
      {
        return makeError(Error::Code::IoError, ec.message());
      }

      auto const timestampRes = library::lastWriteTimestamp(path);

      if (!timestampRes)
      {
        return std::unexpected{timestampRes.error()};
      }

      return FileStatSnapshot{.fileSize = static_cast<std::uint64_t>(fileSize), .mtime = *timestampRes};
    }

    Result<std::filesystem::path> resolveRowFile(std::filesystem::path const& root, std::string_view uri)
    {
      auto parsedRes = library::LibraryUri::parse(uri);

      if (!parsedRes)
      {
        return std::unexpected{std::move(parsedRes.error())};
      }

      return parsedRes->resolveFileUnder(root);
    }

    std::vector<PendingIdentityRow> collectPendingRows(library::MusicLibrary& ml,
                                                       std::optional<std::string> const& optAfterUri)
    {
      auto rows = std::vector<PendingIdentityRow>{};
      auto const transaction = ml.readTransaction();
      auto const reader = ml.manifest().reader(transaction);
      auto it = optAfterUri ? reader.lowerBound(*optAfterUri) : reader.begin();

      for (; it != reader.end(); ++it)
      {
        auto const [uriView, view] = *it;

        // Pagination relies on the manifest reader yielding URIs in strictly
        // increasing lexicographic byte order (LMDB's default memcmp
        // comparator for byte keys); a custom comparator would break it.
        if (optAfterUri && uriView <= *optAfterUri)
        {
          continue;
        }

        if (!isPending(view))
        {
          continue;
        }

        auto row =
          PendingIdentityRow{.uri = std::string{uriView}, .fileSize = view.fileSize(), .optMtime = view.mtime()};

        if (auto resolvedRes = resolveRowFile(ml.rootPath(), row.uri); resolvedRes)
        {
          row.fullPath = std::move(*resolvedRes);
        }
        else
        {
          row.pathError = resolvedRes.error().message;
        }

        rows.push_back(std::move(row));

        if (rows.size() == kPendingIdentityBatchSize)
        {
          break;
        }
      }

      return rows;
    }

    std::int32_t countPendingRows(library::MusicLibrary& ml)
    {
      std::int32_t count = 0;
      auto const transaction = ml.readTransaction();
      auto const reader = ml.manifest().reader(transaction);

      for (auto const& [uriView, view] : reader)
      {
        std::ignore = uriView;

        if (isPending(view))
        {
          ++count;
        }
      }

      return count;
    }

    std::size_t effectiveConcurrency(std::size_t requested, std::size_t workerCount)
    {
      auto const capacity = workerCount > 1 ? workerCount - 1 : std::size_t{1};

      if (requested == 0)
      {
        requested = std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2, 2, 4);
      }

      return std::min(requested, capacity);
    }

    Result<std::optional<library::AudioIdentity>> fingerprintAudioFile(std::filesystem::path const& path,
                                                                       library::AudioIdentityProgressCallback progress,
                                                                       std::stop_token token)
    {
      auto fileRes = media::file::File::open(path);

      if (!fileRes)
      {
        return std::unexpected{fileRes.error()};
      }

      auto payloadRes = fileRes->audioPayload();

      if (!payloadRes)
      {
        return std::unexpected{payloadRes.error()};
      }

      return library::readAudioIdentity(payloadRes->bytes, std::move(progress), token);
    }

    enum class RowStatus : std::uint8_t
    {
      // Never pulled from the cursor, or hashing was interrupted by a stop
      // request; the row stays pending.
      NotProcessed,
      Hashed,
      Failed,
      Skipped
    };

    struct RowSlot final
    {
      RowStatus status = RowStatus::NotProcessed;
      library::AudioIdentity identity{};
    };

    // Shared state for one batch's fingerprint workers. Workers pull row
    // indices from `cursor` and each writes only its own `slots` entry, so the
    // vectors need no locking; user callbacks are serialized through
    // `callbackMutex`.
    struct FingerprintBatch final
    {
      std::vector<PendingIdentityRow> const& rows;
      std::vector<RowSlot>& slots;
      AudioIdentityIndexer::FingerprintFunction const& fingerprint;
      AudioIdentityIndexProgressCallback& progressCallback;
      AudioIdentityIndexFailureCallback& failureCallback;
      std::stop_token stopToken;
      std::int32_t totalCount = 0;
      std::atomic<std::size_t>& cursor;
      std::atomic<std::int32_t>& processedCount;
      std::mutex& callbackMutex;
    };

    void reportProgress(FingerprintBatch& batch, std::filesystem::path const& path, double itemFraction)
    {
      if (!batch.progressCallback)
      {
        return;
      }

      auto const lock = std::scoped_lock{batch.callbackMutex};
      batch.progressCallback(AudioIdentityIndexProgress{.path = utility::ordinaryFilePath(path),
                                                        .processedCount = batch.processedCount.load(),
                                                        .totalCount = batch.totalCount,
                                                        .itemFraction = itemFraction});
    }

    void reportFailure(FingerprintBatch& batch, std::string uri, std::string stage, std::string message)
    {
      if (!batch.failureCallback)
      {
        return;
      }

      auto const lock = std::scoped_lock{batch.callbackMutex};
      batch.failureCallback(
        AudioIdentityIndexFailure{.uri = std::move(uri), .stage = std::move(stage), .message = std::move(message)});
    }

    RowSlot processPendingRow(FingerprintBatch& batch, PendingIdentityRow const& row)
    {
      if (!row.pathError.empty())
      {
        reportFailure(batch, row.uri, "resolve", row.pathError);
        return RowSlot{.status = RowStatus::Failed};
      }

      auto ec = std::error_code{};
      auto const exists = std::filesystem::exists(row.fullPath, ec);

      if (ec)
      {
        reportFailure(batch, row.uri, "stat", ec.message());
        return RowSlot{.status = RowStatus::Failed};
      }

      if (!exists)
      {
        return RowSlot{.status = RowStatus::Skipped};
      }

      auto const isRegularFile = std::filesystem::is_regular_file(row.fullPath, ec);

      if (ec)
      {
        reportFailure(batch, row.uri, "stat", ec.message());
        return RowSlot{.status = RowStatus::Failed};
      }

      if (!isRegularFile || !media::file::File::isSupported(row.fullPath))
      {
        return RowSlot{.status = RowStatus::Skipped};
      }

      auto beforeHashStatRes = readCurrentStat(row.fullPath);

      if (!beforeHashStatRes)
      {
        reportFailure(batch, row.uri, "stat", beforeHashStatRes.error().message);
        return RowSlot{.status = RowStatus::Failed};
      }

      if (!matchesSnapshot(*beforeHashStatRes, row))
      {
        return RowSlot{.status = RowStatus::Skipped};
      }

      auto identityRes = batch.fingerprint(
        row.fullPath,
        [&batch, &row](double fraction) { reportProgress(batch, row.fullPath, fraction); },
        batch.stopToken);

      if (!identityRes)
      {
        reportFailure(batch, row.uri, "fingerprint", identityRes.error().message);
        return RowSlot{.status = RowStatus::Failed};
      }

      if (!*identityRes)
      {
        return RowSlot{.status = RowStatus::NotProcessed};
      }

      auto afterHashStatRes = readCurrentStat(row.fullPath);

      if (!afterHashStatRes)
      {
        reportFailure(batch, row.uri, "stat", afterHashStatRes.error().message);
        return RowSlot{.status = RowStatus::Failed};
      }

      if (!matchesSnapshot(*afterHashStatRes, row))
      {
        return RowSlot{.status = RowStatus::Skipped};
      }

      return RowSlot{.status = RowStatus::Hashed, .identity = **identityRes};
    }

    async::Task<> fingerprintWorkerAsync(async::Runtime* runtime, FingerprintBatch* batch)
    {
      while (!batch->stopToken.stop_requested())
      {
        auto const index = batch->cursor.fetch_add(1);

        if (index >= batch->rows.size())
        {
          break;
        }

        auto const slot = processPendingRow(*batch, batch->rows[index]);

        if (slot.status != RowStatus::NotProcessed)
        {
          batch->processedCount.fetch_add(1);
        }

        batch->slots[index] = slot;

        if (batch->cursor.load(std::memory_order_relaxed) < batch->rows.size() && !batch->stopToken.stop_requested())
        {
          // Yield before claiming another row, even on a single-worker pool.
          // Check caller stop in the loop instead of throwing from the hop so
          // the join finishes normally and the coordinator flushes hashed rows.
          co_await runtime->resumeOnWorkerAsync();
        }
      }

      co_return;
    }

    Result<bool> stillMatchesHashedFile(std::filesystem::path const& root, PendingIdentityRow const& row)
    {
      auto pathRes = resolveRowFile(root, row.uri);

      if (!pathRes)
      {
        return std::unexpected{pathRes.error()};
      }

      if (*pathRes != row.fullPath)
      {
        return false;
      }

      auto ec = std::error_code{};
      auto const status = std::filesystem::status(*pathRes, ec);

      // An absent file is a stale candidate, even when status also sets ec.
      if (ec && status.type() != std::filesystem::file_type::not_found)
      {
        return makeError(Error::Code::IoError, ec.message());
      }

      if (!std::filesystem::is_regular_file(status))
      {
        return false;
      }

      return readCurrentStat(*pathRes).transform([&row](auto const& stat) { return matchesSnapshot(stat, row); });
    }

    std::vector<AudioIdentityWriteCandidate> revalidateBatch(std::filesystem::path const& root,
                                                             FingerprintBatch& batch,
                                                             AudioIdentityIndexResult& result,
                                                             std::stop_token closingStopToken)
    {
      auto const& rows = batch.rows;
      auto const& slots = batch.slots;
      auto candidates = std::vector<AudioIdentityWriteCandidate>{};
      candidates.reserve(slots.size());

      for (std::size_t index = 0; index < slots.size(); ++index)
      {
        auto const& slot = slots[index];

        if (slot.status != RowStatus::Hashed)
        {
          continue;
        }

        async::throwIfStopRequested(closingStopToken);
        auto const& row = rows[index];
        auto const matchesRes = stillMatchesHashedFile(root, row);

        if (!matchesRes)
        {
          reportFailure(batch, row.uri, "revalidate file", matchesRes.error().message);
          ++result.failureCount;
          continue;
        }

        if (!*matchesRes)
        {
          ++result.skippedCount;
          continue;
        }

        candidates.push_back(AudioIdentityWriteCandidate{
          .uri = row.uri, .fileSize = row.fileSize, .optMtime = row.optMtime, .identity = slot.identity});
      }

      return candidates;
    }
  } // namespace

  AudioIdentityIndexer::AudioIdentityIndexer(async::Runtime& asyncRuntime, library::MusicLibrary& library)
    : _asyncRuntime{asyncRuntime}, _library{library}
  {
  }

  async::Task<Result<AudioIdentityIndexResult>> AudioIdentityIndexer::indexPendingAsync(
    CommitBatchCallback commitBatchCallback,
    Options options,
    AudioIdentityIndexProgressCallback progressCallback,
    AudioIdentityIndexFailureCallback failureCallback,
    std::stop_token stopToken)
  {
    if (!commitBatchCallback)
    {
      co_return makeError(Error::Code::InvalidInput, "Audio identity indexer requires batch commit authority");
    }

    auto result = AudioIdentityIndexResult{};
    auto const fingerprint =
      options.fingerprint ? std::move(options.fingerprint) : FingerprintFunction{fingerprintAudioFile};
    auto const concurrency = effectiveConcurrency(options.maxConcurrency, _asyncRuntime.workerCount());
    auto const totalCount = countPendingRows(_library);
    auto processedCount = std::atomic<std::int32_t>{0};
    auto callbackMutex = std::mutex{};
    auto optAfterUri = std::optional<std::string>{};

    while (true)
    {
      if (stopToken.stop_requested())
      {
        async::throwOperationCancelled();
      }

      // Phase 1: snapshot a batch of pending rows. A plain read transaction is
      // a consistent LMDB snapshot, and every row is revalidated before its
      // write, so no mutation lock is needed here.
      auto rows = collectPendingRows(_library, optAfterUri);

      if (rows.empty())
      {
        co_return result;
      }

      optAfterUri = rows.back().uri;

      // Phase 2: fingerprint the batch concurrently, without any lock or LMDB
      // transaction. The coordinator is suspended while workers run, so it
      // holds no worker-pool thread.
      auto slots = std::vector<RowSlot>(rows.size());
      auto cursor = std::atomic<std::size_t>{0};
      auto batch = FingerprintBatch{.rows = rows,
                                    .slots = slots,
                                    .fingerprint = fingerprint,
                                    .progressCallback = progressCallback,
                                    .failureCallback = failureCallback,
                                    .stopToken = stopToken,
                                    .totalCount = totalCount,
                                    .cursor = cursor,
                                    .processedCount = processedCount,
                                    .callbackMutex = callbackMutex};

      auto const workerCount = std::min(concurrency, rows.size());
      auto workers = std::vector<async::Task<>>{};
      workers.reserve(workerCount);

      for (std::size_t worker = 0; worker < workerCount; ++worker)
      {
        workers.push_back(fingerprintWorkerAsync(&_asyncRuntime, &batch));
      }

      co_await _asyncRuntime.whenAllAsync(std::move(workers));

      for (auto const& slot : slots)
      {
        if (slot.status == RowStatus::Failed)
        {
          ++result.failureCount;
        }
        else if (slot.status == RowStatus::Skipped)
        {
          ++result.skippedCount;
        }
      }

      // Phase 3: serial write-back. Flush even on cancellation so already-computed
      // hashes are not lost. Runtime composition supplies the sequencer-owned
      // commit callback; explicit offline composition uses the core writer gate.
      if (std::ranges::any_of(slots, [](auto const& slot) { return slot.status == RowStatus::Hashed; }))
      {
        auto commitRes = co_await commitBatchCallback(
          [this, &batch, &result](std::stop_token closingStopToken)
          { return revalidateBatch(_library.rootPath(), batch, result, closingStopToken); });

        if (!commitRes)
        {
          co_return std::unexpected{commitRes.error()};
        }

        result.completedCount += commitRes->completedCount;
        result.skippedCount += commitRes->skippedCount;
      }

      if (stopToken.stop_requested())
      {
        async::throwOperationCancelled();
      }
    }
  }
} // namespace ao::rt
