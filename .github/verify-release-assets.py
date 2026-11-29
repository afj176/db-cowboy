"""Check that GitHub has the complete, intact release artifacts."""

from hashlib import file_digest
import json
from pathlib import Path
import sys


pages = json.load(sys.stdin)
for name in sys.argv[1:]:
    matches = [asset for page in pages for asset in page if asset.get("name") == name]
    if len(matches) != 1:
        raise SystemExit(f"Expected one uploaded asset named {name}, found {len(matches)}.")
    path = Path(name)
    with path.open("rb") as artifact:
        digest = file_digest(artifact, "sha256").hexdigest()
    asset = matches[0]
    if (asset.get("state") != "uploaded" or asset.get("size") != path.stat().st_size
            or asset.get("digest") != f"sha256:{digest}"):
        raise SystemExit(f"GitHub did not report the expected size and SHA-256 for {name}.")
