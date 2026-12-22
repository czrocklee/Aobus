"""Native compile contexts and cacheable diagnostic-only reports, without product builds."""

load("@aobus_lint_sdk//:flags.bzl", "LINT_SDK_HOST")
load("@aobus_native_tools//:python_action_tools.bzl", "PYTHON_ACTION_TOOLS")
load("@rules_cc//cc:find_cc_toolchain.bzl", "find_cc_toolchain", "use_cc_toolchain")
load("@rules_cc//cc/common:cc_common.bzl", "cc_common")
load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")
load("//bazel:source_layout.bzl", "COMPONENT_GROUPS", "TEST_ROOTS", "is_test_path")

LintVerificationInfo = provider(doc = "Checker registry verification outputs and native inputs reused by lint reports.", fields = ["result", "log", "inputs", "host", "plugin", "policy", "sdk"])
HeaderOriginInfo = provider(
    doc = "Verified origins behind the virtual include symlinks of a compile closure.",
    fields = {
        "origins": "depset of virtual paths and their source paths for diagnostic rewrites",
        "direct_spellings": "checkout source and name pairs declared by this target",
        "spellings": "transitive declarations keyed by the physical or virtual header artifact",
        "candidate_origins": "verified virtual paths with their checkout original (empty for a non-checkout original)",
    },
)

# Whole-graph lint artifacts propagated by lint_graph_aspect. One record is a
# JSON string per project compile owner; the root test decodes them to wire
# replay and gate actions without a second target inventory.
LintGraphInfo = provider(
    doc = "Per-owner lint artifacts and uncovered-header closure of one configured target.",
    fields = [
        "records",
        "closure_items",
        "uncovered_files",
        "indices",
        "reports",
        "logs",
        "contexts",
        # Source context artifact path -> exact native action and header closure.
        "compile_inputs",
    ],
)

_SOURCE_SUFFIXES = ["c", "cc", "cpp", "cxx", "mm"]
_HEADER_SUFFIXES = ["h", "hh", "hpp", "hxx"]
_COMPILE_MNEMONICS = ["CppCompile", "ObjcCompile"]

# Only profiles whose producer inputs are known here are admitted. The portal
# does not forward arbitrary feature/copt overrides through its lint interface.
# The sanctioned sanitizer profiles (asan/ubsan/tsan, injected as target
# platform flags by bazel/sanitizers.bzl) are admitted: they produce only
# compile/link flags and no environment entries, so the diagnostic action
# environment is unchanged, and the prebuilt LLVM host runs in the exec
# configuration and keeps its uninstrumented ABI (sanitizer_admission guard).
_SUPPORTED_FEATURES = ["aobus_warnings", "aobus_test_warnings", "treat_warnings_as_errors", "external_include_paths", "static_link_msvcrt", "dynamic_link_msvcrt", "default_compile_flags", "default_cpp_std", "default_exception_handling", "aobus_release_ipo", "aobus_sampling", "asan", "ubsan", "tsan"]

def native_environment(ctx, action = None, language = "c++", portal = False):
    """Use the pinned producer's feature inputs and native environment precedence.

    Only an action that imports the whole portal (the fixture suite) receives
    the Windows profile; report actions keep it out of their cache keys.

    Args:
        ctx: Rule context supplying the C++ toolchain, feature profile, and configuration.
        action: Native compile action whose environment is the base, or None for shell defaults.
        language: Compile language used to select toolchain features and action environment.
        portal: Include the selected Windows Python profile for actions importing the portal.

    Returns:
        Environment dictionary for the native diagnostic action.
    """
    for feature in ctx.features + ctx.disabled_features:
        if feature not in _SUPPORTED_FEATURES:
            fail("Unadmitted lint feature profile: " + feature)
    toolchain = find_cc_toolchain(ctx)
    features = cc_common.configure_features(
        ctx = ctx,
        cc_toolchain = toolchain,
        language = language,
        requested_features = ctx.features,
        unsupported_features = ctx.disabled_features,
    )
    variables = cc_common.create_compile_variables(cc_toolchain = toolchain, feature_configuration = features)
    action_name = "objc++-compile" if language == "objc++" else "c-compile" if language == "c" else "c++-compile"
    environment = dict(action.env if action != None else ctx.configuration.default_shell_env)
    if action != None:
        # CppCompileAction injects PWD by execution requirements, not host OS;
        # its action.env exposes only the fixed action environment.
        if "requires-darwin" not in cc_common.get_execution_requirements(feature_configuration = features, action_name = action_name):
            environment["PWD"] = "/proc/self/cwd"
    elif LINT_SDK_HOST == "linux":
        environment["PWD"] = "/proc/self/cwd"
    environment.update(cc_common.get_environment_variables(
        feature_configuration = features,
        action_name = action_name,
        variables = variables,
    ))
    environment["PYTHONDONTWRITEBYTECODE"] = "1"
    if LINT_SDK_HOST == "windows" and portal:
        # Portal modules resolve compatibility profile paths when imported.
        # Use the selected Python SDK's observed profile, not ambient inheritance.
        if not PYTHON_ACTION_TOOLS.get("UserProfile"):
            fail("Native lint Python requires the selected Windows USERPROFILE")
        environment["USERPROFILE"] = PYTHON_ACTION_TOOLS["UserProfile"]
    elif LINT_SDK_HOST == "windows":
        environment.pop("USERPROFILE", None)
    if LINT_SDK_HOST != "windows":
        environment["LC_ALL"] = "C.UTF-8"
    return environment

