// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "systemmedia/test/linux/MprisTestSupport.h"

#include "async/testing/ExecutorTestSupport.h"
#include <ao/async/Subscription.h>
#include <ao/rt/playback/PlaybackEvents.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/systemmedia/linux/MprisBridge.h>
#include <ao/utility/Raii.h>

#include <catch2/catch_test_macros.hpp>
#include <gio/gio.h>
#include <gsl-lite/gsl-lite.hpp>
#include <signal.h> // NOLINT(modernize-deprecated-headers) -- POSIX SIGSTOP/SIGCONT require this header.

#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <ios>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>

namespace ao::systemmedia::test
{
  namespace
  {
    struct GObjectDeleter final
    {
      void operator()(void* object) const noexcept
      {
        if (object != nullptr)
        {
          ::g_object_unref(object);
        }
      }
    };

    struct GFreeDeleter final
    {
      void operator()(void* value) const noexcept { g_free(value); }
    };

    using ObjectPtr = std::unique_ptr<void, GObjectDeleter>;
    using FreePtr = std::unique_ptr<char, GFreeDeleter>;

    std::string errorMessage(::GError const* error, std::string_view const fallback)
    {
      return error != nullptr ? std::string{error->message} : std::string{fallback};
    }

    std::string readDaemonAddress(::GInputStream* const stream)
    {
      auto const dataStreamPtr = ObjectPtr{::g_data_input_stream_new(stream)};
      ::GError* error = nullptr;
      ::gsize length = 0;
      auto const linePtr =
        FreePtr{::g_data_input_stream_read_line(G_DATA_INPUT_STREAM(dataStreamPtr.get()), &length, nullptr, &error)};
      auto const errorPtr = detail::ErrorPtr{error};

      if (!linePtr || length == 0)
      {
        throw std::runtime_error{errorMessage(error, "dbus-daemon did not publish an address")};
      }

      return std::string{linePtr.get(), length};
    }

    // sockaddr_un caps Unix socket paths at 108 bytes, and an inherited
    // TMPDIR/TEST_TMPDIR root can already exceed that budget. The daemon
    // therefore listens in a fixture-owned short directory directly under
    // /tmp; cleanup removes the whole directory so a force-killed daemon
    // cannot leak its socket file into the shared /tmp root.
    std::filesystem::path createOwnedSocketDirectory()
    {
      auto device = std::random_device{};
      auto distribution = std::uniform_int_distribution<std::uint64_t>{};

      for (std::uint32_t attempt = 0; attempt != 100; ++attempt)
      {
        auto const candidate = std::filesystem::path{"/tmp"} / std::format("ao-mpris-{:016x}", distribution(device));

        if (auto error = std::error_code{}; std::filesystem::create_directory(candidate, error))
        {
          return candidate;
        }
      }

      throw std::runtime_error{"Could not create a private D-Bus socket directory"};
    }
  } // namespace

  namespace detail
  {
    void GErrorDeleter::operator()(::GError* const error) const noexcept
    {
      ::g_error_free(error);
    }

    void GVariantDeleter::operator()(::GVariant* const value) const noexcept
    {
      ::g_variant_unref(value);
    }
  } // namespace detail

  MprisBridge::PlaybackSource FakePlaybackSource::source()
  {
    return {
      .snapshot = [this] -> rt::PlaybackSnapshot const& { return _snapshot; },
      .onSnapshot =
        [this](rt::PlaybackSnapshotObserver observer)
      {
        _observer = std::move(observer);
        return async::Subscription{[this] { _observer = nullptr; }};
      },
      .elapsed = [this] { return _snapshot.transport.elapsed; },
    };
  }

  void FakePlaybackSource::setSnapshot(rt::PlaybackSnapshot snapshot)
  {
    _snapshot = std::move(snapshot);
  }

  void FakePlaybackSource::publish(rt::PlaybackSnapshot snapshot)
  {
    setSnapshot(std::move(snapshot));
    REQUIRE(_observer);
    _observer(_snapshot);
  }

  PrivateBus::PrivateBus(std::chrono::milliseconds const startupTimeout)
    : PrivateBus{std::string{}, startupTimeout}
  {
  }

