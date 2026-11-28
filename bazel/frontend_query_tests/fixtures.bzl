"""Fixtures for the real frontend query-header guard."""

load("@rules_cc//cc:defs.bzl", "cc_library")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")
load("//bazel:frontend_query_headers.bzl", "frontend_query_headers")

_LINUX = ["@platforms//os:linux"]

_ALLOW_FAILURES = analysis_test_transition(settings = {"//command_line_option:allow_analysis_failures": "True"})

def _guard_test_impl(ctx):
    if ctx.attr.expected_paths:
        guard = ctx.attr.rejected_guard[0]
        causes = guard[AnalysisFailureInfo].causes.to_list() if AnalysisFailureInfo in guard else []
        owner = str(ctx.label.same_package_label(ctx.attr.owner))

        # Match the owner and header paths on the diagnostic line, not in the traceback.
        matched = len(causes) == 1 and causes[0].label == guard.label and any([
            owner in line and all([path in line for path in ctx.attr.expected_paths])
            for line in causes[0].message.split("\n")
        ])
        return [AnalysisTestResultInfo(
            success = matched,
            message = "Expected %s to reject %s for %s; got %s" % (
                guard.label,
                owner,
                ctx.attr.expected_paths,
                [(cause.label, cause.message) for cause in causes],
            ),
        )]

    # The accepted guard is an ordinary dependency: its analysis must succeed.
    guard = ctx.attr.accepted_guard
    expected = ctx.label.same_package_label(ctx.attr.expected_link)
    links = ctx.attr.link_owner[CcInfo].linking_context.linker_inputs.to_list()
    return [AnalysisTestResultInfo(
        success = AnalysisFailureInfo not in guard and expected in [item.owner for item in links],
        message = "Expected %s to analyze successfully with %s still in the link context" % (guard.label, expected),
    )]

_guard_test = rule(
    implementation = _guard_test_impl,
    analysis_test = True,
    test = True,
    attrs = {
        "accepted_guard": attr.label(),
        "expected_link": attr.string(),
        "expected_paths": attr.string_list(),
        "link_owner": attr.label(providers = [CcInfo]),
        "owner": attr.string(mandatory = True),
        "rejected_guard": attr.label(cfg = _ALLOW_FAILURES),
    },
    exec_groups = {"test": exec_group(exec_compatible_with = _LINUX)},
)

def query_header_test_case(name, deps = [], implementation_deps = [], expected_paths = [], expected_link = ""):
    """Check whether the shipping guard admits an owner's compile context.

    Args:
        name: Analysis test target.
        deps: Public dependencies of the checked owner.
        implementation_deps: Private dependencies of the checked owner.
        expected_paths: Headers the guard must report in a rejection.
        expected_link: For an accepted owner, the local library that must stay linked.
    """
    owner = name + "_owner"
    guard = name + "_guard"
    cc_library(
        name = owner,
        srcs = [":compile_probe_source"],
        implementation_deps = implementation_deps,
        tags = ["manual"],
        deps = deps,
    )
    frontend_query_headers(
        name = guard,
        owners = [":" + owner],
        require_format_plan = True,
        tags = ["manual"],
        # Wildcard cquery still sees manual targets outside the test transition.
        target_compatible_with = select({
            ":negative_analysis": [],
            "//conditions:default": ["@platforms//:incompatible"],
        }) if expected_paths else [],
    )
    _guard_test(
        name = name,
        size = "small",
        accepted_guard = ":" + guard if expected_link else None,
        expected_link = expected_link,
        expected_paths = expected_paths,
        link_owner = ":" + owner if expected_link else None,
        owner = owner,
        rejected_guard = ":" + guard if expected_paths else None,
        target_compatible_with = _LINUX,
    )
