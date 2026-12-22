// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "async/testing/ExecutorTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/rt/playback/PlaybackEvents.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/systemmedia/linux/MprisBridge.h>

#include <gio/gio.h>
#include <sys/types.h>

#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <string>

namespace ao::systemmedia::test
{
  namespace detail
  {
    struct GErrorDeleter final
    {
      void operator()(::GError* error) const noexcept;
    };

    struct GVariantDeleter final
    {
      void operator()(::GVariant* value) const noexcept;
    };

    using ErrorPtr = std::unique_ptr<::GError, GErrorDeleter>;
  } // namespace detail

  // The fake stays at a fixed address and outlives the bridge that subscribes to it.
  class FakePlaybackSource final
  {
  public:
    FakePlaybackSource() = default;
    ~FakePlaybackSource() = default;

    FakePlaybackSource(FakePlaybackSource const&) = delete;
    FakePlaybackSource& operator=(FakePlaybackSource const&) = delete;
    FakePlaybackSource(FakePlaybackSource&&) = delete;
    FakePlaybackSource& operator=(FakePlaybackSource&&) = delete;

    MprisBridge::PlaybackSource source();
    void setSnapshot(rt::PlaybackSnapshot snapshot);
    void publish(rt::PlaybackSnapshot snapshot);

  private:
    rt::PlaybackSnapshot _snapshot{};
    rt::PlaybackSnapshotObserver _observer{};
  };

  /** Disposable private session bus for production MPRIS integration tests.
   *
   * The daemon uses an owned minimal configuration without host service activation.
   * It is a direct child (no shell), no process environment is changed, and cleanup
   * signals and reaps only that child. A stalled child is always resumed before termination.
   * The daemon listens in a fixture-owned short directory under /tmp, so cleanup
   * removes the whole directory and a force-killed daemon cannot leak its socket.
   */
  class [[nodiscard]] PrivateBus final
  {
  public:
    explicit PrivateBus(std::chrono::milliseconds startupTimeout = std::chrono::seconds{2});
    explicit PrivateBus(std::string const& listenAddress,
                        std::chrono::milliseconds startupTimeout = std::chrono::seconds{2});
    ~PrivateBus();

    PrivateBus(PrivateBus const&) = delete;
    PrivateBus& operator=(PrivateBus const&) = delete;
    PrivateBus(PrivateBus&&) = delete;
    PrivateBus& operator=(PrivateBus&&) = delete;

    std::string const& address() const noexcept;
    void stall(std::chrono::milliseconds timeout = std::chrono::seconds{2});
    void resume(std::chrono::milliseconds timeout = std::chrono::seconds{2});
    void stop();

  private:
    static ::pid_t parsePid(char const* identifier);
    bool isProcessStopped() const;
    void waitForStoppedState(bool expected, std::chrono::milliseconds timeout) const;
    void resumeNoThrow() noexcept;
    void stopNoThrow() noexcept;
    void removeSocketDirectoryNoThrow() noexcept;

    ao::test::TempDir _directory;
    std::filesystem::path _socketDirectory;
    ::GSubprocess* _process = nullptr;
    std::string _address;
    ::pid_t _pid = 0;
    bool _stalled = false;
    bool _stopped = false;
  };

  using VariantPtr = std::unique_ptr<::GVariant, detail::GVariantDeleter>;
  VariantPtr takeVariant(::GVariant* value);

  class [[nodiscard]] CallResult final
  {
  public:
    CallResult(::GVariant* value, ::GError* error);
    ~CallResult() = default;

    CallResult(CallResult&&) noexcept = default;
    CallResult& operator=(CallResult&&) noexcept = default;
    CallResult(CallResult const&) = delete;
    CallResult& operator=(CallResult const&) = delete;

    explicit operator bool() const noexcept;
    ::GVariant* value() const noexcept;
    ::GError* error() const noexcept;
    std::string errorMessage() const;
    std::string remoteErrorName() const;
    bool isTimeout() const noexcept;

  private:
    VariantPtr _valuePtr;
    detail::ErrorPtr _errorPtr;
  };

  class [[nodiscard]] PendingCall final
  {
  public:
    explicit PendingCall(std::future<CallResult> future);
    ~PendingCall() = default;

    PendingCall(PendingCall&&) noexcept = default;
    PendingCall& operator=(PendingCall&&) noexcept = default;
    PendingCall(PendingCall const&) = delete;
    PendingCall& operator=(PendingCall const&) = delete;

    bool isReady();
    bool tryWaitFor(std::chrono::milliseconds timeout);
    CallResult take();

  private:
    std::future<CallResult> _future;
  };

  /** Explicit-address client. Calls run on bounded worker futures, so a test
   * drives only the Aobus owner executor and never a global/default GLib loop.
   */
  class [[nodiscard]] BusClient final
  {
  public:
    explicit BusClient(std::string const& address);
    ~BusClient();

    BusClient(BusClient const&) = delete;
    BusClient& operator=(BusClient const&) = delete;
    BusClient(BusClient&&) = delete;
    BusClient& operator=(BusClient&&) = delete;

    // Borrowed for protocol-level observers; the client outlives registrations.
    ::GDBusConnection* nativeConnection() const noexcept { return _connection; }

    PendingCall callAsync(std::string destination,
                          std::string interfaceName,
                          std::string methodName,
                          ::GVariant* parameters,
                          ::GVariantType const* replyType,
                          std::chrono::milliseconds timeout = std::chrono::seconds{2});

  private:
    ::GDBusConnection* _connection = nullptr;
    ::GMainContext* _context = nullptr;
  };

  CallResult awaitCall(PendingCall& call,
                       rt::test::QueuedExecutor& executor,
                       std::chrono::milliseconds timeout = std::chrono::seconds{3});
  CallResult awaitCallWithoutOwnerProgress(PendingCall& call,
                                           std::chrono::milliseconds timeout = std::chrono::seconds{3});
} // namespace ao::systemmedia::test
