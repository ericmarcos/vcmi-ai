import hashlib
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from ai_release import CHECKS, PACKAGES, REPO, download, main, select


class ReleaseTest(unittest.TestCase):
    def setUp(self):
        self.sha = "abcd123" + "0" * 33
        self.run = dict(id=14, path=".github/workflows/github.yml", head_sha=self.sha,
                        head_branch="develop", event="push", status="completed",
                        head_repository=dict(full_name=REPO), conclusion="success")
        self.jobs = [dict(name=n, conclusion="success") for n in
                     sorted(CHECKS | {"Build (mac-arm)", "Build (msvc-x64)"})]
        self.files = [dict(name=n, size_in_bytes=10, expired=False) for n in
                      ["release.tar.gz", "14-vcmi-branch-develop-abcd123-arm.dmg",
                       "14-vcmi-branch-develop-abcd123-x64.zip", "partial-json-mac-arm"]]

    def packages(self, preview=True):
        return select(self.run, self.jobs, self.files, self.sha, ["mac-arm", "windows-x64"], preview)

    def test_exact_packages_and_corresponding_source(self):
        self.assertEqual(set(self.packages(False)), {"VCMI-AI-Sources.tar.gz",
                         "VCMI-AI-macOS-arm64.dmg", "VCMI-AI-Windows-x64.zip"})

    def test_wrong_commit_or_event(self):
        for key, value in [("head_sha", "b" * 40), ("event", "pull_request"), ("head_branch", "other")]:
            with patch.dict(self.run, {key: value}), self.assertRaises(ValueError):
                self.packages()

    def test_unrelated_failure_only_allowed_for_preview(self):
        self.run["conclusion"] = "failure"
        self.packages()
        with self.assertRaises(ValueError):
            self.packages(False)
        for job in self.jobs:
            with patch.dict(job, conclusion="failure"), self.assertRaises(ValueError):
                self.packages()

    def test_require_unique_available_files(self):
        for key, value in [("expired", True), ("name", "14-vcmi-branch-develop-bbbbbbb-arm.dmg")]:
            with patch.dict(self.files[1], {key: value}), self.assertRaises(ValueError):
                self.packages()
        self.files.append(self.files[1])
        with self.assertRaises(ValueError):
            self.packages()

    def test_all_package_names(self):
        for key in ["mac-intel", "linux-appimage-x64", "linux-appimage-arm64"]:
            self.jobs.append(dict(name=f"Build ({key})", conclusion="success"))
        for suffix in ["intel.dmg", "x86_64.AppImage", "arm64.AppImage"]:
            self.files.append(dict(name="14-vcmi-branch-develop-abcd123-" + suffix,
                                   expired=False, size_in_bytes=10))
        packages = select(self.run, self.jobs, self.files, self.sha, list(PACKAGES), False)
        self.assertEqual(set(packages), {
            "VCMI-AI-macOS-arm64.dmg", "VCMI-AI-macOS-x64.dmg", "VCMI-AI-Windows-x64.zip",
            "VCMI-AI-Linux-x64.AppImage", "VCMI-AI-Linux-arm64.AppImage", "VCMI-AI-Sources.tar.gz"})

    def test_draft_invocation(self):
        digest = hashlib.sha256(b"0123456789").hexdigest()
        for i, artifact in enumerate(self.files):
            artifact.update(id=i, digest="sha256:" + digest)

        def command(args, check, stdout=None):
            self.assertTrue(check)
            if args[1] == "api":
                stdout.write(b"0123456789")
                return
            self.assertEqual(args[:4], ["gh", "release", "create", tag])
            self.assertIn("--draft", args)
            self.assertEqual("--prerelease" in args, "preview" in tag)
            self.assertEqual(args[args.index("--target") + 1], self.sha)
            self.assertEqual(args[args.index("--repo") + 1], REPO)
            assets = {f.name: f for f in args if isinstance(f, Path)}
            self.assertEqual(set(assets), {"SHA256SUMS", "VCMI-AI-Sources.tar.gz", "VCMI-AI-macOS-arm64.dmg"})
            manifest = assets.pop("SHA256SUMS").read_text()
            self.assertEqual(manifest, "".join(f"{digest}  {name}\n" for name in sorted(assets)))

        for tag in ["ai-v0.1.0", "ai-v0.1.0-preview.1"]:
            responses = [self.run, {"jobs": self.jobs}, {"artifacts": self.files}, [], []]
            with patch.dict(os.environ, RUN_ID="14", TAG=tag, GITHUB_SHA=self.sha, PLATFORMS="mac-arm"), \
                    patch("ai_release.api", side_effect=responses), \
                    patch("ai_release.subprocess.run", side_effect=command) as gh:
                main()
                self.assertEqual(gh.call_count, 3)

    def test_no_overwrites(self):
        tag = "ai-v0.1.0"
        for collision in [[[{"ref": "refs/tags/" + tag}]], [[], [{"tag_name": tag}]]]:
            responses = [self.run, {"jobs": self.jobs}, {"artifacts": self.files}] + collision
            with patch.dict(os.environ, RUN_ID="14", TAG=tag, GITHUB_SHA=self.sha, PLATFORMS="mac-arm"), \
                    patch("ai_release.api", side_effect=responses), \
                    patch("ai_release.subprocess.run") as gh, self.assertRaisesRegex(ValueError, "already exists"):
                main()
            gh.assert_not_called()

    def test_reject_corrupt_download(self):
        artifact = dict(id=1, size_in_bytes=4, digest="sha256:" + hashlib.sha256(b"good").hexdigest())
        with tempfile.TemporaryDirectory() as tmp, patch("ai_release.subprocess.run") as fetch:
            fetch.side_effect = lambda *args, **kw: kw["stdout"].write(b"good")
            self.assertTrue(download(artifact, Path(tmp)/"test").endswith("  test\n"))
            fetch.side_effect = lambda *args, **kw: kw["stdout"].write(b"oops")
            with self.assertRaises(ValueError):
                download(artifact, Path(tmp)/"bad")
