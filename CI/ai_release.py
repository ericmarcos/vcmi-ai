"""Promote original, unarchived CI packages to a new GitHub draft."""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

REPO = "ericmarcos/vcmi-ai"
PACKAGES = {
    "mac-arm": ("mac-arm", "arm.dmg", "macOS-arm64.dmg"),
    "mac-intel": ("mac-intel", "intel.dmg", "macOS-x64.dmg"),
    "windows-x64": ("msvc-x64", "x64.zip", "Windows-x64.zip"),
    "linux-x64": ("linux-appimage-x64", "x86_64.AppImage", "Linux-x64.AppImage"),
    "linux-arm64": ("linux-appimage-arm64", "arm64.AppImage", "Linux-arm64.AppImage"),
}
CHECKS = {"Validate Code", "Upload Source Code Package"} | {
    f"Build+Test ({compiler})" for compiler in
    ("clang-latest-debug", "clang-oldest-release", "gcc-latest-release", "gcc-oldest-debug")
}


def api(path):
    return json.loads(subprocess.check_output(["gh", "api", f"repos/{REPO}/{path}"]))


def select(run, jobs, artifacts, sha, platforms, preview):
    if (run["path"] != ".github/workflows/github.yml" or run["head_sha"] != sha
            or run["head_branch"] != "develop" or run["head_repository"]["full_name"] != REPO
            or run["event"] != "push" or run["status"] != "completed"
            or run["conclusion"] not in (("success", "failure") if preview else ("success",))):
        raise ValueError("Expected a completed develop push for this commit. Stable requires a green run.")
    if not platforms or len(set(platforms)) != len(platforms) or set(platforms) - PACKAGES.keys():
        raise ValueError("Choose distinct platforms from " + ", ".join(PACKAGES))
    required = CHECKS | {f"Build ({PACKAGES[p][0]})" for p in platforms}
    missing = required - {j["name"] for j in jobs if j["conclusion"] == "success"}
    if missing:
        raise ValueError(f"Missing or unsuccessful checks: {sorted(missing)}")
    selected = {}
    for platform in platforms + ["source"]:
        if platform == "source":
            name, pattern = "Sources.tar.gz", r"release\.tar\.gz"
        else:
            _, suffix, name = PACKAGES[platform]
            pattern = rf"{run['id']}-vcmi-branch-develop-([0-9a-f]{{7,40}})-{re.escape(suffix)}"
        matches = [a for a in artifacts if not a["expired"] and a["size_in_bytes"] > 0
                   and (m := re.fullmatch(pattern, a["name"]))
                   and (platform == "source" or sha.startswith(m[1]))]
        if len(matches) != 1:
            raise ValueError(f"Expected exactly one current artifact for {platform}")
        selected["VCMI-AI-" + name] = matches[0]
    return selected


def download(artifact, dest):
    url = f"repos/{REPO}/actions/artifacts/{artifact['id']}/zip"
    with dest.open("xb") as file:
        subprocess.run(["gh", "api", url], stdout=file, check=True)
    with dest.open("rb") as file:
        checksum = hashlib.sha256()
        while chunk := file.read(1024 * 1024):
            checksum.update(chunk)
    digest = checksum.hexdigest()
    if artifact["digest"] != "sha256:" + digest or dest.stat().st_size != artifact["size_in_bytes"]:
        raise ValueError(f"Artifact verification failed for {dest.name}")
    return f"{digest}  {dest.name}\n"


def main():
    run_id, tag, sha = (os.environ[k] for k in ("RUN_ID", "TAG", "GITHUB_SHA"))
    if not re.fullmatch(r"[0-9]+", run_id) or not re.fullmatch(r"ai-v\d+\.\d+\.\d+(-preview\.\d+)?", tag):
        raise ValueError("Use a numeric run ID and ai-vX.Y.Z or ai-vX.Y.Z-preview.N")
    preview = "-preview." in tag
    path = f"actions/runs/{run_id}"
    run = api(path)
    jobs = api(path + "/jobs?per_page=100")["jobs"]
    artifacts = api(path + "/artifacts?per_page=100")["artifacts"]
    selected = select(run, jobs, artifacts, sha, [p.strip() for p in os.environ["PLATFORMS"].split(",")], preview)
    if any(r["ref"] == "refs/tags/" + tag for r in api("git/matching-refs/tags/" + tag)):
        raise ValueError("Tag already exists")
    if any(r["tag_name"] == tag for r in api("releases?per_page=100")):
        raise ValueError("Release already exists")
    notes = ("[Installation and downloads](https://heroesbench.com/vcmi-ai/) · "
             "[Player and CLI guide](https://heroesbench.com/vcmi-ai/docs/)\n\n"
             "Requires your own Heroes III Complete or Shadow of Death files. "
             "Keep your existing VCMI installation and saves separate.\n\n"
             f"[Build {run_id}](https://github.com/{REPO}/{path}) · Commit `{sha}`")
    if run["conclusion"] != "success":
        notes += "\n\nThis preview passed the required tests and included platform builds. Other CI jobs failed."
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        sums = "".join(download(a, folder / name) for name, a in sorted(selected.items()))
        (folder / "SHA256SUMS").write_text(sums)
        subprocess.run(["gh", "release", "create", tag, "--repo", REPO, "--draft", "--target", sha,
                        "--title", "VCMI AI " + tag[4:], "--notes", notes,
                        *(["--prerelease"] if preview else []), *sorted(folder.iterdir())], check=True)


if __name__ == "__main__":
    main()
