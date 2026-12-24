"""Check the native policy aspect's per-owner fixture facts."""

load("//bazel:compile_context.bzl", "ValidationFactsInfo", "validation_facts_aspect")

def _fixture_policy_test_impl(ctx):
    indirect = {
        "sample/testing/Fixture.h": str(ctx.label.same_package_label("fixture")),
        "system/testing/Fixture.h": str(ctx.label.same_package_label("system_fixture")),
        "testing/Fixture.h": str(ctx.label.same_package_label("physical_fixture")),
    }
    expected = {
        "bridge": {},
        "private_direct": {},
        "public_indirect": indirect,
        "private_indirect": indirect,
        "downstream": {},
    }
    actual = {}
    for encoded in ctx.attr.root[ValidationFactsInfo].records.to_list():
        record = json.decode(encoded)
        actual[record["label"]] = record["indirect_fixtures"]
    errors = []
    for name, fixtures in expected.items():
        label = str(ctx.label.same_package_label(name))
        if actual.get(label) != fixtures:
            errors.append("%s: expected indirect fixtures %s, got %s" % (label, fixtures, actual.get(label)))
    return [AnalysisTestResultInfo(success = not errors, message = "\n".join(errors))]

fixture_policy_test = rule(
    implementation = _fixture_policy_test_impl,
    analysis_test = True,
    test = True,
    attrs = {"root": attr.label(mandatory = True, aspects = [validation_facts_aspect])},
    exec_groups = {"test": exec_group(exec_compatible_with = ["@platforms//os:linux"])},
)
