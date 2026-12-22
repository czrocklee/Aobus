"""Analysis controls for header publications in independent lint roots."""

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