def _arguments(ctx, command):
    args = ctx.actions.args()
    args.add_all(["-I", "-S", "-B", "-X", "utf8"])
    args.add(ctx.file._helper)
    args.add(command)
    return args

def _verification_impl(ctx):
    checker = ctx.file._lint_checker
    plugin = None if LINT_SDK_HOST == "windows" else checker
    host = ctx.file._host if plugin else checker
    result = ctx.actions.declare_file(ctx.label.name + ".json")
    log = ctx.actions.declare_file(ctx.label.name + ".log")
    inputs = depset(
        [ctx.file._helper, ctx.file._policy, ctx.file._sdk, host] + ([plugin] if plugin else []),
        transitive = [ctx.attr._modules[DefaultInfo].files, ctx.attr._tools[DefaultInfo].files, ctx.attr._native_tools[DefaultInfo].files],
    )
    args = _arguments(ctx, "verify")
    args.add_all(["--policy", ctx.file._policy, "--sdk", ctx.file._sdk, "--tidy", host])
    if plugin:
        args.add_all(["--plugin", plugin])
    args.add_all(["--output", result, "--log", log])
    ctx.actions.run(
        executable = PYTHON_ACTION_TOOLS["python"],
        arguments = [args],
        inputs = inputs,
        outputs = [result, log],
        env = native_environment(ctx),
        mnemonic = "AobusLintVerify",
        progress_message = "Verify native Aobus checker registry",
    )
    return [
        DefaultInfo(files = depset([result])),
        LintVerificationInfo(result = result, log = log, inputs = inputs, host = host, plugin = plugin, policy = ctx.file._policy, sdk = ctx.file._sdk),
    ]

lint_verification = rule(
    implementation = _verification_impl,
    attrs = {
        "_helper": attr.label(default = Label("//:script/ao/graph/bazel_lint_action.py"), allow_single_file = True),
        "_policy": attr.label(default = Label("@aobus_lint_policy//:policy.json"), allow_single_file = True),
        "_sdk": attr.label(default = Label("@aobus_lint_sdk//:metadata.json"), allow_single_file = True),
        "_lint_checker": attr.label(default = Label("//tool/lint:checker"), cfg = "exec", allow_single_file = True),
        "_host": attr.label(default = Label("//tool/lint:host"), cfg = "exec", allow_single_file = True),
        "_tools": attr.label(default = Label("//tool/lint:tools"), cfg = "exec"),
        "_modules": attr.label(default = Label("//:ao_lint_action_sources")),
        "_native_tools": attr.label(default = Label("@aobus_native_tools//:python_action_tools"), cfg = "exec"),
    },
    fragments = ["cpp"],
    toolchains = use_cc_toolchain(),
)

def _header_inputs(target, ctx):
    contexts = [target[CcInfo].compilation_context] if CcInfo in target else []
    own = []
    own.extend([f for f in getattr(ctx.rule.files, "srcs", []) if f.extension not in _SOURCE_SUFFIXES])
    for attribute in ["hdrs", "textual_hdrs", "additional_compiler_inputs"]:
        own.extend(getattr(ctx.rule.files, attribute, []))
    for attribute in ["deps", "implementation_deps"]:
        for dependency in getattr(ctx.rule.attr, attribute, []):
            if CcInfo in dependency:
                contexts.append(dependency[CcInfo].compilation_context)

                # A header-only direct dependency is an approved companion
                # interface; an implementation dependency's compiled sources
                # do not become this owner's lint scope.
                if not [a for a in dependency.actions if a.mnemonic in _COMPILE_MNEMONICS]:
                    own.extend(dependency[CcInfo].compilation_context.headers.to_list())
    headers = {}
    for file in own:
        if file.is_source and not file.short_path.startswith("../") and file.extension in _HEADER_SUFFIXES + ["def"]:
            headers[file.path] = file
    roots = [c.includes for c in contexts] + [c.system_includes for c in contexts]
    if CcInfo in target:
        roots.append(target[CcInfo].compilation_context.local_includes)
    return depset(own, transitive = [c.headers for c in contexts]), headers, depset(transitive = roots)

