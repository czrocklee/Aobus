"""Analysis controls for header publications in independent lint roots."""

load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

def _custom_headers_impl(ctx):
    # WinUI codegen publishes a CcInfo without local include directories.
    return [CcInfo(compilation_context = cc_common.create_compilation_context(
        headers = depset(ctx.files.hdrs),
        includes = depset([ctx.label.package]),
    ))]

custom_headers = rule(
    implementation = _custom_headers_impl,
    attrs = {"hdrs": attr.label_list(allow_files = [".h"])},
    provides = [CcInfo],
)

def _header_spellings_test_impl(ctx):
    rejected = ctx.attr.rejected[0]
    causes = rejected[AnalysisFailureInfo].causes.to_list() if AnalysisFailureInfo in rejected else []
    expected = [
        "Conflicting include spellings for test/lint/scoped_main-group/detail/ReplayValue.h:",
        " scoped_main-group/detail/ReplayValue.h (",
        " aobus-scoped-fixture/ReplayValue.h (",
    ]
    matched = len(causes) == 1 and causes[0].label == rejected.label and any([
        all([part in line for part in expected])
        for line in causes[0].message.split("\n")
    ])
    return [AnalysisTestResultInfo(
        success = matched and AnalysisFailureInfo not in ctx.attr.accepted,
        message = "Expected matching publications to pass and different names to fail: %s" % [cause.message for cause in causes],
    )]

header_spellings_test = rule(
    implementation = _header_spellings_test_impl,
    analysis_test = True,
    test = True,
    attrs = {
        "accepted": attr.label(mandatory = True),
        "rejected": attr.label(
            cfg = analysis_test_transition(settings = {"//command_line_option:allow_analysis_failures": "True"}),
            mandatory = True,
        ),
    },
    exec_groups = {"test": exec_group(exec_compatible_with = ["@platforms//os:linux"])},
)
