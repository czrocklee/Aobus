// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/ConfigStore.h>

#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/yaml/RymlAdapter.h>
#include <ao/yaml/Serialization.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace ao::rt::test
{
  namespace
  {
    struct State final
    {
      std::int32_t count = 0;
      std::string name{};
      bool enabled = true;
    };

    struct StateYamlSchema final
    {
      Result<> serialize(ryml::NodeRef node, State const& state) const
      {
        auto writer = yaml::MapWriter{node};
        writer.scalar("count", state.count).scalar("name", state.name).scalar("enabled", state.enabled);
        return std::move(writer).finish();
      }

      Result<State> deserialize(ryml::ConstNodeRef node, State const& /*seed*/) const
      {
        constexpr auto kContext = std::string_view{"test state"};
        constexpr auto kKeys = std::to_array<std::string_view>({"count", "name", "enabled"});

        auto state = State{};
        auto reader = yaml::MapReader{node, kKeys, kContext};
        reader.requiredScalar("count", state.count)
          .requiredScalar("name", state.name)
          .requiredScalar("enabled", state.enabled);
        return std::move(reader).finish(std::move(state));
      }
    };

    struct SeededStateYamlSchema final
    {
      Result<> serialize(ryml::NodeRef node, State const& state) const
      {
        return StateYamlSchema{}.serialize(node, state);
      }

      Result<State> deserialize(ryml::ConstNodeRef node, State const& seed) const
      {
        constexpr auto kContext = std::string_view{"seeded test state"};
        constexpr auto kKeys = std::to_array<std::string_view>({"count", "name", "enabled"});

        auto state = seed;
        auto reader = yaml::MapReader{node, kKeys, kContext, yaml::UnknownKeyPolicy::Allow};
        reader.optionalScalar("count", state.count)
          .optionalScalar("name", state.name)
          .optionalScalar("enabled", state.enabled);
        return std::move(reader).finish(std::move(state));
      }
    };

    struct VersionedState final
    {
      std::uint32_t version = 1;
      std::int32_t count = 0;
    };

    // Writes version 1 and reads any version, so that every refusal in the
    // tests below is the store's rather than the schema's.
    struct VersionedStateYamlSchema final
    {
      Result<> serialize(ryml::NodeRef node, VersionedState const& state) const
      {
        auto writer = yaml::MapWriter{node};
        writer.scalar("version", std::uint32_t{1}).scalar("count", state.count);
        return std::move(writer).finish();
      }

      Result<VersionedState> deserialize(ryml::ConstNodeRef node, VersionedState const& seed) const
      {
        constexpr auto kKeys = std::to_array<std::string_view>({"version", "count"});

        auto state = seed;
        auto reader = yaml::MapReader{node, kKeys, "versioned test state", yaml::UnknownKeyPolicy::Allow};
        reader.requiredScalar("version", state.version).optionalScalar("count", state.count);
        return std::move(reader).finish(std::move(state));
      }
    };

    struct ProtectedStateYamlSchema final
    {
      static constexpr std::uint32_t kVersion = 1;

      Result<> serialize(ryml::NodeRef node, VersionedState const& state) const
      {
        return VersionedStateYamlSchema{}.serialize(node, state);
      }

      Result<VersionedState> deserialize(ryml::ConstNodeRef node, VersionedState const& seed) const
      {
        return VersionedStateYamlSchema{}.deserialize(node, seed);
      }
    };

    static_assert(ProtectedConfigSchema<ProtectedStateYamlSchema, VersionedState>);
    static_assert(!ProtectedConfigSchema<VersionedStateYamlSchema, VersionedState>);

    constexpr auto kNewerProtectedDocument = std::string_view{R"(protected:
  version: 2
  count: 7
  fromTheFuture: true
unprotected:
  version: 2
  count: 9
)"};

    struct RejectingYamlSchema final
    {
      std::string reason = "intentional schema rejection";

      Result<> serialize(ryml::NodeRef /*node*/, State const& /*state*/) const
      {
        return makeFailure(Error::Code::InvalidState, reason);
      }

      Result<State> deserialize(ryml::ConstNodeRef /*node*/, State const& /*seed*/) const
      {
        return makeFailure(Error::Code::FormatRejected, reason);
      }
    };

    struct ThrowingYamlSchema final
    {
      Result<> serialize(ryml::NodeRef /*node*/, State const& /*state*/) const
      {
        throw std::runtime_error{"intentional serializer exception"};
      }

      Result<State> deserialize(ryml::ConstNodeRef /*node*/, State const& /*seed*/) const
      {
        throw std::runtime_error{"intentional deserializer exception"};
      }
    };

    void writeFile(std::filesystem::path const& path, std::string_view contents)
    {
      auto output = std::ofstream{path, std::ios::binary | std::ios::trunc};
      REQUIRE(output.is_open());
      output << contents;
    }
  } // namespace

  TEST_CASE("ConfigStore - delegates payload ownership to an explicit schema")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = std::filesystem::path{tempDir.path()} / "config.yaml";
    auto store = ConfigStore{configPath};
    auto const original = State{.count = 42, .name = "line1\nline2 with quotes \"ok\"", .enabled = false};

    REQUIRE(store.save("owned", original, StateYamlSchema{}));
    CHECK(ao::test::readFile(configPath).contains("enabled: false"));

    auto reloaded = ConfigStore{configPath};
    auto restored = State{};
    auto const loadedRes = reloaded.load("owned", restored, StateYamlSchema{});

    REQUIRE(loadedRes);
    REQUIRE(*loadedRes);
    CHECK(restored.count == original.count);
    CHECK(restored.name == original.name);
    CHECK(restored.enabled == original.enabled);
  }

  TEST_CASE("ConfigStore - serializing an update does not publish it to the cache or file")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const path = tempDir.path() / "config.yaml";
    auto const original = std::string{"sibling: {count: 9}\nowned: {count: 3}\n"};
    writeFile(path, original);
    auto store = ConfigStore{path};
    auto const replacement = State{.count = 5, .name = "replacement"};
    auto const bytesRes = store.serializeUpdate("owned", replacement, StateYamlSchema{});
    REQUIRE(bytesRes);
    CHECK(ao::test::readFile(path) == original);
    auto cached = State{};
    auto const loadedRes = store.load("owned", cached, SeededStateYamlSchema{});
    REQUIRE(loadedRes);
    REQUIRE(*loadedRes);
    CHECK(cached.count == 3);
    CHECK(bytesRes->contains("sibling"));
    REQUIRE(store.save("owned", replacement, StateYamlSchema{}));
    CHECK(ao::test::readFile(path) == *bytesRes);
  }

  TEST_CASE("ConfigStore - reports absence without changing the target")
  {
    auto const tempDir = ao::test::TempDir{};

    SECTION("ReadWrite mode treats a missing file and group as absence")
    {
      auto store = ConfigStore{tempDir.path() / "missing.yaml"};
      auto target = State{.count = 99, .name = "unchanged", .enabled = false};
      auto const loadedRes = store.load("absent", target, StateYamlSchema{});

      REQUIRE(loadedRes);
      CHECK_FALSE(*loadedRes);
      CHECK(target.count == 99);
      CHECK(target.name == "unchanged");
      CHECK_FALSE(target.enabled);
    }

    SECTION("ReadOnly mode reports a missing backing file")
    {
      auto store = ConfigStore{tempDir.path() / "missing.yaml", ConfigStore::OpenMode::ReadOnly};
      auto target = State{.count = 99};
      auto const loadedRes = store.load("absent", target, StateYamlSchema{});

      REQUIRE_FALSE(loadedRes);
      CHECK(loadedRes.error().code == Error::Code::NotFound);
      CHECK(target.count == 99);
    }
  }

  TEST_CASE("ConfigStore - a store with nowhere to write keeps the session running")
  {
    // Reached when the platform names no home or profile location at all.
    // Refusing to start would cost the whole session to save preferences that
    // were never going to survive it anyway.
    auto store = ConfigStore{ConfigStore::NoLocation{}};

    CHECK_FALSE(store.hasLocation());

    SECTION("every group reads as absent, leaving the caller its defaults")
    {
      auto target = State{.count = 99, .name = "unchanged", .enabled = false};
      auto const loadedRes = store.load("absent", target, StateYamlSchema{});

      REQUIRE(loadedRes);
      CHECK_FALSE(*loadedRes);
      CHECK(target.count == 99);
      CHECK(target.name == "unchanged");
    }

    SECTION("a write succeeds having stored nothing on disk")
    {
      // Success is the honest answer: this store promised no file, so a caller
      // reporting a failure at every checkpoint would describe a fault that
      // does not exist.
      auto const original = State{.count = 7, .name = "kept in memory", .enabled = true};

      CHECK(store.save("owned", original, StateYamlSchema{}));
    }

    SECTION("the rest of the session reads back what it set")
    {
      auto const original = State{.count = 7, .name = "kept in memory", .enabled = true};
      REQUIRE(store.save("owned", original, StateYamlSchema{}));

      auto restored = State{};
      auto const loadedRes = store.load("owned", restored, StateYamlSchema{});

      REQUIRE(loadedRes);
      REQUIRE(*loadedRes);
      CHECK(restored.count == 7);
      CHECK(restored.name == "kept in memory");
    }

    SECTION("nothing is written into the working directory")
    {
      REQUIRE(store.save("owned", State{.count = 1}, StateYamlSchema{}));

      CHECK_FALSE(std::filesystem::exists("config.yaml"));
      CHECK_FALSE(std::filesystem::exists(".yaml"));
    }
  }

  TEST_CASE("ConfigStore - enforces an optional backing-file byte limit")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";

    SECTION("An oversized backing file is rejected before parsing")
    {
      auto const original = std::string(128, 'x');
      writeFile(configPath, original);
      auto store = ConfigStore{configPath, ConfigStore::OpenMode::ReadOnly, 64};
      auto target = State{.count = 99};
      auto const loadedRes = store.load("owned", target, StateYamlSchema{});

      REQUIRE_FALSE(loadedRes);
      CHECK(loadedRes.error().code == Error::Code::ValueTooLarge);
      CHECK(target.count == 99);
      CHECK(ao::test::readFile(configPath) == original);
    }

    SECTION("An oversized serialized candidate does not replace the backing file")
    {
      auto const original = std::string{"owned:\n  count: 1\n  name: ok\n  enabled: true\n"};
      writeFile(configPath, original);
      auto store = ConfigStore{configPath, ConfigStore::OpenMode::ReadWrite, original.size()};
      auto const savedRes = store.save("added", State{.name = std::string(128, 'x')}, StateYamlSchema{});

      REQUIRE_FALSE(savedRes);
      CHECK(savedRes.error().code == Error::Code::ValueTooLarge);
      CHECK(ao::test::readFile(configPath) == original);
    }
  }

  TEST_CASE("ConfigStore - saves a retained group at the emission depth limit and rejects one level deeper")
  {
    auto const directory = ao::test::TempDir{};
    auto const path = directory.path() / "config.yaml";
    // The root mapping is depth 0, so N nested sequences under one key reach depth N.
    auto const retainedGroup = [](std::size_t depth)
    { return "future: " + std::string(depth, '[') + "value" + std::string(depth, ']') + "\n"; };

    SECTION("at the limit")
    {
      writeFile(path, retainedGroup(132));
      auto store = ConfigStore{path};
      REQUIRE(store.save("new", State{}, StateYamlSchema{}));

      auto reopened = ConfigStore{path};
      auto const futureRes = reopened.contains("future");
      REQUIRE(futureRes);
      CHECK(*futureRes);
      auto const newRes = reopened.contains("new");
      REQUIRE(newRes);
      CHECK(*newRes);
    }

    SECTION("one level deeper leaves the checkpoint unchanged")
    {
      auto const original = retainedGroup(133);
      writeFile(path, original);
      auto store = ConfigStore{path};
      auto const res = store.save("new", State{}, StateYamlSchema{});
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::ValueTooLarge);
      CHECK(ao::test::readFile(path) == original);
      auto const presentRes = store.contains("new");
      REQUIRE(presentRes);
      CHECK_FALSE(*presentRes);
    }
  }

  TEST_CASE("ConfigStore - passes the caller seed only to the selected schema")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    writeFile(configPath,
              "owned:\n"
              "  count: 7\n"
              "  futureField: retained-by-newer-writer\n");

    auto store = ConfigStore{configPath};
    auto target = State{.count = 99, .name = "seed name", .enabled = false};
    auto const loadedRes = store.load("owned", target, SeededStateYamlSchema{});

    REQUIRE(loadedRes);
    REQUIRE(*loadedRes);
    CHECK(target.count == 7);
    CHECK(target.name == "seed name");
    CHECK_FALSE(target.enabled);
  }

  TEST_CASE("ConfigStore - failed deserialization leaves the target unchanged")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";

    SECTION("A schema rejection is contextualized")
    {
      writeFile(configPath,
                "owned:\n"
                "  count: 7\n"
                "  name: changed\n"
                "  enabled: not-a-bool\n");
      auto store = ConfigStore{configPath};
      auto target = State{.count = 99, .name = "unchanged", .enabled = true};
      auto const loadedRes = store.load("owned", target, StateYamlSchema{});

      REQUIRE_FALSE(loadedRes);
      CHECK(loadedRes.error().code == Error::Code::FormatRejected);
      CHECK(loadedRes.error().message.starts_with("Failed to deserialize config group 'owned': "));
      CHECK(target.count == 99);
      CHECK(target.name == "unchanged");
      CHECK(target.enabled);
    }

    SECTION("An unexpected schema exception escapes without changing the target")
    {
      writeFile(configPath, "owned: {}\n");
      auto store = ConfigStore{configPath};
      auto target = State{.count = 99};

      CHECK_THROWS_AS(store.load("owned", target, ThrowingYamlSchema{}), std::runtime_error);
      CHECK(target.count == 99);
    }

    SECTION("Malformed YAML is rejected before schema selection")
    {
      constexpr auto kOriginal = std::string_view{"owned: [unterminated"};
      writeFile(configPath, kOriginal);
      auto store = ConfigStore{configPath};
      auto target = State{.count = 99};
      auto const loadedRes = store.load("owned", target, StateYamlSchema{});

      REQUIRE_FALSE(loadedRes);
      CHECK(loadedRes.error().code == Error::Code::FormatRejected);
      CHECK(target.count == 99);
      CHECK(ao::test::readFile(configPath) == kOriginal);
    }
  }

  TEST_CASE("ConfigStore - serialization errors bound the group and reason independently at UTF-8 boundaries")
  {
    constexpr std::size_t kAsciiCutoff = yaml::kMaximumErrorContextBytes - std::string_view{"..."}.size();
    auto store = ConfigStore{ConfigStore::NoLocation{}};
    auto const groupPrefix = std::string(kAsciiCutoff - 1, 'g');
    auto const reasonPrefix = std::string(kAsciiCutoff - 2, 'r');
    auto const group = groupPrefix + "\xC3\xA9-tail";
    auto const schema = RejectingYamlSchema{.reason = reasonPrefix + "\xE2\x82\xAC-tail"};

    auto const res = store.save(group, State{}, schema);

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidState);
    CHECK(res.error().message == "Failed to serialize config group '" + groupPrefix + "...': " + reasonPrefix + "...");
    CHECK(std::string_view{res.error().location.file_name()}.ends_with("ConfigStoreTest.cpp"));
  }

  TEST_CASE("ConfigStore - batch saves are atomic across schemas")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    auto store = ConfigStore{configPath};
    REQUIRE(store.save("retained", State{.count = 11, .name = "before"}, StateYamlSchema{}));
    auto const originalContents = ao::test::readFile(configPath);

    SECTION("A returned serialization error commits no groups")
    {
      auto const res = store.saveTogether(configWrite("staged", State{.count = 22}, StateYamlSchema{}),
                                          configWrite("broken", State{}, RejectingYamlSchema{}));

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidState);
      CHECK(res.error().message == "Failed to serialize config group 'broken': intentional schema rejection");
      CHECK(std::string_view{res.error().location.file_name()}.ends_with("ConfigStoreTest.cpp"));
      CHECK(ao::test::readFile(configPath) == originalContents);
    }

    SECTION("A thrown serialization error commits no groups")
    {
      CHECK_THROWS_AS(store.saveTogether(configWrite("staged", State{.count = 22}, StateYamlSchema{}),
                                         configWrite("broken", State{}, ThrowingYamlSchema{})),
                      std::runtime_error);
      CHECK(ao::test::readFile(configPath) == originalContents);
    }

    auto reloaded = ConfigStore{configPath};
    auto const stagedRes = reloaded.contains("staged");
    auto const brokenRes = reloaded.contains("broken");
    REQUIRE(stagedRes);
    REQUIRE(brokenRes);
    CHECK_FALSE(*stagedRes);
    CHECK_FALSE(*brokenRes);
  }

  TEST_CASE("ConfigStore - successful batch saves replace independent groups")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    auto store = ConfigStore{configPath};

    REQUIRE(
      store.saveTogether(configWrite("first", State{.count = 1, .name = "one"}, StateYamlSchema{}),
                         configWrite("second", State{.count = 2, .name = "two", .enabled = false}, StateYamlSchema{})));
    REQUIRE(store.save("first", State{.count = 3, .name = "replacement"}, StateYamlSchema{}));

    auto reloaded = ConfigStore{configPath};
    auto first = State{};
    auto second = State{};
    auto firstLoadedRes = reloaded.load("first", first, StateYamlSchema{});
    auto secondLoadedRes = reloaded.load("second", second, StateYamlSchema{});

    REQUIRE(firstLoadedRes);
    REQUIRE(*firstLoadedRes);
    REQUIRE(secondLoadedRes);
    REQUIRE(*secondLoadedRes);
    CHECK(first.count == 3);
    CHECK(first.name == "replacement");
    CHECK(second.count == 2);
    CHECK(second.name == "two");
    CHECK_FALSE(second.enabled);
  }

  TEST_CASE("ConfigStore - failed replacement preserves the live document")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    auto const backupPath = tempDir.path() / "config.backup.yaml";
    auto store = ConfigStore{configPath};
    REQUIRE(store.save("retained", State{.count = 11, .name = "before"}, StateYamlSchema{}));
    auto const originalContents = ao::test::readFile(configPath);

    std::filesystem::rename(configPath, backupPath);
    std::filesystem::create_directory(configPath);
    auto const failedRes = store.save("staged", State{.count = 22}, StateYamlSchema{});

    REQUIRE_FALSE(failedRes);
    CHECK(failedRes.error().code == Error::Code::IoError);
    CHECK(ao::test::readFile(backupPath) == originalContents);

    std::filesystem::remove(configPath);
    std::filesystem::rename(backupPath, configPath);
    REQUIRE(store.save("later", State{.count = 33}, StateYamlSchema{}));

    auto reloaded = ConfigStore{configPath};
    auto retained = State{};
    auto later = State{};
    auto retainedLoadedRes = reloaded.load("retained", retained, StateYamlSchema{});
    auto laterLoadedRes = reloaded.load("later", later, StateYamlSchema{});
    REQUIRE(retainedLoadedRes);
    REQUIRE(*retainedLoadedRes);
    REQUIRE(laterLoadedRes);
    REQUIRE(*laterLoadedRes);
    CHECK(retained.count == 11);
    CHECK(later.count == 33);
    CHECK_FALSE(*reloaded.contains("staged"));
  }

  TEST_CASE("ConfigStore - saves preserve rejected backing documents")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";

    auto original = std::string_view{};

    SECTION("empty document")
    {
      original = "";
    }

    SECTION("unterminated YAML")
    {
      original = "owned: [unterminated";
    }

    SECTION("top-level sequence")
    {
      original = "- first\n- second\n";
    }

    SECTION("duplicate group keys")
    {
      original = "owned: {}\nowned: {}\n";
    }

    CAPTURE(original);
    writeFile(configPath, original);
    auto store = ConfigStore{configPath};
    auto const res = store.save("replacement", State{.count = 7}, StateYamlSchema{});

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::FormatRejected);
    CHECK(ao::test::readFile(configPath) == original);
  }

  TEST_CASE("ConfigStore - later saves preserve owned serialized strings")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";

    {
      auto store = ConfigStore{configPath};
      REQUIRE(store.save("first", State{.name = "temporary value"}, StateYamlSchema{}));
      REQUIRE(store.save("second", State{.count = 7}, StateYamlSchema{}));

      auto liveFirst = State{};
      auto const liveLoadedRes = store.load("first", liveFirst, StateYamlSchema{});
      REQUIRE(liveLoadedRes);
      REQUIRE(*liveLoadedRes);
      CHECK(liveFirst.name == "temporary value");
    }

    auto reloaded = ConfigStore{configPath};
    auto first = State{};
    auto const loadedRes = reloaded.load("first", first, StateYamlSchema{});
    REQUIRE(loadedRes);
    REQUIRE(*loadedRes);
    CHECK(first.name == "temporary value");
  }

  TEST_CASE("ConfigStore - removes groups durably and treats absence as a no-op")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";

    SECTION("Removal is exact, durable, and idempotent")
    {
      auto store = ConfigStore{configPath};
      REQUIRE(store.saveTogether(configWrite("removed", State{.count = 1}, StateYamlSchema{}),
                                 configWrite("retained", State{.count = 2}, StateYamlSchema{})));
      REQUIRE(store.removeGroup("removed"));
      REQUIRE(store.removeGroup("removed"));

      auto reloaded = ConfigStore{configPath};
      auto removedRes = reloaded.contains("removed");
      auto retainedRes = reloaded.contains("retained");
      REQUIRE(removedRes);
      REQUIRE(retainedRes);
      CHECK_FALSE(*removedRes);
      CHECK(*retainedRes);
    }

    SECTION("Removing an absent group does not create a file")
    {
      auto store = ConfigStore{configPath};
      REQUIRE(store.removeGroup("missing"));
      CHECK_FALSE(std::filesystem::exists(configPath));
    }
  }

  TEST_CASE("ConfigStore - a protected group of a newer version is neither read nor written")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    writeFile(configPath, kNewerProtectedDocument);
    auto store = ConfigStore{configPath};
    auto const replacement = VersionedState{.count = 1};

    SECTION("load leaves the value unchanged and remembers the group")
    {
      auto value = VersionedState{.count = 3};
      auto const loadedRes = store.load("protected", value, ProtectedStateYamlSchema{});

      REQUIRE_FALSE(loadedRes);
      CHECK(loadedRes.error().code == Error::Code::NotSupported);
      CHECK(loadedRes.error().message.contains("newer version of Aobus"));
      CHECK(value.count == 3);
      CHECK(store.hasNewerGroup("protected"));
      CHECK_FALSE(store.hasNewerGroup("unprotected"));

      auto const removedRes = store.removeGroup("protected");
      REQUIRE_FALSE(removedRes);
      CHECK(removedRes.error().code == Error::Code::NotSupported);
    }

    SECTION("serializing a replacement refuses without an earlier load")
    {
      auto const bytesRes = store.serializeUpdate("protected", replacement, ProtectedStateYamlSchema{});
      REQUIRE_FALSE(bytesRes);
      CHECK(bytesRes.error().code == Error::Code::NotSupported);
      CHECK(store.hasNewerGroup("protected"));
    }

    SECTION("save refuses without an earlier load")
    {
      auto const savedRes = store.save("protected", replacement, ProtectedStateYamlSchema{});

      REQUIRE_FALSE(savedRes);
      CHECK(savedRes.error().code == Error::Code::NotSupported);
      CHECK(store.hasNewerGroup("protected"));

      auto const removedRes = store.removeGroup("protected");
      REQUIRE_FALSE(removedRes);
      CHECK(removedRes.error().code == Error::Code::NotSupported);
    }

    SECTION("a batch save that includes the group writes nothing")
    {
      auto const savedRes = store.saveTogether(configWrite("other", replacement, VersionedStateYamlSchema{}),
                                               configWrite("protected", replacement, ProtectedStateYamlSchema{}));

      REQUIRE_FALSE(savedRes);
      CHECK(savedRes.error().code == Error::Code::NotSupported);

      // The store keeps what it held, not only the file.
      auto const containsRes = store.contains("other");
      REQUIRE(containsRes);
      CHECK_FALSE(*containsRes);
    }

    CHECK(ao::test::readFile(configPath) == kNewerProtectedDocument);
  }

  TEST_CASE("ConfigStore - preserving an unreadable group allows independent sibling checkpoints")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    auto store = ConfigStore{configPath};
    auto const checkpoint = State{.count = 3};
    writeFile(configPath, "draft: {unknown: original}\n");
    store.preserveGroup("draft");

    auto const batchRes = store.saveTogether(
      configWrite("sibling", checkpoint, StateYamlSchema{}), configWrite("draft", checkpoint, StateYamlSchema{}));
    REQUIRE_FALSE(batchRes);
    CHECK_FALSE(ao::test::requireValue(store.contains("sibling")));
    REQUIRE(store.save("sibling", checkpoint, StateYamlSchema{}));

    auto reloaded = ConfigStore{configPath};
    auto sibling = State{};
    REQUIRE(ao::test::requireValue(reloaded.load("sibling", sibling, StateYamlSchema{})));
    CHECK(sibling.count == checkpoint.count);
    CHECK(ao::test::readFile(configPath).contains("original"));
  }

  TEST_CASE("ConfigStore - protection covers only protected schemas and newer versions")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const configPath = tempDir.path() / "config.yaml";
    writeFile(configPath, kNewerProtectedDocument);
    auto store = ConfigStore{configPath};

    SECTION("an unprotected schema reads and replaces the group as before")
    {
      auto value = VersionedState{};
      REQUIRE(store.load("unprotected", value, VersionedStateYamlSchema{}));
      CHECK(value.count == 9);
      REQUIRE(store.save("unprotected", VersionedState{.count = 4}, VersionedStateYamlSchema{}));
      REQUIRE(store.removeGroup("unprotected"));
    }

    SECTION("a sibling group of a newer protected group is still written")
    {
      REQUIRE(store.save("other", VersionedState{.count = 5}, VersionedStateYamlSchema{}));

      // The newer group keeps the field this build does not know.
      CHECK(ao::test::readFile(configPath).contains("protected:\n  version: 2\n  count: 7\n  fromTheFuture: true\n"));

      auto reloaded = ConfigStore{configPath};
      auto value = VersionedState{};
      CHECK_FALSE(reloaded.load("protected", value, ProtectedStateYamlSchema{}));
      REQUIRE(reloaded.load("protected", value, VersionedStateYamlSchema{}));
      CHECK(value.version == 2);
      CHECK(value.count == 7);
      REQUIRE(reloaded.load("other", value, VersionedStateYamlSchema{}));
      CHECK(value.count == 5);
    }

    SECTION("the current version and a malformed version go to the schema")
    {
      writeFile(configPath, "protected:\n  version: 1\n  count: 2\nmalformed:\n  version: soon\n");
      auto current = ConfigStore{configPath};
      auto value = VersionedState{};
      REQUIRE(current.load("protected", value, ProtectedStateYamlSchema{}));
      CHECK(value.count == 2);

      auto const malformedRes = current.load("malformed", value, ProtectedStateYamlSchema{});
      REQUIRE_FALSE(malformedRes);
      CHECK(malformedRes.error().code != Error::Code::NotSupported);
      CHECK_FALSE(current.hasNewerGroup("malformed"));
      REQUIRE(current.save("protected", VersionedState{.count = 6}, ProtectedStateYamlSchema{}));
    }
  }
} // namespace ao::rt::test