def _component(file):
    # Match ao.policy.lint_ownership.component_parts for scoped and graph pairing.
    parts = file.short_path.split("/")[:-1]
    if parts[:2] == ["include", "ao"]:
        return "/".join(["lib"] + parts[2:])
    if parts[:4] == ["app", "include", "ao", "rt"]:
        return "/".join(["app", "runtime"] + parts[4:])
    if parts[:3] == ["app", "include", "ao"]:
        return "/".join(["app"] + parts[3:])
    if parts and parts[0] in COMPONENT_GROUPS:
        if len(parts) >= 5 and parts[2:4] == ["include", "ao"]:
            return "/".join(parts[:2] + parts[5:])
        if parts[2:3] == ["src"]:
            return "/".join(parts[:2] + parts[3:])
        return "/".join(parts)
    if parts and parts[0] in ["lib", "tool"] + TEST_ROOTS:
        return "/".join(parts)
    return None

def _paired(header, source):
    # Include fragments need an observed include consumer, never a basename guess.
    if header.extension not in _HEADER_SUFFIXES or is_test_path(header.short_path) != is_test_path(source.short_path):
        return False
    component = _component(header)
    if component == None or component != _component(source):
        return False
    stem = header.basename.rpartition(".")[0].lower()
    candidate = source.basename.rpartition(".")[0].lower()
    return candidate in [stem + suffix for suffix in ["", "linux", "macos", "posix", "windows"]]

def _decode_consumers(selection):
    """Decode the portal's whole consumer selection before any owner lookup.

    Every owner's entries validate, including owners this analysis did not
    request, so a malformed selection fails here instead of binding a wrong
    native context elsewhere. Invalid JSON fails the analysis in decode.
    """
    consumers = json.decode(selection)
    if type(consumers) != "dict":
        fail("Invalid native lint consumer selection: %s" % selection)
    for owner, entries in consumers.items():
        if type(owner) != "string" or type(entries) != "list":
            fail("Invalid native lint consumer owner: %s" % owner)
        for entry in entries:
            if type(entry) != "list" or len(entry) != 2 or type(entry[0]) != "string" or type(entry[1]) != "string":
                fail("Invalid native lint consumer entry for %s" % owner)
    return consumers

def _consumer_mains(label, selected, found, headers, pairs):
    """Bind the portal's consumers to this owner's sources and checkout headers.

    The portal names a real consumer for a selected header or include fragment
    without a companion, from the includes a first report pass recorded. The
    main is then analyzed with that consumer's native context.
    """
    consumers = {}
    if selected:
        closure = {f.path: f for f in headers.to_list() if f.is_source}
        for source_path, main_path in selected:
            if source_path not in found or main_path not in closure or main_path in pairs or main_path in consumers:
                fail("Invalid native lint consumer %s for %s in %s" % (source_path, main_path, label))
            consumers[main_path] = (source_path, closure[main_path])
    return consumers

def _action_key(action):
    return sorted([file.path for file in action.outputs.to_list()])[0]

