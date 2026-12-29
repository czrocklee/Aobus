// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/app/ShellLayoutStore.h"

#include "linux-gtk/layout/document/LayoutPresets.h"
#include "linux-gtk/test/app/ShellLayoutStoreTestSupport.h"
#include "testing/ProbeProcess.h"
#include "testing/TestFixtureSupport.h"
#include <ao/Error.h>
#include <ao/uimodel/layout/document/LayoutDocument.h>
#include <ao/uimodel/layout/document/LayoutNode.h>
#include <ao/uimodel/layout/document/LayoutNodeId.h>
#include <ao/uimodel/layout/document/LayoutPreparation.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <vector>

namespace ao::gtk::test
{
  TEST_CASE("ShellLayoutStore - a session with no configuration directory uses the built-in presets")
  {
    // An empty directory would resolve preset files relative to the working
    // directory, so this answers "not customized" instead.
    auto store = ShellLayoutStore{rt::ConfigStore::NoLocation{}};

    auto const loadedRes = store.load("classic");

    REQUIRE(loadedRes);
    CHECK_FALSE(loadedRes->has_value());

    auto doc = uimodel::LayoutDocument{};
    doc.root.type = "box";

    CHECK(store.save(doc, "classic"));
    CHECK(store.remove("classic"));
    bool selected = false;
    REQUIRE(store.saveEdits({{"classic", &doc}, {"modern", nullptr}},
                            [&] -> Result<>
                            {
                              selected = true;
                              return {};
                            }));
    CHECK(selected);
    CHECK_FALSE(std::filesystem::exists("classic.yaml"));
  }

  TEST_CASE("ShellLayoutStore - loads and saves layout documents")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const layoutsDir = std::filesystem::path{tempDir.path()} / "layouts";

    SECTION("load on a missing file returns nullopt")
    {
      auto const store = ShellLayoutStore{layoutsDir};
      auto const res = store.load("classic");

      REQUIRE(res);
      CHECK_FALSE(*res);
    }

