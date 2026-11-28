"""Check the query headers available when compiling interactive frontend owners."""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

_CompileInputsInfo = provider(doc = "Configured compile inputs and available headers of one owner.", fields = ["files"])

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
    return [_CompileInputsInfo(files = depset(transitive = inputs))]

_compile_inputs = aspect(implementation = _compile_inputs_impl, required_providers = [CcInfo])

def _frontend_query_headers_impl(ctx):
    for owner in ctx.attr.owners:
        files = {file: True for file in owner[_CompileInputsInfo].files.to_list()}
        leaked = sorted([file.short_path for file in ctx.files._raw_headers if file in files])
        if leaked:
            fail("%s can compile against raw query headers: %s" % (owner.label, ", ".join(leaked)))
        if ctx.attr.require_format_plan and ctx.file._format_plan not in files:
            fail("%s cannot compile against ao/query/FormatPlan.h" % owner.label)
    return [DefaultInfo()]

frontend_query_headers = rule(
    implementation = _frontend_query_headers_impl,
    doc = "Check product compile inputs at analysis time, without walking the query engine's link closure.",
    attrs = {
        "owners": attr.label_list(mandatory = True, allow_empty = False, providers = [CcInfo], aspects = [_compile_inputs]),
        "require_format_plan": attr.bool(),
        "_format_plan": attr.label(default = Label("//include:ao/query/FormatPlan.h"), allow_single_file = True),
        # Independent of query_public_headers: moving a parser header into the
        # scalar target must not remove that header from the check.
        "_raw_headers": attr.label_list(
            default = [
                Label("//include:ao/query/Expression.h"),
                Label("//include:ao/query/FormatExpression.h"),
                Label("//include:ao/query/Parser.h"),
                Label("//include:ao/query/Serializer.h"),
            ],
            allow_files = [".h"],
        ),
    },
)
