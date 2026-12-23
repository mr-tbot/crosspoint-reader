"""
PlatformIO pre-build script: inject git branch and short SHA into
CROSSPOINT_VERSION for development environments.

Results in a version string like:  1.1.0-dev-feat-kosync-xpath-05c6cf8
Release environments are unaffected; they set CROSSPOINT_VERSION in the ini.

Environments with the automatic firmware update (TBOT_FW_BOARD in their
build_flags) also get TBOT_FW_BUILD, the Unix time of the HEAD commit.
"""

import configparser
import os
import re
import subprocess
import sys


def warn(msg):
    print(f'WARNING [git_branch.py]: {msg}', file=sys.stderr)


def run_git_value(project_dir, args, label):
    try:
        value = subprocess.check_output(
            ['git', *args],
            text=True, stderr=subprocess.PIPE, cwd=project_dir
        ).strip()
        # Strip characters that would break a C string literal
        return ''.join(c for c in value if c not in '"\\')
    except FileNotFoundError:
        warn(f'git not found on PATH; {label} suffix will be "unknown"')
        return 'unknown'
    except subprocess.CalledProcessError as e:
        warn(
            f'git command failed (exit {e.returncode}): '
            f'{e.stderr.strip()}; {label} suffix will be "unknown"'
        )
        return 'unknown'
    except OSError as e:
        warn(
            f'OS error reading git {label}: {e}; '
            f'{label} suffix will be "unknown"'
        )
        return 'unknown'
    except Exception as e:  # pylint: disable=broad-exception-caught
        warn(
            f'Unexpected error reading git {label}: {e}; '
            f'{label} suffix will be "unknown"'
        )
        return 'unknown'


def get_git_branch(project_dir):
    branch = run_git_value(
        project_dir, ['rev-parse', '--abbrev-ref', 'HEAD'], 'branch'
    )
    # Detached HEAD has no branch name.
    if branch == 'HEAD':
        return 'detached'
    return branch


def get_git_short_sha(project_dir):
    return run_git_value(
        project_dir, ['rev-parse', '--short', 'HEAD'], 'short SHA'
    )


def get_base_version(project_dir):
    ini_path = os.path.join(project_dir, 'platformio.ini')
    if not os.path.isfile(ini_path):
        warn(f'platformio.ini not found at {ini_path}; base version will be "0.0.0"')
        return '0.0.0'
    config = configparser.ConfigParser()
    config.read(ini_path, encoding='utf-8')
    if not config.has_option('crosspoint', 'version'):
        warn('No [crosspoint] version in platformio.ini; base version will be "0.0.0"')
        return '0.0.0'
    return config.get('crosspoint', 'version')


DEV_ENVS = (
    'default', 'sticky', 'ws397', 'x4pro', 'x4c', 'metalio_eink4', 'papermono', 'eego_a4',
    'picco', 'onepage', 'lilygo_t5s3', 'lilygo_t5s3-launcher', 'murphy', 'tdeckpro_v10',
    'tdeckpro_v10-launcher'
)


def get_commit_time(project_dir):
    value = run_git_value(project_dir, ['log', '-1', '--format=%ct'], 'commit time')
    return value if value.isdigit() else None


def uses_fw_update(env):
    # Builds with the automatic firmware update set TBOT_FW_BOARD (see [tbot_fw]
    # in platformio.ini); their image marker needs the commit time as its build.
    try:
        flags = env.GetProjectOption('build_flags', [])
    except AttributeError:
        return False
    if not isinstance(flags, str):
        flags = ' '.join(flags)
    return 'TBOT_FW_BOARD' in flags


def marker_safe_version(version):
    # The firmware marker allows [A-Za-z0-9._+-]{1,64} as the version (update
    # contract A2; FwAutoUpdater.cpp static_asserts it). Branch names may hold
    # '/' and other characters, and may be long.
    return re.sub(r'[^A-Za-z0-9._+-]', '-', version)[:64]


def inject_version(env):
    project_dir = env['PROJECT_DIR']
    # (text a source must contain, define to add to it)
    defines = []
    fw_update = uses_fw_update(env)

    # Release environments set the version via build_flags in platformio.ini.
    if env['PIOENV'] in DEV_ENVS:
        base_version = get_base_version(project_dir)
        branch = get_git_branch(project_dir)
        short_sha = get_git_short_sha(project_dir)
        version_string = f'{base_version}-dev-{branch}-{short_sha}'
        if fw_update:
            version_string = marker_safe_version(version_string)
        defines.append((b'CROSSPOINT_VERSION', ('CROSSPOINT_VERSION', f'\\"{version_string}\\"')))
        print(f'CrossPoint build version: {version_string}')

    if fw_update:
        commit_time = get_commit_time(project_dir)
        if commit_time is None:
            # FwAutoUpdater.cpp then stops the build with #error.
            warn('no commit time; TBOT_FW_BUILD is not defined')
        else:
            defines.append((b'TBOT_FW_BUILD', ('TBOT_FW_BUILD', commit_time)))
            print(f'Firmware update build: {commit_time}')

    if not defines:
        return

    def add_defines(build_env, node):
        # Only these translation units depend on Git metadata. Keep library and
        # reader objects reusable when the branch or commit changes.
        contents = node.srcnode().get_contents()
        wanted = [define for text, define in defines if text in contents]
        if not wanted:
            return node
        define_env = build_env.Clone()
        define_env.Append(CPPDEFINES=wanted)
        return define_env.Object(node)

    env.AddBuildMiddleware(add_defines)


# PlatformIO/SCons entry point — Import and env are SCons builtins injected at runtime.
# When run directly with Python (e.g. for validation), a lightweight fake env is used
# so the git/version logic can be exercised without a full build.
try:
    Import('env')           # noqa: F821  # type: ignore[name-defined]
    inject_version(env)     # noqa: F821  # type: ignore[name-defined]
except NameError:
    class _Env(dict):
        def AddBuildMiddleware(self, _):
            # Validation mode only reports the computed version.
            return None

    _project_dir = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    inject_version(_Env({'PIOENV': 'default', 'PROJECT_DIR': _project_dir}))
