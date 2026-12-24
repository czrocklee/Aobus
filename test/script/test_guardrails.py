"""Behavior contracts for build-system-independent completion guardrails."""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path, PureWindowsPath
from unittest.mock import patch

from ao.core.paths import PROJECT_ROOT
from ao.portal import guardrails


class ForbiddenScanTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus shared guards ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def put(self, relative, content):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
        return path

    def test_raw_scan_sees_comments_and_broad_suffixes_but_explicit_files_have_no_suffix_filter(self):
        self.put("Boundary.mm", "// forbidden\n")
        self.put("Fragment.def", "forbidden\n")
        ignored = self.put("Ignored.txt", "forbidden\n")
        result = guardrails.scan_forbidden([self.root], forbidden="forbidden")
        self.assertEqual({Path(f.path).name for f in result.errors}, {"Boundary.mm", "Fragment.def"})
        self.assertFalse(guardrails.scan_forbidden([ignored], forbidden="forbidden").ok)

    def test_inventory_matches_suffixes_case_insensitively_on_windows_and_macos(self):
        self.put("Upper.CPP", "forbidden")
        for platform, expected in (("linux", []), ("win32", ["Upper.CPP"]), ("darwin", ["Upper.CPP"])):
            with self.subTest(platform=platform), patch.object(guardrails.sys, "platform", platform):
                self.assertEqual([path.name for path in guardrails.source_files(self.root)], expected)

    def test_write_transaction_owner_policy_handles_drive_and_share_roots(self):
        examples = (
            (
                "Y:/",
                "Y:/core/library/src/WriteTransactionAccess.h",
                "Y:/test/fixture/core/library/src/WriteTransactionAccess.h",
            ),
            (
                "//server/share/",
                "//server/share/core/library/src/WriteTransaction.cpp",
                "//server/share/test/fixture/core/library/src/WriteTransaction.cpp",
            ),
            (
                "Y:/checkout [guards]+",
                "Y:/checkout [guards]+/core/library/src/detail/WriteTransactionAccess.h",
                "Y:/checkout [guards]+/test/fixture/core/library/src/detail/WriteTransactionAccess.h",
            ),
        )
        for root, owner, fixture in examples:
            with self.subTest(root=root):
                # This policy boundary needs path spelling, not a Windows mount.
                audit = next(
                    audit
                    for audit in guardrails._boundary_audits(PureWindowsPath(root))
                    if audit.name == "ao_library_logical_writer_boundary_check"
                )
                rule = next(rule for rule in audit.rules if rule.name == "write_transaction_access")
                self.assertRegex(owner, rule.exclude)
                self.assertNotRegex(fixture, rule.exclude)
                self.assertNotRegex("Z:/core/library/src/WriteTransactionAccess.h", rule.exclude)

    def test_allowed_removal_leaves_later_forbidden_text_visible(self):
        path = self.put("Boundary.cpp", "class Access;\nusing Alias = Access;\n")
        result = guardrails.scan_forbidden([path], forbidden="Access", allowed=r"class Access;")
        self.assertEqual(len(result.errors), 1)
        path.write_text("class Access;\n", encoding="utf-8")
        self.assertTrue(guardrails.scan_forbidden([path], forbidden="Access", allowed=r"class Access;").ok)

    def test_root_overlap_is_not_deduplicated_and_exclusions_match_full_paths(self):
        path = self.put("owner/Boundary.cpp", "forbidden\n")
        result = guardrails.scan_forbidden([self.root, path], forbidden="forbidden")
        self.assertEqual(len(result.errors), 2)
        self.assertTrue(
            guardrails.scan_forbidden([self.root], forbidden="forbidden", exclude=r"/owner/Boundary\.cpp$").ok
        )

    def test_report_mode_warns_without_failing_but_missing_roots_still_fail(self):
        self.put("Boundary.cpp", "forbidden\n")
        result = guardrails.scan_forbidden([self.root], forbidden="forbidden", mode="report")
        self.assertTrue(result.ok)
        self.assertEqual(len(result.warnings), 1)
        with self.assertRaisesRegex(guardrails.AuditInputError, "root does not exist"):
            guardrails.scan_forbidden([self.root / "missing"], mode="report")
        with self.assertRaisesRegex(guardrails.AuditInputError, "MODE must be"):
            guardrails.scan_forbidden([self.root], mode="ignore")

    def test_code_view_carries_comments_without_joining_tokens_or_hiding_terminator_code(self):
        path = self.put("Leaf.h", "/*\nAppRuntime\n*/ Runtime value;\nApp/* gap */Runtime split;\n")
        lines = guardrails.code_lines(path)
        self.assertEqual([code.strip() for _, code in lines], ["", "", "Runtime value;", "App Runtime split;"])
        path.write_text("/*\ncomment\n*/ AppRuntime& runtime;\n", encoding="utf-8")
        self.assertFalse(guardrails.audit_frontend("gtk-leaf", self.root).ok)


class CompletionAuditTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus completion [guards] ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name) / "source"
        self.output = Path(temporary.name) / "reports"
        # Empty governed domains are valid, but every required domain must exist.
        for relative in (
            "app/desktop/include/ao/desktop",
            "app/i18n/include/ao/i18n",
            "app/runtime/include/ao/rt",
            "app/systemmedia/include/ao/systemmedia",
            "app/uimodel/include/ao/uimodel",
            "app/uimodel/src",
            "app/uimodel/test",
            "app/uimodel/testing",
            "app/desktop/src",
            "app/i18n/src",
            "app/runtime/src",
            "app/systemmedia/src",
            "frontend/linux-gtk/src",
            "frontend/macos-appkit/src",
            "frontend/windows-winui/src",
            "frontend/tui/src",
            "frontend/cli/src",
            "core/utility/include/ao/yaml",
            "core/library/include/ao/library",
            "core/library/src",
            "core/media/include/ao/media",
            "core/media/src",
            "core/audio/src",
            "test",
            "testing",
            "tool",
        ):
            (self.root / relative).mkdir(parents=True, exist_ok=True)
        for relative in (
            "app/runtime/include/ao/rt/TrackField.h",
            "app/runtime/include/ao/rt/TrackPresentation.h",
            "app/runtime/include/ao/rt/completion/CompletionItem.h",
            "core/audio/include/ao/audio/OutputCatalog.h",
        ):
            self.put(relative, "")

    def put(self, relative, content):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
        return path

    def link_directory(self, relative):
        link = self.root / relative
        target = link.rename(self.root.parent / relative.replace("/", "-"))
        link.symlink_to(target, target_is_directory=True)

    def assert_audit(self, audit, path, rejected, allowed):
        source = self.put(path, rejected)
        result = guardrails.run_audits(self.root, [audit])
        self.assertEqual([finding.path for finding in result.errors], [path], result)
        source.write_text(allowed, encoding="utf-8")
        self.assertTrue(guardrails.run_audits(self.root, [audit]).ok)
        source.unlink()

    def test_production_guards_skip_test_roots_without_exempting_them_from_test_policy(self):
        production = (
            "tool/audio/Probe.cpp",
            "core/async/include/ao/async/Task.h",
            "core/async/src/test/Worker.cpp",
            "frontend/cli/src/Main.cpp",
            "app/i18n/include/ao/i18n/Message.h",
            "app/i18n/src/Message.cpp",
        )
        tests = (
            "core/async/test/WorkerTest.cpp",
            "core/async/testing/Executor.h",
            "app/i18n/test/MessageTest.cpp",
            "app/i18n/testing/Catalog.h",
            "frontend/cli/test/MainTest.cpp",
            "frontend/cli/testing/Command.h",
            "test/Scenario.cpp",
            "testing/Shared.h",
        )
        retired = ("lib/async/Worker.cpp", "include/ao/async/Task.h")
        for path in production:
            self.put(path, "assert(value);")
        for path in (*tests, *retired):
            self.put(path, "assert(value); using Access = WriteTransactionAccess;")

        result = guardrails.run_audits(self.root, ["ao_no_c_assert_check", "ao_library_logical_writer_boundary_check"])
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [("c_assert", path) for path in production] + [("write_transaction_access", path) for path in tests],
        )

    def test_core_boundaries_cover_whole_components_but_not_test_contracts(self):
        reverse = {
            "core/async/Other.h": "#include <ao/rt/AppRuntime.h>",
            "core/async/src/testing/Other.cpp": '#include "runtime/Adapter.h"',
            "core/audio/include/ao/audio/Backend.h": "#include <ao/rt/AppRuntime.h>",
            "core/audio/src/Backend.cpp": '#include "runtime/Adapter.h"',
            "core/async/include/ao/async/Task.h": "#include <ao/uimodel/field/TrackRowField.h>",
            "core/utility/include/ao/Contract.h": "#include <ao/rt/AppRuntime.h>",
            "core/async/src/Worker.cpp": '#include "frontend/cli/src/Command.h"',
            "core/utility/src/Path.cpp": "#include <ao/desktop/LibraryPath.h>",
            "core/utility/src/Adapter.cpp": "#include <ao/systemmedia/linux/MprisBridge.h>",
            "core/async/src/Window.mm": "#import <AppKit/AppKit.h>",
        }
        for path, text in reverse.items():
            self.put(path, text)
        self.put("core/async/test/WorkerTest.cpp", "#include <ao/rt/AppRuntime.h>")
        self.put("core/async/testing/Executor.h", '"folder-symbolic"')
        self.put("core/async/src/Label.cpp", '"folder-symbolic"')

        result = guardrails.audit_architecture_rules(self.root)
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [("core_reverse", path) for path in reverse]
            + [("lower_presentation_vocabulary", "core/async/src/Label.cpp")],
        )

    def test_audio_descriptor_copy_is_limited_to_the_public_catalog(self):
        header = "core/audio/include/ao/audio/OutputCatalog.h"
        self.put(header, "std::string iconName;")
        self.put("core/audio/src/OutputCatalog.h", "std::string iconName;")
        result = guardrails.audit_architecture_rules(self.root)
        self.assertEqual([(f.rule, f.path) for f in result.errors], [("backend_descriptor_copy", header)])

    def assert_missing_input(self, audit, path):
        result = guardrails.run_audits(self.root, [audit])
        self.assertEqual([f.rule for f in result.errors], ["audit_input"])
        self.assertIn(str(path), result.errors[0].detail)

    def test_legacy_audio_cannot_replace_the_component_descriptor(self):
        self.put("include/ao/audio/OutputCatalog.h", "")
        self.put("lib/audio/Backend.cpp", "")
        descriptor = self.root / "core/audio/include/ao/audio/OutputCatalog.h"
        descriptor.unlink()
        self.assert_missing_input("ao_application_architecture_audit", descriptor)
        descriptor.mkdir()
        self.assert_missing_input("ao_application_architecture_audit", descriptor)

    def test_production_guards_require_component_groups_even_with_legacy_roots(self):
        self.put("include/ao/audio/OutputCatalog.h", "")
        self.put("lib/audio/Backend.cpp", "")
        self.put("app/cli/Main.cpp", "")
        for group in ("core", "frontend"):
            required = self.root / group
            moved = required.rename(self.root / "moved")
            with self.subTest(group=group, kind="missing"):
                self.assert_missing_input("ao_no_c_assert_check", required)
            required.touch()
            with self.subTest(group=group, kind="file"):
                self.assert_missing_input("ao_no_c_assert_check", required)
            required.unlink()
            moved.rename(required)

    def test_test_inclusive_audits_require_both_project_test_roots(self):
        audits = ("ao_application_architecture_audit", "ao_library_logical_writer_boundary_check")
        self.assertTrue(guardrails.run_audits(self.root, audits).ok)
        for folder in ("test", "testing"):
            required = self.root / folder
            required.rmdir()
            for audit in audits:
                with self.subTest(audit=audit, folder=folder):
                    self.assert_missing_input(audit, required)
            required.mkdir()

    def test_i18n_reverse_boundary_covers_production_but_managed_state_is_public_only(self):
        public = "app/i18n/include/ao/i18n/Message.h"
        production = (public, "app/i18n/src/Message.cpp", "app/i18n/Other.cpp", "app/i18n/include/ao/Other.h")
        for path in (*production, "app/i18n/test/MessageTest.cpp", "app/i18n/testing/Catalog.h"):
            self.put(path, '#include "systemmedia/Adapter.h"\n#include <ao/yaml/Reflect.h>\n')
        result = guardrails.audit_architecture_rules(self.root)
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [("system_media_reverse", path) for path in production] + [("managed_state_mechanism", public)],
        )

    def test_desktop_boundaries_cover_all_production_files(self):
        production = (
            "app/desktop/include/ao/desktop/LibraryPath.h",
            "app/desktop/src/LibraryPath.cpp",
            "app/desktop/Other.cpp",
            "app/desktop/include/ao/Other.h",
        )
        for path in (*production, "app/desktop/test/LibraryPathTest.cpp", "app/desktop/testing/Fixture.h"):
            self.put(
                path,
                "#include <ao/library/MusicLibrary.h>\n#include <ao/systemmedia/Bridge.h>\n"
                '#include <ao/yaml/Reflect.h>\nPlaybackTransport transport;\n"data.mdb";\n',
            )
        self.put("app/desktop/src/Allowed.cpp", "#include <ao/desktop/LibraryPath.h>\nruntime.playback().commands();")
        result = guardrails.audit_architecture_rules(self.root)
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [
                (rule, path)
                for path in production
                for rule in (
                    "frontend_core",
                    "system_media_reverse",
                    "managed_state_mechanism",
                    "playback_internal",
                    "frontend_library_path",
                )
            ],
        )

    def test_frontend_boundaries_cover_misplaced_production_files_but_not_test_helpers(self):
        components = ("frontend/tui", "frontend/linux-gtk", "frontend/macos-appkit", "frontend/windows-winui")
        production = [
            f"{root}/{path}" for root in components for path in ("Main.cpp", "include/Command.h", "src/test/Panel.cpp")
        ]
        helpers = [f"{root}/{path}" for root in components for path in ("test/PanelTest.cpp", "testing/Fixture.h")]
        for path in (*production, *helpers):
            self.put(
                path,
                '#include <ao/library/MusicLibrary.h>\n#include <ao/yaml/Reflect.h>\nPlaybackTransport t; "data.mdb";',
            )
        result = guardrails.audit_architecture_rules(self.root)
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [
                (rule, path)
                for path in production
                for rule in ("frontend_core", "managed_state_mechanism", "playback_internal", "frontend_library_path")
            ],
        )

    def test_winui_contracts_scan_the_component_but_not_test_trees_or_windows_storage(self):
        component = "frontend/windows-winui"
        production = (
            f"{component}/src/MemoryRandomAccessStream.cpp",
            f"{component}/include/ao/winui/MemoryRandomAccessStream.h",
            f"{component}/src/test/Leaf.cpp",
            f"{component}/app/LibrarySession.cpp",
        )
        for path in (
            *production,
            f"{component}/test/probe/WinUiSelectionEventClient.cpp",
            f"{component}/testing/Fixture.h",
            "app/windows/src/MemoryStreamStorage.cpp",
        ):
            self.put(path, "LibrarySession& session;\nbutton.Click([this] {});\nonShellStateChanged();")
        self.put(f"{component}/src/app/LibrarySession.cpp", "AppRuntime& runtime;")
        result = guardrails.run_audits(self.root, ["ao_application_architecture_audit"], gtk=False)
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [(rule, path) for path in production for rule in ("winui-leaf", "winui-events", "winui-state")],
        )

    @unittest.skipIf(os.name == "nt", "native symlink creation needs separate Windows privileges")
    def test_frontend_contracts_follow_only_the_required_source_links(self):
        gtk = "frontend/linux-gtk/src/Panel.cpp"
        winui = "frontend/windows-winui/src/Panel.cpp"
        self.put(gtk, "AppRuntime& runtime;")
        self.put(winui, "LibrarySession& session; button.Click([this] {}); onShellStateChanged();")
        self.put("frontend/linux-gtk/src/app/MainWindow.cpp", "AppRuntime& runtime;")
        for component in ("frontend/linux-gtk", "frontend/windows-winui"):
            self.link_directory(f"{component}/src")
            (self.root / component / "other").symlink_to("src", target_is_directory=True)

        result = guardrails.run_audits(self.root, ["ao_application_architecture_audit"], gtk=False)
        self.assertCountEqual(
            [(finding.rule, finding.path) for finding in result.errors],
            [("gtk-leaf", gtk), ("winui-leaf", winui), ("winui-events", winui), ("winui-state", winui)],
        )

    def test_system_media_rejects_winui_headers_but_allows_windows_storage(self):
        for prefix in ("ao/winui", "windows-winui"):
            with self.subTest(prefix=prefix):
                self.assert_audit(
                    "ao_application_architecture_audit",
                    "app/systemmedia/src/windows/Adapter.cpp",
                    f"#include <{prefix}/MemoryRandomAccessStream.h>",
                    "#include <ao/windows/MemoryStreamStorage.h>",
                )

    def test_system_media_boundaries_cover_all_production_files(self):
        production = (
            "app/systemmedia/include/ao/systemmedia/linux/MprisBridge.h",
            "app/systemmedia/src/linux/MprisBridge.cpp",
            "app/systemmedia/linux/Other.cpp",
            "app/systemmedia/include/ao/Other.h",
        )
        for path in (
            *production,
            "app/systemmedia/test/linux/MprisBridgeTest.cpp",
            "app/systemmedia/testing/Fixture.h",
        ):
            self.put(
                path,
                "#include <gtkmm/widget.h>\n#include <ao/library/MusicLibrary.h>\n"
                '#include <ao/yaml/Reflect.h>\nPlaybackTransport transport;\n"data.mdb";\n',
            )
        result = guardrails.audit_architecture_rules(self.root)
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [
                (rule, path)
                for path in production
                for rule in (
                    "system_media_frontend",
                    "managed_state_mechanism",
                    "playback_internal",
                    "frontend_core",
                    "frontend_library_path",
                )
            ],
        )

    def test_legacy_and_sibling_files_cannot_replace_component_roots(self):
        self.put("app/include/ao/i18n/Message.h", "")
        self.put("app/i18n/Message.cpp", "")
        self.put("app/include/ao/desktop/LibraryPath.h", "")
        self.put("app/desktop/LibraryPath.cpp", "")
        self.put("app/desktop/include/ao/Other.h", "")
        self.put("app/desktop/test/LibraryPathTest.cpp", "")
        self.put("app/include/ao/systemmedia/linux/MprisBridge.h", "")
        self.put("app/systemmedia/linux/MprisBridge.cpp", "")
        self.put("app/systemmedia/include/ao/Other.h", "")
        self.put("app/systemmedia/test/linux/MprisBridgeTest.cpp", "")
        self.put("app/cli/Main.cpp", "")
        self.put("frontend/cli/test/MainTest.cpp", "")
        self.put("include/ao/yaml/Reflect.h", "")
        self.put("core/utility/include/ao/Other.h", "")
        self.put("app/tui/Main.cpp", "")
        self.put("frontend/tui/test/MainTest.cpp", "")
        self.put("app/linux-gtk/Main.cpp", "")
        self.put("frontend/linux-gtk/test/MainTest.cpp", "")
        self.put("app/macos-appkit/DesktopMain.mm", "")
        self.put("frontend/macos-appkit/test/AppKitSmokeMain.mm", "")
        self.put("app/windows-winui/MainWindow.xaml.cpp", "")
        self.put("frontend/windows-winui/test/MainTest.cpp", "")
        self.put("frontend/windows-winui/include/ao/winui/Theme.h", "")
        for relative in (
            "app/i18n/include/ao/i18n",
            "app/i18n/src",
            "app/desktop/include/ao/desktop",
            "app/desktop/src",
            "app/systemmedia/include/ao/systemmedia",
            "app/systemmedia/src",
            "core/utility/include/ao/yaml",
            "frontend/cli/src",
            "frontend/linux-gtk/src",
            "frontend/macos-appkit/src",
            "frontend/tui/src",
            "frontend/windows-winui/src",
        ):
            required = self.root / relative
            required.rmdir()
            with self.subTest(relative=relative):
                self.assert_missing_input("ao_application_architecture_audit", required)
            required.mkdir()

    def test_cli_boundaries_cover_the_whole_component_but_not_its_test_helpers(self):
        production = (
            "frontend/cli/src/Main.cpp",
            "frontend/cli/Other.cpp",
            "frontend/cli/include/Command.h",
            "frontend/cli/src/testing/Command.cpp",
        )
        for path in (*production, "frontend/cli/test/MainTest.cpp", "frontend/cli/testing/Command.h"):
            self.put(
                path,
                '#include <ao/i18n/Message.h>\n#include <ao/systemmedia/Adapter.h>\n"data.mdb"; PlaybackTransport t;',
            )
        self.put("frontend/cli/src/Commands.cc", "#include <ao/rt/CoreRuntime.h>")
        result = guardrails.run_audits(self.root, ["ao_application_architecture_audit"])
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [
                (rule, path)
                for path in production
                for rule in ("cli_localization", "system_media_reverse", "frontend_library_path", "playback_internal")
            ]
            + [("unsupported_cpp_suffix", "frontend/cli/src/Commands.cc")],
        )

    @unittest.skipIf(os.name == "nt", "native symlink creation needs separate Windows privileges")
    def test_architecture_scans_required_subtrees_but_not_unrelated_directory_links(self):
        cli = "frontend/cli/src/Main.cc"
        runtime = "app/runtime/src/library/Writer.cpp"
        runtime_header = "app/runtime/include/ao/rt/Writer.h"
        completion = "app/runtime/include/ao/rt/completion/CompletionItem.h"
        catalog = "core/audio/include/ao/audio/OutputCatalog.h"
        yaml = "core/utility/include/ao/yaml/Example.cc"
        i18n_header = "app/i18n/include/ao/i18n/Message.h"
        model = "app/uimodel/src/field/Field.cpp"
        model_header = "app/uimodel/include/ao/uimodel/field/Field.h"
        self.put(cli, "#include <ao/i18n/Message.h>")
        self.put(runtime, "library.writeTransaction(); rt::Signal signal;")
        self.put("app/runtime/src/library/LibraryWriteLane.cpp", "library.writeTransaction();")
        self.put(runtime_header, "library.writeTransaction();")
        self.put(completion, "std::string detail; rt::Signal signal; library.writeTransaction();")
        self.put(catalog, "#include <ao/rt/AppRuntime.h>\nstd::string name;")
        self.put(yaml, "#include <ao/rt/AppRuntime.h>")
        self.put("core/audio/include/ao/audio/Unrelated.cc", "rt::Signal signal;")
        self.put(i18n_header, "#include <ao/systemmedia/Bridge.h>")
        self.put("app/i18n/src/Message.cc", "")
        self.put(model, "#include <gtkmm/widget.h>")
        self.put(model_header, "#include <ao/library/MusicLibrary.h>")
        self.put("app/uimodel/include/ao/Other.cc", "#include <gtkmm/widget.h>")
        for relative in (
            "frontend/cli/src",
            "app/runtime/src",
            "app/runtime/include/ao/rt/completion",
            "app/runtime/include",
            "core/audio/include",
            "core/utility/include",
            "app/i18n/include",
            "app/i18n",
            "app/uimodel/src",
            "app/uimodel/include",
        ):
            self.link_directory(relative)
        (self.root / "frontend/cli/unrelated").symlink_to(self.root / "frontend/cli/src", target_is_directory=True)

        result = guardrails.audit_architecture_rules(self.root)
        self.assertCountEqual(
            [(finding.rule, finding.path) for finding in result.errors],
            [
                ("cli_localization", cli),
                ("unsupported_cpp_suffix", cli),
                ("runtime_write_transaction", runtime),
                ("runtime_write_transaction", runtime_header),
                ("runtime_write_transaction", completion),
                ("completion_detail_copy", completion),
                ("application_signal", completion),
                ("application_signal", runtime),
                ("backend_descriptor_copy", catalog),
                ("core_reverse", catalog),
                ("core_reverse", yaml),
                ("core_yaml_domain", yaml),
                ("unsupported_cpp_suffix", yaml),
                ("system_media_reverse", i18n_header),
                ("unsupported_cpp_suffix", "app/i18n/src/Message.cc"),
                ("uimodel_platform", model),
                ("uimodel_core", model_header),
            ],
        )

    def test_removed_surfaces_follow_public_include_paths_not_basenames(self):
        retired = (
            "app/include/ao/yaml/ConfigTraits.h",
            "include/ao/yaml/ConfigTraits.h",
            "core/utility/include/ao/yaml/ConfigTraits.h",
            "app/runtime/include/ao/yaml/ConfigTraits.h",
            "app/runtime/include/ao/rt/Signal.h",
            "app/include/ao/rt/Subscription.h",
            "include/ao/rt/PlaybackService.h",
            "frontend/cli/include/ao/rt/PlaybackSequenceService.h",
        )
        for path in (
            *retired,
            "app/runtime/src/ao/yaml/ConfigTraits.h",
            "app/runtime/include/ao/rt/ConfigTraits.h",
            "core/utility/test/include/ao/yaml/ConfigTraits.h",
            "app/runtime/testing/include/ao/rt/Signal.h",
            "test/include/ao/rt/Subscription.h",
        ):
            self.put(path, "#pragma once\n")
        result = guardrails.audit_architecture_rules(self.root)
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors], [("removed_surface", path) for path in retired]
        )

    def test_yaml_domain_is_limited_to_the_utility_yaml_headers(self):
        header = "core/utility/include/ao/yaml/Reflect.h"
        self.put(header, "#include <ao/CoreIds.h>")
        self.put("core/utility/include/ao/utility/Path.h", "#include <ao/CoreIds.h>")
        result = guardrails.audit_architecture_rules(self.root)
        self.assertEqual([(f.rule, f.path) for f in result.errors], [("core_yaml_domain", header)])

    def test_contract_and_termination_spelling_boundaries(self):
        examples = (
            (
                "ao_no_c_assert_check",
                ("assert(value)", " assert (value)", "assert\n(value)"),
                "static_assert(value); AO_INVARIANT(value); myassert(value);",
            ),
            (
                "ao_no_raw_gsl_contract_check",
                ("gsl_Expects(value)", " gsl_Ensures (value)", "gsl_Assert\n(value)"),
                "AO_EXPECTS(value); AO_ENSURES(value); AO_INVARIANT(value); mygsl_Assert(value);",
            ),
            (
                "ao_no_unconditional_terminal_check",
                (
                    "AO_EXPECTS(false)",
                    'AO_ENSURES ( false, "message")',
                    "AO_INVARIANT\n(\nfalse)",
                    "std::unreachable()",
                ),
                'AO_EXPECTS(falseValue); AO_ENSURES(value); AO_INVARIANT(condition); AO_FATAL("message");',
            ),
            (
                "ao_no_removed_exception_surface_check",
                ("#include <ao/Exception.h>", "ExceptionFormat<int> error", "throwException(value)"),
                "std::exception; std::current_exception(); throwOperationCancelled(); throwExceptionResult;",
            ),
            (
                "ao_no_raw_fatal_primitive_check",
                ("std::terminate()", "std::abort ()", "std::quick_exit(1)", "std::_Exit(1)", "::abort()", "_Exit(1)"),
                'AO_FATAL("context"); std::exit(0); worker.abort(); worker->terminate(); application::abort();',
            ),
        )
        # Separate files ensure each forbidden spelling must independently fail;
        # one early match cannot conceal a broken alternative later in the file.
        for audit, rejected, allowed in examples:
            for index, spelling in enumerate(rejected):
                with self.subTest(audit=audit, spelling=spelling):
                    self.assert_audit(audit, f"app/Violation{index}.cpp", spelling, allowed)

    def test_raw_fatal_exception_is_limited_to_the_utility_backend(self):
        self.put("core/utility/src/Fatal.cpp", "std::abort();")
        rejected = ("core/utility/Fatal.cpp", "core/utility/src/Other.cpp", "app/core/utility/src/Fatal.cpp")
        for path in rejected:
            self.put(path, "std::abort();")
        result = guardrails.run_audits(self.root, ["ao_no_raw_fatal_primitive_check"])
        self.assertCountEqual([f.path for f in result.errors], rejected)

    def test_library_logical_ports_allow_only_declarations_and_implementation_owners(self):
        audit = "ao_library_logical_writer_boundary_check"
        for rejected, allowed in (
            (
                '#include "library/PhysicalStoreAccess.h"',
                "class PhysicalStoreAccess; friend class detail::PhysicalStoreAccess;",
            ),
            ("struct ao::library::detail::PhysicalStoreAccess\n{", "PhysicalStoreAccessibility value;"),
            ("detail::PhysicalStoreAccess::writer(store, transaction)", "class PhysicalStoreAccess;"),
            ('#include "TrackWrite.h"', "TrackWriteResult value;"),
            ("createPreparedTrackRecord(writer, hot, cold)", "xcreatePreparedTrackRecord(writer, hot, cold)"),
            ("updatePreparedHotTrackRecord (writer, id, hot)", "createPreparedTrackRecordResult value;"),
            ("options.optInjectedCommitFailure", "xoptInjectedCommitFailure"),
            ("recordOpenValidationTrackRow()", "OpenValidationMetricsPolicy policy;"),
            (
                "using Access = ao::library::detail::WriteTransactionAccess;",
                "friend class ::ao::library::detail::WriteTransactionAccess; class WriteTransactionAccess;",
            ),
        ):
            with self.subTest(rejected=rejected):
                self.assert_audit(audit, "app/Violation.cpp", rejected, allowed)
        for path in (
            "test/fixture/core/library/src/Escape.cpp",
            "core/library/src/nested/Deep.cpp",
            "core/library/src/detail/nested/Deep.cpp",
            "core/library/include/ao/library/WriteTransaction.h",
            "core/library/test/WriteTransactionAccess.h",
            "app/runtime/src/library/Escape.cpp",
        ):
            with self.subTest(path=path):
                self.assert_audit(
                    audit,
                    path,
                    "using Access = WriteTransactionAccess;",
                    "friend class detail::WriteTransactionAccess;",
                )

    def test_storage_exceptions_do_not_follow_nested_copies(self):
        owners = {
            "core/library/src": (
                ("PhysicalStoreAccess.h", "physical_access", "struct PhysicalStoreAccess {"),
                ("TrackWriter.cpp", "track_encoding", "createPreparedTrackRecord(writer);"),
                ("WriteTransaction.cpp", "commit_failure_injection", "optInjectedCommitFailure"),
                ("MusicLibrary.cpp", "open_validation_metrics", "OpenValidationMetrics metrics;"),
                ("detail/LibraryError.cpp", "write_transaction_access", "using T = WriteTransactionAccess;"),
            ),
            "core/library/include/ao/library": (
                ("WriteTransaction.h", "commit_failure_injection", "optInjectedCommitFailure"),
            ),
            "core/lmdb/src": (
                ("detail/ReadFaultInjection.h", "read_fault_injection", "ReadFaultInjection"),
                ("Transaction.cpp", "database_open_admission_probe", "DatabaseOpenAdmissionProbe"),
                ("Database.cpp", "unvalidated_database", "UnvalidatedDatabase"),
            ),
        }
        expected = []
        for current, examples in owners.items():
            for name, rule, text in examples:
                self.put(f"{current}/{name}", text)
                for path in (f"app/fixture/{current}/{name}", f"{current}/nested/{name}"):
                    self.put(path, text)
                    expected.append((rule, path))
        public = "core/lmdb/include/ao/lmdb/detail/ReadFaultInjection.h"
        self.put(public, "ReadFaultInjection")
        expected.append(("read_fault_injection", public))
        self.put("core/lmdb/test/DatabaseTest.cpp", "ReadFaultInjection")
        result = guardrails.run_audits(self.root)
        self.assertCountEqual([(f.rule, f.path) for f in result.errors], expected)

    def test_test_seams_stay_out_of_production_but_are_available_to_tests(self):
        for audit, identifier, owner in (
            (
                "ao_lmdb_read_fault_injection_boundary_check",
                "ReadFaultInjection",
                "core/lmdb/src/detail/ThrowError.cpp",
            ),
            (
                "ao_lmdb_database_open_admission_probe_boundary_check",
                "DatabaseOpenAdmissionProbe",
                "core/lmdb/src/detail/DatabaseOpenAdmissionProbe.h",
            ),
            ("ao_lmdb_unvalidated_database_boundary_check", "UnvalidatedDatabase", "core/library/src/MusicLibrary.cpp"),
            (
                "ao_gtk_field_grid_operation_probe_boundary_check",
                "TrackFieldGridOperationProbe",
                "frontend/linux-gtk/src/layout/component/track/TrackFieldGridComponent.cpp",
            ),
        ):
            with self.subTest(audit=audit):
                for spelling in (f'#include "private/{identifier}.h"', f"auto seam = {identifier}{{}};"):
                    self.assert_audit(audit, "app/Violation.cpp", spelling, f"{identifier}Policy policy;")
                self.assert_audit(audit, f"app/fixture/{owner}", f"{identifier} seam;", "")
                self.put(owner, f"{identifier} seam;")
                self.put("test/SeamTest.cpp", f"{identifier} seam;")
                self.assertTrue(guardrails.run_audits(self.root, [audit]).ok)
                (self.root / owner).unlink()

    def test_dependency_direction_covers_media_and_library_production_but_not_tests(self):
        for audit, component, rejected, allowed in (
            (
                "ao_media_boundary_check",
                "media",
                "#include <ao/library/MusicLibrary.h>",
                "#include <ao/utility/Path.h>",
            ),
            (
                "ao_library_media_file_boundary_check",
                "library",
                '# include "ao/media/file/File.h"',
                "#include <ao/media/opus/Header.h>",
            ),
        ):
            root = f"core/{component}"
            self.put(f"{root}/test/BoundaryTest.cpp", rejected)
            self.put(f"{root}/testing/Fixture.h", rejected)
            for path in (f"include/ao/{component}/Boundary.h", "src/Boundary.cpp", "Other.h", "src/test/Other.cpp"):
                with self.subTest(audit=audit, path=path):
                    self.assert_audit(audit, f"{root}/{path}", rejected, allowed)

    @unittest.skipIf(os.name == "nt", "native symlink creation needs separate Windows privileges")
    def test_dependency_direction_reports_checkout_paths_through_linked_roots(self):
        for component, audit, rejected in (
            ("media", "ao_media_boundary_check", "#include <ao/library/MusicLibrary.h>"),
            ("library", "ao_library_media_file_boundary_check", "#include <ao/media/file/File.h>"),
        ):
            with self.subTest(component=component):
                root = f"core/{component}"
                paths = (f"{root}/include/ao/{component}/Boundary.h", f"{root}/src/Boundary.cpp")
                for path in (*paths, f"{root}/unrelated/Boundary.cpp"):
                    self.put(path, rejected)
                for directory in ("include", "src", "unrelated"):
                    self.link_directory(f"{root}/{directory}")
                result = guardrails.run_audits(self.root, [audit])
                self.assertCountEqual([finding.path for finding in result.errors], paths)

    def test_legacy_roots_cannot_replace_media_or_library_boundary_inputs(self):
        for audit, required, legacy in (
            ("ao_media_boundary_check", "core/media/include/ao/media", "include/ao/media"),
            ("ao_media_boundary_check", "core/media/src", "lib/media"),
            ("ao_library_media_file_boundary_check", "core/library/include/ao/library", "include/ao/library"),
            ("ao_library_media_file_boundary_check", "core/library/src", "lib/library"),
        ):
            (self.root / legacy).mkdir(parents=True)
            (self.root / required).rmdir()
            with self.subTest(required=required):
                self.assert_missing_input(audit, self.root / required)
            (self.root / required).mkdir()

    def test_legacy_uimodel_files_cannot_replace_the_component_roots(self):
        self.put("app/include/ao/uimodel/field/TrackRowField.h", "")
        self.put("app/uimodel/field/TrackRowField.cpp", "")
        self.put("test/uimodel/field/TrackRowFieldTest.cpp", "")
        for area in ("include/ao/uimodel", "src", "test", "testing"):
            with self.subTest(area=area):
                required = self.root / "app/uimodel" / area
                required.rmdir()
                if area in ("include/ao/uimodel", "src"):
                    with self.assertRaises(guardrails.AuditInputError) as error:
                        guardrails.audit_architecture_rules(self.root)
                    self.assertIn(str(required), str(error.exception))
                else:
                    self.assertTrue(guardrails.audit_architecture_rules(self.root).ok)
                self.assert_missing_input("ao_application_architecture_audit", required)
                required.mkdir()

    @unittest.skipIf(os.name == "nt", "native symlink creation needs separate Windows privileges")
    def test_architecture_scans_linked_uimodel_test_trees(self):
        paths = ("app/uimodel/test/Signal.cc", "app/uimodel/testing/Signal.cc")
        for path in paths:
            self.put(path, "rt::Signal signal;")
            self.link_directory(path.rsplit("/", 1)[0])
        (self.root / "app/uimodel/other").symlink_to("test", target_is_directory=True)

        result = guardrails.run_audits(self.root, ["ao_application_architecture_audit"])
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [(rule, path) for path in paths for rule in ("application_signal", "unsupported_cpp_suffix")],
        )

    def test_uimodel_production_boundaries_do_not_apply_to_either_test_tree(self):
        production = (
            "app/uimodel/include/ao/uimodel/field/TrackRowField.h",
            "app/uimodel/src/field/TrackRowField.cpp",
            "app/uimodel/field/Other.cpp",
            "app/uimodel/include/ao/Other.h",
        )
        tests = (
            "app/uimodel/test/field/TrackRowFieldTest.cpp",
            "app/uimodel/testing/library/presentation/TrackPresentationTestSupport.h",
        )
        code = (
            "#include <ao/library/MusicLibrary.h>\n#include <ao/systemmedia/Bridge.h>\n"
            '#include <ao/yaml/Reflect.h>\n"folder-symbolic"; PlaybackTransport transport; rt::Signal signal;'
        )
        for path in (*production, *tests):
            self.put(path, code)
        result = guardrails.run_audits(self.root, ["ao_application_architecture_audit"])
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [("application_signal", path) for path in (*production, *tests)]
            + [
                (rule, path)
                for path in production
                for rule in (
                    "uimodel_core",
                    "uimodel_platform",
                    "system_media_reverse",
                    "managed_state_mechanism",
                    "playback_internal",
                )
            ],
        )

    def test_uimodel_layout_and_neutrality_cover_independent_feature_trees(self):
        paths = (
            "app/uimodel/include/ao/uimodel/Outside.h",
            "app/uimodel/src/test/Outside.cpp",
            "app/uimodel/test/Outside.cpp",
            "app/uimodel/testing/Outside.h",
        )
        for path in paths:
            self.put(path, "Gtk::Widget widget;")
        result = guardrails.run_audits(self.root, ["ao_application_architecture_audit"])
        self.assertCountEqual(
            [(f.rule, f.path) for f in result.errors],
            [(rule, path) for path in paths for rule in ("uimodel-organization", "uimodel-neutrality")],
        )

    def test_runtime_policy_requires_both_production_roots_even_with_legacy_files(self):
        self.put("app/include/ao/rt/TrackField.h", "")
        self.put("app/runtime/Legacy.cpp", "")
        for relative in ("app/runtime/include/ao/rt", "app/runtime/src"):
            with self.subTest(relative=relative):
                required = self.root / relative
                moved = required.rename(self.root / "moved")
                self.assert_missing_input("ao_application_architecture_audit", required)
                moved.rename(required)

    def test_runtime_policy_separates_public_surface_production_and_test_contracts(self):
        public = "app/runtime/include/ao/rt/Library.h"
        production = (
            public,
            "app/runtime/src/library/Library.cpp",
            "app/runtime/library/LibraryWriteLane.cpp",
            "app/runtime/include/ao/Other.h",
            "app/runtime/src/test/Other.cpp",
        )
        code = (
            '#include "runtime/library/LibraryYamlImporter.h"\n#include <ao/systemmedia/Bridge.h>\n'
            '#include <ao/yaml/Reflect.h>\n"folder-symbolic"; PlaybackTransport transport; library.writeTransaction();'
        )
        for path in (*production, "app/runtime/test/LibraryTest.cpp", "app/runtime/testing/Fixture.h"):
            self.put(path, code)
        result = guardrails.audit_architecture_rules(self.root)
        self.assertCountEqual(
            [(finding.rule, finding.path) for finding in result.errors],
            [(rule, public) for rule in ("runtime_public", "runtime_mechanism_surface", "playback_internal")]
            + [
                (rule, path)
                for path in production
                for rule in (
                    "runtime_write_transaction",
                    "system_media_reverse",
                    "managed_state_mechanism",
                    "lower_presentation_vocabulary",
                )
            ],
        )

    def test_application_policy_retains_signal_names_and_playback_only_command_access(self):
        audit = "ao_application_architecture_audit"
        for spelling in ("rt::Signal", "ao::rt::Subscription", "::ao::rt::Signal"):
            self.assert_audit(
                audit,
                "app/runtime/src/Signal.cpp",
                spelling,
                "rt::SignalRouter; rt::SubscriptionScope; Chart::Signal; other::rt::Signal;",
            )
        for spelling in (
            "runtime.library().commands()",
            "_library.commands()",
            "libraryPtr->commands()",
            "lib.commands()",
            "playbackLibrary.commands()",
        ):
            self.assert_audit(
                audit,
                "frontend/tui/src/Commands.cpp",
                spelling,
                "runtime.playback().commands(); _playback.commands(); playbackPtr->commands();",
            )
        writer = "app/runtime/src/library/LibraryWriteLane.cpp"
        self.put(writer, "library.writeTransaction();")
        for path in ("app/runtime/src/library/Lookalike.cpp", f"app/runtime/src/nested/{writer}"):
            self.assert_audit(audit, path, "library.writeTransaction();", "library.readTransaction();")

    def test_frontend_core_rejects_the_library_command_type_and_header(self):
        audit = "ao_application_architecture_audit"
        path = "frontend/tui/src/Commands.cpp"
        self.assert_audit(audit, path, "rt::LibraryCommands& writer;", "rt::Library const& reader;")
        self.assert_audit(
            audit, path, "#include <ao/rt/library/LibraryCommands.h>", "#include <ao/rt/library/Library.h>"
        )

    def test_disabled_gtk_probe_does_not_disable_cross_frontend_architecture_policy(self):
        self.put("frontend/linux-gtk/test/ProbeTest.cpp", "AppRuntime& runtime; TrackFieldGridOperationProbe probe;")
        self.put("frontend/linux-gtk/src/app/MainWindow.cpp", "AppRuntime& runtime;")
        path = self.put("frontend/linux-gtk/src/Probe.cpp", "TrackFieldGridOperationProbe probe;")
        enabled = guardrails.run(self.root, self.output, "linux")
        self.assertEqual(enabled.exit_code, 1)
        report = json.loads(enabled.report_path.read_text())
        self.assertEqual(report["failed"], ["ao_gtk_field_grid_operation_probe_boundary_check"])
        disabled = guardrails.run(self.root, self.output, "linux", gtk=False)
        self.assertEqual(disabled.exit_code, 0)
        report = json.loads(disabled.report_path.read_text())
        self.assertEqual(report["failed"], [])
        self.assertFalse(next(a for a in report["inventory"] if a["condition"] == "gtk")["enabled"])
        path.write_text("", encoding="utf-8")
        self.put("frontend/linux-gtk/app/MainWindow.cpp", "AppRuntime& runtime;")
        result = guardrails.run(self.root, self.output, "windows")
        self.assertEqual(result.exit_code, 1)
        self.assertEqual({f.audit for f in result.errors}, {"ao_application_architecture_audit"})
        self.assertIn("gtk-leaf", {f.rule for f in result.errors})

    def test_receipt_records_all_blockers_and_missing_inputs_fail_closed(self):
        self.put("app/Assert.cpp", "assert(value);")
        self.put("core/media/src/Dependency.cpp", "#include <ao/library/MusicLibrary.h>")
        self.put("app/runtime/include/ao/rt/Signal.h", "")
        result = guardrails.run(self.root, self.output, "macos")
        report = json.loads(result.report_path.read_text())
        self.assertEqual(
            set(report["failed"]),
            {"ao_no_c_assert_check", "ao_media_boundary_check", "ao_application_architecture_audit"},
        )
        self.assertEqual(report["advisory"], [])
        self.assertEqual(report["warnings"], [])
        self.assertIn("removed_surface", {finding["rule"] for finding in report["errors"]})
        (self.root / "tool").rmdir()
        result = guardrails.run(self.root, self.output, "linux")
        self.assertNotEqual(result.exit_code, 0)
        self.assertIn("audit_input", {finding.rule for finding in result.errors})
        with self.assertRaisesRegex(guardrails.AuditInputError, "unknown or disabled"):
            guardrails.run_audits(self.root, ["ao_not_a_real_check"])

    def test_cli_writes_its_machine_readable_receipt_without_external_tools(self):
        result = subprocess.run(
            [
                sys.executable,
                str(PROJECT_ROOT / "script/ao/guardrails.py"),
                "--source-root",
                str(self.root),
                "--output-dir",
                str(self.output),
                "--platform",
                "linux",
            ],
            env={**os.environ, "PATH": ""},
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(json.loads((self.output / "guardrails.json").read_text())["errors"], [])


if __name__ == "__main__":
    unittest.main()