  PrivateBus::PrivateBus(std::string const& listenAddress, std::chrono::milliseconds const startupTimeout)
  {
    try
    {
      // The pinned daemon's --session default can refer to a host-only configuration.
      // Own the policy instead, with no activation directories or host configuration includes.
      _socketDirectory = createOwnedSocketDirectory();
      auto const configPath = _directory.path() / "bus.conf";
      auto config = std::ofstream{configPath, std::ios::binary};
      config.exceptions(std::ios::failbit | std::ios::badbit);
      config << R"(<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=)"
             << _socketDirectory.string() << R"(</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow own="*"/>
    <allow send_destination="*"/>
    <allow receive_sender="*"/>
  </policy>
</busconfig>
)";
      config.close();

      auto const configOption = "--config-file=" + configPath.string();
      auto const addressOption = "--address=" + listenAddress;
      auto const* daemon = std::getenv("AOBUS_TEST_DBUS_DAEMON");

      if (daemon == nullptr)
      {
#ifdef AOBUS_BAZEL_TUI_EXECUTABLE
        throw std::runtime_error{"Bazel MPRIS tests require AOBUS_TEST_DBUS_DAEMON"};
#else
        daemon = "dbus-daemon";
#endif
      }
      else if (!std::filesystem::path{daemon}.is_absolute() || !std::filesystem::is_regular_file(daemon))
      {
        throw std::runtime_error{"Invalid AOBUS_TEST_DBUS_DAEMON for MPRIS tests"};
      }

      ::GError* error = nullptr;
      // Inherit stderr so a startup failure retains the daemon's diagnostic in test output.
      _process = ::g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE,
                                    &error,
                                    daemon,
                                    configOption.c_str(),
                                    "--nofork",
                                    "--print-address",
                                    listenAddress.empty() ? nullptr : addressOption.c_str(),
                                    nullptr);
      auto const errorPtr = detail::ErrorPtr{error};

      if (_process == nullptr)
      {
        throw std::runtime_error{errorMessage(error, "Could not launch dbus-daemon")};
      }

      auto* const output = ::g_subprocess_get_stdout_pipe(_process);
      auto outputPtr = ObjectPtr{g_object_ref(output)};
      auto addressFuture =
        std::async(std::launch::async,
                   [outputPtr = std::move(outputPtr)] { return readDaemonAddress(G_INPUT_STREAM(outputPtr.get())); });

      if (addressFuture.wait_for(startupTimeout) != std::future_status::ready)
      {
        stopNoThrow();

        try
        {
          std::ignore = addressFuture.get();
        }
        catch (...)
        {
          // Forced EOF can fail the reader; the timeout remains the startup failure.
          std::ignore = std::current_exception();
        }

        throw std::runtime_error{"Timed out waiting for dbus-daemon address"};
      }

