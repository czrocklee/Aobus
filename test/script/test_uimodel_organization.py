"""UIModel organization root and layout contracts of the shared audit backend."""

import tempfile
import unittest
from pathlib import Path

from ao.portal import guardrails


class UimodelOrganizationTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="aobus organization ")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.roots = {name: self.root / name for name in ("public", "source", "test", "testing")}
        for root in self.roots.values():
            root.mkdir()

    def audit(self):
        return guardrails.audit_uimodel("uimodel-organization", **self.roots)

    def put(self, name, relative, source):
        path = self.roots[name] / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(source, encoding="utf-8")
        return path

    def test_valid_roots_still_enforce_layout_and_namespaces(self):
        for name in self.roots:
            self.put(name, "field/Example.h", "namespace ao::uimodel {}\n")
        self.assertTrue(self.audit().ok)

        for name in ("public", "test", "testing"):
            with self.subTest(root=name):
                self.put(name, "field/Example.h", "namespace ao::uimodel::feature {}\n")
                result = self.audit()
                self.assertFalse(result.ok, result.errors)
                self.assertIn("declares a feature namespace", result.errors[0].detail)
                self.put(name, "field/Example.h", "namespace ao::uimodel {}\n")

        for name in self.roots:
            with self.subTest(root=name):
                self.put(name, "Outside.cpp", "")
                result = self.audit()
                self.assertFalse(result.ok, result.errors)
                self.assertIn("outside the final UIModel folder layout", result.errors[0].detail)
                self.assertIn("Outside.cpp", result.errors[0].path)
                (self.roots[name] / "Outside.cpp").unlink()

    def test_standalone_audit_finds_sibling_test_support_without_feature_mirrors(self):
        self.put("public", "FrameClock.h", "namespace ao::uimodel::detail {}")
        self.put("source", "field/Example.cpp", "")
        self.put("test", "input/ExampleTest.cpp", "namespace ao::uimodel::test {}")
        support = self.put("testing", "library/presentation/Fixture.h", "namespace ao::uimodel::test {}")
        roots = (self.roots["public"], self.roots["source"], self.roots["test"])
        self.assertTrue(guardrails.audit_uimodel("uimodel-organization", *roots).ok)
        support.write_text("namespace ao::uimodel::detail {}", encoding="utf-8")
        result = guardrails.audit_uimodel("uimodel-organization", *roots)
        self.assertEqual([f.path for f in result.errors], [support.as_posix()])
        self.assertIn("declares a feature namespace", result.errors[0].detail)

    def test_library_editing_exception_does_not_admit_list_editors_at_library_root(self):
        self.put("source", "library/ListEditor.cpp", "")
        self.assertFalse(self.audit().ok)

    def test_narrow_suffixes_are_the_organization_audit_scope(self):
        # The organization audit scans .h/.hpp/.cpp only; a violating .mm file
        # is the neutrality kind's contract, not this one.
        self.put("source", "field/Example.mm", "native code\n")
        self.assertTrue(self.audit().ok)


if __name__ == "__main__":
    unittest.main()
