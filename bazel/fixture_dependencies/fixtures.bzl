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
    facts = ctx.attr.root[ValidationFactsInfo]
    actual = {}
    for encoded in facts.records.to_list():
        record = json.decode(encoded)
        actual[record["label"]] = record["indirect_fixtures"]
    errors = []
    for name, fixtures in expected.items():
        label = str(ctx.label.same_package_label(name))
        if actual.get(label) != fixtures:
            errors.append("%s: expected indirect fixtures %s, got %s" % (label, fixtures, actual.get(label)))
    closure = facts.closure.to_list()
    if closure:
        errors.append("filegroup must not inherit executable sources or own loose files: %s" % closure)
    owners = {}
    for encoded in facts.executables.to_list():
        executable = json.decode(encoded)
        if not executable["is_tool"]:
            owners[executable["label"]] = executable["sources"]
    expected_owners = {
        str(ctx.label.same_package_label("owner")): sorted([src.path for src in ctx.files.owner_sources]),
        str(ctx.label.same_package_label("other")): [ctx.file.other_source.path],
    }
    if owners != expected_owners:
        errors.append("expected source ownership %s, got %s" % (expected_owners, owners))
    return [AnalysisTestResultInfo(success = not errors, message = "\n".join(errors))]

fixture_policy_test = rule(
    implementation = _fixture_policy_test_impl,
    analysis_test = True,
    test = True,
    attrs = {
        "other_source": attr.label(mandatory = True, allow_single_file = True),
        "owner_sources": attr.label_list(mandatory = True, allow_empty = False, allow_files = [".cpp"]),
        "root": attr.label(mandatory = True, aspects = [validation_facts_aspect]),
    },
    exec_groups = {"test": exec_group(exec_compatible_with = ["@platforms//os:linux"])},
)
