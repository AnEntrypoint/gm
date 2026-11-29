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


def load_pins():
    with open(os.path.join(HERE, "pins.json")) as handle:
        pins = json.load(handle)
    return pins, pins.pop("patches", [])


def apply_patches(source, patches):
    for entry in patches:
        path = os.path.join(HERE, "patches", entry["file"])
        digest = hashlib.sha256(open(path, "rb").read()).hexdigest()
        if digest != entry["sha256"]:
            sys.exit("edgejs patch %s has sha256 %s, the pin says %s" % (entry["file"], digest, entry["sha256"]))
        forward = subprocess.run(["patch", "-p1", "--dry-run", "-s", "-i", path], cwd=source, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
        if forward:
            subprocess.run(["patch", "-p1", "-s", "-i", path], cwd=source, check=True)
            print("applied %s" % entry["file"])
            continue
        reversed_already = subprocess.run(["patch", "-p1", "-R", "--dry-run", "-s", "-i", path], cwd=source, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0
        if not reversed_already:
            sys.exit("edgejs patch %s applies to neither the pinned source nor its patched form" % entry["file"])
        print("already applied %s" % entry["file"])


def fetch(store, source):
    pins, patches = load_pins()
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
    apply_patches(source, patches)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--apply":
        apply_patches(os.path.abspath(sys.argv[2]), load_pins()[1])
    elif len(sys.argv) == 3:
        fetch(os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]))
    else:
        sys.exit("usage: fetch.py <store dir> <source dir>  |  fetch.py --apply <source dir>")
