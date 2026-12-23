"""The firmware-update builds keep their version inside the marker's character set."""

from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "git_branch.py"


class _Env(dict):
    """Stands in for the SCons env: build flags with TBOT_FW_BOARD, one middleware."""

    def __init__(self, project_dir, flags):
        super().__init__(PIOENV="murphy", PROJECT_DIR=str(project_dir))
        self.flags = flags
        self.middleware = None

    def GetProjectOption(self, _name, _default):
        return self.flags

    def AddBuildMiddleware(self, fn):
        self.middleware = fn


def load_script():
    source = SCRIPT.read_text(encoding="utf-8")
    namespace = {"__name__": "git_branch_test"}
    exec(compile(source.split("# PlatformIO/SCons entry point")[0], str(SCRIPT), "exec"), namespace)
    return namespace


def version_for_branch(namespace, tmp, branch, flags):
    repo = tmp / branch.replace("/", "_")[:40]
    repo.mkdir()
    (repo / "platformio.ini").write_text("[crosspoint]\nversion = 2.1.0\n", encoding="utf-8")
    git = ["git", "-C", str(repo), "-c", "user.name=t", "-c", "user.email=t@t", "-c", "commit.gpgsign=false"]
    subprocess.run(git + ["init", "-q", "-b", branch], check=True)
    subprocess.run(git + ["add", "platformio.ini"], check=True)
    subprocess.run(git + ["commit", "-q", "-m", "x"], check=True)
    env = _Env(repo, flags)
    namespace["inject_version"](env)
    return namespace


def main():
    import tempfile

    allowed = re.compile(r"^[A-Za-z0-9._+-]{1,64}$")
    namespace = load_script()
    printed = []
    namespace["print"] = lambda *args, **_: printed.append(" ".join(str(a) for a in args))
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for branch in ("feat/ota+x", "a-" + "b" * 80):
            printed.clear()
            version_for_branch(namespace, tmp, branch, '-DTBOT_FW_OTA=1 -DTBOT_FW_BOARD=\\"murphy-m3\\"')
            version = next(p.split(": ", 1)[1] for p in printed if p.startswith("CrossPoint build version"))
            assert allowed.match(version), version
            assert version.startswith("2.1.0-dev-"), version
        # Builds without the update keep the branch name as it is.
        printed.clear()
        version_for_branch(namespace, tmp, "feat/plain", "-DOTHER=1")
        version = next(p.split(": ", 1)[1] for p in printed if p.startswith("CrossPoint build version"))
        assert "/" in version, version
    print("git_branch version: OK")


if __name__ == "__main__":
    main()
