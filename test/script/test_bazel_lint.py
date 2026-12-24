"""Contracts for the production Bazel lint portal orchestration."""

import argparse
import contextlib
import io
import json
import os
import shlex
import sys
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch
from xml.etree import ElementTree as ET

from ao.__main__ import make_parser
from ao.command import check as check_command
from ao.core import bazel_native as native
from ao.core.paths import absolute_path
from ao.graph import bazel_lint_reports
from ao.graph.bazel_lint_schema import Identity
from ao.policy.lint_ownership import consumer_rank
from ao.portal import bazel_lint, build_dir, git_files, source_analyzer, source_lint, source_scope, tidy_engine
from ao.portal.source_scope import SourceScope

QUERY_XML = """<?xml version="1.1" encoding="UTF-8" standalone="no"?>
<query version="2">
  <rule class="cc_library" location="/checkout/core/sample/BUILD:1:1" name="//core/sample:sample">
    <string name="name" value="sample"/>
    <list name="srcs">
      <label value="//core/sample:src/Sample.cpp"/>
      <label value="//core/sample:src/SampleLinux.cpp"/>
      <label value="//core/sample:src/Sample.h"/>
      <label value="//core/sample:group"/>
    </list>
    <list name="hdrs">
      <label value="//core/sample:include/ao/sample/Sample.h"/>
    </list>
    <list name="textual_hdrs">
      <label value="//core/sample:src/Internal.h"/>
    </list>
    <list name="deps">
      <label value="//core/other:other"/>
    </list>
  </rule>
  <rule class="filegroup" name="//core/sample:group">
    <list name="srcs">
      <label value="//core/sample:src/Grouped.cpp"/>
      <label value="//core/sample:alias"/>
    </list>
  </rule>
  <rule class="alias" name="//core/sample:alias">
    <label name="actual" value="//core/sample:src/Aliased.cpp"/>
  </rule>
  <rule class="cc_library" name="//core/other:other">
    <list name="srcs">
      <label value="//core/other:src/Other.cpp"/>
    </list>
  </rule>
  <rule class="cc_library" name="//core/utility:utility">
    <list name="srcs">
      <label value="//core/utility:src/AtomicFilePosix.cpp"/>
      <label value="//core/utility:src/AtomicFileWindows.cpp"/>
    </list>
  </rule>
  <rule class="cc_library" name="//core/sample:header_only">
    <list name="hdrs">
      <label value="//core/sample:src/Only.h"/>
    </list>
  </rule>
  <rule class="cc_binary" name="//app/sample:app">
    <list name="srcs">
      <label value="//app/sample:Main.cpp"/>
      <label value="//app/foo:src/BarWindows.cpp"/>
    </list>
    <list name="hdrs">
      <label value="//app/foo:include/ao/foo/Bar.h"/>
    </list>
  </rule>
  <rule class="cc_library" name="//core/foo:foo">
    <list name="srcs">
      <label value="//core/foo:src/BarPosix.cpp"/>
    </list>
    <list name="hdrs">
      <label value="//core/foo:include/ao/foo/Bar.h"/>
    </list>
  </rule>
  <rule class="cc_test" name="//frontend/windows-winui:winui_test">
    <list name="srcs">
      <label value="//frontend/windows-winui:test/ThemeTest.cpp"/>
    </list>
  </rule>
  <rule class="objc_library" name="//frontend/macos-appkit:appkit">
    <list name="srcs">
      <label value="//frontend/macos-appkit:src/Foo.mm"/>
    </list>
  </rule>
</query>
"""


# Headers and fragments without a companion, reached directly and through
# header-only libraries by owners with native sources.
CONSUMER_XML = """<?xml version="1.1" encoding="UTF-8" standalone="no"?>
<query version="2">
  <rule class="cc_library" name="//core/util:util_headers">
    <list name="hdrs"><label value="//core/util:include/ao/util/Span.h"/></list>
  </rule>
  <rule class="cc_library" name="//core/util:util">
    <list name="srcs"><label value="//core/util:src/Clock.cpp"/></list>
    <list name="deps"><label value="//core/util:util_headers"/></list>
  </rule>
  <rule class="cc_test" name="//test/unit:unit">
    <list name="srcs"><label value="//test/unit:SpanTest.cpp"/></list>
    <list name="deps"><label value="//core/util:util"/><label value="@@external+//:dependency"/></list>
  </rule>
  <rule class="cc_library" name="//app/include:catalog_headers">
    <list name="hdrs"><label value="//app/include:ao/i18n/Inventory.def"/></list>
  </rule>
  <rule class="cc_library" name="//app/include:i18n_headers">
    <list name="hdrs"><label value="//app/include:ao/i18n/Ids.h"/></list>
    <list name="deps"><label value="//app/include:catalog_headers"/></list>
  </rule>
  <rule class="alias" name="//app/include:i18n">
    <label name="actual" value="//app/include:i18n_headers"/>
  </rule>
  <rule class="cc_library" name="//app/i18n:i18n">
    <list name="srcs"><label value="//app/i18n:Catalog.cpp"/></list>
    <list name="deps"><label value="//app/include:i18n"/></list>
  </rule>
  <rule class="cc_binary" name="//tool/catalog:compiler">
    <list name="srcs"><label value="//tool/catalog:Main.cpp"/></list>
    <list name="deps"><label value="//app/include:catalog_headers"/></list>
  </rule>
</query>
"""
SPAN = "core/util/include/ao/util/Span.h"
INVENTORY = "app/include/ao/i18n/Inventory.def"
_CONSUMER_CONFIG_PREFIX = "build:aobus_lint_consumers "
_CONSUMER_PARAMETER_OPTION = "--aspects_parameters=aobus_lint_consumers="
_INPUT_INDEX_PARAMETER = "--aspects_parameters=aobus_lint_inputs="
_SCOPE_CONFIG_PREFIX = "build:aobus_lint_scope "
_OUTPUT_GROUP_OPTION = "--output_groups="
_FULL_GROUP = "aobus_lint"
_INDEX_GROUP = "aobus_lint_index"
_SOURCES_GROUP = "aobus_lint_sources"
_CHECKER_OWNER = "//tool/lint:libAobusLintPlugin.so"
_CHECKER_VERIFICATION = "//tool/lint:verification"
_CHECKER_SOURCE = "tool/lint/check/UseEraseIfCheck.cpp"
_CHECKER_SIBLING = "tool/lint/AobusLintModule.cpp"


def bazel_action_of(command):
    """Return the Bazel action of a recorded command, after the governed rc selection."""
    return next(argument for argument in command[1:] if not argument.startswith("-"))


def bazel_expression_of(command):
    """Return the query expression that follows the action of a recorded command."""
    action = bazel_action_of(command)
    return command[command.index(action) + 1]


def decode_consumer_parameters(prepared):
    """Decode the named consumer config line of the real generated rc."""
    lines = (prepared / "aobus.bazelrc").read_text(encoding="utf-8").splitlines()
    selected = [line for line in lines if line.startswith(_CONSUMER_CONFIG_PREFIX)]
    if len(selected) != 1:
        raise AssertionError(f"expected exactly one named consumer config line: {selected}")
    option = json.loads(selected[0][len(_CONSUMER_CONFIG_PREFIX) :])
    if not option.startswith(_CONSUMER_PARAMETER_OPTION):
        raise AssertionError(f"unexpected aspects parameter option: {option}")
    return json.loads(option[len(_CONSUMER_PARAMETER_OPTION) :])


class TidyLintParserTest(unittest.TestCase):
    def test_explicit_owner_lint_does_not_fall_back_to_an_empty_changed_scope(self):
        arguments = [
            "check",
            "lint",
            "--config",
            "release",
            "--target",
            "//test/lint:cache_clean",
            "--tidy-check",
            "aobus-example",
        ]
        for flags, prune in (((), True), (("--no-prune-lint-inputs",), False)):
            with (
                self.subTest(flags=flags),
                patch.object(source_scope, "resolve", side_effect=AssertionError("no source discovery")) as scope,
                patch.object(bazel_lint, "run", return_value=7) as lint_run,
            ):
                args = make_parser().parse_args([*arguments, *flags])
                self.assertTrue(check_command.requires_build_environment(args))
                self.assertEqual(check_command.run_command(args), 7)
                lint_run.assert_called_once()
                request, native_scope = lint_run.call_args.args
                self.assertIsInstance(request, source_lint.LintRequest)
                self.assertEqual(request.owner_targets, ("//test/lint:cache_clean",))
                self.assertIs(request.prune_lint_inputs, prune)
                self.assertEqual(native_scope, SourceScope())
                scope.assert_not_called()


class QueryGraphTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="ao-lint-graph-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.path = self.root / "query.xml"
        self.path.write_text(QUERY_XML, encoding="utf-8")
        self.graph = bazel_lint.parse_query_xml(self.path)

    def test_source_ownership_follows_actual_srcs_through_filegroups_and_aliases(self):
        self.assertEqual(self.graph.source_owners("core/sample/src/Sample.cpp"), ("//core/sample:sample",))
        self.assertEqual(self.graph.source_owners("core/sample/src/Grouped.cpp"), ("//core/sample:sample",))
        self.assertEqual(self.graph.source_owners("core/sample/src/Aliased.cpp"), ("//core/sample:sample",))
        self.assertEqual(self.graph.source_owners("core/other/src/Other.cpp"), ("//core/other:other",))
        self.assertEqual(self.graph.source_owners("core/sample/src/Only.h"), ())

    def test_optional_nonownership_label_does_not_block_actual_source_owners(self):
        self.path.write_text(
            '<query><rule class="cc_library" name="//core/sample:sample">'
            '<list name="srcs"><label value="//core/sample:src/Sample.cpp"/></list></rule>'
            '<rule class="native_context_test" name="//test:wrapped">'
            '<label name="gtk_enabled"/></rule></query>',
            encoding="utf-8",
        )
        graph = bazel_lint.parse_query_xml(self.path)
        self.assertEqual(graph.source_owners("core/sample/src/Sample.cpp"), ("//core/sample:sample",))
        self.assertEqual(graph.native_sources("//core/sample:sample"), ("core/sample/src/Sample.cpp",))

    def test_dependencies_are_not_treated_as_lint_scope(self):
        self.assertNotIn("//core/other:other", self.graph.source_owners("core/sample/src/Sample.cpp"))
        self.assertEqual(
            self.graph.native_sources("//core/sample:sample"),
            (
                "core/sample/src/Sample.cpp",
                "core/sample/src/SampleLinux.cpp",
                "core/sample/src/Grouped.cpp",
                "core/sample/src/Aliased.cpp",
            ),
        )

    def test_header_ownership_requires_a_same_component_companion_source(self):
        self.assertEqual(self.graph.header_owners("core/sample/include/ao/sample/Sample.h"), ("//core/sample:sample",))
        self.assertEqual(self.graph.header_owners("app/foo/include/ao/foo/Bar.h"), ("//app/sample:app",))
        self.assertEqual(self.graph.header_owners("core/foo/include/ao/foo/Bar.h"), ("//core/foo:foo",))
        self.assertEqual(self.graph.header_owners("core/sample/include/ao/sample/Unpaired.h"), ())
        self.assertEqual(self.graph.header_owners("core/sample/src/Only.h"), ())

    def test_runtime_public_header_pairs_with_implementation_not_same_package_test_support(self):
        self.path.write_text(
            '<query><rule class="cc_library" name="//app/runtime:runtime_headers">'
            '<list name="hdrs"><label value="//app/runtime:include/ao/rt/AppRuntime.h"/></list></rule>'
            '<rule class="cc_library" name="//app/runtime:runtime">'
            '<list name="srcs"><label value="//app/runtime:src/AppRuntime.cpp"/></list>'
            '<list name="deps"><label value="//app/runtime:runtime_headers"/></list></rule>'
            '<rule class="cc_library" name="//app/runtime:app_runtime_test_support">'
            '<list name="srcs"><label value="//app/runtime:testing/AppRuntime.cpp"/></list>'
            '<list name="deps"><label value="//app/runtime:runtime"/></list></rule></query>',
            encoding="utf-8",
        )
        graph = bazel_lint.parse_query_xml(self.path)
        header = "app/runtime/include/ao/rt/AppRuntime.h"
        self.assertEqual(graph.header_owners(header), ("//app/runtime:runtime",))
        self.assertEqual(
            graph.consumer_owners(header), ("//app/runtime:app_runtime_test_support", "//app/runtime:runtime")
        )

    def test_all_header_declarations_reach_consumer_owners(self):
        for path in (
            "core/sample/include/ao/sample/Sample.h",
            "core/sample/src/Internal.h",
            "core/sample/src/Sample.h",
        ):
            with self.subTest(path=path):
                self.assertEqual(self.graph.consumer_owners(path), ("//core/sample:sample",))

    def test_consumer_owners_reach_declarers_through_dependencies_and_have_sources(self):
        self.path.write_text(CONSUMER_XML, encoding="utf-8")
        graph = bazel_lint.parse_query_xml(self.path)
        self.assertEqual(graph.consumer_owners(SPAN), ("//core/util:util", "//test/unit:unit"))
        self.assertEqual(graph.consumer_owners(INVENTORY), ("//app/i18n:i18n", "//tool/catalog:compiler"))
        self.assertEqual(graph.consumer_owners("app/include/ao/i18n/Ids.h"), ("//app/i18n:i18n",))
        self.assertEqual(graph.consumer_owners("core/util/include/ao/util/Undeclared.h"), ())

    def test_bare_target_labels_reject_patterns_external_repositories_and_duplicates(self):
        self.assertEqual(
            bazel_lint._owner_targets(["//lib/sample:sample", "@//lib/other:other"]),
            ["//lib/sample:sample", "//lib/other:other"],
        )
        self.assertEqual(bazel_lint._owner_targets(["@@//lib/sample:sample"]), ["//lib/sample:sample"])
        for values in (
            ["//lib/sample:all"],
            ["//..."],
            ["@repo//lib/sample:sample"],
            ["lib/sample:sample"],
            ["//lib/sample:sample", "//lib/sample:sample"],
        ):
            with self.subTest(values=values), self.assertRaises(ValueError):
                bazel_lint._owner_targets(values)


