"""Check the GCC 16.2.0 Asio workaround on expanded compile actions."""

MATCHED_SOURCE = "app/runtime/src/library/LibraryCommands.cpp"

_CompileArgsInfo = provider("Expanded CppCompile arguments for one library.", fields = ["argv"])

def _compile_args_impl(target, _ctx):
    return [_CompileArgsInfo(argv = [a.argv for a in target.actions if a.mnemonic == "CppCompile"])]

_compile_args = aspect(implementation = _compile_args_impl)

def _source_scope_impl(ctx):
    flag = "-Wno-error=mismatched-new-delete"
    expected = {
        # On a GCC upgrade, rebuild in non-IPO opt without the demotion,
        # then update or remove this test along with the workaround.
        MATCHED_SOURCE: 1,
        "app/runtime/src/library/LibraryCommandsListAuthoring.cpp": 0,
        ctx.file.twin_source.path: 0,
    }
    seen = {}
    errors = []
    for library in ctx.attr.libraries:
        for argv in library[_CompileArgsInfo].argv:
            source = argv[argv.index("-c") + 1]
            if source not in expected:
                continue
            seen[source] = True
            if "-Werror" not in argv:
                errors.append("%s: expected warnings as errors" % source)
            count = len([arg for arg in argv if arg == flag])
            if count != expected[source]:
                errors.append("%s: expected %d occurrences of %s, got %d" % (source, expected[source], flag, count))
    for source in expected:
        if source not in seen:
            errors.append("missing CppCompile action for " + source)
    return [AnalysisTestResultInfo(success = not errors, message = "\n".join(errors))]

gcc_asio_source_scope_test = rule(
    implementation = _source_scope_impl,
    analysis_test = True,
    test = True,
    # The native Linux exec configuration selects GCC in non-IPO opt even
    # when CI tests in fastbuild; no runtime object needs to be built here.
    attrs = {
        "libraries": attr.label_list(cfg = "exec", aspects = [_compile_args], mandatory = True),
        "twin_source": attr.label(cfg = "exec", allow_single_file = True, mandatory = True),
    },
    exec_groups = {"test": exec_group(exec_compatible_with = ["@platforms//os:linux"])},
)