def _header_origin_impl(target, ctx):
    """Bind virtual headers to their native symlink action's exact source input.

    Include prefixes and Windows shortened directories do not identify the
    original header. The producing action does. Input indexing extends this
    proof to external origins without changing diagnostic rewrites.
    """
    input_index = getattr(ctx.attr, "aobus_lint_inputs", "off") == "on"
    external = bool(ctx.label.repo_name)
    dependencies = []
    for attribute in ["deps", "implementation_deps"]:
        dependencies.extend([d[HeaderOriginInfo] for d in getattr(ctx.rule.attr, attribute, []) if HeaderOriginInfo in d])
    origins = {}
    declarations = []
    candidate_origins = []
    if CcInfo in target and (not external or input_index):
        context = target[CcInfo].compilation_context
        declared = {f.path: f for attribute in ["hdrs", "textual_hdrs"] for f in getattr(ctx.rule.files, attribute, [])}
        virtuals = {f.path: f for f in context.direct_public_headers + context.direct_textual_headers if not f.is_source and "/_virtual_includes/" in f.path}
        producers = {}
        for action in target.actions if virtuals else []:
            outputs = [f for f in action.outputs.to_list() if f.path in virtuals]
            if not outputs:
                continue
            inputs = action.inputs.to_list()
            if action.mnemonic != "Symlink" or len(outputs) != 1 or len(inputs) != 1 or inputs[0].path not in declared:
                if not external:
                    fail("Unsupported virtual include producer in %s" % ctx.label)
                for output in outputs:
                    producers[output.path] = None
                continue
            virtual = outputs[0].path
            if virtual in producers:
                if not external:
                    fail("Duplicate virtual include producer for %s" % virtual)
                producers[virtual] = None
            else:
                producers[virtual] = inputs[0]
        for virtual in sorted(virtuals):
            original = producers.get(virtual)
            if original == None:
                if not external:
                    fail("No native symlink producer for virtual include %s in %s" % (virtual, ctx.label))
                continue
            if not external and original.is_source:
                origins[virtual] = original.path
            if input_index:
                # Windows shortens virtual paths into a shared output prefix;
                # only the verified source File identifies its repository.
                path = _source_input_path(original) if original.is_source else ""
                if path != None:
                    candidate_origins.append(virtual + "\n" + path)
        if not external:
            declarations = _declared_spellings(context, origins)
    return [HeaderOriginInfo(
        origins = depset(origins.items(), transitive = [d.origins for d in dependencies]),
        direct_spellings = [(origins.get(path, path), name) for path, name in declarations],
        spellings = depset(declarations, transitive = [d.spellings for d in dependencies]),
        candidate_origins = depset(candidate_origins, transitive = [d.candidate_origins for d in dependencies] if input_index else []),
    )]

header_origin_aspect = aspect(
    implementation = _header_origin_impl,
    attr_aspects = ["deps", "implementation_deps"],
    provides = [HeaderOriginInfo],
)

_LINT_INPUT_PARAMETER = attr.string(default = "off", values = ["off", "on"])

_lint_header_origin_aspect = aspect(
    implementation = _header_origin_impl,
    attr_aspects = ["deps", "implementation_deps"],
    attrs = {"aobus_lint_inputs": _LINT_INPUT_PARAMETER},
    provides = [HeaderOriginInfo],
)

def _non_checkout_path(path):
    # The report normalizer filters these execution-root namespaces.
    return path.startswith("bazel-out/") or path.startswith("external/") or path.startswith("../")

def _source_input_path(file):
    if file.owner != None and file.owner.repo_name:
        return ""

    # Do not treat an unrepresentable checkout root as a verified non-input.
    return file.path if file.path and file.path != "." else None

def _candidate_inputs(header_files, native, origin_entries):
    """Bound checkout include files and possible directory roots for native TUs."""
    if not native:
        return []
    for action, _ in native:
        # A VFS overlay can present checkout spellings not among the declared
        # inputs, and an opaque response file can hide such an option.
        for arg in action.argv:
            lower = arg.lower()
            if arg.startswith("@") or "-ivfsoverlay" in lower or "-vfsoverlay" in lower:
                return None

    origins = {}
    for entry in origin_entries.to_list():
        virtual, _, original = entry.partition("\n")
        if virtual in origins and origins[virtual] != original:
            return None
        origins[virtual] = original

    # Native actions omit undiscovered headers; the configured closure already
    # supplies them, including own additional_compiler_inputs. Add any other
    # native inputs in one owner-wide union, not a copy of the SDK set per TU.
    paths = {}
    action_files = depset(transitive = [action.inputs for action, _ in native]).to_list()
    for files in [header_files, action_files]:
        for file in files:
            if file.is_source:
                # File.is_directory is a declaration type, not a stat. A
                # source File may also be an opaque input directory.
                path = _source_input_path(file)
                if path == None:
                    return None
            elif "/_virtual_includes/" in file.path:
                if file.path not in origins:
                    return None
                path = origins[file.path]
            elif _non_checkout_path(file.path):
                # Ordinary generated files and trees cannot add lexical
                # checkout spellings to the include report.
                continue
            else:
                return None
            if path:
                paths[path] = None
    return sorted(paths)

def _output_stem(identity):
    # Native outputs distinguish source/PIC contexts sharing a main. Hash the
    # complete report identity, not its ordinal, so unrelated sources do not
    # invalidate unchanged reports. Keep the bare hash short for Windows paths.
    return "%x" % (hash(json.encode(identity)) & 0xffffffff)

def _native_compile_actions(target):
    """Return the target's native compile actions in a stable order."""
    return sorted([a for a in target.actions if a.mnemonic in _COMPILE_MNEMONICS], key = _action_key)

