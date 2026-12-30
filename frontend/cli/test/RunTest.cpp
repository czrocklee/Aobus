// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "cli/test/CliTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/AppVersion.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/utility/Path.h>
#include <ao/yaml/RymlAdapter.h>

#include <CLI/CLI.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#ifdef _WIN32
#include <windows.h>

#include <iterator>
#else
#include <stdlib.h> // NOLINT(modernize-deprecated-headers) -- POSIX setenv/unsetenv require this header.
#endif

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <ios>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>

namespace ao::cli::test
{
  namespace
  {
    namespace fs = std::filesystem;

    class FailedFlush final : public std::stringbuf
    {
    protected:
      int sync() override { return view().empty() ? 0 : -1; }
    };

    CliResult runWithFailedFlush(CliFixture const& fixture, std::initializer_list<std::string_view> args)
    {
      auto buffer = FailedFlush{};
      return fixture.run(args, &buffer);
    }

    std::uint64_t storedRevision(CliFixture const& fixture)
    {
      auto const ml =
        library::test::makeTestMusicLibrary(fixture.root(), rt::LibraryPaths{fixture.root()}.databasePath());
      return ml.libraryRevision(ml.readTransaction());
    }

    void checkOnlyList(CliFixture const& fixture, std::string_view name, std::string_view description)
    {
      auto const result = fixture.run({"-Ojson", "list.show"});
      REQUIRE(result.status == 0);
      auto const tree = parseYaml(result.out);
      auto const lists = tree.rootref()["lists"];
      REQUIRE(lists.num_children() == 1);
      CHECK(yaml::scalarView(lists[0]["name"]) == name);
      CHECK(yaml::scalarView(lists[0]["description"]) == description);
    }

#ifdef _WIN32
    constexpr auto kNamespaceRootError =
      std::string_view{"Windows namespace paths are not supported for the library root"};
    constexpr auto kInvalidRootError = std::string_view{"invalid library root"};

    void checkRejectedRoot(CliFixture const& fixture, std::string const& root, std::string_view error)
    {
      checkDomainFailure(runArgs({"aobus", "-C", root, "init"}, fixture.cacheDirectory()), error);
      checkDomainFailure(runArgs({"aobus", "-C", root, "lib", "show"}, fixture.cacheDirectory()), error);
    }

    void requireVolumeGuidLookup(BOOL success, char const* operation)
    {
      if (success == FALSE)
      {
        auto const error = ::GetLastError();

        if (error == ERROR_NOT_SUPPORTED || error == ERROR_INVALID_FUNCTION)
        {
          SKIP(operation << " is unsupported on the fixture volume (Win32 error " << error << ')');
        }

        FAIL(operation << " failed (Win32 error " << error << ')');
      }
    }

    fs::path volumeGuidPath(fs::path const& directory)
    {
      auto mount = std::array<wchar_t, MAX_PATH + 1>{};
      requireVolumeGuidLookup(
        ::GetVolumePathNameW(directory.c_str(), mount.data(), static_cast<DWORD>(mount.size())), "GetVolumePathNameW");

      if (::GetDriveTypeW(mount.data()) == DRIVE_REMOTE)
      {
        SKIP("A network fixture volume has no local volume GUID");
      }

      auto guid = std::array<wchar_t, MAX_PATH + 1>{};
      requireVolumeGuidLookup(
        ::GetVolumeNameForVolumeMountPointW(mount.data(), guid.data(), static_cast<DWORD>(guid.size())),
        "GetVolumeNameForVolumeMountPointW");

      auto const relative = directory.lexically_relative(fs::path{mount.data()});
      REQUIRE_FALSE(relative.empty());
      REQUIRE(relative != ".");
      REQUIRE_FALSE(relative.has_root_path());

      for (auto const& component : relative)
      {
        REQUIRE(component != "..");
      }

      auto const alias = fs::path{guid.data()} / relative;
      REQUIRE(fs::equivalent(alias, directory));
      return alias;
    }

    void requireDosFixture(fs::path const& root)
    {
      if (!root.is_absolute() || root.root_name().native().size() != 2 ||
          ::GetDriveTypeW(root.root_path().c_str()) == DRIVE_REMOTE)
      {
        SKIP("This spelling requires a local DOS drive fixture");
      }
    }
#endif

    void setEnvironmentVariable(std::string const& name, std::string const& value)
    {
#ifdef _WIN32
      std::ignore = ::_putenv_s(name.c_str(), value.c_str());
#else
      // Darwin's public stdlib.h forwards this declaration through private _stdlib.h.
      std::ignore = ::setenv(name.c_str(), value.c_str(), 1); // NOLINT(misc-include-cleaner)
#endif
    }

    void unsetEnvironmentVariable(std::string const& name)
    {
#ifdef _WIN32
      std::ignore = ::_putenv_s(name.c_str(), "");
#else
      // Darwin's public stdlib.h forwards this declaration through private _stdlib.h.
      std::ignore = ::unsetenv(name.c_str()); // NOLINT(misc-include-cleaner)
#endif
    }

    class [[nodiscard]] EnvVarGuard final
    {
    public:
      EnvVarGuard(char const* name, std::optional<fs::path> const& value)
        : _name{name}
      {
        if (auto const* const previous = std::getenv(name); previous != nullptr)
        {
          _hadPrevious = true;
          _previous = previous;
        }

        if (value)
        {
          setEnvironmentVariable(_name, value->string());
        }
        else
        {
          unsetEnvironmentVariable(_name);
        }
      }

      ~EnvVarGuard()
      {
        if (!_hadPrevious)
        {
          unsetEnvironmentVariable(_name);
        }
        else
        {
          setEnvironmentVariable(_name, _previous);
        }
      }

      EnvVarGuard(EnvVarGuard const&) = delete;
      EnvVarGuard& operator=(EnvVarGuard const&) = delete;
      EnvVarGuard(EnvVarGuard&&) = delete;
      EnvVarGuard& operator=(EnvVarGuard&&) = delete;

    private:
      std::string _name;
      std::string _previous;
      bool _hadPrevious = false;
    };

    class [[nodiscard]] CurrentPathGuard final
    {
    public:
      explicit CurrentPathGuard(fs::path const& path)
        : _previous{fs::current_path()}
      {
        fs::current_path(path);
      }

      ~CurrentPathGuard()
      {
        auto ec = std::error_code{};
        fs::current_path(_previous, ec);
      }

      CurrentPathGuard(CurrentPathGuard const&) = delete;
      CurrentPathGuard& operator=(CurrentPathGuard const&) = delete;
      CurrentPathGuard(CurrentPathGuard&&) = delete;
      CurrentPathGuard& operator=(CurrentPathGuard&&) = delete;

    private:
      fs::path _previous;
    };
  } // namespace