    SECTION("save creates directory and layout file, and load retrieves it")
    {
      auto store = ShellLayoutStore{layoutsDir};
      auto doc = uimodel::LayoutDocument{};
      doc.root.type = "box";
      doc.root.id = "my-root";

      REQUIRE(store.save(doc, "classic"));

      auto const freshStore = ShellLayoutStore{layoutsDir};
      auto const loadedRes = freshStore.load("classic");

      REQUIRE(loadedRes);
      REQUIRE(*loadedRes);
      CHECK((*loadedRes)->version == uimodel::kLayoutDocumentVersion);
      CHECK((*loadedRes)->root.type == "box");
      CHECK((*loadedRes)->root.id == "my-root");
      CHECK((*loadedRes)->root.props.empty());
      CHECK((*loadedRes)->root.layout.empty());
      CHECK((*loadedRes)->root.children.empty());
      CHECK_FALSE((*loadedRes)->root.optTooltip);
      CHECK((*loadedRes)->templates.empty());
    }
  }

  TEST_CASE("ShellLayoutStore - an unrelated Modern edit preserves playback button numbers on reload")
  {
    auto const directory = ao::test::TempDir{};
    auto store = ShellLayoutStore{directory.path()};
    auto doc = layout::makeBuiltInLayout(layout::LayoutPresetId::Modern);
    doc.root.children.push_back(uimodel::LayoutNode{.type = "spacer"});
    REQUIRE(store.save(doc, "modern"));
    auto const optLoaded = ao::test::requireValue(store.load("modern"));
    REQUIRE(optLoaded);
    auto const prepared = ao::test::requireValue(uimodel::prepareLayout(*optLoaded));

    bool found = false;
    uimodel::visitExpandedLayoutNodes(prepared,
                                      [&](uimodel::LayoutNode const& node)
                                      {
                                        if (node.type == "playback.soulPlayPauseButton")
                                        {
                                          found = true;
                                          CHECK(node.propertyOr<double>("strokeWidth", 0.0) == 5.0);
                                          CHECK(node.propertyOr<double>("glyphScale", 0.0) == 0.85);
                                        }
                                      });
    CHECK(found);
  }

  TEST_CASE("ShellLayoutStore - a preset at the depth limit saves and loads")
  {
    auto const directory = ao::test::TempDir{};
    constexpr auto kCeiling = uimodel::LayoutDocumentLimits::kMaxDepth;
    auto store = ShellLayoutStore{directory.path()};
    auto doc = uimodel::LayoutDocument{};
    doc.root.type = "box";
    // Use a template and a string-list property so the emitted YAML includes the
    // template, props and sequence wrappers in addition to every children sequence.
    auto& templateRoot = doc.templates["panel"];
    templateRoot.type = "box";
    auto* leaf = &templateRoot;

    for (std::size_t depth = 1; depth < kCeiling; ++depth)
    {
      leaf = &leaf->children.emplace_back(uimodel::LayoutNode{.type = "box"});
    }

    leaf->props["labels"] = uimodel::LayoutValue{std::vector<std::string>{"deepest"}};

    REQUIRE(store.save(doc, "classic"));
    auto const loadedRes = store.load("classic");
    REQUIRE(loadedRes);
    REQUIRE(*loadedRes);
    auto const* restored = &(*loadedRes)->templates.at("panel");

    for (std::size_t depth = 1; depth < kCeiling; ++depth)
    {
      REQUIRE(restored->children.size() == 1);
      restored = &restored->children.front();
    }

    auto const* labels = restored->props.at("labels").getIf<std::vector<std::string>>();
    REQUIRE(labels != nullptr);
    CHECK(*labels == std::vector<std::string>{"deepest"});
  }

  TEST_CASE("ShellLayoutStore - rejected reads report exact errors and preserve bytes")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const layoutsDir = std::filesystem::path{tempDir.path()} / "layouts";

    SECTION("load reports a corrupted file")
    {
      std::filesystem::create_directories(layoutsDir);
      auto const filePath = layoutsDir / "corrupted.yaml";
      {
        auto out = std::ofstream{filePath};
        out << "layout: \"corrupted_data_not_a_map\"\n";
      }

      auto const store = ShellLayoutStore{layoutsDir};
      auto const res = store.load("corrupted");

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
    }

    SECTION("load rejects an existing file without the layout group")
    {
      std::filesystem::create_directories(layoutsDir);
      std::ofstream{layoutsDir / "missing-group.yaml"} << "other: {}\n";

      auto const store = ShellLayoutStore{layoutsDir};
      auto const res = store.load("missing-group");

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::FormatRejected);
    }

    SECTION("load rejects an oversized file before parsing and preserves it")
    {
      std::filesystem::create_directories(layoutsDir);
      auto const filePath = layoutsDir / "classic.yaml";
      auto const original = std::string(128, 'x');
      std::ofstream{filePath, std::ios::binary} << original;

      auto limits = uimodel::LayoutDocumentLimits{};
      limits.maxFileBytes = 64;
      auto const store = ShellLayoutStore{layoutsDir, limits};
      auto const res = store.load("classic");

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::ValueTooLarge);
      CHECK(ao::test::readFile(filePath) == original);
    }
  }

  TEST_CASE("ShellLayoutStore - failed saves preserve the existing layout")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const layoutsDir = std::filesystem::path{tempDir.path()} / "layouts";

    SECTION("save rejects an over-budget candidate and preserves the existing layout")
    {
      auto initialStore = ShellLayoutStore{layoutsDir};
      auto initial = uimodel::LayoutDocument{};
      initial.root.type = "spacer";
      REQUIRE(initialStore.save(initial, "classic"));

      auto const filePath = layoutsDir / "classic.yaml";
      auto const original = ao::test::readFile(filePath);
      auto limits = uimodel::LayoutDocumentLimits{};
      limits.authored.maxEntries = 1;
      auto store = ShellLayoutStore{layoutsDir, limits};
      auto replacement = initial;
      replacement.root.children.push_back(uimodel::LayoutNode{.type = "spacer"});
      auto const res = store.save(replacement, "classic");

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::ValueTooLarge);
      CHECK(res.error().message.contains("classic"));
      CHECK(ao::test::readFile(filePath) == original);
    }

    SECTION("save keeps a preset a newer version saved")
    {
      std::filesystem::create_directories(layoutsDir);
      auto const filePath = layoutsDir / "classic.yaml";
      auto const original = std::string{"layout:\n  version: 2\n  root: future-layout\n"};
      std::ofstream{filePath, std::ios::binary} << original;

      auto store = ShellLayoutStore{layoutsDir};
      auto replacement = uimodel::LayoutDocument{};
      replacement.root.type = "spacer";
      auto const res = store.save(replacement, "classic");

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotSupported);
      CHECK(ao::test::readFile(filePath) == original);
    }
  }

  TEST_CASE("ShellLayoutStore - a single write or removal replaces a dangling link without following it")
  {
    auto const dir = ao::test::TempDir{};
    auto const target = dir.path() / "missing.yaml";
    auto const link = dir.path() / "classic.yaml";
    std::filesystem::create_symlink(target.filename(), link);
    auto store = ShellLayoutStore{dir.path()};

    SECTION("save")
    {
      auto doc = uimodel::LayoutDocument{};
      doc.root.type = "box";
      REQUIRE(store.save(doc, "classic"));
      CHECK(std::filesystem::is_regular_file(link));
    }

    SECTION("remove")
    {
      REQUIRE(store.remove("classic"));
      CHECK_FALSE(std::filesystem::exists(link));
    }

    CHECK_FALSE(std::filesystem::is_symlink(link));
    CHECK_FALSE(std::filesystem::exists(target));
  }

  TEST_CASE("ShellLayoutStore - a dangling override cannot become another preset during Save")
  {
    auto const dir = ao::test::TempDir{};
    auto const classic = dir.path() / "classic.yaml";
    auto const modern = dir.path() / "modern.yaml";
    std::filesystem::create_symlink(classic.filename(), modern);
    auto store = ShellLayoutStore{dir.path()};
    auto const loadedRes = store.load("modern");
    REQUIRE(loadedRes);
    REQUIRE_FALSE(*loadedRes);

    auto doc = uimodel::LayoutDocument{};
    doc.root.type = "box";
    auto const reset = GENERATE(true, false);
    CAPTURE(reset);
    auto const savedRes = store.saveEdits({{"classic", &doc}, {"modern", reset ? nullptr : &doc}}, {});
    REQUIRE_FALSE(savedRes);
    CHECK(savedRes.error().code == Error::Code::IoError);
    CHECK(savedRes.error().message.contains("modern.yaml"));
    CHECK_FALSE(std::filesystem::exists(classic));
    CHECK(std::filesystem::read_symlink(modern) == classic.filename());
  }

  TEST_CASE("ShellLayoutStore - all preset writes serialize before publishing the first override")
  {
    auto const dir = ao::test::TempDir{};
    auto const classic = dir.path() / "classic.yaml";
    auto const modern = dir.path() / "modern.yaml";
    auto const original = std::string{"# keep formatting\nlayout: {version: 1, root: {type: box}}\n"};
    std::ofstream{classic} << original;
    auto const originalTime = backdateWriteTime(classic);
    auto limits = uimodel::LayoutDocumentLimits{};
    limits.maxFileBytes = 256;
    auto store = ShellLayoutStore{dir.path(), limits};
    auto small = uimodel::LayoutDocument{};
    small.root.type = "spacer";
    auto rejected = small;
    auto expectedCode = Error::Code::ValueTooLarge;

    SECTION("the serialized file exceeds the byte limit")
    {
      rejected.root.id = std::string(limits.maxFileBytes, 'x');
    }

    SECTION("the serializer rejects a property without knowing the file path")
    {
      rejected.root.props[""] = uimodel::LayoutValue{true};
      expectedCode = Error::Code::InvalidState;
    }

    REQUIRE(uimodel::prepareLayout(rejected, limits));
    bool selected = false;
    auto const savedRes = store.saveEdits({{"classic", &small}, {"modern", &rejected}},
                                          [&] -> Result<>
                                          {
                                            selected = true;
                                            return {};
                                          });
    REQUIRE_FALSE(savedRes);
    CHECK(savedRes.error().code == expectedCode);
    CHECK(savedRes.error().message.contains("modern.yaml"));
    CHECK_FALSE(selected);
    CHECK(std::filesystem::last_write_time(classic) == originalTime);
    CHECK(ao::test::readFile(classic) == original);
    CHECK_FALSE(std::filesystem::exists(modern));
  }

  TEST_CASE("ShellLayoutStore - a failed second publication restores the first override before saving preferences")
  {
    auto const result =
      ao::test::runProbeProcess(ao::test::currentProbeExecutablePath(), "layout-publication", std::chrono::seconds{10});
    INFO(result.launchError);
    INFO(result.standardError);
    INFO(result.standardOutput);
    REQUIRE(result.hasSuccessfulExit());
    CHECK(result.standardOutput.contains("modern.yaml"));
    CHECK(result.standardOutput.contains("EFBIG=true"));
    CHECK(result.standardOutput.contains("classic rewritten=true"));
    CHECK(result.standardOutput.contains("classic restored=true"));
    CHECK(result.standardOutput.contains("modern rewritten=false"));
    CHECK(result.standardOutput.contains("modern unchanged=true"));
    CHECK(result.standardOutput.contains("selection called=false"));
  }

  TEST_CASE("ShellLayoutStore - a failed selection restores the bytes of a replaced override")
  {
    auto const dir = ao::test::TempDir{};
    auto const classic = dir.path() / "classic.yaml";
    auto const original = std::string{"# keep formatting\nlayout: {version: 1, root: {type: box}}\n"};
    std::ofstream{classic} << original;
    auto store = ShellLayoutStore{dir.path()};
    auto replacement = uimodel::LayoutDocument{};
    replacement.root.type = "spacer";
    auto const savedRes = store.saveEdits({{"classic", &replacement}},
                                          [&] -> Result<>
                                          {
                                            auto const publishedRes = store.load("classic");
                                            REQUIRE(publishedRes);
                                            REQUIRE(*publishedRes);
                                            CHECK((*publishedRes)->root.type == "spacer");
                                            return makeFailure(Error::Code::IoError, "selection failed");
                                          });
    REQUIRE_FALSE(savedRes);
    CHECK(savedRes.error().message.contains("selection failed"));
    CHECK(ao::test::readFile(classic) == original);
  }

  TEST_CASE("ShellLayoutStore - a failed selection restores resets and reports any incomplete recovery")
  {
    auto const dir = ao::test::TempDir{};
    auto const classic = dir.path() / "classic.yaml";
    auto const modern = dir.path() / "modern.yaml";
    auto const original = std::string{"layout: [unterminated\n"};
    std::ofstream{classic} << original;
    std::ofstream{modern} << "";
    auto store = ShellLayoutStore{dir.path()};
    auto const blockRestore = GENERATE(false, true);
    CAPTURE(blockRestore);
    auto const savedRes = store.saveEdits({{"classic", nullptr}, {"modern", nullptr}},
                                          [&] -> Result<>
                                          {
                                            REQUIRE_FALSE(std::filesystem::exists(classic));
                                            REQUIRE_FALSE(std::filesystem::exists(modern));

                                            if (blockRestore)
                                            {
                                              std::filesystem::create_directory(modern);
                                            }

                                            return makeFailure(Error::Code::IoError, "selection failed");
                                          });
    REQUIRE_FALSE(savedRes);
    CHECK(savedRes.error().message.contains("selection failed"));
    CHECK(ao::test::readFile(classic) == original);

    if (blockRestore)
    {
      CHECK(savedRes.error().message.contains("modern.yaml"));
      CHECK(std::filesystem::is_directory(modern));
    }
    else
    {
      REQUIRE(std::filesystem::is_regular_file(modern));
      CHECK(std::filesystem::file_size(modern) == 0);
    }
  }

  TEST_CASE("ShellLayoutStore - remove deletes a layout idempotently")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const layoutsDir = std::filesystem::path{tempDir.path()} / "layouts";
    auto store = ShellLayoutStore{layoutsDir};
    auto doc = uimodel::LayoutDocument{};
    doc.root.type = "box";
    REQUIRE(store.save(doc, "classic"));

    CHECK(std::filesystem::exists(layoutsDir / "classic.yaml"));

    REQUIRE(store.remove("classic"));
    CHECK_FALSE(std::filesystem::exists(layoutsDir / "classic.yaml"));

    REQUIRE(store.remove("classic"));
  }

  TEST_CASE("ShellLayoutStore - isNewer reports only a preset a newer version saved")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const layoutsDir = std::filesystem::path{tempDir.path()} / "layouts";
    std::filesystem::create_directories(layoutsDir);
    auto store = ShellLayoutStore{layoutsDir};

    SECTION("a newer preset")
    {
      std::ofstream{layoutsDir / "classic.yaml", std::ios::binary} << "layout:\n  version: 2\n  root: future-layout\n";

      CHECK_FALSE(store.load("classic"));
      CHECK(store.isNewer("classic"));
    }

    SECTION("a preset of the current version")
    {
      auto doc = uimodel::LayoutDocument{};
      doc.root.type = "box";
      REQUIRE(store.save(doc, "classic"));

      CHECK_FALSE(store.isNewer("classic"));
    }

    SECTION("a preset rejected for another reason")
    {
      std::ofstream{layoutsDir / "classic.yaml", std::ios::binary} << "layout:\n  version: 0\n  root: old-layout\n";

      CHECK_FALSE(store.load("classic"));
      CHECK_FALSE(store.isNewer("classic"));
    }

    SECTION("a preset too large to read far enough to tell")
    {
      std::ofstream{layoutsDir / "classic.yaml", std::ios::binary}
        << "layout:\n  version: 2\n  root: future-layout\n# "
        << std::string(uimodel::LayoutDocumentLimits::kDefaultMaxFileBytes, 'x') << "\n";

      CHECK_FALSE(store.load("classic"));
      CHECK_FALSE(store.isNewer("classic"));
    }

    SECTION("a missing preset")
    {
      CHECK_FALSE(store.isNewer("classic"));
    }
  }

  TEST_CASE("ShellLayoutStore - remove keeps a preset a newer version saved")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const layoutsDir = std::filesystem::path{tempDir.path()} / "layouts";
    std::filesystem::create_directories(layoutsDir);
    auto store = ShellLayoutStore{layoutsDir};

    SECTION("a newer preset stays in place")
    {
      auto const filePath = layoutsDir / "classic.yaml";
      auto const original = std::string{"layout:\n  version: 2\n  root: future-layout\n"};
      std::ofstream{filePath, std::ios::binary} << original;

      auto const res = store.remove("classic");

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotSupported);
      CHECK(ao::test::readFile(filePath) == original);
    }

    SECTION("a newer preset above the size ceiling stays in place")
    {
      // The ceiling stops the read before the version is seen, so nothing
      // shows the preset is not newer.
      auto const filePath = layoutsDir / "classic.yaml";
      auto const original = std::string{"layout:\n  version: 2\n  root: future-layout\n# "} +
                            std::string(uimodel::LayoutDocumentLimits::kDefaultMaxFileBytes, 'x') + "\n";
      std::ofstream{filePath, std::ios::binary} << original;

      auto const res = store.remove("classic");

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::ValueTooLarge);
      CHECK(ao::test::readFile(filePath) == original);
    }

    SECTION("a newer preset too deep for this build stays in place")
    {
      // The version is checked before the payload, so the depth rejection cannot hide it.
      auto const filePath = layoutsDir / "classic.yaml";
      auto original = std::string{"layout:\n  version: 2\n  root: "};

      for (std::size_t depth = 0; depth < uimodel::LayoutDocumentLimits::kMaxDepth; ++depth)
      {
        original += "{type: box, tooltip: ";
      }

      original += "{type: box}" + std::string(uimodel::LayoutDocumentLimits::kMaxDepth, '}') + "\n";
      std::ofstream{filePath, std::ios::binary} << original;

      auto const res = store.remove("classic");

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotSupported);
      CHECK(ao::test::readFile(filePath) == original);
    }

    SECTION("a file that is not YAML is removed")
    {
      auto const filePath = layoutsDir / "broken.yaml";
      std::ofstream{filePath, std::ios::binary} << "layout: [unterminated\n";

      REQUIRE(store.remove("broken"));
      CHECK_FALSE(std::filesystem::exists(filePath));
    }

    SECTION("a readable v1 preset over the authored depth limit is still removable")
    {
      auto const filePath = layoutsDir / "deep.yaml";
      {
        auto file = std::ofstream{filePath};
        file << "layout:\n  version: 1\n  root: ";

        for (std::size_t depth = 0; depth < uimodel::LayoutDocumentLimits::kMaxDepth; ++depth)
        {
          file << "{type: box, tooltip: ";
        }

        file << "{type: box}" << std::string(uimodel::LayoutDocumentLimits::kMaxDepth, '}') << '\n';
      }
      auto const loadedRes = store.load("deep");
      REQUIRE_FALSE(loadedRes);
      REQUIRE(loadedRes.error().code == Error::Code::ValueTooLarge);
      REQUIRE(store.remove("deep"));
      CHECK_FALSE(std::filesystem::exists(filePath));
    }

    SECTION("a preset that is malformed for another reason is still removed")
    {
      auto const filePath = layoutsDir / "broken.yaml";
      std::ofstream{filePath} << "layout: \"corrupted_data_not_a_map\"\n";

      REQUIRE(store.remove("broken"));
      CHECK_FALSE(std::filesystem::exists(filePath));
    }
  }

  TEST_CASE("ShellLayoutStore - remove keeps a preset it cannot open")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const layoutsDir = std::filesystem::path{tempDir.path()} / "layouts";
    std::filesystem::create_directories(layoutsDir);
    auto store = ShellLayoutStore{layoutsDir};
    auto const filePath = layoutsDir / "classic.yaml";
    auto const original = std::string{"layout:\n  version: 2\n  root: future-layout\n"};
    std::ofstream{filePath, std::ios::binary} << original;
    std::filesystem::permissions(filePath, std::filesystem::perms::none);

    if (std::ifstream{filePath}.is_open())
    {
      SKIP("this process reads files regardless of their permission bits");
    }

    auto const res = store.remove("classic");

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::IoError);
    std::filesystem::permissions(filePath, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    CHECK(ao::test::readFile(filePath) == original);
  }
} // namespace ao::gtk::test