class ConsumerSelectionTest(unittest.TestCase):
    def inventory(self, owner, *sources, includes=()):
        configuration = "bazel-out/k8-dbg/bin"
        reports = tuple(
            bazel_lint_reports.Report(
                Identity(owner, configuration, source, main, (configuration + "/x.o",), "STRICT", "linux"),
                "clean",
                0,
                Path("report.json"),
                Path("report.log"),
                tuple(includes),
            )
            for source, main in ((source, source) for source in sources)
        )
        return bazel_lint_reports.OwnerInventory(
            owner, configuration, "config-id", reports, tuple(sources), (), Path("execroot")
        )

    def test_same_component_then_longest_prefix_then_labels_choose_the_consumer(self):
        fragment = "core/util/include/ao/util/detail/Inventory.def"
        inventories = (
            self.inventory("@@//app/runtime:runtime", "app/runtime/src/AppRuntime.cpp", includes=(fragment,)),
            self.inventory("@@//core/util:base", "core/util/src/base/Base.cpp", includes=(SPAN, fragment)),
            self.inventory("@@//core/util:wrapper", "core/util/src/Adapter.cpp", includes=(SPAN,)),
            self.inventory("@@//core/util:util", "core/util/src/Zeta.cpp", "core/util/src/Clock.cpp", includes=(SPAN,)),
        )
        self.assertEqual(
            bazel_lint._choose_consumers([SPAN, fragment, "core/util/include/ao/util/Unused.h"], inventories),
            {
                SPAN: ("@@//core/util:util", "core/util/src/Clock.cpp"),
                fragment: ("@@//core/util:base", "core/util/src/base/Base.cpp"),
            },
        )