def _declares_eligible_sources(ctx):
    """Return whether srcs declares translation-unit sources.

    Only a native compiler owner may turn eligible sources into lint mains:
    a rule that declares them without compiling them (a code generator that
    consumes them as action inputs) is not their owner; the real owner
    compiles them and stays in the graph.
    """
    for file in getattr(ctx.rule.files, "srcs", []):
        if file.extension in _SOURCE_SUFFIXES:
            return True
    return False

def _main_output_group(path):
    # Match the portal's selector codec over the report identity's main path.
    if not all([c in "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_./-" for c in path.elems()]):
        return None
    if LINT_SDK_HOST == "windows":
        path = path.lower()
    return "aobus_lint_main_" + path.replace("_", "__").replace("/", "_s").replace(".", "_d").replace("-", "_h")

def _lint_owner(target, ctx, profile = "lint", cli_groups = False, input_index = False):
    """Declare one configured owner's report actions and describe them for gates."""
    if ctx.label.repo_name:
        fail("Lint roots must be project owners, not external SDK targets")
    actions = _native_compile_actions(target)
    expected = {f.path: f for f in getattr(ctx.rule.files, "srcs", []) if f.extension in _SOURCE_SUFFIXES}
    native = []
    found = {}
    for action in actions:
        candidates = [f for f in action.inputs.to_list() if f.extension in _SOURCE_SUFFIXES and f.path in action.argv]
        if len(candidates) != 1:
            fail("Unsupported native lint source template for " + str(ctx.label))
        source = candidates[0]
        found[source.path] = source
        native.append((action, source))
    if sorted(expected.keys()) != sorted(found.keys()):
        fail("Native lint capture does not cover the configured owner's eligible srcs: " + str(ctx.label))
    headers, own_headers, roots = _header_inputs(target, ctx)
    publications = target[HeaderOriginInfo]
    origins = dict(publications.origins.to_list())

    # Compile actions discover headers at execution, so the owner's declared
    # header closure lists the virtual spellings; null marks generated ones.
    header_files = headers.to_list()
    virtual_headers = {f.path: origins.get(f.path) for f in header_files if not f.is_source and "/_virtual_includes/" in f.path}
    spellings = []
    if native and profile == "lint":
        visible = {f.path: True for f in header_files if f.extension in _HEADER_SUFFIXES}

        # CcInfo carries a dependency's private headers but not its local search roots.
        search = {root: True for root in roots.to_list()}
        spellings = [
            (path, name)
            for path, name in publications.spellings.to_list()
            if path in visible and (path == name or path.removesuffix("/" + name) in search)
        ]
    pairs = {}
    uncovered = []
    for path, header in sorted(own_headers.items()):
        candidates = [source for source in found.values() if _paired(header, source)]
        if len(candidates) == 1:
            pairs[path] = candidates[0].path
        else:
            uncovered.append({"path": path, "reason": "no unambiguous same-component native header companion"})

    # The CLI aspects expose a public consumer parameter; the graph aspect
    # omits it, so replay coverage comes only from declared actions.
    consumers = _consumer_mains(ctx.label, _decode_consumers(getattr(ctx.attr, "aobus_lint_consumers", "{}")).get(str(ctx.label), []), found, headers, pairs)
    uncovered = [item for item in uncovered if item["path"] not in consumers]
    verification = ctx.attr._verification[LintVerificationInfo]
    index = ctx.actions.declare_file(ctx.label.name + ".aobus-lint.index.json")
    artifacts = [index]
    selection_groups = {"aobus_lint_index": [index], "aobus_lint_sources": []} if cli_groups else None
    entries = []
    capture = []
    stems = {}

    # One graph entry per compile action: the main==source report is the
    # replay candidate for uncovered headers and include fragments.
    tus = []
    report_files = []
    log_files = []
    context_files = []
    compile_inputs = {}
    for action, source in native:
        mains = [source] + [header for path, header in sorted(own_headers.items()) if pairs.get(path) == source.path]
        mains.extend([main for _, (consumer, main) in sorted(consumers.items()) if consumer == source.path])
        language = "objc++" if source.extension == "mm" else "c" if source.extension == "c" else "c++"
        environment = native_environment(ctx, action, language)
        capture.append({"source": source.path, "argv": action.argv, "raw_env": action.env, "effective_env": environment, "outputs": [f.path for f in action.outputs.to_list()]})
        source_entry = None
        for main in mains:
            identity = {
                "owner": str(ctx.label),
                "configuration": ctx.bin_dir.path,
                "source": source.path,
                "main": main.path,
                "outputs": sorted([f.path for f in action.outputs.to_list()]),
                # The analyzer profile keeps one mode: its action derives the
                # test-file check exception from the main path, and the lint
                # gate rejects analyzer identities before reading a report.
                "mode": _identity_mode(main, profile),
                "platform": LINT_SDK_HOST,
            }
            stem = _output_stem(identity)
            if stem in stems:
                fail("Lint output stem %s is shared by %s and %s" % (stem, stems[stem], identity))
            stems[stem] = identity
            stem = ctx.label.name + ".aobus-lint/" + stem
            context = ctx.actions.declare_file(stem + ".context.json")
            report = ctx.actions.declare_file(stem + ".report.json")
            log = ctx.actions.declare_file(stem + ".log")
            ctx.actions.write(context, json.encode(dict(identity, schema = 1, argv = action.argv, virtual_headers = virtual_headers, header_spellings = spellings)))
            args = _arguments(ctx, "analyze")
            args.add_all(["--context", context, "--policy", verification.policy, "--sdk", verification.sdk, "--verification", verification.result, "--tidy", verification.host])
            if verification.plugin:
                args.add_all(["--plugin", verification.plugin])
            args.add_all(["--report", report, "--log", log])
            ctx.actions.run(
                executable = PYTHON_ACTION_TOOLS["python"],
                arguments = [args],
                inputs = depset([context, main, verification.result], transitive = [action.inputs, headers, verification.inputs]),
                outputs = [report, log],
                env = environment,
                mnemonic = "AobusLint",
                progress_message = "Lint " + main.short_path,
            )
            entries.append({"identity": identity, "report": report.path, "log": log.path})
            artifacts.extend([report, log])
            context_files.append(context)
            report_files.append(report)
            log_files.append(log)
            if selection_groups != None:
                group = _main_output_group(main.path)
                if group != None:
                    selection_groups.setdefault(group, []).extend([report, log])
            if main == source:
                if selection_groups != None:
                    selection_groups["aobus_lint_sources"].extend([report, log])
                compile_inputs[context.path] = depset([context], transitive = [action.inputs, headers])
                source_entry = {"source": source.path, "context": context.path, "report": report.path, "log": log.path, "env": environment}
        if source_entry == None:
            fail("Native lint capture lost the source main of " + str(ctx.label))
        tus.append(source_entry)
    sources = sorted({path: None for path in found.keys() + own_headers.keys() + consumers.keys()}.keys())

    # Authored mains only: the native is_source fact, mirroring the CLI's
    # authored-main selection. Generated translation units still produce
    # reports (consumer/include evidence for header replays), but the gate
    # holds findings and coverage to authored mains exactly like the portal.
    authored_paths = [
        source.path
        for source in found.values()
        if source.is_source
    ] + own_headers.keys() + consumers.keys()
    authored = sorted({path: None for path in authored_paths}.keys())

    inventory = {
        "schema": 1,
        "owner": str(ctx.label),
        "configuration": ctx.bin_dir.path,
        "sources": sources,
        "authored": authored,
        "uncovered": uncovered,
        "reports": entries,
    }
    if input_index:
        candidates = _candidate_inputs(header_files, native, target[HeaderOriginInfo].candidate_origins)
        if candidates != None:
            inventory["candidate_inputs"] = candidates
    ctx.actions.write(index, json.encode(inventory))
    metadata = ctx.actions.declare_file(ctx.label.name + ".aobus-lint.capture.json")
    ctx.actions.write(metadata, json.encode({"schema": 1, "owner": str(ctx.label), "actions": capture}))
    return struct(
        artifacts = artifacts,
        metadata = metadata,
        selection_groups = selection_groups,
        index = index,
        entries = entries,
        sources = sources,
        authored = authored,
        uncovered = uncovered,
        uncovered_files = [own_headers[item["path"]] for item in uncovered],
        tus = tus,
        compile_inputs = compile_inputs,
        reports = report_files,
        logs = log_files,
        contexts = context_files,
    )

