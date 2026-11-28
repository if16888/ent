#!/usr/bin/env python3
"""Build real Lua/ent link configurations and run ordinary local SDK fixtures."""

import argparse
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess


ROOT = Path(__file__).resolve().parents[1]
PROFILES = {
    # (ent linkage, Lua enabled, Lua link mode)
    "shared-external": ("shared", True, "shared"),
    "static-external": ("static", True, "shared"),
    "shared-vendored": ("shared", True, "static"),
    "shared-off": ("shared", False, "static"),
}
LIFECYCLE = "test_ent_script_lifecycle"
INIT_FAILURE = "test_ent_script_init_failure"


def run(*args, env=None, cwd=None, capture=False):
    command = [str(arg) for arg in args]
    print("+ " + " ".join(shlex.quote(arg) for arg in command), flush=True)
    if capture:
        result = subprocess.run(command, env=env, cwd=cwd, check=False, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        print(result.stdout, end="", flush=True)
        result.check_returncode()
        return result.stdout
    subprocess.run(command, env=env, cwd=cwd, check=True)
    return None


def cmake_cache(path):
    values = {}
    for line in (path / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line.startswith(("#", "//")) or ":" not in line or "=" not in line:
            continue
        key, _, rest = line.partition(":")
        values[key] = rest.partition("=")[2]
    return values


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def check_configuration(build, profile, provider, db):
    linkage, enabled, mode = PROFILES[profile]
    cache = cmake_cache(build)
    require(cache.get("ENT_ENABLE_LUA") == ("ON" if enabled else "OFF"),
            f"{profile}: Lua configuration did not stay enabled/disabled")
    require(cache.get("ENT_BUILD_STATIC") == ("ON" if linkage == "static" else "OFF"),
            f"{profile}: wrong ent static product")
    require(cache.get("ENT_BUILD_SHARED") == ("ON" if linkage == "shared" else "OFF"),
            f"{profile}: wrong ent shared product")
    require(cache.get("ENT_LUA_LINK_MODE") == mode, f"{profile}: wrong Lua link mode")
    require(cache.get("ENT_LUA_TARGET") == ("ent_lua_static" if enabled and mode == "static" else ""),
            f"{profile}: wrong active vendored Lua target")
    require(cache.get("ENT_LUA_DEP_TARGET") == ("EntLua::Lua" if enabled and mode == "shared" else ""),
            f"{profile}: wrong active external Lua target")
    for backend in ("SQLITE", "MYSQL", "PGSQL"):
        require(cache.get("ENT_ENABLE_" + backend) == db,
                f"{profile}: unexpected {backend} backend configuration")
        if db == "ON":
            require(cache.get("ENT_" + backend + "_FOUND") == "ON",
                    f"{profile}: {backend} development dependency missing")
    if enabled and mode == "shared":
        check_provider(cache, provider, profile)


def check_provider(cache, provider, profile):
    for key in ("EntLua_INCLUDE_DIR", "EntLua_LIBRARY"):
        require(key in cache and provider in Path(cache[key]).resolve().parents,
                f"{profile}: {key} did not resolve to the fixture provider")
    require(cache.get("EntLua_LINKS_54") == "1", "Lua 5.4 link check did not pass")


def check_tests(build, enabled, linkage, db, env):
    result = subprocess.run(
        ["ctest", "-C", "Release", "--show-only=json-v1"],
        env=env, cwd=build, check=True, text=True, stdout=subprocess.PIPE)
    registered = {test["name"] for test in json.loads(result.stdout)["tests"]}
    required = {
        "test_ent_msg", "test_ent_script", "test_ent_init_concurrency", "test_ent_shm",
        "test_ent_db_limits", "test_ent_optional_backends", LIFECYCLE,
    }
    if enabled:
        required.update({INIT_FAILURE, "test_ent_script_return_compat"})
    if db == "ON":
        required.update({"test_ent_db", "test_ent_db_sqlite_contract",
                         "test_ent_db_sqlite_cells", "test_ent_db_reinit_failure",
                         "test_ent_db_limits_live"})
    if linkage == "static":
        required.add("test_utl_malloc")
    if enabled:
        required.add("test_lua_upstream")
    require(required <= registered,
            "missing applicable tests: " + ", ".join(sorted(required - registered)))
    require((INIT_FAILURE in registered) == enabled, "unexpected init failure fixture")
    print("Registered applicable tests:", ", ".join(sorted(required)), flush=True)


def check_lifecycle(output, enabled, failure=False):
    require("script lifecycle OK" in output, "fixture did not complete its lifecycle")
    if enabled:
        require(output.count("fixture configuration missing") == 8,
                "expected a diagnostic for each ordinary rule initialization failure")
    if failure:
        require(output.count("ENT_ScriptInit failed,reason[") == 8,
                "expected a diagnostic for each injected library initialization failure")


def runtime_env(provider, install=None):
    env = os.environ.copy()
    if os.name == "nt":
        name, relative = "PATH", "bin"
    elif os.sys.platform == "darwin":
        name, relative = "DYLD_LIBRARY_PATH", "lib"
    else:
        name, relative = "LD_LIBRARY_PATH", "lib"
    paths = []
    if install is not None:
        paths.append(str(install / relative))
    if provider is not None:
        paths.append(str(provider / relative))
    if paths:
        if env.get(name):
            paths.append(env[name])
        env[name] = os.pathsep.join(paths)
    return env


def configure(source, build, generator, *options):
    run("cmake", "-S", source, "-B", build, *generator,
        "-DCMAKE_BUILD_TYPE=Release", *options)


def build_targets(build, jobs, *targets):
    args = ["cmake", "--build", build, "--config", "Release", "--parallel", jobs]
    if targets:
        args += ["--target", *targets]
    run(*args)


def validate_profile(work, provider, profile, generator, jobs, with_db):
    linkage, enabled, mode = PROFILES[profile]
    build = work / profile
    db = "ON" if with_db and profile == "shared-external" else "OFF"
    external = enabled and mode == "shared"
    provider_option = (f"-DCMAKE_PREFIX_PATH={provider}" if external else
                       "-DCMAKE_DISABLE_FIND_PACKAGE_EntLua=TRUE")
    options = [
        provider_option,
        f"-DENT_BUILD_SHARED={'ON' if linkage == 'shared' else 'OFF'}",
        f"-DENT_BUILD_STATIC={'ON' if linkage == 'static' else 'OFF'}",
        f"-DENT_ENABLE_LUA={'ON' if enabled else 'OFF'}", f"-DENT_LUA_LINK_MODE={mode}",
        f"-DENT_ENABLE_SQLITE={db}", f"-DENT_ENABLE_MYSQL={db}", f"-DENT_ENABLE_PGSQL={db}",
        "-DBUILD_TESTING=ON", "-DENT_BUILD_EXAMPLES=OFF",
    ]
    configure(ROOT, build, generator, *options)
    check_configuration(build, profile, provider, db)
    if profile == "shared-external":
        # Repeat configure in place to ensure the provider is not erased by a
        # cache reset. Compile all targets to catch tests linked to absent ent_s.
        run("cmake", "-S", ROOT, "-B", build)
        check_configuration(build, profile, provider, db)
        # An explicitly unavailable library must not look like an enabled
        # backend; the same build directory must recover on re-discovery.
        run("cmake", "-S", ROOT, "-B", build, "-DENT_ENABLE_LUA=ON",
            f"-DEntLua_LIBRARY={work / 'missing-lua-library'}")
        require(cmake_cache(build).get("ENT_ENABLE_LUA") == "OFF",
                "missing Lua dependency did not disable the optional backend")
        run("cmake", "-S", ROOT, "-B", build, "-UEntLua_LIBRARY", "-DENT_ENABLE_LUA=ON")
        check_configuration(build, profile, provider, db)
        build_targets(build, jobs)
    else:
        targets = [LIFECYCLE]
        if enabled:
            targets.append(INIT_FAILURE)
        build_targets(build, jobs, *targets)

    env = runtime_env(provider if external else None)
    check_tests(build, enabled, linkage, db, env)
    output = run("ctest", "-C", "Release", "-V", "--output-on-failure",
                 "-R", f"^{LIFECYCLE}$", capture=True, cwd=build, env=env)
    check_lifecycle(output, enabled)
    if enabled:
        output = run("ctest", "-C", "Release", "-V", "--output-on-failure",
                     "-R", f"^{INIT_FAILURE}$", capture=True, cwd=build, env=env)
        check_lifecycle(output, enabled, failure=True)
    if profile == "shared-external":
        run("ctest", "-C", "Release", "--output-on-failure",
            "-R", "^test_ent_script_return_compat$", cwd=build, env=env)
    if db == "ON":
        run("ctest", "-C", "Release", "--output-on-failure",
            "-R", "^(test_ent_db_sqlite_cells|test_ent_db_sqlite_contract)$",
            cwd=build, env=env)

    install = work / (profile + "-install")
    relocated = work / (profile + "-relocated")
    run("cmake", "--install", build, "--config", "Release", "--prefix", install)
    install.rename(relocated)
    prefix = f"{relocated};{provider}" if external else str(relocated)
    languages = ("C", "CXX") if profile == "shared-external" else ("C",)
    for language in languages:
        consumer = work / (profile + "-consumer-" + language.lower())
        options = [
            f"-DCMAKE_PREFIX_PATH={prefix}", f"-DENT_CONSUMER_LINKAGE={linkage}",
            f"-DENT_EXPECT_LUA={int(enabled)}", f"-DENT_EXPECT_EXTERNAL={int(external)}",
            f"-DENT_CONSUMER_LANG={language}",
        ]
        if not external:
            options.append("-DCMAKE_DISABLE_FIND_PACKAGE_EntLua=TRUE")
        configure(ROOT / "test/lua_sdk_consumer", consumer, generator, *options)
        if external:
            check_provider(cmake_cache(consumer), provider, profile + " SDK")
        build_targets(consumer, jobs)
        output = run("ctest", "-C", "Release", "-V", "--output-on-failure",
                     capture=True, cwd=consumer,
                     env=runtime_env(provider if external else None, relocated))
        check_lifecycle(output, enabled)
    print(f"{profile}: configuration, linked lifecycle and relocated SDK OK", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True, type=Path,
                        help="new directory for independent build/install evidence")
    parser.add_argument("--profiles", nargs="+", choices=PROFILES, default=list(PROFILES))
    parser.add_argument("--platform", choices=("x64", "Win32"),
                        help="Visual Studio generator platform (Windows)")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--with-db", action="store_true",
                        help="compile existing DB backends in the full shared-external build")
    args = parser.parse_args()

    work = args.build_dir.resolve()
    work.mkdir(parents=True, exist_ok=False)
    provider = work / "provider"
    generator = ["-A", args.platform] if args.platform else []
    if not generator and os.name != "nt" and shutil.which("ninja"):
        generator = ["-G", "Ninja"]
    if any(PROFILES[profile][1:] == (True, "shared") for profile in args.profiles):
        provider_build = work / "provider-build"
        configure(ROOT / "test/lua_shared_provider", provider_build, generator)
        build_targets(provider_build, args.jobs)
        run("cmake", "--install", provider_build, "--config", "Release", "--prefix", provider)
    for profile in args.profiles:
        validate_profile(work, provider, profile, generator, args.jobs, args.with_db)


if __name__ == "__main__":
    main()
