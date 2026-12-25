"""Check the query headers available when compiling interactive frontend owners."""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")
load(":compile_inputs.bzl", "CompileInputsInfo", "compile_inputs_aspect")

def _frontend_query_headers_impl(ctx):
    for owner in ctx.attr.owners:
        files = {file: True for file in owner[CompileInputsInfo].files.to_list()}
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
        "owners": attr.label_list(mandatory = True, allow_empty = False, providers = [CcInfo], aspects = [compile_inputs_aspect]),
        "require_format_plan": attr.bool(),
        "_format_plan": attr.label(default = Label("//core/query:include/ao/query/FormatPlan.h"), allow_single_file = True),
        # Moving a parser header into the scalar target must not remove it from the check.
        "_raw_headers": attr.label_list(
            default = [
                Label("//core/query:include/ao/query/Expression.h"),
                Label("//core/query:include/ao/query/FormatExpression.h"),
                Label("//core/query:include/ao/query/Parser.h"),
                Label("//core/query:include/ao/query/Serializer.h"),
            ],
            allow_files = [".h"],
        ),
    },
)
