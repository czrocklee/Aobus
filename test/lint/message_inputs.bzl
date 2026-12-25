"""Check message inventory isolation on production compile and lint actions."""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")
load("//bazel:compile_inputs.bzl", "CompileInputsInfo", "compile_inputs_aspect")
load("//bazel/lint:lint.bzl", "lint_graph_aspect")

_LintInputsInfo = provider(doc = "Declared lint inputs of one production owner.", fields = ["files"])

def _lint_inputs_impl(target, _ctx):
    inputs = [action.inputs for action in target.actions if action.mnemonic == "AobusLint"]
    if not inputs:
        fail("%s has no AobusLint action to check" % target.label)
    return [_LintInputsInfo(files = depset(transitive = inputs))]

_lint_inputs = aspect(implementation = _lint_inputs_impl, requires = [lint_graph_aspect])

def _message_inputs_impl(ctx):
    errors = []
    owners = [(ctx.attr.uimodel, ["Shared"]), (ctx.attr.tui, ["Shared", "Tui"])]
    if ctx.attr.gtk:
        owners.append((ctx.attr.gtk, ["Shared", "Gtk"]))
    for owner, domains in owners:
        expected = sorted([domain + "MessageInventory.def" for domain in domains])
        for kind, inputs in [
            ("CppCompile", owner[CompileInputsInfo].files),
            ("AobusLint", owner[_LintInputsInfo].files),
        ]:
            actual = sorted({file.basename: True for file in inputs.to_list() if file.basename.endswith("MessageInventory.def")})
            if actual != expected:
                errors.append("%s %s: expected %s, got %s" % (owner.label, kind, expected, actual))
    return [AnalysisTestResultInfo(success = not errors, message = "\n".join(errors))]

def _owner(mandatory = True):
    return attr.label(mandatory = mandatory, providers = [CcInfo], aspects = [compile_inputs_aspect, _lint_inputs])

message_inputs_test = rule(
    implementation = _message_inputs_impl,
    analysis_test = True,
    test = True,
    attrs = {
        "gtk": _owner(mandatory = False),
        "tui": _owner(),
        "uimodel": _owner(),
    },
)
