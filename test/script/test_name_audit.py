"""Tests for class/file role naming audit."""

import tempfile
import unittest
from pathlib import Path

from ao.portal import name_audit


class NameAuditTest(unittest.TestCase):
    def test_accepts_role_names_in_expected_layers(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            files = {
                "app/uimodel/include/ao/uimodel/field/FooViewModel.h": "class FooViewModel final {};",
                "app/uimodel/src/field/BarViewModel.cpp": "class BarViewModel final {};",
                "app/uimodel/test/field/ModelTest.cpp": "class StubViewModel final {};",
                "app/uimodel/testing/library/presentation/Fixture.h": "class FakeViewModel final {};",
                "app/runtime/include/ao/rt/PublicService.h": "class PublicService final {};",
                "app/runtime/src/FooService.cpp": "class FooService final {};",
                "frontend/linux-gtk/src/FooController.h": "class FooController final {};",
                "app/systemmedia/include/ao/systemmedia/linux/PublicBridge.h": "class PublicBridge final {};",
                "app/systemmedia/src/linux/ProtocolBridge.h": "class ProtocolBridge final {};",
                "app/systemmedia/test/linux/Fixture.h": "class FakeBridge final {};",
                "app/systemmedia/testing/Fixture.h": "class StubBridge final {};",
                "frontend/linux-gtk/test/layout/components/FooComponentTest.cpp": "class FakeComponent final {};",
                "frontend/windows-winui/src/track/TrackListController.h": "class TrackListController final {};",
                "frontend/windows-winui/src/layout/FooComponent.h": "class FooComponent final {};",
                "frontend/windows-winui/test/Fixture.h": "class FakeHost final {};",
                "frontend/windows-winui/testing/layout/Fixture.h": "class FakeComponent final {};",
                "app/runtime/test/FakeService.cpp": "class FakeService final {};",
                "app/runtime/testing/SpyService.h": "class SpyService final {};",
                "frontend/linux-gtk/src/layout/FooComponent.cpp": "class FooComponent final {};",
                "frontend/windows-winui/test/layout/FooComponentTest.cpp": "class FooComponent final {};",
                "frontend/tui/src/input/FooController.h": "class FooController final {};",
                "frontend/tui/test/platform/Host.h": "class FakeHost final {};",
                "frontend/tui/testing/Panel.h": "class FakePanel final {};",
            }
            for name, source in files.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(source, encoding="utf-8")

            issues = name_audit.audit_paths([], root)

        self.assertEqual(issues, [])

    def test_component_helpers_and_doubles_are_scoped_to_test_trees(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            helpers = [
                root / "testing/ProcessHelpers.h",
                root / "core/audio/test/StreamHelpers.h",
                root / "app/runtime/testing/RuntimeHelpers.h",
                root / "frontend/cli/test/support/CommandHelpers.h",
            ]
            production = root / "core/audio/src/test/StreamHelpers.h"
            files = sorted([*helpers, production])
            for path in files:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("class FakeSource final {};", encoding="utf-8")

            through_test = "core/audio/test/../src/test/StreamHelpers.h"
            for selection in ([], ["."], [str(path) for path in files], [".", through_test]):
                with self.subTest(selection=selection):
                    self.assertEqual(name_audit.resolve_files(selection, root), files)
                    self.assertEqual(
                        [(issue.path, issue.kind) for issue in name_audit.audit_paths(selection, root)],
                        [(production, "generic-file"), (production, "test-double")],
                    )

    def test_reports_generic_files_role_drift_and_production_test_doubles(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            controller = "class BadController final {};"
            component = "class BadComponent final {};"
            files = [
                ("app/FooUtils.h", "struct Foo final {};", "generic-file"),
                ("app/FooHelpers.h", "struct Foo final {};", "generic-file"),
                ("core/audio/src/BadController.cpp", controller, "role-location"),
                ("app/linux-gtk/BadController.h", controller, "role-location"),
                ("test/linux-gtk/BadController.h", controller, "role-location"),
                ("frontend/linux-gtk/include/BadController.h", controller, "role-location"),
                ("app/windows-winui/BadController.h", controller, "role-location"),
                ("test/winui/layout/BadComponent.h", component, "role-location"),
                ("frontend/windows-winui/include/BadController.h", controller, "role-location"),
                ("frontend/windows-winui/layout/BadComponent.h", component, "role-location"),
                ("frontend/windows-winui/src/BadComponent.h", component, "role-location"),
                ("app/windows/src/BadController.h", controller, "role-location"),
                ("app/tui/BadController.h", controller, "role-location"),
                ("test/tui/BadController.h", controller, "role-location"),
                ("frontend/tui/include/BadController.h", controller, "role-location"),
                ("core/audio/include/ao/audio/FakeBackend.h", "class FakeBackend final {};", "test-double"),
                ("core/audio/include/ao/audio/SpyProbe.h", "class SpyProbe final {};", "test-double"),
                ("lib/audio/BadController.cpp", controller, None),
                ("include/ao/audio/FakeBackend.h", "class FakeBackend final {};", None),
            ]
            for name, source, _ in files:
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(source, encoding="utf-8")

            issues = name_audit.audit_paths([], root)

        self.assertCountEqual(
            [(issue.path, issue.kind) for issue in issues],
            [(root / name, kind) for name, _, kind in files if kind is not None],
        )

    def test_shared_media_bridge_location_does_not_admit_runtime_or_sibling_bridges(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            paths = [
                root / "app/runtime/src/ProtocolBridge.h",
                root / "app/systemmedia/include/ao/OtherBridge.h",
                root / "app/systemmedia/linux/ProtocolBridge.h",
            ]
            for path in paths:
                path.parent.mkdir(parents=True)
                path.write_text("class ProtocolBridge final {};", encoding="utf-8")

            issues = name_audit.audit_paths([], root)

        self.assertCountEqual(
            [(issue.path, issue.kind) for issue in issues], [(path, "role-location") for path in paths]
        )

    def test_ignores_lint_fixtures(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            fixture = root / "test" / "lint" / "fixture" / "aobus" / "BadUtils.h"
            fixture.parent.mkdir(parents=True)
            fixture.write_text("class BadController final {};", encoding="utf-8")

            for selection in ([], ["test"], [str(fixture)]):
                with self.subTest(selection=selection):
                    self.assertEqual(name_audit.audit_paths(selection, root), [])

    def test_reports_every_test_access_definition_but_not_forward_declarations(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            files = {
                "core/audio/include/ao/audio/PlaybackTransport.h": "struct PlaybackTransportTestAccess;",
                "app/runtime/src/TestAccess.cpp": "class TestAccess final {};",
                "app/runtime/testing/AppRuntimeTestSupport.h": "class RuntimeTestAccess final {};",
            }
            for name, source in files.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(source, encoding="utf-8")

            issues = name_audit.audit_paths([], root)

        self.assertEqual(
            [(issue.path.relative_to(root).as_posix(), issue.kind, issue.message) for issue in issues],
            [
                (
                    "app/runtime/src/TestAccess.cpp",
                    "test-access",
                    "*TestAccess types are banned; use public behavior or inject collaborators "
                    "through a production composition seam",
                ),
                (
                    "app/runtime/testing/AppRuntimeTestSupport.h",
                    "test-access",
                    "*TestAccess types are banned; use public behavior or inject collaborators "
                    "through a production composition seam",
                ),
            ],
        )


if __name__ == "__main__":
    unittest.main()
