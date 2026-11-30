#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
cd "${1:?Pass the artifact directory}"
packages=(DbCowboy-Setup-x64.exe DbCowboy-win-x64.zip DbCowboy-mac-arm64.dmg DbCowboy-mac-arm64.zip DbCowboy-linux-amd64.deb)
for package in "${packages[@]}"; do
  if [[ ! -s "$package" ]]; then
    echo "Missing or empty package $package" >&2
    exit 1
  fi
done
sha256sum "${packages[@]}" > SHA256SUMS.txt
assets=("${packages[@]}" SHA256SUMS.txt)
tag="v$VERSION"
tagref="refs/tags/$tag"

check_tag() {
  local refs
  refs=$(git -c credential.helper= -c 'credential.helper=!gh auth git-credential' \
    ls-remote origin "$tagref" "$tagref^{}") || return 1
  tagged=$(awk -v ref="$tagref" '$2 == ref { direct = $1 } $2 == ref "^{}" { peeled = $1 } END { print (peeled ? peeled : direct) }' <<< "$refs")
  if [[ -n "$tagged" || "$TAG_EXISTED" == true ]] && [[ "$tagged" != "$SOURCE" ]]; then
    echo "$tag no longer points to $SOURCE." >&2
    return 1
  fi
}

release_details() {
  gh release view "$tag" --repo "$GITHUB_REPOSITORY" --json databaseId,isDraft,targetCommitish \
    --jq '[.databaseId,.isDraft,.targetCommitish] | @tsv'
}

check_draft() {
  local details=$1 draft target
  IFS=$'\t' read -r release_id draft target <<< "$details"
  if [[ "$draft" == false ]]; then
    echo "$tag is already published. Choose a new version." >&2
    return 1
  fi
  if [[ "$draft" != true || ! "$release_id" =~ ^[0-9]+$ ]]; then
    echo "Unable to verify the identity of the $tag draft." >&2
    return 1
  fi
  if [[ -z "$tagged" && "$target" != "$SOURCE" ]]; then
    echo "The $tag draft targets $target instead of $SOURCE." >&2
    return 1
  fi
}

check_tag
if ! details=$(release_details); then
  notes=()
  if [[ "${MAC_NOTARIZED:-true}" != true ]]; then
    notes=(--notes "The macOS build in this release is not notarized. After moving DB Cowboy to Applications, Control-click it and choose Open the first time.")
  fi
  gh release create "$tag" --repo "$GITHUB_REPOSITORY" --title "DB Cowboy $VERSION" \
    --draft --generate-notes "${notes[@]}" --target "$SOURCE"
  details=$(release_details)
fi
check_tag
check_draft "$details"
uploaded_to=$release_id
gh release upload "$tag" "${assets[@]}" --repo "$GITHUB_REPOSITORY" --clobber
gh api --paginate --slurp "repos/$GITHUB_REPOSITORY/releases/$uploaded_to/assets?per_page=100" \
  | python3 "$script_dir/verify-release-assets.py" "${assets[@]}"

check_tag
details=$(release_details)
check_draft "$details"
if [[ "$release_id" != "$uploaded_to" ]]; then
  echo "The $tag draft changed during upload." >&2
  exit 1
fi
gh release edit "$tag" --repo "$GITHUB_REPOSITORY" --draft=false
