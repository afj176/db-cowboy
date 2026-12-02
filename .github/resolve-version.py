"""Resolve a native CI package version from a release override or PR label."""

import json
import os
from pathlib import Path
import re
import subprocess


VERSION = re.compile(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)")
BUMP_LABELS = {"release: major", "release: minor", "release: patch"}


def merged_pull(repository, sha, branch):
    pages = json.loads(subprocess.check_output([
        "gh", "api", "--paginate", "--slurp", f"repos/{repository}/commits/{sha}/pulls?per_page=100",
    ], text=True))
    pulls = [
        pull for page in pages for pull in page
        if pull.get("merged_at") and pull.get("merge_commit_sha") == sha
        and pull.get("base", {}).get("ref") == branch
        and pull.get("base", {}).get("repo", {}).get("full_name", "").casefold() == repository.casefold()
    ]
    if len(pulls) > 1:
        raise ValueError("More than one merged pull request is associated with the build commit.")
    return pulls[0] if pulls else {}


def resolve(override, event, merged=None):
    if override:
        if not VERSION.fullmatch(override):
            raise ValueError("Version must be three decimal components, such as 1.2.3.")
        return override

    pull = event.get("pull_request") or merged or {}
    selected = BUMP_LABELS.intersection(label["name"] for label in pull.get("labels", []))
    if len(selected) > 1:
        raise ValueError("Use one release label per pull request.")
    bump = next(iter(selected), "release: patch")
    base = "HEAD" if merged is not None else pull.get("base", {}).get("sha", "HEAD")
    if base != "HEAD" and not re.fullmatch(r"[0-9a-f]{40}", base):
        raise ValueError("Invalid pull request base commit.")
    tags = subprocess.check_output(["git", "tag", "--merged", base, "--list", "v*"], text=True)
    versions = [tuple(map(int, match.groups())) for tag in tags.splitlines()
                if (match := VERSION.fullmatch(tag[1:]))]
    major, minor, patch = max(versions, default=(0, 0, 0))
    if bump == "release: major":
        return f"{major + 1}.0.0"
    if bump == "release: minor":
        return f"{major}.{minor + 1}.0"
    return f"{major}.{minor}.{patch + 1}"


if __name__ == "__main__":
    event = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text(encoding="utf-8"))
    override = os.environ.get("REQUESTED_VERSION", "")
    source = subprocess.check_output(["git", "rev-parse", "--verify", "HEAD^{commit}"], text=True).strip()
    try:
        merged = None
        branch_build = (os.environ.get("GITHUB_EVENT_NAME") in ("push", "workflow_dispatch")
                        and os.environ.get("GITHUB_REF_TYPE") == "branch")
        if not override and branch_build:
            merged = merged_pull(os.environ["GITHUB_REPOSITORY"], source, os.environ["GITHUB_REF_NAME"])
        version = resolve(override, event, merged)
    except ValueError as error:
        raise SystemExit(str(error)) from None
    with Path(os.environ["GITHUB_OUTPUT"]).open("a", encoding="utf-8") as output:
        print(f"value={version}", file=output)
        print(f"source={source}", file=output)
    print(f"Native package version {version} from {source}")