  TEST_CASE("CLI - version flag reports the application version")
  {
    auto const result = runArgs({"aobus", "--version"});
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, ao::kAppVersion));
  }

  TEST_CASE("CLI - help and version report stdout failures without opening storage")
  {
    auto const fixture = CliFixture{};

    for (auto const* option : {"--help", "--help-all", "--version"})
    {
      CAPTURE(option);
      auto const result = runWithFailedFlush(fixture, {option});
      CHECK_FALSE(result.out.empty());
      CHECK(result.status == 1);
      CHECK(contains(result.err, "stdout"));
    }

    CHECK(fs::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - an immediate stdout write failure is not a successful query")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    auto readOnly = std::stringbuf{std::ios::in};
    auto const result = fixture.run({"-Oyaml", "lib", "stats"}, &readOnly);
    CHECK(result.status == 1);
    CHECK(result.out.empty());
    CHECK(contains(result.err, "stdout"));
  }

  TEST_CASE("CLI - init leaves a valid empty library when stdout flush fails")
  {
    auto const fixture = CliFixture{};
    auto const result = runWithFailedFlush(fixture, {"init"});
    CHECK_FALSE(result.out.empty());
    CHECK(result.status == 1);
    CHECK(contains(result.err, "stdout"));
    CHECK_FALSE(contains(result.err, "committed"));

    auto const stats = fixture.run({"lib", "stats"});
    REQUIRE(stats.status == 0);
    CHECK(contains(stats.out, "tracks: 0"));
    CHECK(contains(stats.out, "lists: 0"));
    CHECK(storedRevision(fixture) == 0);
  }

  TEST_CASE("CLI - a failed stdout flush distinguishes a committed edit from a preview or no-op")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    fixture.initializeAndScan();
    auto const before = storedRevision(fixture);
    REQUIRE(before != 0);

    auto const preview = runWithFailedFlush(fixture, {"-Ojson", "tag", "add", "live", "1", "--dry-run"});
    CHECK(preview.status == 1);
    CHECK(contains(preview.err, "stdout"));
    CHECK(storedRevision(fixture) == before);
    auto const empty = runWithFailedFlush(fixture, {"-Ojson", "track", "show", "-f", "#live"});
    CHECK(empty.status == 0);
    CHECK(empty.out.empty());
    CHECK(empty.err.empty());

    auto const edit = runWithFailedFlush(fixture, {"-Ojson", "tag", "add", "live", "1"});
    CHECK(edit.status == 2);
    CHECK(contains(edit.err, "stdout"));
    CHECK(contains(edit.err, "committed"));
    CHECK(contains(edit.err, "revision " + std::to_string(before + 1)));
    CHECK(storedRevision(fixture) == before + 1);
    auto const matches = fixture.run({"track", "show", "-f", "#live"});
    REQUIRE(matches.status == 0);
    CHECK(contains(matches.out, "Test Title"));

    auto const repeat = runWithFailedFlush(fixture, {"tag", "add", "live", "1"});
    CHECK(repeat.status == 1);
    CHECK(contains(repeat.err, "stdout"));
    CHECK(storedRevision(fixture) == before + 1);
  }

  TEST_CASE("CLI - lib export replaces the backup without a library commit when stdout flush fails")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    auto const path = fixture.root() / "backup.yaml";
    auto const created = fixture.run({"list", "create", "--name", "Original"});
    REQUIRE(created.status == 0);
    auto const listId = std::to_string(parseCreatedListId(created.out));
    auto const checkBackup = [&path](std::string_view name)
    {
      auto const document = parseYaml(ao::test::readFile(path));
      auto const lists = document.rootref()["library"]["lists"];
      REQUIRE(lists.num_children() == 1);
      CHECK(yaml::scalarView(lists[0]["name"]) == name);
    };

    REQUIRE(fixture.run({"lib", "export", path.string()}).status == 0);
    checkBackup("Original");
    REQUIRE(fixture.run({"list", "update", listId, "--name", "Replacement"}).status == 0);
    auto const before = storedRevision(fixture);

    auto const result = runWithFailedFlush(fixture, {"lib", "export", path.string()});
    CHECK_FALSE(result.out.empty());
    CHECK(result.status == 1);
    CHECK(contains(result.err, "stdout"));
    CHECK_FALSE(contains(result.err, "committed"));
    CHECK(storedRevision(fixture) == before);
    checkBackup("Replacement");
  }

  TEST_CASE("CLI - the writer is free before final flush and the diagnostic keeps this invocation's revision")
  {
    struct EditOnFlush final : std::stringbuf
    {
      CliFixture fixture;
      std::optional<CliResult> optEdit;

    protected:
      int sync() override
      {
        optEdit = fixture.run({"list", "create", "--name", "Second"});
        return -1;
      }
    };

    auto buffer = EditOnFlush{};
    buffer.fixture.initialize();
    auto const result = buffer.fixture.run({"list", "create", "--name", "First"}, &buffer);
    REQUIRE(buffer.optEdit);
    REQUIRE(buffer.optEdit->status == 0);
    CHECK(storedRevision(buffer.fixture) == 2);
    CHECK(result.status == 2);
    CHECK(contains(result.err, "revision 1"));
  }

  TEST_CASE("CLI - stdout failure preserves partial scan diagnostics and signals the commit")
  {
    auto readOnly = std::stringbuf{std::ios::in};
    auto failedFlush = FailedFlush{};

    for (auto* const output : std::array<std::stringbuf*, 2>{&readOnly, &failedFlush})
    {
      CAPTURE(output == &readOnly);
      auto const fixture = CliFixture{};
      fixture.initialize();
      fixture.copyAudio("basic_metadata.flac", "good.flac");
      std::ofstream{fixture.root() / "bad.flac"} << "not FLAC";
      auto const result = fixture.run({"-Ojson", "scan"}, output);
      CHECK(result.status == 2);
      CHECK(result.out.empty() == (output == &readOnly));
      CHECK(contains(result.err, "scan apply failed"));
      CHECK(contains(result.err, "stdout"));
      CHECK(contains(result.err, "committed"));
      CHECK(storedRevision(fixture) == 1);
      auto const tracks = fixture.run({"track", "show"});
      REQUIRE(tracks.status == 0);
      CHECK(contains(tracks.out, "Test Title"));
    }
  }

  TEST_CASE("CLI - help-all includes teaching footers and representative help pages once without opening storage")
  {
    auto const fixture = CliFixture{};
    auto const all = fixture.run({"--help-all"});
    auto const nestedAll = fixture.run({"list", "order", "--help-all"});
    REQUIRE(all.status == 0);
    REQUIRE(nestedAll.status == 0);
    CHECK(all.err.empty());
    CHECK(nestedAll.err.empty());
    CHECK(contains(all.out, "track update"));
    CHECK(contains(all.out, "list create"));
    CHECK(contains(all.out, "--dry-run"));
    CHECK(contains(all.out, "not $genre?"));
    CHECK(contains(all.out, "$artist + \" - \" + $title"));

    auto const checkPage = [&](std::initializer_list<std::string_view> args)
    {
      auto const help = fixture.run(args);
      CAPTURE(args, help.out);
      REQUIRE(help.status == 0);
      REQUIRE_FALSE(help.out.empty());
      CHECK(countOccurrences(all.out, help.out) == 1);
      CHECK(countOccurrences(nestedAll.out, help.out) == 1);
    };

    checkPage({"--help"});
    checkPage({"track", "show", "--help"});
    checkPage({"list", "--help"});
    checkPage({"list", "order", "move", "--help"});
    CHECK(fs::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - help-all follows parser option and literal boundaries")
  {
    SECTION("A subcommand can request the recursive help tree under an alternate executable name")
    {
      auto const nested = runArgs({"music-tool", "track", "--help-all"});
      REQUIRE(nested.status == 0);
      CHECK(nested.err.empty());
      CHECK(contains(nested.out, "music-tool list create"));
    }

    SECTION("An argument after the literal boundary remains an import path")
    {
      auto const fixture = CliFixture{};
      fixture.initialize();
      auto const literal = fixture.run({"lib", "import", "--", "--help-all"});
      CHECK(literal.status != 0);
      CHECK(contains(literal.err, "Failed to read '--help-all'"));
      CHECK_FALSE(contains(literal.out, "list create"));
    }

    SECTION("An option value does not bypass parser requirements")
    {
      auto const malformed = runArgs({"aobus", "--output", "--help-all"});
      CHECK(malformed.status != 0);
      CHECK(contains(malformed.err, "subcommand is required"));
      CHECK_FALSE(contains(malformed.out, "list create"));
    }
  }

  TEST_CASE("CLI - bare command groups are usage errors")
  {
    auto const fixture = CliFixture{};

    for (auto const* const group : {"track", "list", "tag", "lib"})
    {
      auto const result = fixture.run({group});
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::RequiredError));
      CHECK(result.out.empty());
    }
  }

  TEST_CASE("CLI - plain-only output conflicts fail before library access")
  {
    auto const fixture = CliFixture{};
    auto const checkConflicts = [&]
    {
      checkDomainFailure(fixture.run({"-Ojson", "track", "show", "--format", "$title"}),
                         "track show --format supports only plain output");
      checkDomainFailure(
        fixture.run({"-Oyaml", "list", "dump", "--raw"}), "list dump --raw supports only plain output");
      checkDomainFailure(fixture.run({"-Ojson", "lib", "dump", "--raw"}), "lib dump --raw supports only plain output");
    };

    checkConflicts();
    REQUIRE(fs::is_empty(fixture.root()));
    fixture.initialize();
    checkConflicts();
  }

  TEST_CASE("CLI - dotted options cannot stand in for an explicit command")
  {
    auto const fixture = CliFixture{};
    auto const checkRejected = [&fixture](std::initializer_list<std::string_view> args, std::string_view command)
    {
      auto const result = fixture.run(args);
      CAPTURE(args, result.err);
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
      CHECK(result.out.empty());
      CHECK(contains(result.err, command));
    };

    checkRejected({"--init.dry-run"}, "init");
    checkRejected({"--list.create.name=Alpha"}, "list create");
    checkRejected({"list", "--create.name=Alpha"}, "list create");
    checkRejected({"list", "--order.move.before=1"}, "list order move");
    checkRejected({"--lib.import.dry-run"}, "lib import");
    CHECK(fs::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - help and parser errors take precedence over command selection")
  {
    auto const fixture = CliFixture{};
    auto const help = fixture.run({"--list.create.name=Alpha", "--help"});
    REQUIRE(help.status == 0);
    CHECK(contains(help.out, "list create"));
    CHECK(help.err.empty());

    auto const missing = fixture.run({"--scan.dry-run", "list.create"});
    CHECK(missing.status == static_cast<int>(CLI::ExitCodes::RequiredError));
    CHECK(missing.out.empty());
    CHECK(contains(missing.err, "--name"));

    auto const extra = fixture.run({"--list.create.name=Alpha", "--unknown"});
    CHECK(extra.status == static_cast<int>(CLI::ExitCodes::ExtrasError));
    CHECK(extra.out.empty());
    CHECK(contains(extra.err, "--unknown"));
    CHECK(fs::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - empty attached scalar values fail before a command can open the library")
  {
    auto const fixture = CliFixture{};
    auto const reject = [&fixture](std::initializer_list<std::string_view> args, std::string_view option)
    {
      auto const result = fixture.run(args);
      CAPTURE(args, result.out, result.err);
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
      CHECK(result.out.empty());
      CHECK(contains(result.err, option));
      CHECK(contains(result.err, "empty attached value"));
    };

    reject({"list", "create", "--name=X", "--desc=", "--dry-run"}, "--desc");
    reject({"list.create", "--name=X", "--create.desc=", "--help"}, "--desc");
    reject({"list.create", "--name=X", "--list.create.d=", "--list.create.dry-run"}, "--desc");
    reject({"list.create", "--name=", "operand"}, "--name");
    reject({"list.create", "--name="}, "--name");
    reject({"list.create", "--help", "--name="}, "--name");
    reject({"lib.import", "--input=", "--dry-run"}, "--input");
#ifdef _WIN32
    reject({"list.create", "--name=X", "/desc:", "--dry-run"}, "--desc");
    reject({"list.create", "--name=X", "/list.create.d:", "--dry-run"}, "--desc");
#endif

    auto const show = fixture.run({"track.show", "--filter="});
    CHECK(show.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
    CHECK(contains(show.err, "--filter"));
    CHECK_FALSE(contains(show.err, "--dry-run"));
    CHECK(fs::is_empty(fixture.root()));
  }

#ifdef _WIN32
  TEST_CASE("CLI - Windows dotted options reject mixed separators without rewriting values")
  {
    auto const fixture = CliFixture{};

    for (auto const* option : {"/list.create.name=A:B", "/list.create.n=A:B", "/create.name=A", "/list.create.name="})
    {
      CAPTURE(option);
      auto const result = fixture.run({"list.create", option});
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
      CHECK(result.out.empty());
      CHECK(contains(result.err, "--name"));
    }

    CHECK(fs::is_empty(fixture.root()));
    fixture.initialize();
    REQUIRE(fixture.run({"list.create", "/list.create.name:A:B", "/create.d:A=B"}).status == 0);
    checkOnlyList(fixture, "A:B", "A=B");
  }
#endif

  TEST_CASE("CLI - assignments on unknown options retain extras and help handling")
  {
    auto const fixture = CliFixture{};
    auto const checkUnknown = [&fixture](std::string_view option)
    {
      CAPTURE(option);
      auto const unknown = fixture.run({"list.create", "--name=X", option});
      CHECK(unknown.status == static_cast<int>(CLI::ExitCodes::ExtrasError));
      CHECK(contains(unknown.err, option));
      auto const help = fixture.run({"list.create", "--name=X", option, "--help"});
      CHECK(help.status == 0);
      CHECK(contains(help.out, "list create"));
    };
    checkUnknown("--unknown=");
#ifdef _WIN32
    checkUnknown("/unknown=x");
    checkUnknown("/list.create.unknown=x");
#endif
    CHECK(fs::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - short options keep a literal equals sign alongside dotted aliases")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    REQUIRE(fixture.run({"list.create", "--list.create.n=Alias", "-d="}).status == 0);
    checkOnlyList(fixture, "Alias", "=");
  }

  TEST_CASE("CLI - subcommands inherit the opt-in policy for empty attached values")
  {
    auto const parse = [](bool strict)
    {
      constexpr auto kArgs = std::to_array<char const*>({"probe", "child", "--name=", "next"});
      auto name = std::string{};
      auto app = CLI::App{};

      if (strict)
      {
        app.strict_attached_values();
      }

      app.add_subcommand("child")->add_option("--name", name)->required();
      app.parse(static_cast<std::int32_t>(kArgs.size()), kArgs.data());
      return name;
    };

    CHECK_THROWS_AS(parse(true), CLI::ArgumentMismatch);
    CHECK(parse(false) == "next");
  }

  TEST_CASE("CLI - an empty attached root cannot turn the preview flag into a directory")
  {
    auto const fixture = CliFixture{};
    auto const other = ao::test::TempDir{};
    auto const cwd = CurrentPathGuard{other.path()};
    auto const env = EnvVarGuard{"AOBUS_ROOT", fixture.root()};
    auto const unintended = other.path() / "--dry-run";
    REQUIRE(fs::create_directory(unintended));

    auto const result =
      runArgs({"aobus", "list.create", "--name=WrongRoot", "--root=", "--dry-run"}, fixture.cacheDirectory());
    CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
    CHECK(result.out.empty());
    CHECK(contains(result.err, "--root"));
    CHECK(fs::is_empty(unintended));
    CHECK(fs::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - doubled brackets in a database path never redirect a write to a different library")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    REQUIRE(fixture.run({"--database", "./[[aabb]]", "init"}).status == 0);
    REQUIRE(fixture.run({"--database", "[ab]", "init"}).status == 0);
    auto const peer = fixture.run({"--database", "[ab]", "lib", "show"});
    REQUIRE(peer.status == 0);

    REQUIRE(fixture.run({"--database", "[[aabb]]", "list", "create", "--name", "Target"}).status == 0);
    auto const stored = fixture.run({"--database", "./[[aabb]]", "list", "show"});
    REQUIRE(stored.status == 0);
    CHECK(contains(stored.out, "Target"));
    CHECK(fixture.run({"--database=[[aabb]]", "list", "show"}).out == stored.out);
#ifdef _WIN32
    CHECK(fixture.run({"/database:[[aabb]]", "list", "show"}).out == stored.out);
#endif
    CHECK(fixture.run({"--database", "[ab]", "lib", "show"}).out == peer.out);
  }

  TEST_CASE("CLI - doubled brackets in YAML paths neither overwrite nor import the other backup")
  {
    auto const source = CliFixture{};
    auto const target = CliFixture{};
    auto const cwd = CurrentPathGuard{source.root()};
    source.initialize();
    target.initialize();
    REQUIRE(source.run({"list", "create", "--name", "Saved"}).status == 0);
    REQUIRE(target.run({"lib", "export", "./[ab]"}).status == 0);
    auto const peer = ao::test::readFile("[ab]");
    REQUIRE_FALSE(peer.empty());

    SECTION("export")
    {
      auto const exported = source.run({"-Ojson", "lib", "export", "[[aabb]]"});
      REQUIRE(exported.status == 0);
      auto const receipt = parseYaml(exported.out);
      CHECK(yaml::scalarView(receipt.rootref()["path"]) == "[[aabb]]");
      CHECK(contains(ao::test::readFile("[[aabb]]"), "Saved"));
    }

    SECTION("import")
    {
      REQUIRE(source.run({"lib", "export", "./[[aabb]]"}).status == 0);
      auto const imported = target.run({"-Ojson", "lib", "import", "--input=[[aabb]]"});
      REQUIRE(imported.status == 0);
      auto const receipt = parseYaml(imported.out);
      CHECK(yaml::scalarView(receipt.rootref()["path"]) == "[[aabb]]");
      checkOnlyList(target, "Saved", "");
    }

    SECTION("confirmed restore")
    {
      REQUIRE(source.run({"lib", "export", "./[[aabb]]"}).status == 0);
      REQUIRE(target.run({"list", "create", "--name", "Replaced"}).status == 0);
      auto const restored =
        target.run({"lib", "import", "--mode", "restore", "--confirm-destructive-restore", "[[aabb]]"});
      REQUIRE(restored.status == 0);
      checkOnlyList(target, "Saved", "");
    }

    CHECK((ao::test::readFile("[ab]") == peer));
  }

  TEST_CASE("CLI - cover export replaces the literal doubled-bracket filename")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    fixture.copyAudio("with_cover.flac", "song.flac");
    fixture.initializeAndScan();
    auto const listing = fixture.run({"-Ojson", "lib", "resource", "list"});
    REQUIRE(listing.status == 0);
    auto const tree = parseYaml(listing.out);
    auto const resource = tree.rootref()["resources"][0];
    auto const id = yaml::scalarView(resource["id"]);
    REQUIRE(std::ofstream{"[[aabb]]"} << "old");
    REQUIRE(std::ofstream{"[ab]"} << "keep");

    auto const exported = fixture.run({"-Ojson", "lib", "resource", "export", id, "-o", "[[aabb]]"});
    REQUIRE(exported.status == 0);
    auto const receipt = parseYaml(exported.out);
    CHECK(yaml::scalarView(receipt.rootref()["output"]) == "[[aabb]]");
    CHECK((ao::test::readFile("[ab]") == "keep"));
    CHECK(std::to_string(ao::test::readFile("[[aabb]]").size()) == yaml::scalarView(resource["size"]));
  }

  TEST_CASE("CLI - an explicit or environment music root keeps literal brackets with a custom database")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    REQUIRE(fs::create_directory("[[aabb]]"));
    REQUIRE(fs::create_directory("[ab]"));
    REQUIRE(fixture.run({"--database", "db", "init"}).status == 0);
    auto const check = [](CliResult const& result)
    {
      REQUIRE(result.status == 0);
      auto const info = parseYaml(result.out);
      auto const root = utility::pathFromUtf8(yaml::scalarView(info.rootref()["musicRoot"]));
      REQUIRE(root.is_absolute());
      CHECK(fs::equivalent(root, "[[aabb]]"));
    };

    {
      auto const env = EnvVarGuard{"AOBUS_ROOT", fs::path{"[[aabb]]"}};
      check(runArgs({"aobus", "--database", "db", "-Ojson", "lib", "show"}, fixture.cacheDirectory()));
    }

    auto const otherRoot = EnvVarGuard{"AOBUS_ROOT", fs::path{"[ab]"}};
    check(runArgs({"aobus", "-C", "[[aabb]]", "--database", "db", "-Ojson", "lib", "show"}, fixture.cacheDirectory()));
    check(runArgs({"aobus", "--root=[[aabb]]", "--database", "db", "-Ojson", "lib", "show"}, fixture.cacheDirectory()));
  }

  TEST_CASE("CLI - a missing option value cannot redirect an edit or add track IDs")
  {
    auto const fixture = CliFixture{};
    auto const first = std::to_string(fixture.addTrack(library::test::makeEmptyTrackSpec("one.flac")).raw());
    auto const second = std::to_string(fixture.addTrack(library::test::makeEmptyTrackSpec("two.flac")).raw());
    auto const before = storedRevision(fixture);
    auto const database = utility::pathToUtf8(rt::LibraryPaths{fixture.root()}.databasePath());
    auto const reject = [&](std::initializer_list<std::string_view> args, std::string_view option)
    {
      auto const result = fixture.run(args);
      CAPTURE(args, result.err);
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
      CHECK(result.out.empty());
      CHECK(contains(result.err, option));
      CHECK(storedRevision(fixture) == before);
    };

    reject({"track", "update", first, "--title", "--database", second}, "--title");
    reject({"--database", database, "track.update", first, "--track.update.title", "--database", second}, "--title");
    reject({"track.update", first, "--add-tag", "--database=db"}, "--add-tag");
    reject({"track.update", first, "--set", "--root=other"}, "--set");
    reject({"list.create", "--name", "--database=db"}, "--name");
    reject({"list.create", "--list.create.n", "-Cother"}, "--name");
#ifdef _WIN32
    reject({"list.create", "-n", "/database:db"}, "--name");
    reject({"list.create", "--name", "/C:other"}, "--name");
    reject({"track.update", first, "--add-tag", "/root:other"}, "--add-tag");
#endif

    REQUIRE(fixture.run({"list.create", "--list.create.n=--database=db", "-d-Cother"}).status == 0);
    checkOnlyList(fixture, "--database=db", "-Cother");
  }

  TEST_CASE("CLI - a missing backup operand cannot restore a selector-named file over the default library")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    fixture.initialize();
    REQUIRE(fixture.run({"lib.export", "./--database=db"}).status == 0);
    REQUIRE(fixture.run({"list.create", "--name", "Keep"}).status == 0);
    auto const result =
      fixture.run({"lib.import", "-i", "--database=db", "--mode", "restore", "--confirm-destructive-restore"});
    CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
    CHECK(result.out.empty());
    checkOnlyList(fixture, "Keep", "");
  }

  TEST_CASE("CLI - a bare marker cannot redirect a deletion or confirmed restore to another library")
  {
    auto const original = CliFixture{};
    auto const other = CliFixture{};
    auto const first = original.addTrack(library::test::makeEmptyTrackSpec("original.flac"));
    REQUIRE(other.addTrack(library::test::makeEmptyTrackSpec("other.flac")) == first);
    auto const id = std::to_string(first.raw());
    auto const database = utility::pathToUtf8(rt::LibraryPaths{other.root()}.databasePath());
    auto const before = storedRevision(original);
    auto const peerBefore = storedRevision(other);
    auto const reject = [](CliResult const& result, std::string_view option)
    {
      CAPTURE(result.out, result.err);
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
      CHECK(result.out.empty());
      CHECK(contains(result.err, option));
    };

    SECTION("the database follows a completed subcommand")
    {
      reject(original.run({"track", "delete", id, "--", "--database=" + database}), "--database");
    }

    SECTION("a second marker cannot hide a selector after the first")
    {
      reject(original.run({"track.delete", id, "--", "--database=" + database, "--", "-Ojson"}), "--database");
    }

    SECTION("the music root follows an intervening parent option and another command boundary")
    {
      auto const env = EnvVarGuard{"AOBUS_ROOT", original.root()};
      reject(runArgs({"aobus", "track.delete", id, "--", "-Ojson", "++", "-C" + utility::pathToUtf8(other.root())},
                     original.cacheDirectory()),
             "--root");
    }

    SECTION("confirmed restore")
    {
      auto const cwd = CurrentPathGuard{original.root()};
      REQUIRE(original.run({"lib.export", "backup.yaml"}).status == 0);
      reject(original.run({
               "lib.import",
               "backup.yaml",
               "--mode",
               "restore",
               "--confirm-destructive-restore",
               "--",
               "--database",
               database,
             }),
             "--database");
    }

    SECTION("parent help still takes precedence")
    {
      auto const help = original.run({"track.delete", id, "--", "--help", "--database", database});
      REQUIRE(help.status == 0);
      CHECK(contains(help.out, "Delete a track by id"));
    }

    CHECK(storedRevision(original) == before);
    CHECK(storedRevision(other) == peerBefore);
  }

  TEST_CASE("CLI - a bare marker cannot select storage for init")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    auto const env = EnvVarGuard{"AOBUS_ROOT", fs::path{"music"}};
    auto const cache = fixture.cacheDirectory();

    for (auto const* selector : {"--database=db", "--root=other", "-Cother"})
    {
      CAPTURE(selector);
      auto const result = runArgs({"aobus", "init", "--", selector}, cache);
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
      CHECK(result.out.empty());
      CHECK(fs::is_empty(fixture.root()));
    }

    REQUIRE(runArgs({"aobus", "init", "--database=db", "--", "-Ojson"}, cache).status == 0);
    CHECK(fs::is_regular_file("db/data.mdb"));
  }

  TEST_CASE("CLI - a missing root cannot turn the database option into a music directory")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    auto const result = runArgs({"aobus", "-C", "--database=db", "init"}, fixture.cacheDirectory());
    checkDomainFailure(result, R"(--root received "--database=db")");
    checkDomainFailure(
      runArgs({"aobus", "--root", "--database", "init"}, fixture.cacheDirectory()), R"(--root received "--database")");
    REQUIRE(fs::is_empty(fixture.root()));

    REQUIRE(runArgs({"aobus", "-C", "./--database=db", "init"}, fixture.cacheDirectory()).status == 0);
    CHECK(fs::is_regular_file("--database=db/.aobus/library/data.mdb"));
  }

  TEST_CASE("CLI - an empty database option cannot select default storage or consume the preview flag")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};

    auto const empty = fixture.run({"--database", "", "init"});
    checkDomainFailure(empty, "the database path must not be empty");
    REQUIRE(fs::is_empty(fixture.root()));

    auto const attached = fixture.run({"init", "--database=", "--dry-run"});
    CHECK(attached.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
    CHECK(attached.out.empty());
    CHECK(contains(attached.err, "--database"));
    REQUIRE(fs::is_empty(fixture.root()));

    checkDomainFailure(fixture.run({"init", "--database", "--dry-run"}), R"(--database received "--dry-run")");
    checkDomainFailure(fixture.run({"init", "--database=-db"}), R"(--database received "-db")");
    REQUIRE(fs::is_empty(fixture.root()));
    REQUIRE(fixture.run({"init", "--database", "./--dry-run"}).status == 0);
    CHECK(fs::is_regular_file("--dry-run/data.mdb"));
  }

  TEST_CASE("CLI - a missing root cannot consume help or preview flags and write to default storage")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    auto const cache = fixture.cacheDirectory();

    for (auto const* flag : {
           "--dry-run",
           "--dry-run=true",
           "--init.dry-run",
           "-h",
           "-hh",
           "-hOjson",
           "--help",
           "--help-all",
           "--version",
           "--init.h",
         })
    {
      CAPTURE(flag);
      checkDomainFailure(runArgs({"aobus", "init", "--root", flag}, cache), "--root received");
    }

    REQUIRE(fs::is_empty(fixture.root()));
    REQUIRE(runArgs({"aobus", "-C", "./--dry-run", "init"}, cache).status == 0);
    auto const env = EnvVarGuard{"AOBUS_ROOT", fs::path{"--dry-run"}};
    auto const created = runArgs({"aobus", "list.create", "--name", "Keep"}, cache);
    REQUIRE(created.status == 0);
    auto const id = std::to_string(parseCreatedListId(created.out));

    for (auto const* flag : {"--dry-run", "--list.delete.dry-run", "--delete.help", "--list.help-all"})
    {
      CAPTURE(flag);
      checkDomainFailure(runArgs({"aobus", "list.delete", id, "-C", flag}, cache), "--root received");
    }

    CHECK(contains(runArgs({"aobus", "list.show"}, cache).out, "Keep"));
  }

  TEST_CASE("CLI - explicit dash-prefixed roots require a path prefix even with default storage")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};

    checkDomainFailure(runArgs({"aobus", "--root=-music", "init"}, fixture.cacheDirectory()), "--root received");

    for (auto const* path : {"--music/album.dry-run", "--archive.help", "--tmp.backup.dry-run", "-music"})
    {
      CAPTURE(path);
      checkDomainFailure(runArgs({"aobus", "-C", path, "init"}, fixture.cacheDirectory()), "--root received");
      CHECK_FALSE(fs::exists(path));
      REQUIRE(runArgs({"aobus", "--root=./" + std::string{path}, "init"}, fixture.cacheDirectory()).status == 0);
      CHECK(fs::is_regular_file(fs::path{path} / ".aobus/library/data.mdb"));
    }
  }

  TEST_CASE("CLI - literal container markers cannot bypass duplicate path rejection")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    auto const rejected = [](CliResult const& result)
    {
      CHECK(result.status == static_cast<int>(CLI::ExitCodes::ArgumentMismatch));
      CHECK(result.out.empty());
    };

    rejected(runArgs({"aobus", "-C", "{}", "--root", "%%", "init"}, fixture.cacheDirectory()));
    rejected(fixture.run({"--database={}", "--database=%%", "init"}));
    REQUIRE(fs::is_empty(fixture.root()));
    fixture.initialize();
    rejected(fixture.run({"lib", "export", "-o", "{}", "--output-file", "%%"}));
    CHECK_FALSE(fs::exists("{}"));
    REQUIRE(fixture.run({"lib", "export", "{}"}).status == 0);
    CHECK(fs::is_regular_file("{}"));
    REQUIRE(fixture.run({"--database", "%%", "init"}).status == 0);
    CHECK(fs::is_regular_file("%%/data.mdb"));
  }

  TEST_CASE("CLI - a dash-prefixed root with a custom database requires a prefix only on the command line")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    auto const env = EnvVarGuard{"AOBUS_ROOT", fs::path{"-music"}};
    REQUIRE(runArgs({"aobus", "--database", "db", "init"}, fixture.cacheDirectory()).status == 0);
    auto const created = fixture.run({"--database", "db", "list", "create", "--name", "Keep"});
    REQUIRE(created.status == 0);
    auto const id = std::to_string(parseCreatedListId(created.out));
    auto const before = fixture.run({"--database", "db", "lib", "show"});
    REQUIRE(before.status == 0);
    auto const result =
      runArgs({"aobus", "--database", "db", "list.delete", id, "-C", "-music"}, fixture.cacheDirectory());
    checkDomainFailure(result, R"(--root received "-music")");
    CHECK(fixture.run({"--database", "db", "lib", "show"}).out == before.out);
    CHECK(contains(fixture.run({"--database", "db", "list", "show"}).out, "Keep"));
  }

  TEST_CASE("CLI - relative database paths use the working directory while scan reads the selected music root")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    auto const other = ao::test::TempDir{};
    auto const cwd = CurrentPathGuard{other.path()};
    auto const env = EnvVarGuard{"AOBUS_ROOT", other.path()};

    REQUIRE(fixture.run({"--database", "My Library", "init"}).status == 0);
    REQUIRE(fs::is_regular_file(other.path() / "My Library/data.mdb"));
    auto const shown = fixture.run({"lib", "show", "--database", "My Library", "-Ojson"});
    REQUIRE(shown.status == 0);
    auto const info = parseYaml(shown.out);
    auto const database = utility::pathFromUtf8(yaml::scalarView(info.rootref()["databasePath"]));
    REQUIRE(database.is_absolute());
    CHECK(fs::equivalent(database, other.path() / "My Library"));
    auto const scan = fixture.run({"--database", "My Library", "scan", "--defer-fingerprint"});
    REQUIRE(scan.status == 0);
    CHECK(contains(scan.out, "new 1"));
    CHECK(contains(scan.out, "--database"));
    fs::rename(fixture.root() / "track.flac", fixture.root() / "moved.flac");
    auto const relink =
      fixture.run({"--database", "My Library", "lib", "relink", "--from", "track.flac", "--to", "moved.flac"});
    checkDomainFailure(relink, "no audio signature");
    CHECK(contains(relink.err, "--database"));
    CHECK_FALSE(fs::exists(fixture.root() / ".aobus/library"));
  }

  TEST_CASE("CLI - a missing selected database does not fall back to an existing default library")
  {
    auto const fixture = CliFixture{};
    fixture.initialize();
    auto const cwd = CurrentPathGuard{fixture.root()};

    auto const result = fixture.run({"--database", "Missing Library", "lib", "show"});
    checkDomainFailure(result, "no existing library");
    CHECK(contains(result.err, "Missing Library\""));
    CHECK(contains(result.err, "--database"));
    CHECK_FALSE(contains(result.err, "aobus -C . init"));
    CHECK_FALSE(fs::exists(fixture.root() / "Missing Library"));
  }

  TEST_CASE("CLI - a custom database does not bypass music root validation")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    REQUIRE(std::ofstream{"file"} << "not a directory");
    checkDomainFailure(
      runArgs({"aobus", "-C", "file", "--database", "db", "init"}, fixture.cacheDirectory()), "Not a directory");
    CHECK_FALSE(fs::exists("db"));
  }

  TEST_CASE("CLI - root option works outside the music root")
  {
    auto const fixture = CliFixture{};
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    fixture.initializeAndScan();

    auto const other = ao::test::TempDir{};
    auto const currentPath = CurrentPathGuard{other.path()};

    auto const result =
      runArgs({"aobus", "track", "show", "--root", fixture.root().string()}, fixture.cacheDirectory());
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(contains(result.out, "Test Title"));
  }

  TEST_CASE("CLI - missing library diagnostics identify the selected music root")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    auto const env = EnvVarGuard{"AOBUS_ROOT", fs::path{"Old Music"}};
    auto const result = runArgs({"aobus", "lib", "show"}, fixture.cacheDirectory());
    checkDomainFailure(result, "no existing library");
    CHECK(contains(result.err, fixture.root().filename().string()));
    CHECK(contains(result.err, "Old Music\""));
    CHECK(contains(result.err, "-C or AOBUS_ROOT"));