# Only the checker needs a scoped report from behind a configuration transition.
# Carry its per-main groups across the same edges that supply the verified tool.
_CheckerReportsInfo = provider(doc = "Selected report groups from the checker binary's native configuration.", fields = ["groups"])
_CHECKER_EDGES = ["_lint_checker", "lint_checker_binary"]

def _lint_impl(target, ctx, profile = "lint"):
    if hasattr(ctx.rule.attr, "lint_checker_binary"):
        return [ctx.rule.attr.lint_checker_binary[0][_CheckerReportsInfo]]
    if LintVerificationInfo in target:
        groups = dict(ctx.rule.attr._lint_checker[_CheckerReportsInfo].groups)

        # Bind the forwarded index to the checker named by this configuration's
        # successful registry verification, not a sibling product-mode binary.
        for name in ["aobus_lint", "aobus_lint_index"]:
            if name in groups:
                groups[name] = depset([target[LintVerificationInfo].result], transitive = [groups[name]])
        return [OutputGroupInfo(**groups)]
    owner = _lint_owner(
        target,
        ctx,
        profile,
        cli_groups = profile == "lint",
        input_index = getattr(ctx.attr, "aobus_lint_inputs", "off") == "on",
    )
    groups = {"aobus_lint": depset(owner.artifacts), "aobus_lint_contexts": depset([owner.metadata])}
    if owner.selection_groups != None:
        groups.update({name: depset(files) for name, files in owner.selection_groups.items()})
    if "aobus-lint-sdk-host" in getattr(ctx.rule.attr, "tags", []):
        return [OutputGroupInfo(**groups), _CheckerReportsInfo(groups = groups)]
    return [OutputGroupInfo(**groups)]