class _OrchestrationHarness:
    """The owned transport fakes shared by the scoped and project gates."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="ao-bazel-lint-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.checkout = self.root / "checkout"
        self.tree = self.root / "tree"
        self.checkout.mkdir()
        self.tree.mkdir()
        for name in (
            "core/sample/src/Sample.cpp",
            "core/sample/src/Grouped.cpp",
            "core/sample/src/Aliased.cpp",
            "core/other/src/Other.cpp",
            "core/utility/src/AtomicFilePosix.cpp",
            "core/utility/src/AtomicFileWindows.cpp",
            "core/sample/include/ao/sample/Sample.h",
            "core/sample/include/ao/sample/Unpaired.h",
            "frontend/macos-appkit/src/Foo.mm",
            "frontend/macos-appkit/src/Foo.h",
            "frontend/macos-appkit/src/Unmapped.mm",
            "frontend/windows-winui/test/ThemeTest.cpp",
            "app/foo/include/ao/foo/Bar.h",
            "app/foo/src/BarWindows.cpp",
            "core/foo/include/ao/foo/Bar.h",
            "core/foo/src/BarPosix.cpp",
            "core/sample/src/Foo.def",
            "core/sample/src/Unknown.cpp",
            SPAN,
            "core/util/src/Clock.cpp",
            "test/unit/SpanTest.cpp",
            INVENTORY,
            "app/i18n/Catalog.cpp",
            "tool/catalog/Main.cpp",
        ):
            path = self.checkout / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("// test input\n", encoding="utf-8")

        self.query_xml = QUERY_XML
        self.query_status = 0
        self.cquery_text = "@@//core/sample:sample|False\n"
        self.cquery_status = 0
        self.cquery_texts: list[str] = []
        self.build_status = 0
        self.inventories: tuple[bazel_lint_reports.OwnerInventory, ...] = ()
        self.pass_inventories: list[tuple[bazel_lint_reports.OwnerInventory, ...]] = []
        self.commands: list[list[str]] = []
        self.prepare_calls: list[dict[str, object]] = []
        self.execute_calls: list[dict[str, object]] = []
        self.read_calls: list[tuple[Path, list[str], tuple[str, ...], str | None]] = []
        self.read_profiles: list[str] = []
        self.read_input_indexes: list[bool] = []
        self.log_sequence = 0
        # The owned transport is faked below; the focused rc-isolation case
        # still needs the real production function at the process boundary.
        self.real_run_process = bazel_lint._run_process

        patches = [
            patch.object(bazel_lint, "PROJECT_ROOT", self.checkout),
            patch.object(bazel_lint, "os", SimpleNamespace(name="posix")),
            patch.object(tidy_engine, "PROJECT_ROOT", self.checkout),
            patch.object(bazel_lint.bazel_workspace, "workspace_path", side_effect=lambda path, config: self.tree),
            patch.object(bazel_lint.bazel_workspace, "bazel_executable", return_value=Path("bazel")),
            patch.object(native, "require_supported_source"),
            patch.object(native, "source_root", return_value=str(self.checkout)),
            patch.object(bazel_lint.bazel_workspace, "prepare_workspace", side_effect=self.fake_prepare),
            # Only the selected-Nix-JDK boundary is faked; the rc isolation
            # logic of bazel_workspace.invocation stays real.
            patch.object(
                bazel_lint.bazel_workspace, "_linux_server_javabase", return_value=Path("/nix/store/fixture-jdk")
            ),
            patch.object(bazel_lint.bazel_workspace, "execute", side_effect=self.fake_execute),
            patch.object(bazel_lint.bazel_lint_reports, "read_reports", side_effect=self.fake_read_reports),
            patch.object(bazel_lint, "build_tree_lock", return_value=contextlib.nullcontext()),
            patch.object(bazel_lint, "_run_process", side_effect=self.fake_process),
        ]
        for patcher in patches:
            patcher.start()
            self.addCleanup(patcher.stop)

    def fake_prepare(
        self, tree, config, *, prefix=None, graph_options=None, lint_configuration=None, lockfile_readonly=False
    ):
        self.prepare_calls.append(
            {
                "tree": tree,
                "config": config,
                "prefix": prefix,
                "graph_options": graph_options,
                "lint_configuration": lint_configuration,
                "lockfile_readonly": lockfile_readonly,
            }
        )
        prepared = tree / "configuration"
        prepared.mkdir(parents=True, exist_ok=True)
        rc = prepared / "aobus.bazelrc"
        if not rc.is_file():
            # Prior consumer and output selection lines persist until the
            # next report pass rewrites them.
            rc.write_text("build " + json.dumps("--config=" + config, ensure_ascii=False) + "\n", encoding="utf-8")
        return prepared

    def fake_execute(
        self,
        executable,
        tree,
        prepared,
        action,
        config,
        targets,
        *,
        jobs=2,
        remote_cache=None,
        isolate_rc=False,
        log=None,
    ):
        self.assertEqual((executable, action), (Path("bazel"), "build"))
        group_options = [option for option in targets if option.startswith(_OUTPUT_GROUP_OPTION)]
        if "--config=aobus_lint_scope" in targets:
            self.assertFalse(group_options)
            lines = (prepared / "aobus.bazelrc").read_text(encoding="utf-8").splitlines()
            group_options = [
                option
                for line in lines
                if line.startswith(_SCOPE_CONFIG_PREFIX)
                for option in shlex.split(line.removeprefix(_SCOPE_CONFIG_PREFIX))
            ]
        self.assertEqual(len(group_options), 1, group_options)
        self.assertTrue(group_options[0].startswith(_OUTPUT_GROUP_OPTION), group_options)
        self.execute_calls.append(
            {
                "executable": executable,
                "tree": tree,
                "prepared": prepared,
                "action": action,
                "config": config,
                "targets": list(targets),
                "jobs": jobs,
                "remote_cache": remote_cache,
                "isolate_rc": isolate_rc,
                "output_groups": tuple(group_options[0].removeprefix(_OUTPUT_GROUP_OPTION).split(",")),
                "consumers": decode_consumer_parameters(prepared),
            }
        )
        (event_file,) = [
            Path(option.split("=", 1)[1]) for option in targets if option.startswith("--build_event_json_file=")
        ]
        phase = event_file.name.removesuffix(".bep.json")
        destination = tree / "build.log" if log is None else log
        destination.write_bytes(f"{phase} stdout\n{phase} stderr\n".encode())
        return self.build_status

    def fake_read_reports(
        self,
        bep,
        owners,
        *,
        checker_owner,
        consumers="{}",
        profile="lint",
        output_groups=(_FULL_GROUP,),
        input_index=False,
    ):
        self.read_calls.append((bep, list(owners), tuple(output_groups), checker_owner))
        self.read_profiles.append(profile)
        self.read_input_indexes.append(input_index)
        build = self.execute_calls[-1]
        self.assertIn(f"--build_event_json_file={bep}", build["targets"])
        self.assertEqual(
            [option for option in build["targets"] if option.startswith(_INPUT_INDEX_PARAMETER)],
            [_INPUT_INDEX_PARAMETER + "on"] if input_index else [],
        )
        self.assertNotIn(_INPUT_INDEX_PARAMETER, (build["prepared"] / "aobus.bazelrc").read_text(encoding="utf-8"))
        self.assertEqual(json.loads(consumers), build["consumers"])
        self.assertCountEqual(output_groups, build["output_groups"])
        roots = [word for word in build["targets"] if word.startswith("//")]
        if checker_owner is not None:
            self.assertIn(_CHECKER_VERIFICATION, roots)
            roots[roots.index(_CHECKER_VERIFICATION)] = checker_owner
        self.assertCountEqual(owners, ["@@" + root for root in roots])
        inventory = self.pass_inventories.pop(0) if self.pass_inventories else self.inventories
        self.assertCountEqual([item.owner for item in inventory], owners)

        def materialized(report):
            group = bazel_lint_reports.main_output_group(
                report.identity.main, windows=report.identity.platform == "windows"
            )
            return (
                _FULL_GROUP in output_groups
                or (_SOURCES_GROUP in output_groups and report.identity.source == report.identity.main)
                or group in output_groups
            )

        # The index still describes the full owner when a pass materializes no TU reports.
        return tuple(
            replace(
                item,
                reports=tuple(report for report in item.reports if materialized(report)),
                _omitted_native_tu=any(
                    report.identity.source == report.identity.main and not materialized(report)
                    for report in item.reports
                ),
            )
            for item in inventory
        )

    def assert_report_groups(self, *passes):
        self.assertEqual(len(self.read_calls), len(passes))
        for (bep, _, groups, _), (name, expected) in zip(self.read_calls, passes, strict=True):
            self.assertEqual(bep.name, f"{name}.bep.json")
            self.assertCountEqual(groups, expected)

    def assert_input_index_passes(self, *expected):
        self.assertEqual(
            [
                bep.name.removesuffix(".bep.json")
                for (bep, _, _, _), enabled in zip(self.read_calls, self.read_input_indexes, strict=True)
                if enabled
            ],
            list(expected),
        )

    def fake_process(self, command, stdout, stderr):
        # Replace only the owned transport, not subprocess.run shared with the
        # standard library's lazy native platform probes.
        self.commands.append(list(command))
        action = bazel_action_of(command)
        self.assertEqual(command[0], "bazel")
        expression = bazel_expression_of(command)
        if action == "query" and "--output=xml" in command:
            xml = self.query_xml
            if expression.startswith('kind("rule", set(') and expression.endswith("))"):
                labels = shlex.split(expression.removeprefix('kind("rule", set(')[:-2])
                root = ET.fromstring(xml)
                for rule in root.findall("rule"):
                    if rule.attrib["name"] not in labels:
                        root.remove(rule)
                xml = ET.tostring(root, encoding="unicode")
            else:
                self.assertEqual(expression, 'kind("rule", //...)')
            stdout.write_text(xml, encoding="utf-8")
            stderr.write_text("query failure\n" if self.query_status else "", encoding="utf-8")
            return self.query_status
        if action == "cquery" and "--output=starlark" in command:
            self.assertTrue(expression.startswith("config(set(") and expression.endswith("), target)"), expression)
            labels = shlex.split(expression.removeprefix("config(set(").removesuffix("), target)"))
            rows = self.cquery_texts.pop(0) if self.cquery_texts else self.cquery_text
            self.assertCountEqual(labels, [row.split("|")[0].removeprefix("@@") for row in rows.splitlines()])
            stdout.write_text(rows, encoding="utf-8")
            stderr.write_text("cquery failure\n" if self.cquery_status else "", encoding="utf-8")
            return self.cquery_status
        raise AssertionError(f"unexpected Bazel query command: {command}")

    def lint_request(self, **options):
        return source_lint.LintRequest(path=str(self.tree), config="debug", jobs=2, **options)

    def touch(self, *names: str) -> None:
        """Create authored checkout files the scope fixtures select."""
        for name in names:
            path = self.checkout / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("// test input\n", encoding="utf-8")

    def report(self, owner, source, *, header=None, outcome="clean", log="", includes=()):
        configuration = "bazel-out/k8-dbg/bin"
        main = header or source
        identity = Identity(
            owner,
            configuration,
            source,
            main,
            (configuration + "/core/sample/_objs/sample/Sample.o",),
            "STRICT",
            "linux",
        )
        log_path = self.root / f"log-{self.log_sequence}.log"
        self.log_sequence += 1
        log_path.write_text(log, encoding="utf-8")
        return bazel_lint_reports.Report(
            identity,
            outcome,
            1 if outcome == "compiler_error" else 0,
            self.root / "report.json",
            log_path,
            tuple(includes),
        )

    def owner_inventory(self, owner, *reports, sources=None, candidate_inputs=None):
        configuration = "bazel-out/k8-dbg/bin"
        paths = (
            tuple(sources)
            if sources is not None
            else tuple(
                dict.fromkeys(path for report in reports for path in (report.identity.source, report.identity.main))
            )
        )
        return bazel_lint_reports.OwnerInventory(
            owner,
            configuration,
            "config-id",
            tuple(reports),
            paths,
            (),
            self.root / "execroot",
            candidate_inputs=candidate_inputs,
        )

    def checker_inventory(self):
        self.touch(_CHECKER_SOURCE, _CHECKER_SIBLING)
        self.query_xml = QUERY_XML.replace(
            "</query>",
            f'''<rule class="cc_binary" name="{_CHECKER_OWNER}">
              <list name="srcs">
                <label value="//tool/lint:check/UseEraseIfCheck.cpp"/>
                <label value="//tool/lint:AobusLintModule.cpp"/>
              </list>
              <list name="tags"><string value="aobus-lint-sdk-host"/></list>
            </rule>
            <rule class="lint_verification" name="{_CHECKER_VERIFICATION}">
              <list name="tags"><string value="aobus-lint-sdk-host"/></list>
            </rule></query>''',
        )
        owner = "@@" + _CHECKER_OWNER
        return self.owner_inventory(
            owner,
            self.report(owner, _CHECKER_SOURCE),
            self.report(
                owner,
                _CHECKER_SIBLING,
                outcome="warning",
                log=f"{_CHECKER_SIBLING}:1:1: warning: unselected checker finding [aobus-example]\n",
            ),
        )

    def assert_checker_report_binding(self, *ordinary_owners):
        (build,) = self.execute_calls
        self.assertCountEqual(
            [word for word in build["targets"] if word.startswith("//")], (*ordinary_owners, _CHECKER_VERIFICATION)
        )
        ((bep, owners, _, checker_owner),) = self.read_calls
        raw_owners = (*ordinary_owners, _CHECKER_OWNER)
        self.assertEqual(checker_owner, _CHECKER_OWNER)
        self.assertCountEqual(owners, ["@@" + owner for owner in raw_owners])
        receipt = json.loads((bep.parent / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertCountEqual(receipt["owners"], raw_owners)
        return receipt["selected"]


class PerFileProvenanceTest(_OrchestrationHarness, unittest.TestCase):
    def setUp(self):
        super().setUp()
        for module in (source_lint, source_analyzer, source_scope, git_files):
            self.enterContext(patch.object(module, "PROJECT_ROOT", self.checkout))
        self.enterContext(patch.object(build_dir, "platform_profile", return_value=build_dir.LINUX_PROFILE))
        self.enterContext(patch.object(git_files, "prettier_sources", return_value=[]))
        self.touch("frontend/macos-appkit/src/Other.cpp")

    def run_service(self, kind, scope, *, report_only=False, **options):
        request_type = source_lint.LintRequest if kind == "lint" else source_analyzer.AnalyzerRequest
        request = request_type(path=str(self.tree), tidy_check="aobus-example", report_only=report_only, **options)
        run = source_lint.run if kind == "lint" else source_analyzer.run
        with (
            contextlib.redirect_stdout(io.StringIO()) as output,
            contextlib.redirect_stderr(io.StringIO()) as diagnostics,
        ):
            status = run(scope, request)
        return status, output.getvalue(), diagnostics.getvalue()

    def inventory(self, kind, *, main="core/sample/src/Sample.cpp", owner="@@//core/sample:sample", **diagnostic):
        report = self.report(owner, main, **diagnostic)
        if kind == "analyzer":
            report = replace(report, identity=replace(report.identity, mode="ANALYZER"))
        return (self.owner_inventory(owner, report),)

    def test_explicit_linux_file_does_not_make_scanned_macos_directory_explicit(self):
        scope = source_scope.resolve(
            source_scope.Selection(paths=("core/sample/src/Sample.cpp", "frontend/macos-appkit/src"))
        )
        self.assertEqual(scope.explicit_files, ("core/sample/src/Sample.cpp",))
        scanned = set(scope.files) - set(scope.explicit_files)
        self.assertIn("frontend/macos-appkit/src/Foo.mm", scanned)
        self.cquery_text = "@@//frontend/macos-appkit:appkit|True\n@@//core/sample:sample|False\n"
        for kind in ("lint", "analyzer"):
            with self.subTest(kind=kind):
                self.inventories = self.inventory(kind)
                status, _output, diagnostics = self.run_service(kind, scope)
                self.assertEqual(status, 0, diagnostics)
                receipt = json.loads(
                    next((self.tree / kind).glob("run-*/run.receipt.json")).read_text(encoding="utf-8")
                )
                self.assertEqual(receipt["selected"], ["core/sample/src/Sample.cpp"])
                self.assertEqual(set(receipt["deferred"]), scanned)

    def system_media_test_files(self):
        files = (
            "app/systemmedia/test/linux/MprisArtUrlSessionTest.cpp",
            "app/systemmedia/test/linux/MprisTestSupport.cpp",
            "app/systemmedia/test/linux/MprisTestSupport.h",
        )
        self.touch(*files)
        self.query_xml = QUERY_XML.replace(
            "</query>",
            """<rule class="cc_library" name="//app/systemmedia:systemmedia_test_headers">
              <list name="hdrs"><label value="//app/systemmedia:test/linux/MprisTestSupport.h"/></list>
            </rule>
            <rule class="cc_test" name="//app/systemmedia:systemmedia_test.native">
              <list name="srcs">
                <label value="//app/systemmedia:test/linux/MprisArtUrlSessionTest.cpp"/>
                <label value="//app/systemmedia:test/linux/MprisTestSupport.cpp"/>
              </list>
              <list name="deps">
                <label value="//app/systemmedia:systemmedia_test_headers"/>
                <label value="//app/systemmedia:linux"/>
                <label value="//app/systemmedia:private_headers"/>
              </list>
            </rule></query>""",
        )
        return files

    def test_completion_defers_disabled_system_media_tests_and_foreign_files_but_keeps_native_findings(self):
        local = "core/sample/src/Sample.cpp"
        foreign = "frontend/macos-appkit/src/Foo.mm"
        media_files = self.system_media_test_files()
        self.cquery_text = (
            "@@//frontend/macos-appkit:appkit|True\n@@//core/sample:sample|False\n"
            "@@//app/systemmedia:systemmedia_test.native|True\n"
        )
        self.inventories = self.inventory(
            "lint", outcome="warning", log=f"{local}:1:1: warning: scoped finding [aobus-test]\n"
        )
        with (
            contextlib.redirect_stdout(io.StringIO()) as output,
            contextlib.redirect_stderr(io.StringIO()) as diagnostics,
        ):
            status = bazel_lint.run(
                self.lint_request(system_media="off"),
                SourceScope((local, foreign, *media_files)),
                lockfile_readonly=True,
            )
        self.assertEqual(status, 1, diagnostics.getvalue())
        self.assertIn("scoped finding", output.getvalue())
        self.assertIn("incompatible with --system-media off", diagnostics.getvalue())
        self.assertIn("incompatible with this platform", diagnostics.getvalue())
        self.assertTrue(self.prepare_calls[0]["lockfile_readonly"])
        self.assertIn("--//bazel:system_media_enabled=false", self.prepare_calls[0]["graph_options"])
        (receipt_path,) = (self.tree / "lint").glob("run-*/run.receipt.json")
        self.assertIn(str(receipt_path.parent), diagnostics.getvalue())
        receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], [local])
        self.assertCountEqual(receipt["deferred"], [foreign, *media_files])

    def test_system_media_off_defers_folder_but_not_an_explicit_configured_out_file(self):
        media_test, *_ = self.system_media_test_files()
        self.cquery_text = "@@//app/systemmedia:systemmedia_test.native|True\n"
        folder = "app/systemmedia/test/linux"
        for paths, expected in (((folder,), 0), ((media_test, folder), 2)):
            with self.subTest(paths=paths):
                scope = source_scope.resolve(source_scope.Selection(paths=paths))
                status, _output, diagnostics = self.run_service("lint", scope, system_media="off", report_only=True)
                self.assertEqual(status, expected, diagnostics)
                if expected:
                    self.assertIn(f"no native lint owner covers selected path(s): {media_test}", diagnostics)
        self.assertFalse(self.execute_calls)

    def test_system_media_off_keeps_compatible_adapter_and_does_not_defer_unowned_file(self):
        media_files = self.system_media_test_files()
        adapter = "app/systemmedia/src/linux/MprisBusSession.cpp"
        header = "app/systemmedia/src/linux/MprisBusSession.h"
        unowned = "app/systemmedia/test/linux/UnownedTest.cpp"
        self.touch(adapter, header, unowned)
        self.query_xml = self.query_xml.replace(
            "</query>",
            """<rule class="cc_library" name="//app/systemmedia:private_headers">
              <list name="hdrs"><label value="//app/systemmedia:src/linux/MprisBusSession.h"/></list>
            </rule>
            <rule class="cc_library" name="//app/systemmedia:linux">
              <list name="srcs"><label value="//app/systemmedia:src/linux/MprisBusSession.cpp"/></list>
              <list name="implementation_deps"><label value="//app/systemmedia:private_headers"/></list>
            </rule></query>""",
        )
        owner = "@@//app/systemmedia:linux"
        self.cquery_text = f"{owner}|False\n@@//app/systemmedia:systemmedia_test.native|True\n"
        self.inventories = (
            self.owner_inventory(owner, self.report(owner, adapter), self.report(owner, adapter, header=header)),
        )
        scope = source_scope.resolve(source_scope.Selection(paths=("app/systemmedia",)))
        status, _output, diagnostics = self.run_service("lint", scope, system_media="off")
        self.assertEqual(status, 2, diagnostics)
        self.assertIn(unowned, diagnostics)
        receipt = json.loads(next((self.tree / "lint").glob("run-*/run.receipt.json")).read_text(encoding="utf-8"))
        self.assertCountEqual(receipt["selected"], [adapter, header, unowned])
        self.assertCountEqual(receipt["deferred"], media_files)

    def gtk_scope(self):
        gtk_test = "frontend/linux-gtk/test/list/ListTest.cpp"
        bus_support = "frontend/linux-gtk/test/GtkSessionBusTestSupport.cpp"
        self.touch(gtk_test, bus_support)
        self.query_xml = """<query version="2">
          <rule class="cc_test" name="//frontend/linux-gtk:gtk_test.native">
            <list name="srcs"><label value="//frontend/linux-gtk:test/list/ListTest.cpp"/></list>
          </rule>
          <rule class="cc_library" name="//frontend/linux-gtk:gtk_session_bus_test_support">
            <list name="srcs"><label value="//frontend/linux-gtk:test/GtkSessionBusTestSupport.cpp"/></list>
          </rule>
        </query>"""
        self.cquery_text = (
            "@@//frontend/linux-gtk:gtk_test.native|True\n@@//frontend/linux-gtk:gtk_session_bus_test_support|False\n"
        )
        self.inventories = self.inventory(
            "lint",
            main=bus_support,
            owner="@@//frontend/linux-gtk:gtk_session_bus_test_support",
            outcome="warning",
            log=f"{bus_support}:3:1: warning: GTK support finding [aobus-example]\n",
        )
        return gtk_test, bus_support

    def test_gtk_off_folder_defers_configured_out_tests_and_keeps_compatible_support(self):
        gtk_test, bus_support = self.gtk_scope()
        scope = source_scope.resolve(source_scope.Selection(paths=("frontend/linux-gtk/test",)))
        status, output, diagnostics = self.run_service("lint", scope, gtk="off")
        self.assertEqual(status, 1, diagnostics)
        self.assertIn(gtk_test, diagnostics)
        self.assertIn(f"{Path(bus_support)}:3:1: warning: GTK support finding", output)

    def test_gtk_off_folder_without_compatible_sources_needs_no_report_build(self):
        gtk_test, _bus_support = self.gtk_scope()
        self.cquery_text = "@@//frontend/linux-gtk:gtk_test.native|True\n"
        scope = source_scope.resolve(source_scope.Selection(paths=("frontend/linux-gtk/test/list",)))
        status, _output, diagnostics = self.run_service("lint", scope, gtk="off")
        self.assertEqual(status, 0, diagnostics)
        self.assertIn(gtk_test, diagnostics)
        self.assertFalse(self.execute_calls)

    def test_gtk_off_still_fails_for_an_explicit_configured_out_test(self):
        gtk_test, _bus_support = self.gtk_scope()
        scope = source_scope.resolve(source_scope.Selection(paths=(gtk_test, "frontend/linux-gtk/test")))
        status, _output, diagnostics = self.run_service("lint", scope, gtk="off", report_only=True)
        self.assertEqual(status, 2, diagnostics)
        self.assertIn(gtk_test, diagnostics)

    def test_gtk_off_does_not_defer_an_unowned_file_just_because_it_is_gtk(self):
        self.gtk_scope()
        unowned = "frontend/linux-gtk/test/UnownedTest.cpp"
        self.touch(unowned)
        scope = source_scope.resolve(source_scope.Selection(paths=("frontend/linux-gtk/test",)))
        status, _output, diagnostics = self.run_service("lint", scope, gtk="off")
        self.assertEqual(status, 2, diagnostics)
        self.assertIn(unowned, diagnostics)

    def test_gtk_off_keeps_coverage_required_when_a_possible_owner_is_compatible(self):
        gtk_test, _ = self.gtk_scope()
        # Query unions the srcs branches, but the configured support target
        # only produced a report for its own source in this configuration.
        self.query_xml = self.query_xml.replace(
            '<label value="//frontend/linux-gtk:test/GtkSessionBusTestSupport.cpp"/>',
            '<label value="//frontend/linux-gtk:test/GtkSessionBusTestSupport.cpp"/>'
            '<label value="//frontend/linux-gtk:test/list/ListTest.cpp"/>',
        )
        scope = source_scope.resolve(source_scope.Selection(paths=("frontend/linux-gtk/test",)))
        status, _output, diagnostics = self.run_service("lint", scope, gtk="off")
        self.assertEqual(status, 2, diagnostics)
        self.assertIn(gtk_test, diagnostics)

    def test_windows_inventory_case_alias_retains_explicit_membership(self):
        canonical = "frontend/macos-appkit/src/Foo.h"
        alias = canonical.upper()
        owner = "@@//frontend/macos-appkit:appkit"
        report = self.report(owner, "frontend/macos-appkit/src/Other.cpp")
        report = replace(report, identity=replace(report.identity, platform="windows"))
        inventory = self.owner_inventory(owner, report, sources=(report.identity.source, canonical))
        inventory = replace(inventory, uncovered=(bazel_lint_reports.Uncovered(canonical, "no companion"),))
        with (
            patch.object(bazel_lint, "os", SimpleNamespace(name="nt")),
            patch.object(bazel_lint, "_platform_incompatible", return_value=True),
        ):
            selected = bazel_lint._match_paths({alias}, (inventory,))
            self.assertEqual(selected, {canonical})
            self.assertEqual(
                bazel_lint._deferred_paths(tuple(selected), (inventory,), allow=True, explicit_files=(alias,)), set()
            )
            self.assertEqual(bazel_lint._deferred_paths(tuple(selected), (inventory,), allow=True), {canonical})

    def test_early_unowned_explicit_file_survives_later_deferred_or_unreported_files(self):
        explicit = "frontend/macos-appkit/src/Unmapped.mm"
        scope = SourceScope((explicit, "frontend/macos-appkit/src/Foo.mm"), (explicit,))
        for kind in ("lint", "analyzer"):
            for later in ("incompatible-owner", "unreported-main"):
                self.cquery_text = "@@//frontend/macos-appkit:appkit|" + (
                    "True\n" if later == "incompatible-owner" else "False\n"
                )
                self.inventories = self.inventory(
                    kind, main="frontend/macos-appkit/src/Other.cpp", owner="@@//frontend/macos-appkit:appkit"
                )
                for advisory in (False, True):
                    with self.subTest(kind=kind, later=later, advisory=advisory):
                        status, _output, diagnostics = self.run_service(kind, scope, report_only=advisory)
                        self.assertEqual(status, 2, diagnostics)
                        self.assertIn(explicit, diagnostics)

    def test_explicit_foreign_main_missing_from_compatible_inventory_is_not_deferred(self):
        explicit = "frontend/macos-appkit/src/Foo.mm"
        scope = SourceScope((explicit,), (explicit,))
        self.cquery_text = "@@//frontend/macos-appkit:appkit|False\n"
        for kind in ("lint", "analyzer"):
            self.inventories = self.inventory(
                kind, main="frontend/macos-appkit/src/Other.cpp", owner="@@//frontend/macos-appkit:appkit"
            )
            for advisory in (False, True):
                with self.subTest(kind=kind, advisory=advisory):
                    status, _output, diagnostics = self.run_service(kind, scope, report_only=advisory)
                    self.assertEqual(status, 2, diagnostics)
                    self.assertIn(explicit, diagnostics)


def explicit_scope(*files: str) -> SourceScope:
    return SourceScope(files, files)


class RunOrchestrationTest(_OrchestrationHarness, unittest.TestCase):
    def run_quiet(self, scope, **options):
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            return bazel_lint.run(self.lint_request(**options), scope)

    def test_report_only_suppresses_findings_but_not_compiler_or_missing_context_failures(self):
        owner = "@@//core/sample:sample"
        for advisory in (False, True):
            for outcome, expected in (("clean", 0), ("warning", 0 if advisory else 1), ("compiler_error", 2)):
                with self.subTest(advisory=advisory, outcome=outcome):
                    report = self.report(
                        owner,
                        "core/sample/src/Sample.cpp",
                        outcome=outcome,
                        log="core/sample/src/Sample.cpp:1:1: warning: finding [aobus-example]\n"
                        if outcome == "warning"
                        else "",
                    )
                    self.inventories = (self.owner_inventory(owner, report),)
                    self.assertEqual(
                        self.run_quiet(explicit_scope("core/sample/src/Sample.cpp"), report_only=advisory),
                        expected,
                    )
        self.inventories = (
            self.owner_inventory(
                owner, self.report(owner, "core/sample/src/Sample.cpp", header="core/sample/include/ao/sample/Sample.h")
            ),
        )
        self.assertEqual(self.run_quiet(SourceScope(), owner_targets=("//core/sample:sample",), report_only=True), 2)

    def test_stale_findings_do_not_mask_explicit_missing_compile_context(self):
        owner = "@@//core/sample:sample"
        source = self.checkout / "core/sample/src/Sample.cpp"
        source.write_text("// NOLINT(misc-multiple-inheritance)\nint value;\n", encoding="utf-8")
        self.inventories = (self.owner_inventory(owner, self.report(owner, "core/sample/src/Sample.cpp")),)
        for advisory in (False, True):
            with self.subTest(advisory=advisory):
                self.assertEqual(
                    self.run_quiet(
                        explicit_scope("core/sample/src/Sample.cpp", "frontend/macos-appkit/src/Unmapped.mm"),
                        report_only=advisory,
                    ),
                    2,
                )

    def test_named_checker_bypasses_the_unrelated_stale_suppression_audit(self):
        owner = "@@//core/sample:sample"
        self.inventories = (self.owner_inventory(owner, self.report(owner, "core/sample/src/Sample.cpp")),)
        with patch.object(
            bazel_lint,
            "find_stale_nolint_suppressions",
            side_effect=AssertionError("named check must not audit unrelated suppressions"),
        ):
            self.assertEqual(
                self.run_quiet(explicit_scope("core/sample/src/Sample.cpp"), tidy_check="aobus-example"),
                0,
            )

    def test_default_lint_leaves_previous_custom_configuration_unselected(self):
        owner = "@@//core/sample:sample"
        self.inventories = (self.owner_inventory(owner, self.report(owner, "core/sample/src/Sample.cpp")),)
        scope = explicit_scope("core/sample/src/Sample.cpp")
        configuration = self.tree / "configuration" / "lint.json"
        for option, value, key, expected in (
            ("tidy_check", "aobus-example", "check", "aobus-example"),
            ("header_filter", "sample", "header_filter", "sample"),
            ("tidy_args", ("--quiet",), "clang_tidy_args", ["--quiet"]),
        ):
            with self.subTest(option=option):
                self.assertEqual(self.run_quiet(scope, **{option: value}), 0)
                self.assertEqual(self.prepare_calls[-1]["lint_configuration"], configuration)
                custom = configuration.read_bytes()
                self.assertEqual(json.loads(custom)[key], expected)

                self.assertEqual(self.run_quiet(scope), 0)
                self.assertIsNone(self.prepare_calls[-1]["lint_configuration"])
                self.assertEqual(configuration.read_bytes(), custom)

    def test_advisory_stale_findings_do_not_bypass_native_admission(self):
        source = self.checkout / "core/sample/src/Sample.cpp"
        source.write_text("// NOLINT(misc-multiple-inheritance)\nint value;\n", encoding="utf-8")
        with patch.object(
            bazel_lint.bazel_workspace, "prepare_workspace", side_effect=native.BazelWorkspaceError("missing ready SDK")
        ) as prepare:
            self.assertEqual(self.run_quiet(explicit_scope("core/sample/src/Sample.cpp"), report_only=True), 2)
        prepare.assert_called_once()

    def test_lint_queries_use_the_prepared_state_root_and_windows_shell_without_ambient_overrides(self):
        owner = "@@//core/sample:sample"
        self.inventories = (self.owner_inventory(owner, self.report(owner, "core/sample/src/Sample.cpp")),)
        ambient = self.root / "ambient.bazelrc"
        ambient.write_text("build --aspects_parameters=aobus_lint_consumers=ambient\n", encoding="utf-8")
        child = (
            "import json,os; print(json.dumps({k: v for k, v in os.environ.items() "
            "if k.upper() in {'BAZELRC', 'BAZEL_SH', 'AOBUS_STATE_ROOT', 'AOBUS_BAZEL_LINT_CONFIGURATION'}}))"
        )
        shell = self.root / "Git for Windows/usr/bin/bash.exe"
        environment = {
            key: value for key, value in os.environ.items() if key.upper() not in {"BAZEL_SH", "AOBUS_STATE_ROOT"}
        }
        environment.update(
            BAZELRC=str(ambient), AOBUS_BAZEL_LINT_CONFIGURATION="lint-selection", LOCALAPPDATA=str(self.root)
        )
        with (
            patch.dict(os.environ, environment, clear=True),
            patch.object(native, "native_platform", return_value="windows"),
            patch.object(bazel_lint.bazel_workspace, "_git_bash", return_value=shell),
        ):
            self.assertEqual(self.run_quiet(explicit_scope("core/sample/src/Sample.cpp")), 0)
            stdout, stderr = self.root / "child.env.json", self.root / "child.stderr"
            self.assertEqual(self.real_run_process([sys.executable, "-c", child], stdout, stderr), 0)
        self.assertEqual(
            json.loads(stdout.read_text(encoding="utf-8")),
            {"AOBUS_STATE_ROOT": str(self.root / "Aobus"), "BAZEL_SH": str(shell)},
        )
        for command in self.commands:
            self.assertEqual(command[1:4], ["--nosystem_rc", "--nohome_rc", "--noworkspace_rc"])
            self.assertEqual(
                [argument for argument in command if argument.startswith("--bazelrc=")],
                [
                    f"--bazelrc={native.PROJECT_ROOT / '.bazelrc'}",
                    f"--bazelrc={self.tree / 'configuration' / 'aobus.bazelrc'}",
                ],
            )
        self.assertTrue(self.execute_calls)
        self.assertTrue(all(call["isolate_rc"] for call in self.execute_calls))

    def test_scoped_lint_forwards_explicit_feature_selections_to_the_prepared_workspace(self):
        owner = "@@//core/sample:sample"
        self.cquery_text = "@@//core/sample:sample|False\n"
        self.inventories = (self.owner_inventory(owner, self.report(owner, "core/sample/src/Sample.cpp")),)
        # A fixed Linux profile keeps the cross-host assertion deterministic.
        linux = argparse.Namespace(name="linux")
        with patch.object(bazel_lint.bazel_workflows.build_dir, "platform_profile", return_value=linux):
            status = self.run_quiet(explicit_scope("core/sample/src/Sample.cpp"), compiler="clang", gtk="off")
        self.assertEqual(status, 0)
        self.assertFalse(self.prepare_calls[0]["lockfile_readonly"])
        self.assertEqual(
            self.prepare_calls[0]["graph_options"],
            ("--//bazel:gtk_enabled=false", "--compiler=clang"),
        )

    def test_target_only_selects_source_and_paired_header_reports(self):
        owner = "@@//core/sample:sample"
        source = self.report(owner, "core/sample/src/Sample.cpp")
        header = self.report(
            owner,
            "core/sample/src/Sample.cpp",
            header="core/sample/include/ao/sample/Sample.h",
            outcome="warning",
            log="core/sample/include/ao/sample/Sample.h:1:1: warning: header [aobus-example]\n",
        )
        self.inventories = (self.owner_inventory(owner, source, header),)
        self.assertEqual(self.run_quiet(SourceScope(), owner_targets=("//core/sample:sample",)), 1)
        self.assert_report_groups(("build", {_FULL_GROUP}))
        receipt = json.loads((self.tree / "lint").glob("run-*/run.receipt.json").__next__().read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], ["core/sample/include/ao/sample/Sample.h", "core/sample/src/Sample.cpp"])

    def test_explicit_owner_query_is_bounded_and_uses_native_inventory_for_grouped_sources(self):
        self.query_xml = """<query><rule class="cc_library" name="//core/sample:sample">
        <list name="srcs"><label value="//core/sample:group"/></list></rule></query>"""
        owner = "@@//core/sample:sample"
        self.inventories = (self.owner_inventory(owner, self.report(owner, "core/sample/src/Grouped.cpp")),)
        self.assertEqual(self.run_quiet(SourceScope(), owner_targets=("//core/sample:sample",)), 0)
        query = next(command for command in self.commands if bazel_action_of(command) == "query")
        self.assertEqual(bazel_expression_of(query), 'kind("rule", set("//core/sample:sample"))')
        receipt = json.loads((self.tree / "lint").glob("run-*/run.receipt.json").__next__().read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], ["core/sample/src/Grouped.cpp"])

    def test_scoped_source_requests_its_encoded_main_without_siblings_or_donors(self):
        owner = "@@//core/sample:sample"
        main = "core/sample-extra/src/Selected_Name.cpp"
        self.touch(main)
        self.query_xml = QUERY_XML.replace("//core/sample:src/Sample.cpp", "//core/sample-extra:src/Selected_Name.cpp")
        selected = self.report(owner, main)
        sibling = self.report(owner, "core/sample/src/Grouped.cpp")
        self.inventories = (self.owner_inventory(owner, selected, sibling),)

        self.assertEqual(self.run_quiet(explicit_scope(main)), 0)
        self.assert_report_groups(
            ("build", {_INDEX_GROUP, "aobus_lint_main_core_ssample_hextra_ssrc_sSelected__Name_dcpp"})
        )

    def test_mixed_file_scope_builds_checker_verification_without_widening_reports(self):
        ordinary_owner = "//core/sample:sample"
        ordinary_source = "core/sample/src/Sample.cpp"
        checker = self.checker_inventory()
        self.cquery_text += f"{checker.owner}|False\n"
        self.inventories = (
            self.owner_inventory(
                "@@" + ordinary_owner,
                self.report("@@" + ordinary_owner, ordinary_source),
                self.report("@@" + ordinary_owner, "core/sample/src/Grouped.cpp"),
            ),
            checker,
        )

        self.assertEqual(self.run_quiet(explicit_scope(_CHECKER_SOURCE, ordinary_source)), 0)
        self.assert_report_groups(
            (
                "build",
                {
                    _INDEX_GROUP,
                    "aobus_lint_main_core_ssample_ssrc_sSample_dcpp",
                    "aobus_lint_main_tool_slint_scheck_sUseEraseIfCheck_dcpp",
                },
            )
        )
        self.assertCountEqual(self.assert_checker_report_binding(ordinary_owner), [ordinary_source, _CHECKER_SOURCE])

    def test_explicit_checker_owner_uses_verification_with_all_its_reports(self):
        checker = self.checker_inventory()
        self.cquery_text = f"{checker.owner}|False\n"
        self.inventories = (checker,)

        self.assertEqual(self.run_quiet(SourceScope(), owner_targets=(_CHECKER_OWNER,)), 1)
        self.assert_report_groups(("build", {_FULL_GROUP}))
        self.assert_input_index_passes()
        self.assertCountEqual(self.assert_checker_report_binding(), [_CHECKER_SOURCE, _CHECKER_SIBLING])

    def test_windows_case_alias_materializes_and_gates_the_canonical_main(self):
        owner = "@@//core/sample:sample"
        canonical = "core/sample/src/Sample.cpp"
        alias = "core/sample/src/SAMPLE.CPP"
        self.touch(alias)
        report = self.report(
            owner, canonical, outcome="warning", log=f"{canonical}:1:1: warning: finding [aobus-example]\n"
        )
        report = replace(report, identity=replace(report.identity, platform="windows"))
        self.inventories = (self.owner_inventory(owner, report),)
        with patch.object(bazel_lint, "os", SimpleNamespace(name="nt")):
            self.assertEqual(self.run_quiet(explicit_scope(alias), owner_targets=("//core/sample:sample",)), 1)
        self.assert_report_groups(("build", {_INDEX_GROUP, "aobus_lint_main_core_ssample_ssrc_ssample_dcpp"}))
        receipt = json.loads(next((self.tree / "lint").glob("run-*/run.receipt.json")).read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], [canonical])

    def test_explicit_owner_header_scope_uses_the_index_to_admit_the_companion_tu(self):
        owner = "@@//core/sample:sample"
        source = self.report(
            owner,
            "core/sample/src/Sample.cpp",
            outcome="warning",
            log="core/sample/src/Sample.cpp:1:1: warning: source [aobus-example]\n",
        )
        header = self.report(owner, "core/sample/src/Sample.cpp", header="core/sample/include/ao/sample/Sample.h")
        self.inventories = (self.owner_inventory(owner, source, header),)
        self.assertEqual(
            self.run_quiet(
                explicit_scope("core/sample/include/ao/sample/Sample.h"), owner_targets=("//core/sample:sample",)
            ),
            0,
        )
        self.assert_report_groups(
            ("build", {_INDEX_GROUP, "aobus_lint_main_core_ssample_sinclude_sao_ssample_sSample_dh"})
        )
        receipt = json.loads((self.tree / "lint").glob("run-*/run.receipt.json").__next__().read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], ["core/sample/include/ao/sample/Sample.h"])

    def test_discovered_owner_labels_with_punctuation_are_quoted_in_queries(self):
        self.query_xml = (
            '<query><rule class="cc_library" name="//core/odd:odd@rule">'
            '<list name="srcs"><label value="//core/odd:src/Source=File.cpp"/></list></rule></query>'
        )
        self.touch("core/odd/src/Source=File.cpp")
        odd = "@@//core/odd:odd@rule"
        self.cquery_text = odd + "|False\n"
        self.inventories = (self.owner_inventory(odd, self.report(odd, "core/odd/src/Source=File.cpp")),)
        self.assertEqual(
            self.run_quiet(explicit_scope("core/odd/src/Source=File.cpp")),
            0,
        )
        cquery = next(command for command in self.commands if bazel_action_of(command) == "cquery")
        self.assertEqual(bazel_expression_of(cquery), 'config(set("//core/odd:odd@rule"), target)')
        self.assertIn("//core/odd:odd@rule", self.execute_calls[0]["targets"])
        self.assert_report_groups(("build", {_FULL_GROUP}))

    def test_all_explicit_owners_incompatible_fails_without_a_report_build(self):
        self.cquery_text = "@@//frontend/macos-appkit:appkit|True\n"
        self.assertEqual(
            self.run_quiet(SourceScope(), owner_targets=("//frontend/macos-appkit:appkit",)),
            2,
        )
        self.assertFalse(self.execute_calls)

    def test_file_scope_cannot_hide_an_empty_explicit_owner_beside_a_covering_owner(self):
        owner = "@@//core/sample:sample"
        empty = "@@//core/sample:header_only"
        self.cquery_text = owner + "|False\n" + empty + "|False\n"
        self.inventories = (
            self.owner_inventory(owner, self.report(owner, "core/sample/src/Sample.cpp")),
            self.owner_inventory(empty),
        )
        self.assertEqual(
            self.run_quiet(
                explicit_scope("core/sample/src/Sample.cpp"),
                owner_targets=("//core/sample:sample", "//core/sample:header_only"),
            ),
            2,
        )

    def test_batch_platform_incompatible_source_omitted_from_actual_configured_srcs_is_deferred(self):
        owner = "@@//core/utility:utility"
        self.cquery_text = f"{owner}|False\n"
        self.inventories = (self.owner_inventory(owner, self.report(owner, "core/utility/src/AtomicFilePosix.cpp")),)
        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(
                self.run_quiet(SourceScope(("core/utility/src/AtomicFileWindows.cpp",))),
                0,
            )
        self.assertEqual(self.read_calls[0][1], [owner])
        self.assert_report_groups(
            ("build", {_INDEX_GROUP, "aobus_lint_main_core_sutility_ssrc_sAtomicFileWindows_dcpp"})
        )
        receipt = json.loads((self.tree / "lint").glob("run-*/run.receipt.json").__next__().read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], [])
        self.assertEqual(receipt["deferred"], ["core/utility/src/AtomicFileWindows.cpp"])
        self.assertEqual(receipt["input_pruned"], [])

    def _excluded_foreign_inputs_fixture(self):
        self.query_xml = CONSUMER_XML
        util = "@@//core/util:util"
        i18n = "@@//app/i18n:i18n"
        compiler = "@@//tool/catalog:compiler"
        unit = "@@//test/unit:unit"
        direct = "core/util/src/Clock.cpp"
        self.cquery_texts = [f"{util}|False\n{i18n}|False\n", f"{compiler}|False\n{unit}|True\n"]
        clock = self.report(util, direct, outcome="warning", log=f"{direct}:1:1: warning: selected [aobus-example]\n")
        catalog = self.report(i18n, "app/i18n/Catalog.cpp")
        main = self.report(compiler, "tool/catalog/Main.cpp")
        # Loading sees both paths and the held owners; the configured inputs exclude them.
        primary = (
            self.owner_inventory(util, clock, candidate_inputs=frozenset({clock.identity.source})),
            self.owner_inventory(i18n, catalog, candidate_inputs=frozenset({catalog.identity.source})),
        )
        held = (self.owner_inventory(compiler, main, candidate_inputs=frozenset({main.identity.source})),)
        direct_groups = {
            _INDEX_GROUP,
            "aobus_lint_main_core_sutil_ssrc_sClock_dcpp",
            "aobus_lint_main_core_sutil_sinclude_sao_sutil_sSpan_dh",
            "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef",
        }
        return SourceScope((direct, SPAN, INVENTORY)), primary, held, direct_groups

    def test_default_pruning_uses_held_indexes_to_skip_absent_foreign_headers_and_fragments(self):
        scope, primary, held, direct_groups = self._excluded_foreign_inputs_fixture()
        self.pass_inventories = [primary, held]

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(scope), 1)

        self.assert_report_groups(("build", direct_groups), ("platform-inputs", {_INDEX_GROUP}))
        self.assert_input_index_passes("build", "platform-inputs")
        run_dir = self.read_calls[0][0].parent
        probe = json.loads((run_dir / "cquery-platform-inputs.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(probe["incompatible"], ["//test/unit:unit"])
        self.assertEqual(self.read_calls[1][1], [held[0].owner])
        receipt = json.loads((run_dir / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], ["core/util/src/Clock.cpp"])
        self.assertCountEqual(receipt["deferred"], [SPAN, INVENTORY])
        self.assertEqual(receipt["input_pruned"], sorted((SPAN, INVENTORY)))

    def test_deferred_foreign_path_records_pruned_held_owner_after_primary_search(self):
        self.query_xml = CONSUMER_XML.replace(
            '<label value="//app/i18n:Catalog.cpp"/>',
            '<label value="//app/i18n:Catalog.cpp"/><label value="//app/i18n:Sibling.cpp"/>',
        )
        nearest = "@@//app/i18n:i18n"
        held = "@@//tool/catalog:compiler"
        direct = "app/i18n/Catalog.cpp"
        sibling = "app/i18n/Sibling.cpp"
        donor = "tool/catalog/Main.cpp"
        self.touch(sibling)
        self.cquery_texts = [f"{nearest}|False\n", f"{held}|False\n"]
        selected = self.report(
            nearest, direct, outcome="warning", log=f"{direct}:1:1: warning: selected [aobus-example]\n"
        )
        primary = self.owner_inventory(
            nearest, selected, self.report(nearest, sibling), candidate_inputs=frozenset({direct, sibling, INVENTORY})
        )
        excluded = self.owner_inventory(held, self.report(held, donor), candidate_inputs=frozenset({donor}))
        self.pass_inventories = [(primary,), (primary,), (excluded,)]

        with patch.object(bazel_lint, "_platform_incompatible", side_effect=lambda path: path == INVENTORY):
            self.assertEqual(self.run_quiet(SourceScope((direct, INVENTORY))), 1)

        groups = {
            _INDEX_GROUP,
            "aobus_lint_main_app_si18n_sCatalog_dcpp",
            "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef",
        }
        self.assert_report_groups(
            ("build", groups), ("discovery", groups | {_SOURCES_GROUP}), ("platform-inputs", {_INDEX_GROUP})
        )
        self.assertEqual([call[1] for call in self.read_calls], [[nearest], [nearest], [held]])
        self.assert_input_index_passes("build", "discovery", "platform-inputs")
        receipt = json.loads((self.read_calls[0][0].parent / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], [direct])
        self.assertEqual(receipt["deferred"], [INVENTORY])
        self.assertEqual(receipt["input_pruned"], [INVENTORY])

    def test_opt_out_runs_donor_discovery_without_querying_input_indexes(self):
        scope, primary, held, direct_groups = self._excluded_foreign_inputs_fixture()
        self.pass_inventories = [primary, primary + held]

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(scope, prune_lint_inputs=False), 1)

        discovery_groups = direct_groups | {_SOURCES_GROUP}
        self.assert_report_groups(("build", discovery_groups), ("consumer-owners", discovery_groups))
        self.assert_input_index_passes()
        run_dir = self.read_calls[0][0].parent
        self.assertFalse((run_dir / "cquery-platform-inputs.receipt.json").exists())
        receipt = json.loads((run_dir / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], ["core/util/src/Clock.cpp"])
        self.assertCountEqual(receipt["deferred"], [SPAN, INVENTORY])
        self.assertEqual(receipt["input_pruned"], [])

    def test_mixed_paths_prune_only_owners_with_complete_absence_evidence(self):
        self.query_xml = CONSUMER_XML.replace(
            "</query>",
            '<rule class="cc_test" name="//test/other:unit">'
            '<list name="srcs"><label value="//test/other:Other.cpp"/></list>'
            '<list name="deps"><label value="//core/util:util"/></list>'
            "</rule></query>",
        )
        util = "@@//core/util:util"
        i18n = "@@//app/i18n:i18n"
        compiler = "@@//tool/catalog:compiler"
        other = "@@//test/other:unit"
        unit = "@@//test/unit:unit"
        direct = "app/i18n/Catalog.cpp"
        donor = "test/unit/SpanTest.cpp"
        span_source = self.report(unit, donor, includes=(SPAN,))
        span_header = self.report(
            unit, donor, header=SPAN, outcome="warning", log=f"{SPAN}:1:1: warning: held donor [aobus-example]\n"
        )

        def owner_excluding(owner, path):
            return self.owner_inventory(owner, self.report(owner, path), candidate_inputs=frozenset({path}))

        clock = "core/util/src/Clock.cpp"
        configured = {
            util: self.owner_inventory(util, self.report(util, clock), candidate_inputs=frozenset({clock, SPAN})),
            i18n: owner_excluding(i18n, direct),
            compiler: owner_excluding(compiler, "tool/catalog/Main.cpp"),
            other: owner_excluding(other, "test/other/Other.cpp"),
            unit: self.owner_inventory(unit, span_source),
        }

        primary = (configured[util], configured[i18n])
        self.cquery_texts = [f"{util}|False\n{i18n}|False\n", f"{compiler}|False\n{other}|False\n{unit}|False\n"]
        self.pass_inventories = [
            primary,
            (configured[util],),
            (configured[compiler], configured[other], configured[unit]),
            (configured[unit],),
            (*primary, self.owner_inventory(unit, span_source, span_header)),
        ]

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(SourceScope((direct, SPAN, INVENTORY))), 1)

        direct_groups = {
            _INDEX_GROUP,
            "aobus_lint_main_app_si18n_sCatalog_dcpp",
            "aobus_lint_main_core_sutil_sinclude_sao_sutil_sSpan_dh",
            "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef",
        }
        self.assert_report_groups(
            ("build", direct_groups),
            ("discovery", direct_groups | {_SOURCES_GROUP}),
            ("platform-inputs", {_INDEX_GROUP}),
            ("consumer-owners", direct_groups | {_SOURCES_GROUP}),
            ("consumers", direct_groups),
        )
        self.assertEqual(self.read_calls[1][1], [util])
        self.assertCountEqual(self.read_calls[2][1], [compiler, other, unit])
        self.assertEqual(self.read_calls[3][1], [unit])
        self.assert_input_index_passes("build", "discovery", "platform-inputs", "consumer-owners")
        self.assertEqual(self.execute_calls[-1]["consumers"], {unit: [[donor, SPAN]]})
        run_dir = self.read_calls[0][0].parent
        receipt = json.loads((run_dir / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], [direct, SPAN])
        self.assertEqual(receipt["deferred"], [INVENTORY])
        self.assertEqual(receipt["input_pruned"], [INVENTORY])

    def _check_cross_path_donor_widening(self, *, primary_may_include_foreign):
        portable = "tool/catalog/config/Options.h"
        self.touch(portable)
        self.query_xml = CONSUMER_XML.replace(
            '<list name="deps"><label value="//app/include:i18n"/></list>',
            '<list name="deps"><label value="//app/include:i18n"/></list>'
            '<list name="additional_compiler_inputs"><label value="//tool/catalog:config/Options.h"/></list>',
        ).replace(
            '<list name="srcs"><label value="//tool/catalog:Main.cpp"/></list>',
            '<list name="srcs"><label value="//tool/catalog:config/Main.cpp"/></list>'
            '<list name="additional_compiler_inputs"><label value="//tool/catalog:config"/></list>',
        )
        nearest = "@@//app/i18n:i18n"
        held = "@@//tool/catalog:compiler"
        weaker = "app/i18n/Catalog.cpp"
        stronger = "tool/catalog/config/Main.cpp"
        self.assertLess(consumer_rank(portable, held, stronger), consumer_rank(portable, nearest, weaker))
        self.cquery_texts = [f"{nearest}|False\n", f"{held}|False\n"]
        weak = self.report(nearest, weaker, includes=(portable,))
        strong = self.report(held, stronger, includes=(portable,))
        warning = self.report(
            held,
            stronger,
            header=portable,
            outcome="warning",
            log=f"{portable}:1:1: warning: stronger donor [aobus-example]\n",
        )
        candidates = {weaker, portable}
        if primary_may_include_foreign:
            candidates.add(INVENTORY)
        primary = self.owner_inventory(nearest, weak, candidate_inputs=frozenset(candidates))
        held_owner = self.owner_inventory(held, strong, candidate_inputs=frozenset({stronger, portable}))
        self.pass_inventories = [(primary,), (primary,), (held_owner,)]
        direct = {
            _INDEX_GROUP,
            "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef",
            "aobus_lint_main_tool_scatalog_sconfig_sOptions_dh",
        }
        passes = [("build", direct), ("discovery", direct | {_SOURCES_GROUP}), ("platform-inputs", {_INDEX_GROUP})]
        owners = [[nearest], [nearest], [held]]
        indexed = ["build", "discovery", "platform-inputs"]
        if primary_may_include_foreign:
            self.pass_inventories += [(held_owner,), (primary, self.owner_inventory(held, strong, warning))]
            passes.append(("consumer-owners", direct | {_SOURCES_GROUP}))
            owners += [[held], [nearest, held]]
            indexed.append("consumer-owners")
            expected_consumer = {held: [[stronger, portable]]}
        else:
            clean = self.report(nearest, weaker, header=portable)
            self.pass_inventories.append((self.owner_inventory(nearest, weak, clean),))
            owners.append([nearest])
            expected_consumer = {nearest: [[weaker, portable]]}
        passes.append(("consumers", direct))

        with patch.object(bazel_lint, "_platform_incompatible", side_effect=lambda path: path == INVENTORY):
            status = self.run_quiet(SourceScope((INVENTORY, portable)), prune_lint_inputs=True)

        self.assertEqual(status, 1 if primary_may_include_foreign else 0)
        self.assert_report_groups(*passes)
        self.assertEqual([call[1] for call in self.read_calls], owners)
        self.assert_input_index_passes(*indexed)
        self.assertEqual(self.execute_calls[-1]["consumers"], expected_consumer)
        receipt = json.loads((self.read_calls[0][0].parent / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["deferred"], [INVENTORY])
        self.assertEqual(receipt["input_pruned"], [] if primary_may_include_foreign else [INVENTORY])

    def test_held_owner_excluding_unresolved_foreign_path_can_improve_an_observed_donor(self):
        self._check_cross_path_donor_widening(primary_may_include_foreign=True)

    def test_held_owner_cannot_improve_donor_when_all_evidence_excludes_foreign_path(self):
        self._check_cross_path_donor_widening(primary_may_include_foreign=False)

    def test_split_gate_records_the_report_bep_for_each_owner_without_replay(self):
        self.query_xml = CONSUMER_XML
        nearest = "@@//app/i18n:i18n"
        held = "@@//tool/catalog:compiler"
        direct = "app/i18n/Catalog.cpp"
        donor = "tool/catalog/Main.cpp"
        self.cquery_texts = [f"{nearest}|False\n", f"{held}|False\n"]
        primary_source = self.report(
            nearest, direct, outcome="warning", log=f"{direct}:1:1: warning: retained direct report [aobus-example]\n"
        )
        primary = self.owner_inventory(nearest, primary_source, candidate_inputs=frozenset({direct}))
        held_owner = self.owner_inventory(
            held, self.report(held, donor), candidate_inputs=frozenset({donor, INVENTORY})
        )
        self.pass_inventories = [(primary,), (held_owner,), (held_owner,)]

        with patch.object(bazel_lint, "_platform_incompatible", side_effect=lambda path: path == INVENTORY):
            self.assertEqual(self.run_quiet(SourceScope((direct, INVENTORY)), prune_lint_inputs=True), 1)

        groups = {
            _INDEX_GROUP,
            "aobus_lint_main_app_si18n_sCatalog_dcpp",
            "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef",
        }
        self.assert_report_groups(
            ("build", groups), ("platform-inputs", {_INDEX_GROUP}), ("consumer-owners", groups | {_SOURCES_GROUP})
        )
        initial = self.read_calls[0][0]
        widened = self.read_calls[2][0]
        receipt = json.loads((initial.parent / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(
            receipt["report_beps"], {nearest.removeprefix("@@"): str(initial), held.removeprefix("@@"): str(widened)}
        )
        self.assertEqual(receipt["selected"], [direct])
        self.assertEqual(receipt["deferred"], [INVENTORY])

    def test_foreign_fragment_discovery_keeps_a_held_donor_whose_index_contains_it(self):
        self.query_xml = CONSUMER_XML
        nearest = "@@//app/i18n:i18n"
        compiler = "@@//tool/catalog:compiler"
        donor = "tool/catalog/Main.cpp"
        self.cquery_texts = [f"{nearest}|False\n", f"{compiler}|False\n"]
        nearest_source = "app/i18n/Catalog.cpp"
        catalog = self.owner_inventory(
            nearest, self.report(nearest, nearest_source), candidate_inputs=frozenset({nearest_source})
        )
        main = self.report(compiler, donor, includes=(INVENTORY,))
        fragment = self.report(
            compiler,
            donor,
            header=INVENTORY,
            outcome="warning",
            log=f"{INVENTORY}:1:1: warning: fragment finding [aobus-example]\n",
        )
        held = self.owner_inventory(compiler, main, candidate_inputs=frozenset({donor, INVENTORY}))
        self.pass_inventories = [
            (catalog,),
            (held,),
            (held,),
            (catalog, self.owner_inventory(compiler, main, fragment)),
        ]

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(SourceScope((INVENTORY,))), 1)

        direct = {_INDEX_GROUP, "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef"}
        self.assert_report_groups(
            ("build", direct),
            ("platform-inputs", {_INDEX_GROUP}),
            ("consumer-owners", direct | {_SOURCES_GROUP}),
            ("consumers", direct),
        )
        self.assert_input_index_passes("build", "platform-inputs", "consumer-owners")
        self.assertEqual([bazel_action_of(command) for command in self.commands], ["query", "cquery", "cquery"])
        self.assertEqual(self.execute_calls[-1]["consumers"], {compiler: [[donor, INVENTORY]]})
        receipt = json.loads((self.read_calls[0][0].parent / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["input_pruned"], [])

    def test_foreign_header_with_unknown_primary_inputs_still_discovers_its_donor(self):
        self.query_xml = CONSUMER_XML
        owner = "@@//core/util:util"
        donor = "core/util/src/Clock.cpp"
        self.cquery_text = f"{owner}|False\n"
        source = self.report(owner, donor, includes=(SPAN,))
        header = self.report(
            owner, donor, header=SPAN, outcome="warning", log=f"{SPAN}:1:1: warning: header finding [aobus-example]\n"
        )
        primary = (self.owner_inventory(owner, source),)
        self.pass_inventories = [primary, primary, (self.owner_inventory(owner, source, header),)]

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(SourceScope((SPAN,))), 1)

        direct = {_INDEX_GROUP, "aobus_lint_main_core_sutil_sinclude_sao_sutil_sSpan_dh"}
        self.assert_report_groups(("build", direct), ("discovery", direct | {_SOURCES_GROUP}), ("consumers", direct))
        self.assert_input_index_passes("build", "discovery")
        self.assertEqual(self.execute_calls[-1]["consumers"], {owner: [[donor, SPAN]]})
        receipt = json.loads((self.read_calls[0][0].parent / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["input_pruned"], [])

    def test_foreign_header_with_no_observed_consumer_is_not_recorded_as_input_pruned(self):
        self.query_xml = CONSUMER_XML
        owner = "@@//core/util:util"
        self.cquery_texts = [f"{owner}|False\n", "@@//test/unit:unit|True\n"]
        self.inventories = (self.owner_inventory(owner, self.report(owner, "core/util/src/Clock.cpp")),)

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(SourceScope((SPAN,))), 0)

        direct = {_INDEX_GROUP, "aobus_lint_main_core_sutil_sinclude_sao_sutil_sSpan_dh"}
        self.assert_report_groups(("build", direct), ("discovery", direct | {_SOURCES_GROUP}))
        self.assert_input_index_passes("build", "discovery")
        receipt = json.loads((self.read_calls[0][0].parent / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["deferred"], [SPAN])
        self.assertEqual(receipt["input_pruned"], [])

    def test_unrelated_primary_with_unknown_inputs_can_supply_a_foreign_header(self):
        self.query_xml = CONSUMER_XML.replace(
            '<list name="srcs"><label value="//app/i18n:Catalog.cpp"/></list>',
            '<list name="srcs"><label value="//app/i18n:Catalog.cpp"/><label value="//app/i18n:Sibling.cpp"/></list>',
        )
        owner = "@@//app/i18n:i18n"
        util = "@@//core/util:util"
        direct = "app/i18n/Catalog.cpp"
        donor = "app/i18n/Sibling.cpp"
        clock = "core/util/src/Clock.cpp"
        self.cquery_text = f"{owner}|False\n{util}|False\n"
        catalog = self.report(owner, direct)
        source = self.report(owner, donor, includes=(SPAN,))
        header = self.report(
            owner, donor, header=SPAN, outcome="warning", log=f"{SPAN}:1:1: warning: unknown owner [aobus-example]\n"
        )
        unknown = self.owner_inventory(owner, catalog, source)
        absent = self.owner_inventory(util, self.report(util, clock), candidate_inputs=frozenset({clock}))
        self.pass_inventories = [
            (unknown, absent),
            (unknown,),
            (self.owner_inventory(owner, catalog, source, header), absent),
        ]

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(SourceScope((direct, SPAN))), 1)

        groups = {
            _INDEX_GROUP,
            "aobus_lint_main_app_si18n_sCatalog_dcpp",
            "aobus_lint_main_core_sutil_sinclude_sao_sutil_sSpan_dh",
        }
        self.assert_report_groups(("build", groups), ("discovery", groups | {_SOURCES_GROUP}), ("consumers", groups))
        self.assertEqual(self.read_calls[1][1], [owner])
        self.assert_input_index_passes("build", "discovery")
        self.assertEqual(self.execute_calls[-1]["consumers"], {owner: [[donor, SPAN]]})
        receipt = json.loads((self.read_calls[0][0].parent / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], [direct, SPAN])
        self.assertEqual(receipt["input_pruned"], [])

    def test_windows_header_candidate_matches_selected_path_ignoring_case(self):
        self.query_xml = CONSUMER_XML
        owner = "@@//core/util:util"
        donor = "core/util/src/Clock.cpp"
        self.cquery_text = f"{owner}|False\n"
        source = self.report(owner, donor, includes=(SPAN,))
        header = self.report(owner, donor, header=SPAN)
        source = replace(source, identity=replace(source.identity, platform="windows"))
        header = replace(header, identity=replace(header.identity, platform="windows"))
        candidates = frozenset({donor, SPAN.upper()})
        primary = (self.owner_inventory(owner, source, candidate_inputs=candidates),)
        self.pass_inventories = [primary, primary, (self.owner_inventory(owner, source, header),)]

        with (
            patch.object(bazel_lint, "os", SimpleNamespace(name="nt")),
            patch.object(bazel_lint, "_platform_incompatible", return_value=True),
        ):
            self.assertEqual(self.run_quiet(SourceScope((SPAN,))), 0)

        direct = {_INDEX_GROUP, "aobus_lint_main_core_sutil_sinclude_sao_sutil_sspan_dh"}
        self.assert_report_groups(("build", direct), ("discovery", direct | {_SOURCES_GROUP}), ("consumers", direct))
        self.assert_input_index_passes("build", "discovery")
        self.assertEqual(self.execute_calls[-1]["consumers"], {owner: [[donor, SPAN]]})

    def test_foreign_fragment_remains_possible_under_an_additional_compiler_input_directory(self):
        directory = "app/include/ao/i18n"
        self.assertTrue((self.checkout / directory).is_dir())
        self.query_xml = CONSUMER_XML.replace(
            '<list name="deps"><label value="//app/include:i18n"/></list>',
            '<list name="deps"><label value="//app/include:i18n"/></list>'
            '<list name="additional_compiler_inputs"><label value="//app/include:ao/i18n"/></list>',
        )
        owner = "@@//app/i18n:i18n"
        donor = "app/i18n/Catalog.cpp"
        self.cquery_text = f"{owner}|False\n"
        source = self.report(owner, donor, includes=(INVENTORY,))
        fragment = self.report(owner, donor, header=INVENTORY)
        initial = (self.owner_inventory(owner, source, candidate_inputs=frozenset({donor, directory})),)
        discovery = (self.owner_inventory(owner, source),)
        self.pass_inventories = [initial, discovery, (self.owner_inventory(owner, source, fragment),)]

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(SourceScope((INVENTORY,))), 0)

        direct = {_INDEX_GROUP, "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef"}
        self.assert_report_groups(("build", direct), ("discovery", direct | {_SOURCES_GROUP}), ("consumers", direct))
        self.assert_input_index_passes("build", "discovery")
        self.assertEqual(self.execute_calls[-1]["consumers"], {owner: [[donor, INVENTORY]]})

    def test_observed_include_invalidates_empty_candidate_inputs_and_discovers_a_better_donor(self):
        self.query_xml = CONSUMER_XML.replace(
            '<label value="//core/util:src/Clock.cpp"/>',
            '<label value="//core/util:src/detail/Clock.cpp"/><label value="//core/util:src/Near.cpp"/>',
        )
        owner = "@@//core/util:util"
        weaker = "core/util/src/detail/Clock.cpp"
        stronger = "core/util/src/Near.cpp"
        self.touch(weaker, stronger)
        self.assertLess(consumer_rank(SPAN, owner, stronger), consumer_rank(SPAN, owner, weaker))
        self.cquery_text = f"{owner}|False\n"
        weak = self.report(owner, weaker, includes=(SPAN,))
        strong = self.report(owner, stronger, includes=(SPAN,))
        header = self.report(
            owner,
            stronger,
            header=SPAN,
            outcome="warning",
            log=f"{SPAN}:1:1: warning: stronger donor [aobus-example]\n",
        )
        indexed = (self.owner_inventory(owner, weak, strong, candidate_inputs=frozenset()),)
        self.pass_inventories = [indexed, indexed, (self.owner_inventory(owner, weak, strong, header),)]

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(SourceScope((weaker, SPAN))), 1)

        direct = {
            _INDEX_GROUP,
            "aobus_lint_main_core_sutil_ssrc_sdetail_sClock_dcpp",
            "aobus_lint_main_core_sutil_sinclude_sao_sutil_sSpan_dh",
        }
        self.assert_report_groups(("build", direct), ("discovery", direct | {_SOURCES_GROUP}), ("consumers", direct))
        self.assert_input_index_passes("build", "discovery")
        self.assertEqual(self.execute_calls[-1]["consumers"], {owner: [[stronger, SPAN]]})

    def test_already_run_donors_do_not_count_as_input_pruned_for_a_foreign_path(self):
        portable = "app/include/ao/i18n/Portable.def"
        self.touch(portable)
        self.query_xml = CONSUMER_XML.replace(
            '<list name="deps"><label value="//app/include:i18n"/></list>',
            '<list name="deps"><label value="//app/include:i18n"/></list>'
            '<list name="additional_compiler_inputs"><label value="//app/include:ao/i18n/Portable.def"/></list>',
        )
        owner = "@@//app/i18n:i18n"
        compiler = "@@//tool/catalog:compiler"
        donor = "app/i18n/Catalog.cpp"
        direct = "tool/catalog/Main.cpp"
        self.cquery_text = f"{owner}|False\n{compiler}|False\n"
        source = self.report(owner, donor, includes=(portable,))
        fragment = self.report(owner, donor, header=portable)
        primary = self.owner_inventory(owner, source, candidate_inputs=frozenset({donor, portable}))
        also_primary = self.owner_inventory(
            compiler, self.report(compiler, direct), candidate_inputs=frozenset({direct})
        )
        self.pass_inventories = [(primary, also_primary), (self.owner_inventory(owner, source, fragment), also_primary)]

        with patch.object(bazel_lint, "_platform_incompatible", side_effect=lambda path: path == INVENTORY):
            self.assertEqual(self.run_quiet(SourceScope((direct, INVENTORY, portable))), 0)

        groups = {
            _INDEX_GROUP,
            "aobus_lint_main_tool_scatalog_sMain_dcpp",
            "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef",
            "aobus_lint_main_app_sinclude_sao_si18n_sPortable_ddef",
        }
        self.assert_report_groups(("build", groups | {_SOURCES_GROUP}), ("consumers", groups))
        self.assert_input_index_passes("build")
        self.assertEqual(self.execute_calls[-1]["consumers"], {owner: [[donor, portable]]})
        receipt = json.loads((self.read_calls[0][0].parent / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["deferred"], [INVENTORY])
        self.assertEqual(receipt["input_pruned"], [])

    def test_portable_fragment_does_not_request_native_input_index(self):
        self.query_xml = CONSUMER_XML
        owner = "@@//app/i18n:i18n"
        donor = "app/i18n/Catalog.cpp"
        self.cquery_text = f"{owner}|False\n"
        source = self.report(owner, donor, includes=(INVENTORY,))
        fragment = self.report(owner, donor, header=INVENTORY)
        self.pass_inventories = [
            (self.owner_inventory(owner, source),),
            (self.owner_inventory(owner, source, fragment),),
        ]

        with patch.object(bazel_lint, "_platform_incompatible", return_value=False):
            self.assertEqual(self.run_quiet(SourceScope((INVENTORY,))), 0)

        direct = {_INDEX_GROUP, "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef"}
        self.assert_report_groups(("build", direct | {_SOURCES_GROUP}), ("consumers", direct))
        self.assert_input_index_passes()

    def test_full_group_fallback_does_not_request_native_input_index(self):
        path = "app/include/ao/i18n/Inventory=Data.def"
        self.touch(path)
        self.query_xml = CONSUMER_XML.replace("Inventory.def", "Inventory=Data.def")
        owner = "@@//app/i18n:i18n"
        donor = "app/i18n/Catalog.cpp"
        self.cquery_text = f"{owner}|False\n"
        source = self.report(owner, donor, includes=(path,))
        fragment = self.report(owner, donor, header=path)
        self.pass_inventories = [
            (self.owner_inventory(owner, source),),
            (self.owner_inventory(owner, source, fragment),),
        ]

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(SourceScope((path,))), 0)

        self.assert_report_groups(("build", {_FULL_GROUP}), ("consumers", {_FULL_GROUP}))
        self.assert_input_index_passes()
        self.assertEqual(self.execute_calls[-1]["consumers"], {owner: [[donor, path]]})

    def test_explicit_target_does_not_skip_discovery_for_an_absent_foreign_fragment(self):
        self.query_xml = CONSUMER_XML
        owner = "@@//app/i18n:i18n"
        self.cquery_text = f"{owner}|False\n"
        source = self.report(owner, "app/i18n/Catalog.cpp")
        self.inventories = (self.owner_inventory(owner, source, candidate_inputs=frozenset({source.identity.source})),)

        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(
                self.run_quiet(SourceScope((INVENTORY,)), owner_targets=(owner.removeprefix("@@"),)),
                2,
            )

        direct = {_INDEX_GROUP, "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef"}
        self.assert_report_groups(("build", direct | {_SOURCES_GROUP}))
        self.assert_input_index_passes()

    def test_unpaired_header_replay_keeps_the_direct_source_but_not_its_donor(self):
        direct = "core/util/src/Time.cpp"
        self.touch(direct)
        self.query_xml = CONSUMER_XML.replace(
            '<label value="//core/util:src/Clock.cpp"/>',
            '<label value="//core/util:src/Clock.cpp"/><label value="//core/util:src/Time.cpp"/>',
        )
        owner = "@@//core/util:util"
        self.cquery_text = owner + "|False\n"
        selected = self.report(owner, direct)
        source = self.report(owner, "core/util/src/Clock.cpp", includes=(SPAN, "core/util/src/Clock.h"))
        header = self.report(
            owner,
            "core/util/src/Clock.cpp",
            header=SPAN,
            outcome="warning",
            log=f"{SPAN}:1:1: warning: header [aobus-example]\n",
        )
        before_replay = (self.owner_inventory(owner, selected, source),)
        self.pass_inventories = [before_replay, before_replay, (self.owner_inventory(owner, selected, source, header),)]
        self.assertEqual(self.run_quiet(explicit_scope(direct, SPAN)), 1)

        selected_groups = {
            _INDEX_GROUP,
            "aobus_lint_main_core_sutil_sinclude_sao_sutil_sSpan_dh",
            "aobus_lint_main_core_sutil_ssrc_sTime_dcpp",
        }
        self.assert_report_groups(
            ("build", selected_groups),
            ("discovery", selected_groups | {_SOURCES_GROUP}),
            ("consumers", selected_groups),
        )
        self.assertEqual(
            [call["consumers"] for call in self.execute_calls], [{}, {}, {owner: [["core/util/src/Clock.cpp", SPAN]]}]
        )
        run_dir = self.read_calls[0][0].parent
        latest = self.tree / "build.log"
        replay_output = b"consumers stdout\nconsumers stderr\n"
        self.assertEqual(latest.read_bytes(), replay_output)
        # Other Bazel commands replace the convenience log by writing in place.
        latest.write_bytes(b"unrelated Bazel command output\n")
        self.assertEqual((run_dir / "consumers.log").read_bytes(), replay_output)
        self.inventories = (self.owner_inventory(owner, source),)
        self.assertEqual(self.run_quiet(explicit_scope("core/util/src/Clock.cpp")), 0)
        self.assertEqual(self.execute_calls[-1]["consumers"], {})
        self.assertCountEqual(self.read_calls[-1][2], {_INDEX_GROUP, "aobus_lint_main_core_sutil_ssrc_sClock_dcpp"})
        self.assertEqual(latest.read_bytes(), b"build stdout\nbuild stderr\n")
        self.assertEqual((run_dir / "build.log").read_bytes(), b"build stdout\nbuild stderr\n")
        self.assertEqual((run_dir / "discovery.log").read_bytes(), b"discovery stdout\ndiscovery stderr\n")
        self.assertEqual((run_dir / "consumers.log").read_bytes(), replay_output)

    def test_held_back_consumers_build_only_when_the_nearest_reports_miss_the_fragment(self):
        self.query_xml = CONSUMER_XML
        nearest = "@@//app/i18n:i18n"
        compiler = "@@//tool/catalog:compiler"
        self.cquery_texts = [nearest + "|False\n", compiler + "|False\n"]
        catalog = self.report(nearest, "app/i18n/Catalog.cpp", includes=("app/include/ao/i18n/Ids.h",))
        main = self.report(compiler, "tool/catalog/Main.cpp", includes=(INVENTORY,))
        fragment = self.report(compiler, "tool/catalog/Main.cpp", header=INVENTORY)
        primary = self.owner_inventory(nearest, catalog, candidate_inputs=frozenset({catalog.identity.source}))
        held = self.owner_inventory(compiler, main, candidate_inputs=frozenset({main.identity.source, INVENTORY}))
        self.pass_inventories = [(primary,), (primary, held), (primary, self.owner_inventory(compiler, main, fragment))]
        with patch.object(bazel_lint, "_platform_incompatible", return_value=True):
            self.assertEqual(self.run_quiet(explicit_scope(INVENTORY)), 0)

        selected_groups = {_INDEX_GROUP, "aobus_lint_main_app_sinclude_sao_si18n_sInventory_ddef"}
        self.assert_report_groups(
            ("build", selected_groups | {_SOURCES_GROUP}),
            ("consumer-owners", selected_groups | {_SOURCES_GROUP}),
            ("consumers", selected_groups),
        )
        self.assert_input_index_passes()
        self.assertEqual(
            [owners for _, owners, _, _ in self.read_calls], [[nearest], [nearest, compiler], [nearest, compiler]]
        )
        self.assertEqual(self.execute_calls[-1]["consumers"], {compiler: [["tool/catalog/Main.cpp", INVENTORY]]})
        receipt = json.loads((self.read_calls[0][0].parent / "run.receipt.json").read_text(encoding="utf-8"))
        self.assertEqual(receipt["input_pruned"], [])

    def test_platform_named_header_is_not_deferred_before_held_consumers_are_checked(self):
        header_path = "frontend/windows-winui/include/ao/winui/Unpaired.h"
        path = self.checkout / header_path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("// portable header\n", encoding="utf-8")
        self.query_xml = (
            CONSUMER_XML.replace(
                "//core/util:include/ao/util/Span.h", "//frontend/windows-winui:include/ao/winui/Unpaired.h"
            )
            .replace("//core/util:util_headers", "//frontend/windows-winui:headers")
            .replace("//core/util:util", "//frontend/windows-winui:native")
        )
        owner = "@@//test/unit:unit"
        self.cquery_texts = ["//frontend/windows-winui:native|True\n", owner + "|False\n"]
        source = self.report(owner, "test/unit/SpanTest.cpp", includes=(header_path,))
        header = self.report(
            owner,
            "test/unit/SpanTest.cpp",
            header=header_path,
            outcome="warning",
            log=f"{header_path}:1:1: warning: portable header [aobus-example]\n",
        )
        self.pass_inventories = [
            (self.owner_inventory(owner, source),),
            (self.owner_inventory(owner, source),),
            (self.owner_inventory(owner, source, header),),
        ]
        self.assertEqual(self.run_quiet(explicit_scope(header_path)), 1)
        receipt = json.loads(next((self.tree / "lint").glob("run-*/run.receipt.json")).read_text(encoding="utf-8"))
        self.assertEqual(receipt["selected"], [header_path])
        self.assertEqual(receipt["deferred"], [])
        self.assertEqual(len(self.execute_calls), 3)

    def test_compatible_header_that_no_analyzed_unit_includes_fails_with_its_reason(self):
        self.query_xml = CONSUMER_XML
        owner = "@@//core/util:util"
        test = "@@//test/unit:unit"
        self.cquery_texts = [owner + "|False\n", test + "|False\n"]
        self.pass_inventories = [
            (self.owner_inventory(owner, self.report(owner, "core/util/src/Clock.cpp")),),
            (self.owner_inventory(owner, self.report(owner, "core/util/src/Clock.cpp")),),
            (
                self.owner_inventory(owner, self.report(owner, "core/util/src/Clock.cpp")),
                self.owner_inventory(test, self.report(test, "test/unit/SpanTest.cpp")),
            ),
        ]
        stderr = io.StringIO()
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
            self.assertEqual(bazel_lint.run(self.lint_request(), explicit_scope(SPAN)), 2)
        selected_groups = {_INDEX_GROUP, "aobus_lint_main_core_sutil_sinclude_sao_sutil_sSpan_dh"}
        self.assert_report_groups(
            ("build", selected_groups),
            ("discovery", selected_groups | {_SOURCES_GROUP}),
            ("consumer-owners", selected_groups | {_SOURCES_GROUP}),
        )
        self.assertIn(f"{SPAN}: no analyzed translation unit includes it", stderr.getvalue())

    def test_public_configuration_guard_rejects_raw_options_before_workspace_and_tool_lookup(self):
        for argument in (
            "--fix",
            "--export-fixes=out.yaml",
            "--list-checks",
            "--config=other",
            "--help-hidden",
            "--vfsoverlay=/tmp/missing",
            "--warnings-as-errors=*",
        ):
            with (
                self.subTest(argument=argument),
                patch.object(bazel_lint.bazel_workspace, "workspace_path", side_effect=AssertionError("workspace")),
                patch.object(bazel_lint.bazel_workspace, "bazel_executable", side_effect=AssertionError("tool")),
            ):
                self.assertEqual(
                    self.run_quiet(explicit_scope("core/sample/src/Sample.cpp"), tidy_args=(argument,)),
                    2,
                )

    def test_frozen_missing_and_outside_checkout_paths_fail_before_workspace(self):
        outside = self.root / "outside.cpp"
        outside.write_text("// outside\n", encoding="utf-8")
        for path in ("core/sample/src/Missing.cpp", str(outside)):
            for scope in (explicit_scope(path), SourceScope((path,))):
                with (
                    self.subTest(scope=scope),
                    patch.object(bazel_lint.bazel_workspace, "workspace_path", side_effect=AssertionError("workspace")),
                    patch.object(bazel_lint.bazel_workspace, "bazel_executable", side_effect=AssertionError("tool")),
                ):
                    self.assertEqual(self.run_quiet(scope), 2)

    def test_file_removed_after_admission_is_still_required_by_lint(self):
        name = "core/sample/src/Sample.cpp"
        source = absolute_path(self.checkout / name)
        is_file = Path.is_file

        def remove_after_check(path):
            present = is_file(path)
            if present and path == source:
                path.unlink()
            return present

        self.build_status = 1
        with patch.object(Path, "is_file", remove_after_check):
            self.assertEqual(self.run_quiet(SourceScope((name,))), 2)
        self.assertFalse(source.exists())
        self.assertEqual(len(self.execute_calls), 1)
        self.assertIn("aobus_lint_main_core_ssample_ssrc_sSample_dcpp", self.execute_calls[0]["output_groups"])

    def test_query_failure_stops_before_compatibility_or_report_build(self):
        self.query_status = 1
        self.assertEqual(self.run_quiet(explicit_scope("core/sample/src/Sample.cpp")), 2)
        self.assertFalse(any(bazel_action_of(command) == "cquery" for command in self.commands))
        self.assertFalse(self.execute_calls)

    def test_report_build_failure_preserves_its_output_without_gating_an_inventory(self):
        self.build_status = 1
        with contextlib.redirect_stderr(io.StringIO()) as diagnostics:
            status = bazel_lint.run(self.lint_request(report_only=True), explicit_scope("core/sample/src/Sample.cpp"))
        self.assertEqual(status, 2)
        self.assertFalse(self.read_calls)
        (log,) = (self.tree / "lint").glob("run-*/build.log")
        self.assertIn(str(log), diagnostics.getvalue())
        self.assertEqual(log.read_bytes(), b"build stdout\nbuild stderr\n")
        self.assertEqual((self.tree / "build.log").read_bytes(), log.read_bytes())

    def test_empty_scope_returns_clean_without_preparing_a_workspace(self):
        self.assertEqual(self.run_quiet(SourceScope()), 0)
        self.assertFalse(self.prepare_calls)
        self.assertFalse(self.commands)


class AnalyzerOrchestrationTest(_OrchestrationHarness, unittest.TestCase):
    def run_analyzer(self, args, files, *, explicit_files=()):
        with contextlib.redirect_stdout(io.StringIO()) as out, contextlib.redirect_stderr(io.StringIO()) as err:
            status = bazel_lint.run_analyzer(args, files, explicit_files=explicit_files)
        return status, out.getvalue(), err.getvalue()

    def args(self, **overrides):
        return source_analyzer.AnalyzerRequest(path=str(self.tree), jobs=2, **overrides)

    def report(self, owner, source, *, outcome="clean", log=""):
        report = super().report(owner, source, outcome=outcome, log=log)
        return replace(report, identity=replace(report.identity, mode="ANALYZER"))

    def test_alpha_reaches_the_analyzer_policy_in_its_native_fastbuild_context(self):
        owner = "@@//core/sample:sample"
        source = "core/sample/src/Sample.cpp"
        self.inventories = (self.owner_inventory(owner, self.report(owner, source)),)
        status, _, diagnostics = self.run_analyzer(self.args(alpha=True), [source], explicit_files=(source,))
        self.assertEqual(status, 0, diagnostics)
        prepared = self.prepare_calls[0]
        self.assertTrue(json.loads(prepared["lint_configuration"].read_text(encoding="utf-8"))["alpha"])
        self.assertEqual(prepared["config"], "fastbuild")
        self.assertEqual(self.read_profiles, ["analyzer"])
        self.assert_report_groups(("build", {_FULL_GROUP}))

    def test_analyzer_uses_checker_verification_without_gating_unselected_sources(self):
        checker = self.checker_inventory()
        self.cquery_text = f"{checker.owner}|False\n"
        self.inventories = (checker,)

        status, _, diagnostics = self.run_analyzer(self.args(), [_CHECKER_SOURCE], explicit_files=(_CHECKER_SOURCE,))
        self.assertEqual(status, 0, diagnostics)
        self.assertEqual(self.read_profiles, ["analyzer"])
        self.assert_report_groups(("build", {_FULL_GROUP}))
        self.assertEqual(self.assert_checker_report_binding(), [_CHECKER_SOURCE])

    def test_analyzer_findings_fail_by_default_and_report_only_is_explicit(self):
        log = "core/sample/src/Sample.cpp:1:1: warning: leak [clang-analyzer-cplusplus.NewDeleteLeaks]\n"
        owner = "@@//core/sample:sample"
        source = "core/sample/src/Sample.cpp"
        self.inventories = (self.owner_inventory(owner, self.report(owner, source, outcome="warning", log=log)),)
        status, out, _ = self.run_analyzer(
            self.args(),
            [str(self.checkout / "core/sample/src/Sample.cpp")],
            explicit_files=(str(self.checkout / "core/sample/src/Sample.cpp"),),
        )
        self.assertEqual(status, 1)
        self.assertIn("Analyzer diagnostics: 1", out)
        self.assertIn("leak", out)
        status, out, _ = self.run_analyzer(
            self.args(report_only=True),
            [str(self.checkout / "core/sample/src/Sample.cpp")],
            explicit_files=(str(self.checkout / "core/sample/src/Sample.cpp"),),
        )
        self.assertEqual(status, 0)

    def test_analyzer_compiler_errors_stay_nonzero_even_report_only(self):
        log = "core/sample/src/Sample.cpp:2:3: error: unknown type [clang-diagnostic-error]\n"
        owner = "@@//core/sample:sample"
        source = "core/sample/src/Sample.cpp"
        self.inventories = (self.owner_inventory(owner, self.report(owner, source, outcome="compiler_error", log=log)),)
        status, _, err = self.run_analyzer(self.args(report_only=True), [source], explicit_files=(source,))
        self.assertEqual(status, 2)
        self.assertIn("unknown type", err)

    def test_explicit_covered_but_unreported_objective_cpp_requires_an_exact_context(self):
        # A compatible owner whose configured build captured no Objective-C++ compile action leaves the explicit .mm
        # unreported; the analyzer never borrows a context, so the exactness error stays a failure.
        self.cquery_text = "@@//frontend/macos-appkit:appkit|False\n"
        owner = "@@//frontend/macos-appkit:appkit"
        self.touch("frontend/macos-appkit/src/Other.cpp")
        self.inventories = (self.owner_inventory(owner, self.report(owner, "frontend/macos-appkit/src/Other.cpp")),)
        status, out, err = self.run_analyzer(
            self.args(),
            [str(self.checkout / "frontend/macos-appkit/src/Foo.mm")],
            explicit_files=(str(self.checkout / "frontend/macos-appkit/src/Foo.mm"),),
        )
        self.assertEqual(status, 2)
        self.assertIn("Objective-C++ analysis requires an exact native compile command:", err)
        self.assertIn("frontend/macos-appkit/src/Foo.mm", err)
        self.assertEqual(len(self.execute_calls), 1)
        self.assertNotIn("No analyzer diagnostics found.", out)


if __name__ == "__main__":
    unittest.main()
