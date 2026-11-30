(async function () {
  const repository = "afj176/db-cowboy";
  const api = `https://api.github.com/repos/${repository}/releases`;
  const downloads = Array.from(document.querySelectorAll("[data-release-asset]"));
  const primaryLinks = new Map(downloads.map(link => [link.dataset.releaseAsset, link]));
  const assetURL = (release, link) => release.assets.get(link.dataset.releaseAsset) ??
    release.assets.get(link.dataset.releaseFallback);

  async function read(path) {
    try {
      const response = await fetch(api + path);
      return response.ok ? await response.json() : null;
    } catch {
      return null;
    }
  }

  function inspect(release) {
    if (!release || release.draft || release.prerelease ||
        !/^v\d+\.\d+\.\d+$/.test(release.tag_name) || !Array.isArray(release.assets)) return null;
    const releasePage = `https://github.com/${repository}/releases/tag/${release.tag_name}`;
    const base = `https://github.com/${repository}/releases/download/${release.tag_name}/`;
    const assets = new Map();
    for (const asset of release.assets) {
      if (asset?.state === "uploaded" && asset.size > 0 && asset.browser_download_url === base + asset.name) {
        assets.set(asset.name, asset.browser_download_url);
      }
    }
    return { version: release.tag_name, releasePage, assets };
  }

  const complete = release => release && Array.from(primaryLinks.values()).every(link => assetURL(release, link));
  const latest = inspect(await read("/latest"));
  let release = latest;
  if (!complete(latest)) {
    const recent = await read("?per_page=30");
    if (Array.isArray(recent)) release = recent.map(inspect).find(complete) ?? latest;
  }
  if (!release) return;

  for (const link of downloads) {
    const url = assetURL(release, link);
    link.href = url ?? release.releasePage;
    if (url && link.dataset.platformName) link.textContent = `Download for ${link.dataset.platformName}`;
    else if (url && link.dataset.releaseAsset === "SHA256SUMS.txt") link.textContent = "Download SHA-256 checksums";
  }

  const status = document.getElementById("download-release");
  if (status) {
    const missing = Array.from(primaryLinks.values())
      .filter(link => link.dataset.platformName && !assetURL(release, link))
      .map(link => link.dataset.platformName);
    const availability = missing.length === 0 ? "" : ` · No package in this release for ${missing.join(", ")}.`;
    const checksums = release.assets.has("SHA256SUMS.txt") ? "" : " · SHA-256 checksums unavailable.";
    status.textContent = `DB Cowboy ${release.version}${availability}${checksums}`;
    status.hidden = false;
  }
})();