def _identity_mode(main, profile):
    if profile == "analyzer":
        return "ANALYZER"
    return "RELAXED" if is_test_path(main.short_path) and not main.short_path.startswith("test/lint/fixture/") else "STRICT"

lint_aspect = aspect(
    implementation = _lint_impl,
    attr_aspects = _CHECKER_EDGES,
    requires = [_lint_header_origin_aspect],
    attrs = {
        # The portal names real consumers per run through --aspects_parameters;
        # the selection stays out of the policy every report action reads.
        "aobus_lint_consumers": attr.string(default = "{}"),
        # Only platform-input pruning needs the additional inventory scan.
        "aobus_lint_inputs": _LINT_INPUT_PARAMETER,
        "_helper": attr.label(default = Label("//:script/ao/graph/bazel_lint_action.py"), allow_single_file = True),
        "_verification": attr.label(default = Label("//tool/lint:verification")),
    },
    fragments = ["cpp"],
    toolchains = use_cc_toolchain(),
)

def _analyzer_impl(target, ctx):
    # The explicit clang-analyzer profile: same native compile contexts and
    # consumer passes, never an alias the ordinary lint gate could accept.
    return _lint_impl(target, ctx, profile = "analyzer")

analyzer_aspect = aspect(
    implementation = _analyzer_impl,
    attr_aspects = _CHECKER_EDGES,
    requires = [header_origin_aspect],
    attrs = {
        "aobus_lint_consumers": attr.string(default = "{}"),
        "_helper": attr.label(default = Label("//:script/ao/graph/bazel_lint_action.py"), allow_single_file = True),
        "_verification": attr.label(default = Label("//tool/lint:verification")),
    },
    fragments = ["cpp"],
    toolchains = use_cc_toolchain(),
)

def _graph_dep_infos(ctx):
    """Merge the propagated graph providers of every attribute value.

    attr_aspects = "*" propagates along all attributes, including the implicit
    tool dependencies such as _verification, so the checker plugin sources are
    reached. dir() enumerates the attribute names without a per-rule list that
    could silently drop a future dependency edge.
    """
    records = []
    closure = []
    uncovered = []
    indices = []
    reports = []
    logs = []
    contexts = []
    compile_input_maps = []
    for name in dir(ctx.rule.attr):
        value = getattr(ctx.rule.attr, name)
        for item in (value if type(value) == "list" else [value]):
            # Source files and plain values carry no aspect application.
            if type(item) == "Target" and LintGraphInfo in item:
                info = item[LintGraphInfo]
                records.append(info.records)
                closure.append(info.closure_items)
                uncovered.append(info.uncovered_files)
                indices.append(info.indices)
                reports.append(info.reports)
                logs.append(info.logs)
                contexts.append(info.contexts)
                compile_input_maps.append(info.compile_inputs)
    return (records, closure, uncovered, indices, reports, logs, contexts, compile_input_maps)

def _empty_graph_info():
    return LintGraphInfo(
        records = depset(),
        closure_items = depset(),
        uncovered_files = depset(),
        indices = depset(),
        reports = depset(),
        logs = depset(),
        contexts = depset(),
        compile_inputs = {},
    )

def _has_authored_lint_input(ctx):
    # Match the portal's authored-source owner scope. Generated-only catalogs
    # and GLib resource owners still build normally, but are not authored lint
    # mains; their generated style is not project source policy.
    for attribute in ["srcs", "hdrs", "textual_hdrs", "additional_compiler_inputs"]:
        for file in getattr(ctx.rule.files, attribute, []):
            if file.is_source and not file.path.startswith("external/") and file.extension in _SOURCE_SUFFIXES + _HEADER_SUFFIXES + ["def"]:
                return True
    return False

