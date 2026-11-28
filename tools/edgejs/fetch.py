import json
import os
import shutil
import subprocess
import sys
import tarfile
import io
import hashlib

HERE = os.path.dirname(os.path.abspath(__file__))


def git(*args, cwd=None, capture=False):
    result = subprocess.run(["git", *args], cwd=cwd, check=True, stdout=subprocess.PIPE if capture else None)
    return result.stdout if capture else None


def fetch(store, source):
    with open(os.path.join(HERE, "pins.json")) as handle:
        pins = json.load(handle)
    shutil.rmtree(source, ignore_errors=True)
    os.makedirs(source)
    for name, pin in pins.items():
        repo_dir = os.path.join(store, name)
        if not os.path.isdir(os.path.join(repo_dir, ".git")):
            os.makedirs(repo_dir, exist_ok=True)
            git("init", "-q", repo_dir)
        have = subprocess.run(["git", "cat-file", "-e", pin["commit"] + "^{commit}"], cwd=repo_dir, stderr=subprocess.DEVNULL).returncode == 0
        if not have:
            git("fetch", "-q", "--depth", "1", "https://github.com/" + pin["repo"] + ".git", pin["commit"], cwd=repo_dir)
        archive = git("archive", "--format=tar", pin["commit"], cwd=repo_dir, capture=True)
        actual = hashlib.sha256(archive).hexdigest()
        if actual != pin["sha256"]:
            sys.exit("edgejs fetch: %s at %s has sha256 %s, the pin says %s" % (name, pin["commit"], actual, pin["sha256"]))
        target = os.path.join(source, pin["path"])
        os.makedirs(target, exist_ok=True)
        with tarfile.open(fileobj=io.BytesIO(archive)) as tar:
            tar.extractall(target, filter="fully_trusted")
        print("fetched %s %s sha256 %s" % (name, pin["commit"], actual))


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: fetch.py <store dir> <source dir>")
    fetch(os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]))
