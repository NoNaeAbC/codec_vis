"""Install the pinned OpenAPV archive and headers under build/."""
import json
from pathlib import Path
import subprocess

url, revision = json.loads(Path("packaging/ci/dependencies.json").read_text())["openapv"]
source = Path("build/openapv-src")
output = Path("build/openapv-build")
prefix = Path("build/openapv-local").resolve()


def run(*args):
    subprocess.run(args, check=True)


if not (source / ".git").exists():
    run("git", "init", source)
head = subprocess.run(["git", "-C", source, "rev-parse", "--verify", "--quiet", "HEAD"],
                      capture_output=True, text=True)
if head.stdout.strip() != revision:
    run("git", "-C", source, "fetch", "--depth=1", url, revision)
    run("git", "-C", source, "checkout", "--detach", revision)
run("cmake", "-S", source, "-B", output, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
    f"-DCMAKE_INSTALL_PREFIX={prefix}", "-DCMAKE_INSTALL_LIBDIR=lib", "-DOAPV_BUILD_SHARED_LIB=OFF",
    "-DOAPV_BUILD_APPS=OFF", "-DENABLE_TESTS=OFF")
run("cmake", "--build", output)
run("cmake", "--install", output)