#ifndef _WIN32
    auto const explicitRoot = runArgs({"aobus", "-C", "New\nMusic", "lib", "show"}, fixture.cacheDirectory());
    checkDomainFailure(explicitRoot, "no existing library");
    CHECK(contains(explicitRoot.err, R"(New\nMusic)"));
    CHECK_FALSE(contains(explicitRoot.err, "Old Music"));
#endif

    CHECK(fs::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - an empty root flag never falls back to the current directory or environment")
  {
    auto const fixture = CliFixture{};
    auto const envFixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    auto optEnvRoot = std::optional<fs::path>{};

    SECTION("No environment root is set")
    {
    }

    SECTION("An environment root is set")
    {
      optEnvRoot = envFixture.root();
    }

    auto const env = EnvVarGuard{"AOBUS_ROOT", optEnvRoot};
    auto const result = runArgs({"aobus", "-C", "", "init"}, fixture.cacheDirectory());
    checkDomainFailure(result, "the library root must not be empty");
    REQUIRE(fs::is_empty(fixture.root()));
    REQUIRE(fs::is_empty(envFixture.root()));

    fixture.initialize();

    if (optEnvRoot)
    {
      envFixture.initialize();
    }

    checkDomainFailure(
      runArgs({"aobus", "-C", "", "lib", "show"}, fixture.cacheDirectory()), "the library root must not be empty");
  }

  TEST_CASE("CLI - uses the current directory without a nonempty environment root")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    // Only the non-Windows section assigns the root, so Windows analysis sees no write.
    // NOLINTNEXTLINE(misc-const-correctness)
    auto optEnvRoot = std::optional<fs::path>{};

    SECTION("The environment variable is unset")
    {
    }

#ifndef _WIN32
    // The Windows CRT deletes the variable when assigned an empty value. A true empty value needs a child environment.
    SECTION("The environment variable is empty")
    {
      optEnvRoot = fs::path{};
    }
#endif

    auto const env = EnvVarGuard{"AOBUS_ROOT", optEnvRoot};
    auto const result = runArgs({"aobus", "init"}, fixture.cacheDirectory());
    REQUIRE(result.status == 0);
    CHECK(result.err.empty());
    CHECK(fs::is_regular_file(fixture.root() / ".aobus/library/data.mdb"));

    auto const shown = runArgs({"aobus", "-Ojson", "lib", "show"}, fixture.cacheDirectory());
    REQUIRE(shown.status == 0);
    auto const info = parseYaml(shown.out);
    auto const root = fs::current_path();
    CHECK(utility::pathFromUtf8(yaml::scalarView(info.rootref()["musicRoot"])) == root);
    CHECK(utility::pathFromUtf8(yaml::scalarView(info.rootref()["databasePath"])) == root / ".aobus/library");
  }

