// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "runtime/testing/PlaybackUiTestSupport.h"
#include "systemmedia/test/linux/MprisTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/async/Subscription.h>
#include <ao/audio/Transport.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackEvents.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/systemmedia/linux/MprisBridge.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/utility/Raii.h>
#include <ao/utility/ScopedRegistration.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <gio/gio.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace ao::systemmedia::test
{
  namespace
  {
    constexpr auto kRootInterface = "org.mpris.MediaPlayer2";
    constexpr auto kPlayerInterface = "org.mpris.MediaPlayer2.Player";
    constexpr auto kPropertiesInterface = "org.freedesktop.DBus.Properties";

    MprisBridgeOptions optionsFor(PrivateBus const& bus,
                                  std::string busName = "org.mpris.MediaPlayer2.aobus.integration",
                                  bool const uniqueInstance = false,
                                  std::string identity = "Aobus Integration")
    {
      return {
        .busName = std::move(busName),
        .identity = std::move(identity),
        .desktopEntry = "aobus-integration",
        .uniqueInstance = uniqueInstance,
        .optBusAddress = bus.address(),
      };
    }

    void startAndAwait(MprisBridge& bridge, rt::test::QueuedExecutor& executor)
    {
      bridge.start();
      CHECK_FALSE(bridge.isActive());
      REQUIRE(executor.tryDrainUntil([&bridge] { return bridge.isActive(); }));
      REQUIRE_FALSE(bridge.busName().empty());
    }

    void requireUnitReply(CallResult const& result)
    {
      REQUIRE(result);
      REQUIRE(result.value() != nullptr);
      CHECK(::g_variant_is_of_type(result.value(), G_VARIANT_TYPE("()")) == TRUE);
    }

    VariantPtr getReplyValue(CallResult const& result)
    {
      REQUIRE(result);
      REQUIRE(result.value() != nullptr);
      REQUIRE(::g_variant_is_of_type(result.value(), G_VARIANT_TYPE("(v)")) == TRUE);
      auto boxedPtr = takeVariant(::g_variant_get_child_value(result.value(), 0));
      REQUIRE(boxedPtr);
      return takeVariant(::g_variant_get_variant(boxedPtr.get()));
    }

    std::string requireStringGet(CallResult const& result)
    {
      auto const valuePtr = getReplyValue(result);
      REQUIRE(::g_variant_is_of_type(valuePtr.get(), G_VARIANT_TYPE_STRING) == TRUE);
      return std::string{::g_variant_get_string(valuePtr.get(), nullptr)};
    }

    PendingCall getProperty(BusClient& client,
                            std::string const& destination,
                            std::string_view const interfaceName,
                            std::string_view const propertyName)
    {
      auto const interfaceText = std::string{interfaceName};
      auto const propertyText = std::string{propertyName};
      return client.callAsync(destination,
                              kPropertiesInterface,
                              "Get",
                              ::g_variant_new("(ss)", interfaceText.c_str(), propertyText.c_str()),
                              G_VARIANT_TYPE("(v)"));
    }

    void checkRemoteError(CallResult const& result, std::string_view const expectedName)
    {
      REQUIRE_FALSE(result);
      REQUIRE(result.error() != nullptr);
      CHECK(result.remoteErrorName() == expectedName);
      CHECK_FALSE(result.isTimeout());
    }

    bool hasBusOwner(::GDBusConnection* connection, std::string const& name)
    {
      ::GError* error = nullptr;
      auto result = CallResult{::g_dbus_connection_call_sync(connection,
                                                             "org.freedesktop.DBus",
                                                             "/org/freedesktop/DBus",
                                                             "org.freedesktop.DBus",
                                                             "NameHasOwner",
                                                             ::g_variant_new("(s)", name.c_str()),
                                                             G_VARIANT_TYPE("(b)"),
                                                             G_DBUS_CALL_FLAGS_NONE,
                                                             2000,
                                                             nullptr,
                                                             &error),
                               error};
      REQUIRE(result);
      ::gboolean owned = FALSE;
      ::g_variant_get(result.value(), "(b)", &owned);
      return owned == TRUE;
    }

    std::uint32_t changeBusName(::GDBusConnection* connection, char const* method, std::string const& name)
    {
      ::GError* error = nullptr;
      auto result = CallResult{::g_dbus_connection_call_sync(connection,
                                                             "org.freedesktop.DBus",
                                                             "/org/freedesktop/DBus",
                                                             "org.freedesktop.DBus",
                                                             method,
                                                             method == std::string_view{"RequestName"}
                                                               ? ::g_variant_new("(su)", name.c_str(), 0U)
                                                               : ::g_variant_new("(s)", name.c_str()),
                                                             G_VARIANT_TYPE("(u)"),
                                                             G_DBUS_CALL_FLAGS_NONE,
                                                             2000,
                                                             nullptr,
                                                             &error),
                               error};
      REQUIRE(result);
      ::guint32 reply = 0;
      ::g_variant_get(result.value(), "(u)", &reply);
      return reply;
    }
  } // namespace

  TEST_CASE("MprisBridge private bus - properties and native methods cross the owner executor", "[concurrency]")
  {
    auto const bus = PrivateBus{};
    auto fixture = rt::test::PlaybackUiFixture{};
    auto& runtime = fixture.runtime();
    auto& playback = runtime.playback();
    fixture.makePlaybackReady();
    auto const selected = fixture.addPlayableTrack("Selected row");
    REQUIRE(runtime.views().setSelection(fixture.viewId(), {selected}));
    auto& executor = fixture.executor();
    auto const ownerThread = std::this_thread::get_id();
    std::int32_t selectionStartCount = 0;
    bool selectionStartOnOwner = false;
    auto actions = uimodel::PlaybackActions{playback,
                                            [&]
                                            {
                                              ++selectionStartCount;
                                              selectionStartOnOwner =
                                                std::this_thread::get_id() == ownerThread && executor.isCurrent();
                                              return runtime.playSelectionInFocusedView().has_value();
                                            }};
    actions.bindFocusedSelection(runtime.workspace(), runtime.views());
    std::int32_t raiseCount = 0;
    std::int32_t quitCount = 0;
    bool raiseOnOwner = false;
    auto bridge = MprisBridge{executor,
                              playback,
                              actions,
                              MprisBridge::Callbacks{
                                .raise =
                                  [&]
                                {
                                  ++raiseCount;
                                  raiseOnOwner = std::this_thread::get_id() == ownerThread && executor.isCurrent();
                                  return true;
                                },
                                .quit = [&quitCount] { ++quitCount; },
                              },
                              optionsFor(bus)};
    startAndAwait(bridge, executor);
    auto const destination = std::string{bridge.busName()};
    auto client = BusClient{bus.address()};

    auto identityCall = getProperty(client, destination, kRootInterface, "Identity");
    executor.checkQueued();
    CHECK_FALSE(identityCall.isReady());
    auto const identityReply = awaitCall(identityCall, executor);
    CHECK(requireStringGet(identityReply) == "Aobus Integration");

    auto getAllCall = client.callAsync(
      destination, kPropertiesInterface, "GetAll", ::g_variant_new("(s)", kRootInterface), G_VARIANT_TYPE("(a{sv})"));
    auto getAllReply = awaitCall(getAllCall, executor);
    REQUIRE(getAllReply);
    REQUIRE(::g_variant_is_of_type(getAllReply.value(), G_VARIANT_TYPE("(a{sv})")) == TRUE);
    auto propertiesPtr = takeVariant(::g_variant_get_child_value(getAllReply.value(), 0));
    REQUIRE(propertiesPtr);
    CHECK(::g_variant_n_children(propertiesPtr.get()) == 9);
    auto allIdentityPtr = takeVariant(::g_variant_lookup_value(propertiesPtr.get(), "Identity", G_VARIANT_TYPE_STRING));
    REQUIRE(allIdentityPtr);
    CHECK(std::string_view{::g_variant_get_string(allIdentityPtr.get(), nullptr)} == "Aobus Integration");
    auto canQuitPtr = takeVariant(::g_variant_lookup_value(propertiesPtr.get(), "CanQuit", G_VARIANT_TYPE_BOOLEAN));
    REQUIRE(canQuitPtr);
    CHECK(::g_variant_get_boolean(canQuitPtr.get()) == TRUE);

    auto volumeSetCall =
      client.callAsync(destination,
                       kPropertiesInterface,
                       "Set",
                       ::g_variant_new("(ssv)", kPlayerInterface, "Volume", ::g_variant_new_double(0.37)),
                       G_VARIANT_TYPE("()"));
    auto const volumeSetReply = awaitCall(volumeSetCall, executor);
    requireUnitReply(volumeSetReply);
    CHECK(playback.snapshot().transport.volume.level == Catch::Approx{0.37F});

    auto volumeGetCall = getProperty(client, destination, kPlayerInterface, "Volume");
    auto const volumeGetReply = awaitCall(volumeGetCall, executor);
    auto const volumePtr = getReplyValue(volumeGetReply);
    REQUIRE(::g_variant_is_of_type(volumePtr.get(), G_VARIANT_TYPE_DOUBLE) == TRUE);
    CHECK(::g_variant_get_double(volumePtr.get()) == Catch::Approx{0.37});

    auto readOnlyCall =
      client.callAsync(destination,
                       kPropertiesInterface,
                       "Set",
                       ::g_variant_new("(ssv)", kPlayerInterface, "PlaybackStatus", ::g_variant_new_string("Playing")),
                       G_VARIANT_TYPE("()"));
    auto const readOnlyReply = awaitCall(readOnlyCall, executor);
    // GDBus validates introspected access before forwarding to the owner.
    checkRemoteError(readOnlyReply, "org.freedesktop.DBus.Error.InvalidArgs");

    auto wrongTypeCall =
      client.callAsync(destination,
                       kPropertiesInterface,
                       "Set",
                       ::g_variant_new("(ssv)", kPlayerInterface, "Volume", ::g_variant_new_string("loud")),
                       G_VARIANT_TYPE("()"));
    auto const wrongTypeReply = awaitCall(wrongTypeCall, executor);
    checkRemoteError(wrongTypeReply, "org.freedesktop.DBus.Error.InvalidArgs");

    auto unknownCall = getProperty(client, destination, kPlayerInterface, "NotAProperty");
    auto const unknownReply = awaitCall(unknownCall, executor);
    checkRemoteError(unknownReply, "org.freedesktop.DBus.Error.InvalidArgs");

    executor.drain();
    auto raiseCall =
      client.callAsync(destination, kRootInterface, "Raise", ::g_variant_new("()"), G_VARIANT_TYPE("()"));
    executor.checkQueued();
    CHECK(raiseCount == 0);
    bool raisedInRequestTurn = false;
    executor.defer([&] { raisedInRequestTurn = raiseCount == 1; });
    auto const raiseReply = awaitCall(raiseCall, executor);
    requireUnitReply(raiseReply);
    executor.drain();
    CHECK(raisedInRequestTurn);
    CHECK(raiseCount == 1);
    CHECK(raiseOnOwner);
    CHECK(quitCount == 0);

    auto const previousRevision = playback.snapshot().transport.positionRevision;
    auto playCall =
      client.callAsync(destination, kPlayerInterface, "Play", ::g_variant_new("()"), G_VARIANT_TYPE("()"));
    executor.checkQueued();
    CHECK_FALSE(playCall.isReady());
    CHECK(selectionStartCount == 0);
    auto const playReply = awaitCall(playCall, executor);
    requireUnitReply(playReply);
    CHECK(selectionStartCount == 1);
    CHECK(selectionStartOnOwner);
    REQUIRE(fixture.tryWaitForPlayback(selected, previousRevision));
  }

  TEST_CASE("MprisBridge private bus - missing and refused Raise return NotSupported")
  {
    auto const hasRaise = GENERATE(false, true);
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    auto& executor = fixture.executor();
    std::int32_t raiseCount = 0;
    auto callbacks = MprisBridge::Callbacks{};

    if (hasRaise)
    {
      callbacks.raise = [&raiseCount]
      {
        ++raiseCount;
        return false;
      };
    }

    auto bridge = MprisBridge{executor, playback, actions, std::move(callbacks), optionsFor(bus)};
    startAndAwait(bridge, executor);
    auto const destination = std::string{bridge.busName()};
    auto client = BusClient{bus.address()};
    auto capabilityCall = getProperty(client, destination, kRootInterface, "CanRaise");
    auto const capabilityPtr = getReplyValue(awaitCall(capabilityCall, executor));
    REQUIRE(::g_variant_is_of_type(capabilityPtr.get(), G_VARIANT_TYPE_BOOLEAN) == TRUE);
    CHECK((::g_variant_get_boolean(capabilityPtr.get()) != 0) == hasRaise);
    CHECK(raiseCount == 0);

    auto raiseCall = client.callAsync(destination, kRootInterface, "Raise", nullptr, G_VARIANT_TYPE("()"));
    checkRemoteError(awaitCall(raiseCall, executor), "org.mpris.MediaPlayer2.Error.NotSupported");
    CHECK(raiseCount == (hasRaise ? 1 : 0));

    auto quitCall = client.callAsync(destination, kRootInterface, "Quit", nullptr, G_VARIANT_TYPE("()"));
    checkRemoteError(awaitCall(quitCall, executor), "org.mpris.MediaPlayer2.Error.NotSupported");
    CHECK(raiseCount == (hasRaise ? 1 : 0));
  }

  TEST_CASE("MprisBridge private bus - Play targets the visible selection or retained playback")
  {
    auto const bus = PrivateBus{};
    auto fixture = rt::test::PlaybackUiFixture{};
    fixture.makePlaybackReady();
    auto const other = fixture.addPlayableTrack("Another row");
    auto const selected = fixture.addPlayableTrack("Selected row");
    auto& runtime = fixture.runtime();
    auto& playback = runtime.playback();
    std::int32_t selectionStartCount = 0;
    auto actions = uimodel::PlaybackActions{playback,
                                            [&]
                                            {
                                              ++selectionStartCount;
                                              return runtime.playSelectionInFocusedView().has_value();
                                            }};
    actions.bindFocusedSelection(runtime.workspace(), runtime.views());
    auto& executor = fixture.executor();
    auto bridge = MprisBridge{executor, playback, actions, {}, optionsFor(bus)};
    startAndAwait(bridge, executor);
    auto const destination = std::string{bridge.busName()};
    auto client = BusClient{bus.address()};
    auto const canPlay = [&]
    {
      auto call = getProperty(client, destination, kPlayerInterface, "CanPlay");
      auto const valuePtr = getReplyValue(awaitCall(call, executor));
      REQUIRE(::g_variant_is_of_type(valuePtr.get(), G_VARIANT_TYPE_BOOLEAN) == TRUE);
      return ::g_variant_get_boolean(valuePtr.get()) != FALSE;
    };
    auto const runMethod = [&](char const* method)
    {
      auto call = client.callAsync(destination, kPlayerInterface, method, ::g_variant_new("()"), G_VARIANT_TYPE("()"));
      requireUnitReply(awaitCall(call, executor));
    };

    CHECK_FALSE(canPlay());
    runMethod("Play");
    runMethod("PlayPause");
    CHECK(selectionStartCount == 0);
    CHECK(playback.snapshot().transport.transport == audio::Transport::Idle);
    CHECK(playback.snapshot().transport.nowPlaying.trackId == kInvalidTrackId);

    REQUIRE(runtime.views().setSelection(fixture.viewId(), {selected}));
    CHECK(canPlay());
    REQUIRE(runtime.views().setFilter(fixture.viewId(), R"($title = "Another row")"));
    executor.drain();
    CHECK_FALSE(canPlay());
    runMethod("Play");
    CHECK(selectionStartCount == 0);
    CHECK(playback.snapshot().transport.nowPlaying.trackId == kInvalidTrackId);

    REQUIRE(runtime.views().setFilter(fixture.viewId(), ""));
    executor.drain();
    CHECK(canPlay());

    auto pendingPlay =
      client.callAsync(destination, kPlayerInterface, "Play", ::g_variant_new("()"), G_VARIANT_TYPE("()"));
    executor.checkQueued();
    REQUIRE(runtime.views().setSelection(fixture.viewId(), {}));
    requireUnitReply(awaitCall(pendingPlay, executor));
    CHECK(selectionStartCount == 0);
    CHECK(playback.snapshot().transport.nowPlaying.trackId == kInvalidTrackId);

    REQUIRE(runtime.views().setSelection(fixture.viewId(), {selected}));
    CHECK(canPlay());
    auto const previousRevision = playback.snapshot().transport.positionRevision;
    runMethod("Play");
    REQUIRE(fixture.tryWaitForPlayback(selected, previousRevision));
    REQUIRE(playback.snapshot().transport.transport == audio::Transport::Playing);
    CHECK(selectionStartCount == 1);

    REQUIRE(runtime.views().setSelection(fixture.viewId(), {}));
    auto const beforeRepeat = playback.snapshot().transport;
    CHECK(canPlay());
    runMethod("Play");
    CHECK(selectionStartCount == 1);
    CHECK(playback.snapshot().transport.transport == audio::Transport::Playing);
    CHECK(playback.snapshot().transport.occurrenceId == beforeRepeat.occurrenceId);
    CHECK(playback.snapshot().transport.positionRevision == beforeRepeat.positionRevision);

    auto const offset = std::chrono::milliseconds{250};
    playback.commands().seek(offset);
    executor.drain();
    REQUIRE(playback.snapshot().transport.elapsed == offset);
    REQUIRE(runtime.savePlaybackSession());
    playback.commands().stop();
    auto const restoredRes = runtime.restorePlaybackSession();
    REQUIRE(restoredRes);
    REQUIRE(restoredRes->restored);
    playback.commands().clearSequence();
    REQUIRE(playback.snapshot().transport.transport == audio::Transport::Idle);
    REQUIRE(playback.snapshot().transport.hasDeferredResume);
    REQUIRE(playback.snapshot().succession.currentTrackId == kInvalidTrackId);
    CHECK(canPlay());
    REQUIRE(runtime.views().setSelection(fixture.viewId(), {other}));
    runMethod("Play");
    REQUIRE(
      executor.tryDrainUntil([&] { return playback.snapshot().transport.transport == audio::Transport::Playing; }));
    CHECK(selectionStartCount == 1);
    CHECK(playback.snapshot().transport.nowPlaying.trackId == selected);
    CHECK(playback.snapshot().transport.elapsed == offset);
  }

  TEST_CASE("MprisBridge private bus - DesktopEntry is available only when configured")
  {
    auto const desktopEntry = std::string{GENERATE("", "aobus")};
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    auto options = optionsFor(bus);
    options.desktopEntry = desktopEntry;
    auto& executor = fixture.executor();
    auto bridge = MprisBridge{executor, playback, actions, {}, std::move(options)};
    startAndAwait(bridge, executor);
    auto const destination = std::string{bridge.busName()};
    auto client = BusClient{bus.address()};

    auto getAllCall = client.callAsync(
      destination, kPropertiesInterface, "GetAll", ::g_variant_new("(s)", kRootInterface), G_VARIANT_TYPE("(a{sv})"));
    auto getAllReply = awaitCall(getAllCall, executor);
    REQUIRE(getAllReply);
    auto const propertiesPtr = takeVariant(::g_variant_get_child_value(getAllReply.value(), 0));
    auto entryPtr = takeVariant(::g_variant_lookup_value(propertiesPtr.get(), "DesktopEntry", nullptr));
    auto canQuitPtr = takeVariant(::g_variant_lookup_value(propertiesPtr.get(), "CanQuit", G_VARIANT_TYPE_BOOLEAN));
    REQUIRE(canQuitPtr);
    CHECK(::g_variant_get_boolean(canQuitPtr.get()) == FALSE);

    auto getCall = getProperty(client, destination, kRootInterface, "DesktopEntry");
    auto const getReply = awaitCall(getCall, executor);
    auto introspectCall = client.callAsync(
      destination, "org.freedesktop.DBus.Introspectable", "Introspect", ::g_variant_new("()"), G_VARIANT_TYPE("(s)"));
    auto introspectReply = awaitCall(introspectCall, executor);
    REQUIRE(introspectReply);
    auto const xmlPtr = takeVariant(::g_variant_get_child_value(introspectReply.value(), 0));
    auto nodePtr = utility::makeUniquePtr<::g_dbus_node_info_unref>(
      ::g_dbus_node_info_new_for_xml(::g_variant_get_string(xmlPtr.get(), nullptr), nullptr));
    REQUIRE(nodePtr);
    auto* const root = ::g_dbus_node_info_lookup_interface(nodePtr.get(), kRootInterface);
    REQUIRE(root != nullptr);
    auto const* const entry = ::g_dbus_interface_info_lookup_property(root, "DesktopEntry");

    if (desktopEntry.empty())
    {
      CHECK_FALSE(entryPtr);
      CHECK(entry == nullptr);
      CHECK(::g_variant_n_children(propertiesPtr.get()) == 8);
      // GDBus rejects a property absent from introspection before owner dispatch.
      checkRemoteError(getReply, "org.freedesktop.DBus.Error.InvalidArgs");
      CHECK(getReply.errorMessage().contains("DesktopEntry"));
    }
    else
    {
      REQUIRE(entryPtr);
      REQUIRE(::g_variant_is_of_type(entryPtr.get(), G_VARIANT_TYPE_STRING) == TRUE);
      CHECK(std::string_view{::g_variant_get_string(entryPtr.get(), nullptr)} == "aobus");
      CHECK(requireStringGet(getReply) == "aobus");
      REQUIRE(entry != nullptr);
      CHECK(std::string_view{entry->signature} == "s");
      CHECK(entry->flags == G_DBUS_PROPERTY_INFO_FLAGS_READABLE);
      CHECK(::g_variant_n_children(propertiesPtr.get()) == 9);
    }
  }

  TEST_CASE("MprisBridge private bus - canonical and unique instances coexist")
  {
    constexpr auto kBaseName = "org.mpris.MediaPlayer2.aobus.multi";
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto canonicalActions = uimodel::PlaybackActions{playback, {}};
    auto firstActions = uimodel::PlaybackActions{playback, {}};
    auto secondActions = uimodel::PlaybackActions{playback, {}};
    auto& executor = fixture.executor();
    auto canonical =
      MprisBridge{executor, playback, canonicalActions, {}, optionsFor(bus, kBaseName, false, "Canonical")};
    auto first = MprisBridge{executor, playback, firstActions, {}, optionsFor(bus, kBaseName, true, "First unique")};
    auto second = MprisBridge{executor, playback, secondActions, {}, optionsFor(bus, kBaseName, true, "Second unique")};

    canonical.start();
    first.start();
    second.start();
    REQUIRE(executor.tryDrainUntil([&] { return canonical.isActive() && first.isActive() && second.isActive(); }));

    auto const canonicalName = std::string{canonical.busName()};
    auto const firstName = std::string{first.busName()};
    auto const secondName = std::string{second.busName()};
    CHECK(canonicalName == kBaseName);
    CHECK(firstName.starts_with(std::string{kBaseName} + ".instance"));
    CHECK(secondName.starts_with(std::string{kBaseName} + ".instance"));
    CHECK(firstName != secondName);
    CHECK(firstName != canonicalName);
    CHECK(secondName != canonicalName);

    auto client = BusClient{bus.address()};
    auto canonicalCall = getProperty(client, canonicalName, kRootInterface, "Identity");
    auto firstCall = getProperty(client, firstName, kRootInterface, "Identity");
    auto secondCall = getProperty(client, secondName, kRootInterface, "Identity");
    auto const canonicalReply = awaitCall(canonicalCall, executor);
    auto const firstReply = awaitCall(firstCall, executor);
    auto const secondReply = awaitCall(secondCall, executor);
    CHECK(requireStringGet(canonicalReply) == "Canonical");
    CHECK(requireStringGet(firstReply) == "First unique");
    CHECK(requireStringGet(secondReply) == "Second unique");
  }

  TEST_CASE("MprisBridge private bus - same-name contender cannot revoke or inherit the current owner", "[concurrency]")
  {
    constexpr auto kName = "org.mpris.MediaPlayer2.aobus.lifetime";
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    auto const client = BusClient{bus.address()};
    auto& executor = fixture.executor();
    auto ownerPtr =
      std::make_unique<MprisBridge>(executor, playback, actions, MprisBridge::Callbacks{}, optionsFor(bus, kName));
    ownerPtr->start();
    REQUIRE(executor.tryDrainUntil([&] { return ownerPtr->isActive(); }));
    REQUIRE(hasBusOwner(client.nativeConnection(), kName));
    executor.drain();
    REQUIRE(executor.queuedCount() == 0);

    std::int32_t subscribed = 0;
    auto source = MprisBridge::PlaybackSource{
      .snapshot = [&playback] -> rt::PlaybackSnapshot const& { return playback.snapshot(); },
      .onSnapshot =
        [&](rt::PlaybackSnapshotObserver)
      {
        ++subscribed;
        return async::Subscription{};
      },
      .elapsed = [&playback] { return playback.elapsed(); },
    };
    auto contenderPtr = std::make_unique<MprisBridge>(
      executor, playback, actions, MprisBridge::Callbacks{}, std::move(source), optionsFor(bus, kName));
    contenderPtr->start();
    // A separate private connection must fail with no queue: it cannot take
    // ownership even after the successful owner releases its name.
    executor.checkQueued();
    executor.drain();
    CHECK_FALSE(contenderPtr->isActive());
    CHECK(subscribed == 0);
    CHECK(ownerPtr->isActive());
    CHECK(hasBusOwner(client.nativeConnection(), kName));
    contenderPtr.reset();
    CHECK(ownerPtr->isActive());
    CHECK(hasBusOwner(client.nativeConnection(), kName));
    executor.drain();
    REQUIRE(executor.queuedCount() == 0);

    auto waitingContender = MprisBridge{executor, playback, actions, MprisBridge::Callbacks{}, optionsFor(bus, kName)};
    waitingContender.start();
    executor.checkQueued();
    executor.drain();
    CHECK_FALSE(waitingContender.isActive());
    ownerPtr.reset();
    CHECK_FALSE(hasBusOwner(client.nativeConnection(), kName));
    executor.drain();
    CHECK_FALSE(waitingContender.isActive());
    CHECK_FALSE(hasBusOwner(client.nativeConnection(), kName));

    auto replacement = MprisBridge{executor, playback, actions, {}, optionsFor(bus, kName)};
    startAndAwait(replacement, executor);
    CHECK(hasBusOwner(client.nativeConnection(), kName));
  }

  TEST_CASE("MprisBridge private bus - external ownership rejects a contender without queueing a promotion",
            "[concurrency]")
  {
    constexpr auto kName = "org.mpris.MediaPlayer2.aobus.external";
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    auto const peer = BusClient{bus.address()};
    auto const observer = BusClient{bus.address()};
    REQUIRE(changeBusName(peer.nativeConnection(), "RequestName", kName) == 1U);
    REQUIRE(hasBusOwner(observer.nativeConnection(), kName));
    auto& executor = fixture.executor();
    executor.drain();
    REQUIRE(executor.queuedCount() == 0);

    auto contenderPtr =
      std::make_unique<MprisBridge>(executor, playback, actions, MprisBridge::Callbacks{}, optionsFor(bus, kName));
    contenderPtr->start();
    executor.checkQueued();
    executor.drain();
    CHECK_FALSE(contenderPtr->isActive());
    CHECK(hasBusOwner(observer.nativeConnection(), kName));
    REQUIRE(changeBusName(peer.nativeConnection(), "ReleaseName", kName) == 1U);
    CHECK_FALSE(hasBusOwner(observer.nativeConnection(), kName));
    contenderPtr.reset();
    CHECK_FALSE(hasBusOwner(observer.nativeConnection(), kName));

    auto replacement = MprisBridge{executor, playback, actions, {}, optionsFor(bus, kName)};
    startAndAwait(replacement, executor);
    CHECK(hasBusOwner(observer.nativeConnection(), kName));
  }

  TEST_CASE("MprisBridge private bus - failed startup joins and permits replacement without resurrection",
            "[concurrency]")
  {
    enum class FailureStage : std::uint8_t
    {
      Snapshot,
      Artwork,
      Subscription,
    };
    auto const failureStage = GENERATE(FailureStage::Snapshot, FailureStage::Artwork, FailureStage::Subscription);
    constexpr auto kName = "org.mpris.MediaPlayer2.aobus.startup";
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    auto executor = rt::test::ManualExecutor{};
    auto const observer = BusClient{bus.address()};
    REQUIRE_FALSE(hasBusOwner(observer.nativeConnection(), kName));

    auto snapshot = rt::PlaybackSnapshot{};
    snapshot.transport.occurrenceId = rt::PlaybackOccurrenceId{1};
    snapshot.transport.nowPlaying = rt::NowPlayingInfo{.trackId = TrackId{1}, .coverArtId = ResourceId{11}};
    bool failStartup = false;
    std::int32_t snapshotReads = 0;
    std::int32_t subscriptions = 0;
    std::int32_t detachments = 0;
    std::int32_t requests = 0;
    std::int32_t cancellations = 0;
    auto requestedResourceId = ResourceId{kInvalidResourceId};
    auto capturedCompletion = MprisBridge::OnArtUrlReady{};
    auto bridge =
      MprisBridge{executor,
                  playback,
                  actions,
                  MprisBridge::Callbacks{
                    .requestArtUrl = [&](ResourceId const resourceId,
                                         MprisBridge::OnArtUrlReady complete) -> utility::ScopedRegistration
                    {
                      requestedResourceId = resourceId;
                      capturedCompletion = std::move(complete);
                      ++requests;

                      if (failStartup && failureStage == FailureStage::Artwork)
                      {
                        throw std::runtime_error{"startup failure"};
                      }

                      return utility::ScopedRegistration{[&]
                                                         {
                                                           ++cancellations;
                                                           capturedCompletion("file:///tmp/cancelled-art.png");
                                                         }};
                    },
                  },
                  MprisBridge::PlaybackSource{
                    .snapshot = [&] -> rt::PlaybackSnapshot const&
                    {
                      ++snapshotReads;

                      if (failStartup && failureStage == FailureStage::Snapshot)
                      {
                        throw std::runtime_error{"startup failure"};
                      }

                      return snapshot;
                    },
                    .onSnapshot =
                      [&](rt::PlaybackSnapshotObserver publish)
                    {
                      ++subscriptions;

                      if (failStartup && failureStage == FailureStage::Subscription)
                      {
                        // The new bridge subscribes before requesting its initial art.
                        // Publish a new cover while subscribing to prove that rollback
                        // cancels an already outstanding artwork request.
                        auto changed = snapshot;
                        changed.transport.nowPlaying.trackId = TrackId{2};
                        changed.transport.nowPlaying.coverArtId = ResourceId{22};
                        publish(changed);
                        throw std::runtime_error{"startup failure"};
                      }

                      return async::Subscription{[&] { ++detachments; }};
                    },
                    .elapsed = [&playback] { return playback.elapsed(); },
                  },
                  optionsFor(bus, kName)};
    REQUIRE(snapshotReads == 1);
    // Construction reads a valid snapshot; failure starts only in the acquired
    // callback, delivered to this test by the throwing ManualExecutor turn.
    failStartup = true;
    bridge.start();
    CHECK_FALSE(bridge.isActive());
    executor.checkQueued();
    REQUIRE_THROWS_WITH(executor.tryRunOne(), "startup failure");
    executor.runUntilIdle();
    CHECK_FALSE(bridge.isActive());
    CHECK(bridge.busName().empty());
    CHECK_FALSE(hasBusOwner(observer.nativeConnection(), kName));
    CHECK(subscriptions == (failureStage == FailureStage::Snapshot ? 0 : 1));
    CHECK(requests == (failureStage == FailureStage::Snapshot ? 0 : 1));
    CHECK(cancellations == (failureStage == FailureStage::Subscription ? 1 : 0));
    CHECK(detachments == (failureStage == FailureStage::Artwork ? 1 : 0));

    if (failureStage != FailureStage::Snapshot)
    {
      CHECK(requestedResourceId == (failureStage == FailureStage::Subscription ? ResourceId{22} : ResourceId{11}));
      REQUIRE(capturedCompletion);
    }
    else
    {
      CHECK(requestedResourceId == kInvalidResourceId);
    }

    failStartup = false;

    if (capturedCompletion)
    {
      capturedCompletion("file:///tmp/late-art.png");
      CHECK(bridge.metadataSnapshot().artUrl.empty());
    }

    auto const readsAfterFailure = snapshotReads;
    bridge.start();
    executor.runUntilIdle();
    CHECK_FALSE(bridge.isActive());
    CHECK(bridge.busName().empty());
    CHECK_FALSE(hasBusOwner(observer.nativeConnection(), kName));
    CHECK(snapshotReads == readsAfterFailure);
    CHECK(requests == (failureStage == FailureStage::Snapshot ? 0 : 1));

    auto replacement = MprisBridge{executor, playback, actions, {}, optionsFor(bus, kName)};
    replacement.start();
    REQUIRE(executor.tryDrainUntil([&] { return replacement.isActive(); }));
    CHECK(replacement.busName() == kName);
    CHECK(hasBusOwner(observer.nativeConnection(), kName));
    CHECK_FALSE(bridge.isActive());
  }

  TEST_CASE("MprisBridge private bus - replacement survives retiring an unsettled or acquired owner", "[concurrency]")
  {
    constexpr auto kName = "org.mpris.MediaPlayer2.aobus.retirement";
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    auto const observer = BusClient{bus.address()};
    auto& executor = fixture.executor();
    bool settleFirst = false;

    SECTION("before acquisition")
    {
      settleFirst = false;
    }

    SECTION("after acquisition")
    {
      settleFirst = true;
    }

    {
      auto first = MprisBridge{executor, playback, actions, {}, optionsFor(bus, kName)};
      first.start();

      if (settleFirst)
      {
        REQUIRE(executor.tryDrainUntil([&] { return first.isActive(); }));
        CHECK(hasBusOwner(observer.nativeConnection(), kName));
      }
      else
      {
        CHECK_FALSE(first.isActive());
      }
    }

    auto replacement = MprisBridge{executor, playback, actions, {}, optionsFor(bus, kName)};
    startAndAwait(replacement, executor);
    executor.drain();
    CHECK(replacement.isActive());
    CHECK(hasBusOwner(observer.nativeConnection(), kName));
  }

  TEST_CASE("MprisBridge private bus - Quit replies before deferred host destruction", "[concurrency]")
  {
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    auto& executor = fixture.executor();
    auto bridgePtr = std::unique_ptr<MprisBridge>{};
    bool quitOnOwner = false;
    bool destroyed = false;
    auto callbacks = MprisBridge::Callbacks{
      .quit =
        [&]
      {
        quitOnOwner = executor.isCurrent();
        bridgePtr.reset();
        destroyed = true;
      },
    };
    bridgePtr = std::make_unique<MprisBridge>(executor, playback, actions, std::move(callbacks), optionsFor(bus));
    startAndAwait(*bridgePtr, executor);
    auto const destination = std::string{bridgePtr->busName()};
    auto client = BusClient{bus.address()};

    auto quitCall = client.callAsync(destination, kRootInterface, "Quit", ::g_variant_new("()"), G_VARIANT_TYPE("()"));
    auto const quitReply = awaitCall(quitCall, executor);
    requireUnitReply(quitReply);
    REQUIRE(executor.tryDrainUntil([&] { return destroyed; }));
    CHECK(quitOnOwner);
    CHECK_FALSE(bridgePtr);
  }

  TEST_CASE("MprisBridge private bus - queued invocation outlives native join without host access", "[concurrency]")
  {
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    std::int32_t raiseCount = 0;
    auto& executor = fixture.executor();
    auto bridgePtr = std::make_unique<MprisBridge>(executor,
                                                   playback,
                                                   actions,
                                                   MprisBridge::Callbacks{
                                                     .raise =
                                                       [&]
                                                     {
                                                       ++raiseCount;
                                                       return true;
                                                     },
                                                   },
                                                   optionsFor(bus));
    startAndAwait(*bridgePtr, executor);
    executor.drain();
    REQUIRE(executor.queuedCount() == 0);
    auto const destination = std::string{bridgePtr->busName()};
    auto client = BusClient{bus.address()};

    auto heldCall = client.callAsync(destination, kRootInterface, "Raise", ::g_variant_new("()"), G_VARIANT_TYPE("()"));
    executor.checkQueued();
    CHECK_FALSE(heldCall.isReady());

    auto const retirementStart = std::chrono::steady_clock::now();
    bridgePtr->retire();
    bridgePtr.reset();
    auto const retirementElapsed = std::chrono::steady_clock::now() - retirementStart;
    CHECK(retirementElapsed < std::chrono::seconds{2});

    auto const heldReply = awaitCallWithoutOwnerProgress(heldCall);
    checkRemoteError(heldReply, "org.freedesktop.DBus.Error.NoReply");
    CHECK((heldReply.errorMessage().contains("disconnected") || heldReply.errorMessage().contains("closed")));
    CHECK(raiseCount == 0);

    executor.drain();
    CHECK(raiseCount == 0);
  }

  TEST_CASE("MprisBridge private bus - an empty address disables admission")
  {
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    std::int32_t subscriptionCount = 0;
    auto source = MprisBridge::PlaybackSource{
      .snapshot = [&playback] -> rt::PlaybackSnapshot const& { return playback.snapshot(); },
      .onSnapshot =
        [&](rt::PlaybackSnapshotObserver observer)
      {
        ++subscriptionCount;
        return playback.events().onSnapshot(std::move(observer));
      },
      .elapsed = [&playback] { return playback.elapsed(); },
    };
    auto options = MprisBridgeOptions{.optBusAddress = std::string{}};
    auto bridge = MprisBridge{fixture.executor(), playback, actions, {}, std::move(source), std::move(options)};

    bridge.start();
    CHECK_FALSE(bridge.isActive());
    CHECK(subscriptionCount == 0);
  }

  TEST_CASE("MprisBridge private bus - a Unix candidate survives an autolaunch fallback", "[concurrency]")
  {
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    auto& executor = fixture.executor();
    auto control =
      MprisBridge{executor, playback, actions, {}, optionsFor(bus, "org.mpris.MediaPlayer2.aobus.allowed")};
    startAndAwait(control, executor);

    auto options = optionsFor(bus, "org.mpris.MediaPlayer2.aobus.mixed");
    options.optBusAddress = bus.address() + ";autolaunch:";
    auto bridge = MprisBridge{executor, playback, actions, {}, std::move(options)};
    startAndAwait(bridge, executor);
    CHECK(bridge.busName() == "org.mpris.MediaPlayer2.aobus.mixed");
    CHECK(control.isActive());
  }

  TEST_CASE("MprisBridge private bus - invalid addresses degrade without interests", "[concurrency]")
  {
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    std::int32_t subscriptionCount = 0;
    auto source = MprisBridge::PlaybackSource{
      .snapshot = [&playback] -> rt::PlaybackSnapshot const& { return playback.snapshot(); },
      .onSnapshot =
        [&](rt::PlaybackSnapshotObserver observer)
      {
        ++subscriptionCount;
        return playback.events().onSnapshot(std::move(observer));
      },
      .elapsed = [&playback] { return playback.elapsed(); },
    };
    auto const missingSocket = fixture.runtime().musicRoot() / "no-session-bus";
    auto options = MprisBridgeOptions{.optBusAddress = "unix:path=" + missingSocket.string()};
    auto& executor = fixture.executor();
    auto bridge = MprisBridge{executor, playback, actions, {}, std::move(source), std::move(options)};

    bridge.start();
    executor.checkQueued();
    executor.drain();
    CHECK_FALSE(bridge.isActive());
    CHECK(subscriptionCount == 0);
  }

  TEST_CASE("MprisBridge private bus - disappearance retires an active adapter", "[concurrency]")
  {
    auto bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    auto& executor = fixture.executor();
    auto bridge = MprisBridge{executor, playback, actions, {}, optionsFor(bus)};
    startAndAwait(bridge, executor);

    bus.stop();
    REQUIRE(executor.tryDrainUntil([&] { return !bridge.isActive(); }));
    CHECK(bridge.busName().empty());
  }

  TEST_CASE("MprisBridge private bus - retirement suppresses queued acquisition", "[concurrency]")
  {
    auto const bus = PrivateBus{};
    auto const fixture = rt::test::PlaybackUiFixture{};
    auto& playback = fixture.runtime().playback();
    auto actions = uimodel::PlaybackActions{playback, {}};
    std::int32_t subscriptionCount = 0;
    auto source = MprisBridge::PlaybackSource{
      .snapshot = [&playback] -> rt::PlaybackSnapshot const& { return playback.snapshot(); },
      .onSnapshot =
        [&](rt::PlaybackSnapshotObserver observer)
      {
        ++subscriptionCount;
        return playback.events().onSnapshot(std::move(observer));
      },
      .elapsed = [&playback] { return playback.elapsed(); },
    };
    auto& executor = fixture.executor();
    auto bridgePtr = std::make_unique<MprisBridge>(
      executor, playback, actions, MprisBridge::Callbacks{}, std::move(source), optionsFor(bus));

    executor.drain();
    REQUIRE(executor.queuedCount() == 0);
    bridgePtr->start();
    executor.checkQueued();
    CHECK_FALSE(bridgePtr->isActive());
    bridgePtr->retire();
    bridgePtr.reset();
    executor.drain();
    CHECK(subscriptionCount == 0);
  }
} // namespace ao::systemmedia::test
