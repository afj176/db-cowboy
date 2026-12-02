"""Verify version bumps and source pinning using a throwaway Git repository."""

import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


RESOLVER = Path(__file__).resolve().parents[1] / "resolve-version.py"


class BuildVersionChecks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temporary = tempfile.TemporaryDirectory(prefix="dbcowboy-build-version-")
        cls.addClassCleanup(temporary.cleanup)
        cls.directory = Path(temporary.name)
        # Start from the runner's environment minus its own event and ref, so a manual or push run of this
        # workflow doesn't turn the fixture into a branch build that asks the GitHub API for pull requests.
        inherited = {key: value for key, value in os.environ.items()
                     if key not in ("GITHUB_EVENT_NAME", "GITHUB_REF_TYPE", "GITHUB_REF_NAME", "GITHUB_REPOSITORY",
                                    "GITHUB_EVENT_PATH", "GH_TOKEN", "GITHUB_TOKEN")}
        cls.environment = dict(inherited, GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL=os.devnull)

        def git(*arguments):
            return subprocess.check_output(
                ["git", "-c", "user.name=DB Cowboy fixture", "-c", "user.email=fixture@example.invalid",
                 "-c", "commit.gpgsign=false", *arguments],
                cwd=cls.directory, env=cls.environment, text=True,
            ).strip()

        git("init", "-q", "--initial-branch=main")
        git("commit", "-q", "--allow-empty", "-m", "Base fixture")
        cls.base = git("rev-parse", "HEAD")
        for tag in ("v1.9.9", "v1.10.4", "v9.0.0-rc.1", "v09.0.0"):
            git("tag", tag)
        git("commit", "-q", "--allow-empty", "-m", "Pull request fixture")
        cls.source = git("rev-parse", "HEAD")
        git("tag", "v8.4.2")

    def run_resolver(self, *, event=None, override=""):
        payload = self.directory / "event.json"
        payload.write_text(json.dumps(event or {}), encoding="utf-8")
        output = self.directory / "outputs"
        output.unlink(missing_ok=True)
        env = dict(self.environment, GITHUB_EVENT_PATH=str(payload), GITHUB_OUTPUT=str(output),
                   REQUESTED_VERSION=override, GITHUB_EVENT_NAME="pull_request" if event else "workflow_dispatch",
                   GITHUB_SHA=self.base)
        process = subprocess.run([sys.executable, "-B", str(RESOLVER)], cwd=self.directory, env=env,
                                 capture_output=True, text=True, check=False)
        return process, output.read_text(encoding="utf-8").splitlines() if output.exists() else []

    def pull_event(self, *labels):
        return {"pull_request": {"base": {"sha": self.base}, "labels": [{"name": label} for label in labels]}}

    def test_pull_request_uses_reachable_base_tags_and_pins_checkout(self):
        for label, expected in (("release: major", "2.0.0"), ("release: minor", "1.11.0"),
                                ("release: patch", "1.10.5"), ("unrelated", "1.10.5")):
            with self.subTest(label=label):
                process, outputs = self.run_resolver(event=self.pull_event(label))
                self.assertEqual(process.returncode, 0, process.stderr)
                self.assertEqual(outputs, [f"value={expected}", f"source={self.source}"])

    def test_ambiguous_request_does_not_emit_build_outputs(self):
        process, outputs = self.run_resolver(event=self.pull_event("release: minor", "release: major"))
        self.assertNotEqual(process.returncode, 0)
        self.assertIn("Use one release label", process.stderr)
        self.assertEqual(outputs, [])

    def test_explicit_version_and_non_pr_tag_lookup(self):
        process, outputs = self.run_resolver(override="2.0.3")
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertEqual(outputs, ["value=2.0.3", f"source={self.source}"])
        process, outputs = self.run_resolver()
        self.assertEqual(process.returncode, 0, process.stderr)
        self.assertEqual(outputs, ["value=8.4.3", f"source={self.source}"])

    def test_main_ignores_unmerged_and_unrelated_pull_requests(self):
        merged_pull = runpy.run_path(str(RESOLVER))["merged_pull"]
        pull = {"merged_at": "fixture", "merge_commit_sha": self.source,
                "base": {"ref": "main", "repo": {"full_name": "Owner/Repo"}},
                "labels": [{"name": "release: minor"}]}
        wrong_branch = dict(pull, base=dict(pull["base"], ref="release"))
        wrong_commit = dict(pull, merge_commit_sha=self.base)
        open_request = dict(pull, merged_at=None)
        with patch("subprocess.check_output", return_value=json.dumps([[wrong_branch, open_request], [wrong_commit, pull]])) as gh:
            self.assertEqual(merged_pull("owner/repo", self.source, "main"), pull)
            self.assertIn(f"repos/owner/repo/commits/{self.source}/pulls?per_page=100", gh.call_args.args[0])

    def test_branch_dispatch_pins_the_version_from_the_merged_pull_request(self):
        payload = self.directory / "dispatch-event.json"
        payload.write_text("{}", encoding="utf-8")
        output = self.directory / "dispatch-output"
        pull = {"merged_at": "fixture", "merge_commit_sha": self.source,
                "base": {"ref": "main", "repo": {"full_name": "owner/repo"}},
                "labels": [{"name": "release: minor"}]}
        check_output = subprocess.check_output
        requests = []

        def run(command, **options):
            if command[0] == "gh":
                requests.append(command[-1])
                return json.dumps([[pull]])
            return check_output(command, cwd=self.directory, env=self.environment, **options)

        environment = dict(self.environment, GITHUB_EVENT_PATH=str(payload), GITHUB_OUTPUT=str(output),
                           REQUESTED_VERSION="", GITHUB_EVENT_NAME="workflow_dispatch", GITHUB_REF_TYPE="branch",
                           GITHUB_REF_NAME="main", GITHUB_REPOSITORY="owner/repo")
        with patch.dict(os.environ, environment, clear=True), patch("subprocess.check_output", side_effect=run):
            runpy.run_path(str(RESOLVER), run_name="__main__")
        self.assertEqual(requests, [f"repos/owner/repo/commits/{self.source}/pulls?per_page=100"])
        self.assertEqual(output.read_text(encoding="utf-8").splitlines(),
                         ["value=8.5.0", f"source={self.source}"])


if __name__ == "__main__":
    unittest.main()