#ifdef _WIN32
  TEST_CASE("CLI - rejects namespace Windows library roots without initializing storage")
  {
    auto const fixture = CliFixture{};
    auto const& root = fixture.root();
    REQUIRE(fs::is_empty(root));
    auto rejectedRoot = fs::path{};

    SECTION("An extended DOS root is not a library root")
    {
      requireDosFixture(root);
      rejectedRoot = fs::path{LR"(\\?\)" + root.native()};
      REQUIRE(fs::equivalent(rejectedRoot, root));
    }

    SECTION("A real volume GUID alias is not a library root")
    {
      rejectedRoot = volumeGuidPath(root);
    }

    SECTION("An extended DOS prefix written with slashes is not a library root")
    {
      requireDosFixture(root);
      rejectedRoot = fs::path{L"//?/" + root.generic_wstring()};
    }

    SECTION("A device prefix on a private DOS path is not a library root")
    {
      requireDosFixture(root);
      rejectedRoot = fs::path{LR"(\\.\)" + root.native()};
    }

    checkRejectedRoot(fixture, utility::pathToUtf8(rejectedRoot), kNamespaceRootError);
    CHECK(fs::is_empty(root));

    fixture.copyAudio("basic_metadata.flac", "track.flac");
    auto const ordinary = runArgs({"aobus", "-C", utility::pathToUtf8(root), "init"}, fixture.cacheDirectory());
    REQUIRE(ordinary.status == 0);
    CHECK(ordinary.err.empty());
    auto const scanned = runArgs({"aobus", "-C", utility::pathToUtf8(root), "scan"}, fixture.cacheDirectory());
    REQUIRE(scanned.status == 0);
    CHECK(scanned.err.empty());
    CHECK(contains(scanned.out, "new 1"));
  }

  TEST_CASE("CLI - rejects relative Windows library roots from a namespace current directory")
  {
    auto const fixture = CliFixture{};
    auto const& root = fixture.root();
    auto cwd = fs::path{};

    SECTION("The current directory has an extended DOS spelling")
    {
      requireDosFixture(root);
      cwd = fs::path{LR"(\\?\)" + root.native()};
      REQUIRE(fs::equivalent(cwd, root));
    }

    SECTION("The current directory has a volume GUID spelling")
    {
      cwd = volumeGuidPath(root);
    }

    auto const guard = CurrentPathGuard{cwd};
    REQUIRE(fs::current_path().native() == cwd.native());
    auto const noRoot = EnvVarGuard{"AOBUS_ROOT", std::nullopt};

    checkRejectedRoot(fixture, ".", kNamespaceRootError);
    REQUIRE(fs::is_empty(root));
    checkDomainFailure(runArgs({"aobus", "init"}, fixture.cacheDirectory()), kNamespaceRootError);
    REQUIRE(fs::is_empty(root));

    auto const envRoot = EnvVarGuard{"AOBUS_ROOT", fs::path{"."}};
    checkDomainFailure(runArgs({"aobus", "init"}, fixture.cacheDirectory()), kNamespaceRootError);
    REQUIRE(fs::is_empty(root));

    auto const absolute = runArgs({"aobus", "-C", utility::pathToUtf8(root), "init"}, fixture.cacheDirectory());
    REQUIRE(absolute.status == 0);
    CHECK(absolute.err.empty());
    CHECK(fs::is_regular_file(root / ".aobus/library/data.mdb"));
  }

  TEST_CASE("CLI - rejects invalid Windows library root spellings before creating storage")
  {
    auto const fixture = CliFixture{};
    auto const& root = fixture.root();
    auto const library = root / "library";
    REQUIRE(fs::create_directory(library));
    auto const cwd = CurrentPathGuard{root};

    SECTION("A drive-relative root")
    {
      requireDosFixture(root);
      auto const driveRelative = fs::path{root.root_name().native() + L"library"};
      // If admission regresses, even this drive-relative input must stay in the fixture.
      REQUIRE(fs::equivalent(fs::absolute(driveRelative), library));
      checkRejectedRoot(fixture, utility::pathToUtf8(driveRelative), kInvalidRootError);
    }

    SECTION("A root with an ambiguous final component")
    {
      for (auto const* supplied : {"library.", "library "})
      {
        CAPTURE(supplied);
        checkRejectedRoot(fixture, supplied, kInvalidRootError);
        REQUIRE(fs::is_empty(library));
        REQUIRE(std::distance(fs::directory_iterator{root}, fs::directory_iterator{}) == 1);
      }
    }

    REQUIRE(fs::is_empty(library));
    REQUIRE(std::distance(fs::directory_iterator{root}, fs::directory_iterator{}) == 1);

    auto const ordinary = runArgs({"aobus", "-C", "library", "init"}, fixture.cacheDirectory());
    REQUIRE(ordinary.status == 0);
    CHECK(ordinary.err.empty());
    CHECK(fs::is_regular_file(library / ".aobus/library/data.mdb"));
  }

  TEST_CASE("CLI - rejects ambiguous Windows database spellings before creating storage")
  {
    auto const fixture = CliFixture{};
    auto const cwd = CurrentPathGuard{fixture.root()};
    checkDomainFailure(fixture.run({"--database", "db.", "init"}), "invalid database path");
    CHECK(fs::is_empty(fixture.root()));
  }

  TEST_CASE("CLI - accepts extended DOS media under an ordinary Windows library root")
  {
    auto const fixture = CliFixture{};
    auto const& root = fixture.root();
    requireDosFixture(root);
    fixture.initialize();
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    auto const media = fs::path{LR"(\\?\)" + (root / "track.flac").native()};
    auto const rootText = utility::pathToUtf8(root);
    auto const created = runArgs(
      {"aobus", "-C", rootText, "-O", "json", "track", "create", utility::pathToUtf8(media)}, fixture.cacheDirectory());
    REQUIRE(created.status == 0);
    CHECK(created.err.empty());
    auto const creation = parseYaml(created.out);
    CHECK(yaml::scalarView(creation.rootref()["uri"]) == "track.flac");
    REQUIRE(creation.rootref().has_child("trackId"));
    auto const trackId = yaml::scalarView(creation.rootref()["trackId"]);
    REQUIRE_FALSE(trackId.empty());

    auto const reopened = runArgs({"aobus", "-C", rootText, "-O", "json", "track", "show"}, fixture.cacheDirectory());
    REQUIRE(reopened.status == 0);
    CHECK(reopened.err.empty());
    auto const view = parseYaml(reopened.out);
    CHECK(yaml::scalarView(view.rootref()["uri"]) == "track.flac");
    CHECK(yaml::scalarView(view.rootref()["id"]) == trackId);
  }

  TEST_CASE("CLI - rejects volume GUID and device namespace media paths")
  {
    auto const fixture = CliFixture{};
    auto const& root = fixture.root();
    fixture.initialize();
    fixture.copyAudio("basic_metadata.flac", "track.flac");
    auto media = fs::path{};
    auto error = std::string_view{};

    SECTION("A volume GUID media alias")
    {
      media = volumeGuidPath(root) / "track.flac";
      REQUIRE(fs::equivalent(media, root / "track.flac"));
      error = "Windows volume GUID paths are not supported";
    }

    SECTION("A device prefix on a private DOS media path")
    {
      requireDosFixture(root);
      media = fs::path{LR"(\\.\)" + (root / "track.flac").native()};
      error = "Invalid Windows disk namespace spelling";
    }

    auto const rejected =
      runArgs({"aobus", "-C", utility::pathToUtf8(root), "track", "create", utility::pathToUtf8(media)},
              fixture.cacheDirectory());
    checkDomainFailure(rejected, error);

    auto const rows = fixture.run({"track", "show"});
    REQUIRE(rows.status == 0);
    CHECK(rows.err.empty());
    CHECK(rows.out.empty());
  }
#endif

  TEST_CASE("CLI - root flag overrides AOBUS_ROOT")
  {
    auto const envFixture = CliFixture{};
    envFixture.copyAudio("basic_metadata.flac", "env.flac");
    envFixture.initializeAndScan();

    auto const flagFixture = CliFixture{};
    flagFixture.copyAudio("hires.flac", "flag.flac");
    flagFixture.initializeAndScan();

    auto const env = EnvVarGuard{"AOBUS_ROOT", envFixture.root()};

    auto result = runArgs({"aobus", "track", "show"}, envFixture.cacheDirectory());
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "Test Title"));
    CHECK_FALSE(contains(result.out, "HiRes Title"));

    result = runArgs({"aobus", "track", "show", "--root", flagFixture.root().string()}, flagFixture.cacheDirectory());
    REQUIRE(result.status == 0);
    CHECK(contains(result.out, "HiRes Title"));
    CHECK_FALSE(contains(result.out, "Test Title"));
  }
} // namespace ao::cli::test
