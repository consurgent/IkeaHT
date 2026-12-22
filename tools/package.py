#!/usr/bin/env python3
# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0

"""Export the full source and a matching header-only archive from one revision."""

import argparse
import hashlib
import posixpath
import re
import subprocess
import tarfile
import tempfile
from pathlib import Path
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parents[1]


def git(*args):
    return subprocess.check_output(["git", *args], text=True, cwd=ROOT).strip()


def check_links(files):
    """Check relative Markdown links and heading fragments in the actual archive."""
    texts = {k: v.decode() for k, v in files.items() if k.endswith(".md")}
    headings = {
        k: {
            re.sub(r"[^\w -]", "", h.lower()).replace(" ", "-")
            for h in re.findall(r"^#+ (.+)$", text, re.MULTILINE)
        }
        for k, text in texts.items()
    }
    targets = files.keys() | {str(d) for k in files for d in Path(k).parents}
    count = 0
    for path, text in texts.items():
        prose = re.sub(r"```.*?```", "", text, flags=re.DOTALL)
        prose = re.sub(r"`[^`]*`", "code", prose)
        links = re.findall(r"\[[^\]]+\]\(([^\s)]+)", prose)
        # Responsive illustrations use a picture element with one URL
        # per source, plus an ordinary img for other Markdown renderers.
        links += re.findall(r'<(?:source|img)\b[^>]*?\bsrc(?:set)?="([^"]+)"', prose)
        for url in links:
            if "://" in url or url.startswith("mailto:"):
                continue
            name, _, fragment = url.partition("#")
            target = path
            if name:
                target = posixpath.normpath(
                    posixpath.join(posixpath.dirname(path), unquote(name))
                )
            if target not in targets or (
                fragment and unquote(fragment) not in headings.get(target, set())
            ):
                raise SystemExit(f"{path} links to missing {url}")
            count += 1
    print(f"Checked {count} local links in {len(texts)} documents")


def build(directory):
    if not (ROOT / ".git").exists():
        raise SystemExit(
            "Package from a Git checkout. Source archives are ready to use."
        )
    commit = git("rev-parse", "HEAD")
    header = git("show", f"{commit}:include/ikea/ht/types.hpp")
    version = re.search(r'\bversion = "(\d+\.\d+\.\d+(?:-rc\.\d+)?)";', header)
    if not version:
        raise SystemExit("Missing release version in the committed public header")
    base = "ikeaht-" + version[1]
    directory.mkdir(parents=True, exist_ok=True)
    print(f"Packaging {commit} from Git. Local working tree changes are excluded.")
    with tempfile.TemporaryDirectory(dir=directory) as tmp:
        root = Path(tmp).resolve()
        source, files = export(root, base, commit)
        if files.keys() != set(
            git("ls-tree", "-r", "--name-only", commit).splitlines()
        ):
            raise SystemExit("Archive file list differs from the committed sources")
        for required in ("LICENSE", "NOTICE", "include/ikea/ht.hpp", "README.md"):
            if not files.get(required):
                raise SystemExit(f"Missing {required}")
        check_links(files)
        examples = re.findall(rb"```cpp\n(.*?)```", files["README.md"], re.DOTALL)
        if not examples or examples[0] not in files["examples/count.cpp"]:
            raise SystemExit("Keep the README example in sync with examples/count.cpp")
        headers, subset = export(
            root, base + "-headers", commit, "include", "LICENSE", "NOTICE"
        )
        expected = {
            k: v
            for k, v in files.items()
            if k.startswith("include/") or k in ("LICENSE", "NOTICE")
        }
        if subset != expected:
            raise SystemExit("Vendor files differ from the source distribution")
        for archive in source, headers:
            digest = hashlib.sha256(archive.read_bytes()).hexdigest()
            dest = archive.replace(directory / archive.name)
            dest.with_suffix(".gz.sha256").write_text(f"{digest}  {dest.name}\n")
            print(f"{dest}  {digest}")


def export(root, name, commit, *paths):
    archive = root / (name + ".tar.gz")
    git(
        "-c",
        "tar.umask=0022",
        "archive",
        "--format=tar.gz",
        f"--prefix={name}/",
        f"--output={archive}",
        commit,
        *paths,
    )
    files = {}
    with tarfile.open(archive) as source:
        for item in source:
            if item.isdir():
                continue
            if not item.isfile() or not item.name.startswith(name + "/"):
                raise SystemExit(f"Unexpected archive member {item.name}")
            files[item.name[len(name) + 1 :]] = source.extractfile(item).read()
    return archive, files


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="Artifact directory")
    build(parser.parse_args().directory)
