"""Configured C++ compile inputs for analysis-time dependency checks."""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

CompileInputsInfo = provider(doc = "Configured compile inputs and available headers of one owner.", fields = ["files"])

def _compile_inputs_impl(target, ctx):
    inputs = [action.inputs for action in target.actions if action.mnemonic == "CppCompile"]
    if not inputs:
        fail("%s has no CppCompile action to check" % target.label)

    # Analysis-time action inputs need not enumerate every discoverable header.
    # Include each direct dependency's exported headers, not its private deps.
    inputs.append(target[CcInfo].compilation_context.headers)
    for attr_name in ("deps", "implementation_deps"):
        inputs.extend([
            dep[CcInfo].compilation_context.headers
            for dep in getattr(ctx.rule.attr, attr_name, [])
            if CcInfo in dep
        ])
    return [CompileInputsInfo(files = depset(transitive = inputs))]

compile_inputs_aspect = aspect(implementation = _compile_inputs_impl, required_providers = [CcInfo])
