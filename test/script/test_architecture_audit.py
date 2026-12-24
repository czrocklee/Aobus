"""Tests for the declarative application architecture audit.

The policy oracle is the shared Python backend (ao.portal.guardrails); these
cases prove rule adjudication over a governed fixture tree, the generic
forbidden-include adapter, and UIModel frontend neutrality.
"""

import tempfile
import unittest
from pathlib import Path

from ao.portal import guardrails


class ArchitectureAuditTest(unittest.TestCase):
    def test_rule_examples_are_adjudicated_by_the_self_test(self):
        guardrails.architecture_self_test()

    def test_audit_reports_all_violations_from_a_governed_source_tree(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            source_root = Path(temp_dir)
            public_field = "app/uimodel/include/ao/uimodel/field"
            source_field = "app/uimodel/src/field"
            media_public = "app/systemmedia/include/ao/systemmedia/linux"
            media_src = "app/systemmedia/src/linux"
            for relative_dir in (
                "app/desktop/include/ao/desktop",
                "app/i18n/include/ao/i18n",
                "app/runtime/include/ao/rt",
                media_public,
                public_field,
                source_field,
                "app/desktop/src",
                "app/i18n/src",
                "app/runtime/src",
                "frontend/linux-gtk/src",
                media_src,
                "frontend/macos-appkit/src",
                "frontend/windows-winui/src",
                "frontend/tui/src",
                "frontend/cli/src",
                "core/audio/include/ao/audio",
                "core/utility/include/ao/yaml",
                "test",
                "testing",
            ):
                (source_root / relative_dir).mkdir(parents=True, exist_ok=True)

            for relative_file in (
                "app/runtime/include/ao/rt/TrackField.h",
                "app/runtime/include/ao/rt/TrackPresentation.h",
                "app/runtime/include/ao/rt/completion/CompletionItem.h",
                "frontend/tui/src/input/EventController.h",
                f"{media_src}/input/EventController.h",
            ):
                path = source_root / relative_file
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()

            violation = source_root / "frontend/tui/src/Violation.cpp"
            violation.write_text("#include <ao/rt/CoreRuntime.h>\n", encoding="utf-8")
            violation.with_suffix(".mm").write_text("#include <ao/rt/CoreRuntime.h>\n", encoding="utf-8")
            media = source_root / media_src
            (media / "Gui.cpp").write_text("#include <gtkmm/widget.h>\n", encoding="utf-8")
            (media / "Native.cpp").write_text("#include <giomm/file.h>\n", encoding="utf-8")
            (media / "Umbrella.cpp").write_text("#include <gtkmm.h>\n", encoding="utf-8")
            (media / "GdkUmbrella.mm").write_text('#import "gdkmm.h"\n', encoding="utf-8")
            (media / "TuiComponent.cpp").write_text("#include <ftxui/component/component.hpp>\n", encoding="utf-8")
            (media / "TuiDom.mm").write_text('#import "ftxui/dom/elements.hpp"\n', encoding="utf-8")
            (media / "Documented.h").write_text(
                "// #include <gtkmm.h>\n// #include <ftxui/component/component.hpp>\n"
                '/*\n#include <gdkmm.h>\n#include <gtk/gtk.h>\n#import "ftxui/dom/elements.hpp"\n*/\n'
                "#include <giomm.h>\n#include <glibmm.h>\n",
                encoding="utf-8",
            )
            (media / "WinUi.cpp").write_text("#include <winrt/Microsoft.UI.Dispatching.h>\n", encoding="utf-8")
            (source_root / media_public / "Frontend.h").write_text(
                '#include "tui/input/EventController.h"\n#include <ao/yaml/Reflect.h>\n', encoding="utf-8"
            )
            (media / "Input.cpp").write_text('#include "input/EventController.h"\n', encoding="utf-8")
            (media / "Os.cpp").write_text(
                "#include <winrt/Windows.Media.h>\n#import <MediaPlayer/MediaPlayer.h>\n", encoding="utf-8"
            )
            (source_root / "app/runtime/src/Reverse.cpp").write_text(
                '#include "systemmedia/linux/MprisBusSession.h"\n', encoding="utf-8"
            )
            (source_root / "frontend/cli/src/Reverse.cpp").write_text(
                '#include "ao/systemmedia/linux/MprisBridge.h"\n', encoding="utf-8"
            )
            (source_root / public_field / "Reverse.h").write_text(
                "#include <ao/systemmedia/macos/MediaPlayerAdapter.h>\n", encoding="utf-8"
            )
            descriptor = "core/audio/include/ao/audio/OutputCatalog.h"
            (source_root / descriptor).write_text("std::string description{};\n", encoding="utf-8")
            yaml_header = "core/utility/include/ao/yaml/Reflect.h"
            (source_root / yaml_header).write_text("#include <spdlog/spdlog.h>\n", encoding="utf-8")
            managed_state_violation = source_root / "frontend/tui/src/ManagedState.def"
            managed_state_violation.write_text("#include <ao/yaml/Reflect.h>\n", encoding="utf-8")
            suffix_violation = source_root / "frontend/tui/src/Unsupported.cc"
            suffix_violation.write_text("// unsupported suffix\n", encoding="utf-8")
            suffix_violation.with_suffix(".m").write_text("// unsupported suffix\n", encoding="utf-8")
            (source_root / source_field / "Native.mm").write_text("#import <AppKit/AppKit.h>\n", encoding="utf-8")
            (source_root / source_field / "NativeModule.h").write_text(
                "@import Foundation.NSString;\n", encoding="utf-8"
            )
            (source_root / source_field / "Documented.h").write_text(
                "// @import AppKit;\n/*\n@import Foundation;\n*/\n", encoding="utf-8"
            )
            core_value_includes = (
                "#include <ao/library/RecordingDate.h>\n"
                '#include "ao/library/RecordingDate.h"\n'
                "#include <ao/library/Credits.h>\n"
                '#include "ao/library/Credits.h"\n'
            )
            core_values = (f"{public_field}/CoreValues.h", f"{source_field}/CoreValues.cpp")
            for relative_file in core_values:
                (source_root / relative_file).write_text(core_value_includes, encoding="utf-8")

            uimodel_core_rejections = {
                "MusicLibrary": "#include <ao/library/MusicLibrary.h>\n",
                "TrackView": '#include "ao/library/TrackView.h"\n',
                "TrackBuilder": '#include "ao/library/TrackBuilder.h"\n',
                "ListStore": '#include "ao/library/ListStore.h"\n',
                "ResourceStore": '#include "ao/library/ResourceStore.h"\n',
                "DictionaryStore": '#include "ao/library/DictionaryStore.h"\n',
                "FileManifestStore": '#include "ao/library/FileManifestStore.h"\n',
                "DateSuffix": "#include <ao/library/RecordingDate.hpp>\n",
                "DateExtension": '#include "ao/library/RecordingDate.h.extra"\n',
                "DateTraversal": '#include "ao/library/RecordingDate.h/../MusicLibrary.h"\n',
                "RetiredMusicians": "#include <ao/library/Musicians.h>\n",
                "CreditsPrefix": '#include "ao/library/CreditsExtra.h"\n',
                "CreditsChild": '#include "ao/library/Credits.h/TrackView.h"\n',
                "CreditsDetail": '#include "ao/library/detail/Credits.h"\n',
                "LibraryTraversal": '#include "ao/library/../lmdb/Transaction.h"\n',
                "Lmdb": '#include "ao/lmdb/Transaction.h"\n',
                "Player": "#include <ao/audio/Player.h>\n",
                "Backend": '#include "ao/audio/Backend.h"\n',
                "Engine": "#include <ao/audio/Engine.h>\n",
                "AudioBackend": '#include "ao/audio/backend/Backend.h"\n',
                "AudioDetail": "#include <ao/audio/detail/Control.h>\n",
                "DateDelimiter": '#include <ao/library/RecordingDate.h"\n',
                "CreditsDelimiter": '#include "ao/library/Credits.h>\n',
                "WriteTransaction": "ao::library::WriteTransaction& transaction;\n",
                "WritableLibrary": "ao::library::WritableMusicLibrary& library;\n",
            }
            # Each file starts with all four allowed forms: filtering them must
            # not swallow a later forbidden include or write-authority reference.
            for name, forbidden_source in uimodel_core_rejections.items():
                (source_root / source_field / f"CoreValuesThen{name}.cpp").write_text(
                    core_value_includes + "\n" + forbidden_source, encoding="utf-8"
                )

            (source_root / "frontend/macos-appkit/src/Violation.mm").write_text(
                "#include <ao/rt/CoreRuntime.h>\n#include <ao/yaml/Reflect.h>\n"
                'PlaybackTransport* transport;\nauto database = "data.mdb";\n',
                encoding="utf-8",
            )

            result = guardrails.audit_architecture_rules(source_root)

        findings = {(finding.rule, finding.path) for finding in result.errors}
        self.assertEqual(len(result.errors), 24 + len(uimodel_core_rejections))
        self.assertIn(("backend_descriptor_copy", descriptor), findings)
        self.assertIn(("core_yaml_domain", yaml_header), findings)
        for relative_file in core_values:
            self.assertNotIn(relative_file, {path for _, path in findings})
        for name in uimodel_core_rejections:
            self.assertIn(("uimodel_core", f"{source_field}/CoreValuesThen{name}.cpp"), findings)
        self.assertIn(("system_media_frontend", f"{media_public}/Frontend.h"), findings)
        for name in ("Gui.cpp", "Umbrella.cpp", "GdkUmbrella.mm", "TuiComponent.cpp", "TuiDom.mm", "WinUi.cpp"):
            self.assertIn(("system_media_frontend", f"{media_src}/{name}"), findings)
        for name in ("Native.cpp", "Documented.h", "Os.cpp", "Input.cpp"):
            self.assertNotIn(("system_media_frontend", f"{media_src}/{name}"), findings)
        for reverse in ("app/runtime/src/Reverse.cpp", "frontend/cli/src/Reverse.cpp", f"{public_field}/Reverse.h"):
            self.assertIn(("system_media_reverse", reverse), findings)
        self.assertIn(("frontend_core", "frontend/tui/src/Violation.cpp"), findings)
        self.assertIn(("frontend_core", "frontend/tui/src/Violation.mm"), findings)
        self.assertIn(("managed_state_mechanism", "frontend/tui/src/ManagedState.def"), findings)
        self.assertIn(("managed_state_mechanism", f"{media_public}/Frontend.h"), findings)
        self.assertIn(("unsupported_cpp_suffix", "frontend/tui/src/Unsupported.cc"), findings)
        self.assertIn(("unsupported_cpp_suffix", "frontend/tui/src/Unsupported.m"), findings)
        self.assertIn(("uimodel_platform", f"{source_field}/Native.mm"), findings)
        self.assertIn(("uimodel_platform", f"{source_field}/NativeModule.h"), findings)
        self.assertNotIn(("uimodel_platform", f"{source_field}/Documented.h"), findings)
        for rule in ("frontend_core", "managed_state_mechanism", "playback_internal", "frontend_library_path"):
            self.assertIn((rule, "frontend/macos-appkit/src/Violation.mm"), findings)
        self.assertTrue(any("use .cpp, .mm, .h, .hpp, or .def" in finding.detail for finding in result.errors))


class ForbiddenIncludeGuardrailTest(unittest.TestCase):
    def test_guardrail_checks_objective_cpp_sources(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            (root / "Boundary.mm").write_text("#include <forbidden/Api.h>\n", encoding="utf-8")
            result = guardrails.scan_forbidden([root], forbidden="forbidden/Api.h")
        self.assertFalse(result.ok)
        self.assertIn("Forbidden dependency in", result.errors[0].rule)
        self.assertIn("Boundary.mm", result.errors[0].path)

    def test_default_forbidden_include_regex_rejects_gtk_and_allows_shared_headers(self):
        for directive, include, rejected in (
            (directive, include, rejected)
            for directive in ("include", "import")
            for include, rejected in (("gtkmm/widget.h", True), ("ao/uimodel/field/TrackRowField.h", False))
        ):
            with self.subTest(directive=directive, include=include), tempfile.TemporaryDirectory() as temp_dir:
                root = Path(temp_dir)
                (root / "Boundary.mm").write_text(f"#{directive} <{include}>\n", encoding="utf-8")
                result = guardrails.scan_forbidden([root])
            self.assertEqual(not result.ok, rejected, result.errors)
            if rejected:
                self.assertIn("Forbidden dependency in", result.errors[0].rule)


class UimodelFrontendNeutralityTest(unittest.TestCase):
    def run_fixture(self, filename: str, source: str, *, create_source_root: bool = True):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        public_root = root / "public"
        source_root = root / "source"
        test_root = root / "test"
        public_root.mkdir()
        if create_source_root:
            source_root.mkdir()
        test_root.mkdir()
        (public_root / filename).write_text(source, encoding="utf-8")
        return guardrails.audit_uimodel("uimodel-neutrality", public_root, source_root, test_root)

    def test_neutrality_rejects_native_types_and_names(self):
        vocabulary_rejected = self.run_fixture("Projection.h", "ftxui::Event event;\n")
        self.assertFalse(vocabulary_rejected.ok, vocabulary_rejected.errors)
        self.assertIn("Projection.h", vocabulary_rejected.errors[0].path)
        self.assertIn("frontend's vocabulary", vocabulary_rejected.errors[0].detail)

        name_rejected = self.run_fixture("Tui.h", "struct SharedValue {};\n")
        self.assertFalse(name_rejected.ok, name_rejected.errors)
        self.assertIn("Tui.h", name_rejected.errors[0].path)
        self.assertIn("file names a frontend", name_rejected.errors[0].detail)

        for filename, source in (
            ("Projection.mm", "NSView* view;\n"),
            ("Projection.h", "NSWindow* window;\n"),
            ("Projection.h", "#import <AppKit/AppKit.h>\n"),
            ("Projection.mm", "#include <Cocoa/Cocoa.h>\n"),
            ("Projection.mm", "#import <Foundation/Foundation.h>\n"),
            ("Projection.h", "#include <CoreGraphics/CGGeometry.h>\n"),
            ("Projection.h", "NSButton* button;\n"),
            ("Projection.h", "NSString* title;\n"),
            ("Projection.h", "CGRect rect;\n"),
            ("Projection.h", "CGContextRef context;\n"),
            ("Projection.h", "NS_ENUM(int, Mode) { Default };\n"),
            ("Projection.h", "NS_OPTIONS(int, Options) { None };\n"),
            ("Projection.h", "NS_ASSUME_NONNULL_BEGIN\n"),
            ("Projection.h", "CG_EXTERN void configure();\n"),
            ("Projection.h", "CG_INLINE void configure() {}\n"),
            ("Projection.h", "auto colorSpace = kCGColorSpaceSRGB;\n"),
            ("Projection.mm", "@import AppKit;\n"),
            ("Projection.mm", "@import Cocoa;\n"),
            ("Projection.mm", "@import Foundation.NSString;\n"),
            ("Projection.mm", "@import CoreGraphics.CGGeometry;\n"),
            ("Projection.mm", "@import\nFoundation;\n"),
            ("Projection.mm", "@ import Foundation . NSString;\n"),
            ("Projection.mm", "/*\ncomment\n*/ @import AppKit;\n"),
            ("AppKitProjection.h", "struct SharedValue {};\n"),
        ):
            with self.subTest(filename=filename, source=source):
                rejected = self.run_fixture(filename, source)
                self.assertFalse(rejected.ok, (filename, source, rejected.errors))
                self.assertIn(filename, rejected.errors[0].path)

        native_comment_allowed = self.run_fixture(
            "Projection.mm",
            "// NSView and NSWindow remain frontend-owned.\n"
            "// @import AppKit;\n"
            "/*\n@import Foundation;\nNSString* title;\n*/\n"
            "struct SharedNSStringState {};\n"
            "@import FoundationExtras;\n"
            "@import Shared.AppKit;\n",
        )
        self.assertTrue(native_comment_allowed.ok, native_comment_allowed.errors)

        comment_allowed = self.run_fixture("Projection.h", "// ftxui::Event remains frontend-owned.\n")
        self.assertTrue(comment_allowed.ok, comment_allowed.errors)


if __name__ == "__main__":
    unittest.main()