      _address = addressFuture.get();
      _pid = parsePid(::g_subprocess_get_identifier(_process));
    }
    catch (...)
    {
      stopNoThrow();

      if (_process != nullptr)
      {
        ::g_object_unref(_process);
        _process = nullptr;
      }

      throw;
    }
  }

  PrivateBus::~PrivateBus()
  {
    stopNoThrow();

    if (_process != nullptr)
    {
      ::g_object_unref(_process);
    }
  }

  std::string const& PrivateBus::address() const noexcept
  {
    return _address;
  }

  void PrivateBus::stall(std::chrono::milliseconds const timeout)
  {
    if (_stopped)
    {
      throw std::logic_error{"Cannot stall a stopped private bus"};
    }

    if (!_stalled)
    {
      ::g_subprocess_send_signal(_process, SIGSTOP);
      // Cleanup must issue SIGCONT even if confirmation itself fails.
      _stalled = true;
      waitForStoppedState(true, timeout);
    }
  }

  void PrivateBus::resume(std::chrono::milliseconds const timeout)
  {
    if (_stopped || !_stalled)
    {
      return;
    }

    ::g_subprocess_send_signal(_process, SIGCONT);
    waitForStoppedState(false, timeout);
    _stalled = false;
  }

  void PrivateBus::stop()
  {
    if (_stopped)
    {
      return;
    }

    resume();
    ::g_subprocess_force_exit(_process);
    ::GError* error = nullptr;
    auto const waited = ::g_subprocess_wait(_process, nullptr, &error);
    auto const errorPtr = detail::ErrorPtr{error};

    if (waited == FALSE)
    {
      throw std::runtime_error{errorMessage(error, "Could not reap private dbus-daemon")};
    }

    _stopped = true;
    removeSocketDirectoryNoThrow();
  }

  ::pid_t PrivateBus::parsePid(char const* const identifier)
  {
    if (identifier == nullptr)
    {
      throw std::runtime_error{"dbus-daemon did not expose its child identifier"};
    }

    ::pid_t pid = 0;
    auto const text = std::string_view{identifier};
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), pid);

    if (error != std::errc{} || end != text.data() + text.size() || pid <= 0)
    {
      throw std::runtime_error{"dbus-daemon child identifier is not a PID"};
    }

    return pid;
  }

  bool PrivateBus::isProcessStopped() const
  {
    auto input = std::ifstream{std::filesystem::path{"/proc"} / std::to_string(_pid) / "stat"};
    auto line = std::string{};
    std::getline(input, line);
    auto const commandEnd = line.rfind(')');
    return commandEnd != std::string::npos && commandEnd + 2 < line.size() &&
           (line[commandEnd + 2] == 'T' || line[commandEnd + 2] == 't');
  }

  void PrivateBus::waitForStoppedState(bool const expected, std::chrono::milliseconds const timeout) const
  {
    auto const deadline = std::chrono::steady_clock::now() + timeout;

    while (isProcessStopped() != expected)
    {
      if (std::chrono::steady_clock::now() >= deadline)
      {
        throw std::runtime_error{expected ? "Timed out stopping private dbus-daemon"
                                          : "Timed out resuming private dbus-daemon"};
      }

      std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
  }

  void PrivateBus::resumeNoThrow() noexcept
  {
    if (_process != nullptr && !_stopped && _stalled)
    {
      ::g_subprocess_send_signal(_process, SIGCONT);
      _stalled = false;
    }
  }

  void PrivateBus::stopNoThrow() noexcept
  {
    if (_process != nullptr && !_stopped)
    {
      resumeNoThrow();
      ::g_subprocess_force_exit(_process);
      std::ignore = ::g_subprocess_wait(_process, nullptr, nullptr);
      _stopped = true;
    }

    removeSocketDirectoryNoThrow();
  }

  void PrivateBus::removeSocketDirectoryNoThrow() noexcept
  {
    if (_socketDirectory.empty())
    {
      return;
    }

    // A force-exited daemon cannot unlink its socket, so removing the owned
    // directory is what retires the socket file after the reaping above.
    auto error = std::error_code{};
    std::ignore = std::filesystem::remove_all(_socketDirectory, error);
    _socketDirectory.clear();
  }

  VariantPtr takeVariant(::GVariant* const value)
  {
    return VariantPtr{value};
  }

  CallResult::CallResult(::GVariant* const value, ::GError* const error)
    : _valuePtr{value}, _errorPtr{error}
  {
  }

  CallResult::operator bool() const noexcept
  {
    return _valuePtr != nullptr && _errorPtr == nullptr;
  }

  ::GVariant* CallResult::value() const noexcept
  {
    return _valuePtr.get();
  }

  ::GError* CallResult::error() const noexcept
  {
    return _errorPtr.get();
  }

  std::string CallResult::errorMessage() const
  {
    return _errorPtr ? std::string{_errorPtr->message} : std::string{};
  }

  std::string CallResult::remoteErrorName() const
  {
    if (!_errorPtr)
    {
      return {};
    }

    auto const namePtr = FreePtr{::g_dbus_error_get_remote_error(_errorPtr.get())};
    return namePtr ? std::string{namePtr.get()} : std::string{};
  }

  bool CallResult::isTimeout() const noexcept
  {
    return _errorPtr && ::g_error_matches(_errorPtr.get(), G_IO_ERROR, G_IO_ERROR_TIMED_OUT) == TRUE;
  }

  PendingCall::PendingCall(std::future<CallResult> future)
    : _future{std::move(future)}
  {
  }

  bool PendingCall::isReady()
  {
    return _future.wait_for(std::chrono::milliseconds{0}) == std::future_status::ready;
  }

  bool PendingCall::tryWaitFor(std::chrono::milliseconds const timeout)
  {
    return _future.wait_for(timeout) == std::future_status::ready;
  }

  CallResult PendingCall::take()
  {
    return _future.get();
  }

  BusClient::BusClient(std::string const& address)
  {
    auto contextPtr = utility::makeUniquePtr<::g_main_context_unref>(::g_main_context_new());
    ::g_main_context_push_thread_default(contextPtr.get());
    auto const popContext =
      gsl_lite::finally([context = contextPtr.get()] { ::g_main_context_pop_thread_default(context); });
    ::GError* error = nullptr;
    _connection = ::g_dbus_connection_new_for_address_sync(
      address.c_str(),
      static_cast<::GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                          G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
      nullptr,
      nullptr,
      &error);
    auto const errorPtr = detail::ErrorPtr{error};

    if (_connection == nullptr)
    {
      throw std::runtime_error{errorMessage(error, "Could not connect private-bus client")};
    }

    ::g_dbus_connection_set_exit_on_close(_connection, FALSE);
    _context = contextPtr.release();
  }

  BusClient::~BusClient()
  {
    // Only client cleanup dispatches this private context. Active protocol
    // tests never pump the frontend/default GLib context. Drain closed signals
    // so a stopped context cannot retain its connection through queued sources.
    ::g_main_context_push_thread_default(_context);
    bool closeFinished = false;
    bool isClosed = false;
    auto const closedHandler = ::g_signal_connect_data(
      _connection,
      "closed",
      G_CALLBACK(+[](::GDBusConnection*, ::gboolean, ::GError*, ::gpointer data) { *static_cast<bool*>(data) = true; }),
      &isClosed,
      nullptr,
      static_cast<::GConnectFlags>(0));
    isClosed = ::g_dbus_connection_is_closed(_connection) != 0;
    ::g_dbus_connection_close(
      _connection,
      nullptr,
      [](::GObject* object, ::GAsyncResult* result, void* data)
      {
        std::ignore = ::g_dbus_connection_close_finish(G_DBUS_CONNECTION(object), result, nullptr);
        *static_cast<bool*>(data) = true;
      },
      &closeFinished);

    while (!closeFinished || !isClosed)
    {
      std::ignore = ::g_main_context_iteration(_context, TRUE);
    }

    while (::g_main_context_iteration(_context, FALSE) == TRUE)
    {
    }

    ::g_signal_handler_disconnect(_connection, closedHandler);
    ::g_main_context_pop_thread_default(_context);
    ::g_object_unref(_connection);
    ::g_main_context_unref(_context);
  }

  PendingCall BusClient::callAsync(std::string destination,
                                   std::string interfaceName,
                                   std::string methodName,
                                   ::GVariant* const parameters,
                                   ::GVariantType const* const replyType,
                                   std::chrono::milliseconds const timeout)
  {
    auto connectionPtr = ObjectPtr{g_object_ref(_connection)};
    auto parametersPtr = VariantPtr{parameters != nullptr ? ::g_variant_ref_sink(parameters) : nullptr};
    return PendingCall{std::async(std::launch::async,
                                  [connectionPtr = std::move(connectionPtr),
                                   destination = std::move(destination),
                                   interfaceName = std::move(interfaceName),
                                   methodName = std::move(methodName),
                                   parametersPtr = std::move(parametersPtr),
                                   replyType,
                                   timeout]
                                  {
                                    ::GError* error = nullptr;
                                    auto* const value =
                                      ::g_dbus_connection_call_sync(G_DBUS_CONNECTION(connectionPtr.get()),
                                                                    destination.c_str(),
                                                                    "/org/mpris/MediaPlayer2",
                                                                    interfaceName.c_str(),
                                                                    methodName.c_str(),
                                                                    parametersPtr.get(),
                                                                    replyType,
                                                                    G_DBUS_CALL_FLAGS_NONE,
                                                                    static_cast<std::int32_t>(timeout.count()),
                                                                    nullptr,
                                                                    &error);

                                    return CallResult{value, error};
                                  })};
  }

  CallResult awaitCall(PendingCall& call, rt::test::QueuedExecutor& executor, std::chrono::milliseconds const timeout)
  {
    if (!executor.tryDrainUntil([&call] { return call.isReady(); }, timeout))
    {
      throw std::runtime_error{"Timed out awaiting private-bus call while driving owner executor"};
    }

    return call.take();
  }

  CallResult awaitCallWithoutOwnerProgress(PendingCall& call, std::chrono::milliseconds const timeout)
  {
    if (!call.tryWaitFor(timeout))
    {
      throw std::runtime_error{"Timed out awaiting private-bus call without owner progress"};
    }

    return call.take();
  }
} // namespace ao::systemmedia::test