def _declared_spellings(context, virtual_headers):
    """Bind direct checkout headers to the roots of their declaring target."""
    direct = context.direct_public_headers + context.direct_textual_headers + context.direct_private_headers
    aliases = {f.path: virtual_headers[f.path] for f in direct if virtual_headers.get(f.path) and not _non_checkout_path(virtual_headers[f.path])}
    originals = {path: True for path in aliases.values()}
    roots = depset(transitive = [context.includes, context.system_includes, context.local_includes]).to_list()
    physical_roots = [root + "/" for root in roots if root and root != "." and not _non_checkout_path(root)]

    # rules_cc adds a generated counterpart to each physical search root.
    # That ancestor of a symlink does not publish its _virtual_includes path.
    alias_roots = [root + "/" for root in roots if "/_virtual_includes/" in root]
    declarations = []
    for file in direct:
        if file.extension not in _HEADER_SUFFIXES:
            continue
        if file.path in aliases:
            prefixes = alias_roots
        elif file.is_source and _source_input_path(file):
            prefixes = physical_roots
        else:
            continue
        names = [file.path[len(prefix):] for prefix in prefixes if file.path.startswith(prefix)]
        if not names:
            # rules_cc also lists the source alongside its virtual symlink.
            # The execroot fallback is not a second publication of that source.
            if file.path in originals:
                continue
            if not file.is_source:
                fail("Missing declared include root for " + file.path)
            names = [file.path]
        declarations.extend([(file.path, name) for name in names])
    return declarations

def _lint_graph_impl(target, ctx):
    if ctx.label.repo_name:
        # External SDK targets are never lint owners; nothing below them is one.
        return [_empty_graph_info()]
    records, closure, uncovered, indices, reports, logs, contexts, compile_input_maps = _graph_dep_infos(ctx)
    dep_closure = depset(transitive = closure)
    compile_inputs = {}
    for mapping in compile_input_maps:
        compile_inputs.update(mapping)
    own_record = None
    own_uncovered_files = []
    own_indices = []
    own_reports = []
    own_logs = []
    own_contexts = []
    own_closure = []

    # Native compiler ownership: a rule that declares eligible sources but
    # compiles none of them (a code generator consuming them as action
    # inputs) is not their owner; the real owners compile these sources and
    # stay in this aspect's reach, so the fail-loud coverage contract is
    # preserved. Header-only interface owners keep their inventory below.
    owns_native_sources = _native_compile_actions(target) or not _declares_eligible_sources(ctx)
    if CcInfo in target and _has_authored_lint_input(ctx) and owns_native_sources:
        owner = _lint_owner(target, ctx)
        own_indices = [owner.index]
        own_reports = owner.reports
        own_logs = owner.logs
        own_contexts = owner.contexts
        own_uncovered_files = owner.uncovered_files
        own_closure = [item["path"] for item in owner.uncovered]
        if owner.sources:
            # The record's closure items are the uncovered paths this owner and
            # its dependencies declare; a consumer of an unpaired header always
            # depends on its owner, so this is the candidate set for replay.
            own_record = json.encode({
                "schema": 1,
                "owner": str(ctx.label),
                "configuration": ctx.bin_dir.path,
                "index": owner.index.path,
                "sources": owner.sources,
                "spellings": target[HeaderOriginInfo].direct_spellings,
                "uncovered": owner.uncovered,
                "closure_items": sorted({path: None for path in own_closure + dep_closure.to_list()}),
                "tus": owner.tus,
            })
            compile_inputs.update(owner.compile_inputs)
    return [LintGraphInfo(
        records = depset([own_record] if own_record else [], transitive = records),
        closure_items = depset(own_closure, transitive = closure),
        uncovered_files = depset(own_uncovered_files, transitive = uncovered),
        indices = depset(own_indices, transitive = indices),
        reports = depset(own_reports, transitive = reports),
        logs = depset(own_logs, transitive = logs),
        contexts = depset(own_contexts, transitive = contexts),
        compile_inputs = compile_inputs,
    )]

lint_graph_aspect = aspect(
    implementation = _lint_graph_impl,
    # "*" must be the only entry: propagate along every attribute, including
    # implicit tool dependencies, so no project compile owner is skipped.
    attr_aspects = ["*"],
    requires = [header_origin_aspect],
    apply_to_generating_rules = True,
    attrs = {
        # No public parameter attribute: a rule-applied aspect may not carry an
        # unrestricted string parameter, and the graph's consumer replays are
        # declared actions, never a command-line selection.
        "_helper": attr.label(default = Label("//:script/ao/graph/bazel_lint_action.py"), allow_single_file = True),
        "_verification": attr.label(default = Label("//tool/lint:verification")),
    },
    fragments = ["cpp"],
    toolchains = use_cc_toolchain(),
)
