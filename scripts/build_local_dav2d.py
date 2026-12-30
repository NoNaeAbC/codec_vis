"""Build the same static dav2d revision as the release, without a system install."""
import json
from pathlib import Path
import subprocess

url, revision = json.loads(Path("packaging/ci/dependencies.json").read_text())["dav2d"]
source = Path("build/dav2d-src")
output = Path("build/dav2d-local")


def run(*args):
    subprocess.run(args, check=True)


if not (source / ".git").exists():
    run("git", "init", source)
head = subprocess.run(["git", "-C", source, "rev-parse", "--verify", "--quiet", "HEAD"],
                      capture_output=True, text=True)
if head.stdout.strip() != revision:
    run("git", "-C", source, "fetch", "--depth=1", url, revision)
    run("git", "-C", source, "checkout", "--detach", revision)
run("meson", "setup", output, source, "--buildtype=release", "--default-library=static",
    "-Denable_tests=false", "-Denable_tools=false")
run("meson", "compile", "-C", output)
