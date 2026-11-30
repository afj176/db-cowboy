const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const site = path.join(__dirname, "../../site");
const html = fs.readFileSync(path.join(site, "index.html"), "utf8");
const script = fs.readFileSync(path.join(site, "app.js"), "utf8");
const releases = "https://github.com/afj176/db-cowboy/releases";
const api = "https://api.github.com/repos/afj176/db-cowboy/releases";
const windows = "DbCowboy-Setup-x64.exe";
const portable = "DbCowboy-win-x64.zip";
const mac = "DbCowboy-mac-arm64.dmg";
const macZip = "DbCowboy-mac-arm64.zip";
const linux = "DbCowboy-linux-amd64.deb";
const checksums = "SHA256SUMS.txt";
const packages = [windows, mac, linux, portable, checksums];

// Every local file the page references must ship with the site.
for (const [, reference] of html.matchAll(/(?:src|href|srcset)="((?:assets\/)[^"#?]+)"/g)) {
  assert.ok(fs.existsSync(path.join(site, reference)), `The page references ${reference}, which is missing from site/`);
}
for (const shot of ["shot-table", "shot-table-dark", "shot-query", "shot-mongo", "shot-connect", "shot-redis-dark"]) {
  assert.ok(html.includes(`assets/${shot}.png`), `The page must show the ${shot} screenshot`);
}

function release(version, names = packages, flags = {}) {
  return {
    tag_name: version, draft: false, prerelease: false, ...flags,
    assets: names.map(name => ({
      name, state: "uploaded", size: 100,
      browser_download_url: `${releases}/download/${version}/${name}`
    }))
  };
}

async function render(latest, recent) {
  const calls = [];
  const links = [...html.matchAll(/<a\b([^>]*data-release-asset="[^"]+"[^>]*)>([^<]+)<\/a>/g)].map(([, attributes, textContent]) => ({
    href: /\bhref="([^"]+)"/.exec(attributes)[1],
    dataset: {
      releaseAsset: /data-release-asset="([^"]+)"/.exec(attributes)[1],
      releaseFallback: /data-release-fallback="([^"]+)"/.exec(attributes)?.[1],
      platformName: /data-platform-name="([^"]+)"/.exec(attributes)?.[1]
    },
    textContent
  }));
  assert.deepEqual(packages.map(name => links.filter(link => link.dataset.releaseAsset === name).length), [2, 2, 2, 1, 1]);
  const status = { textContent: "", hidden: true };
  await vm.runInNewContext(script, {
    document: { getElementById: id => id === "download-release" ? status : null, querySelectorAll: () => links },
    fetch: async url => {
      calls.push(url);
      const data = url === `${api}/latest` ? latest : recent;
      if (data instanceof Error) throw data;
      return { ok: data !== undefined, json: async () => data };
    }
  });
  return { calls, links, status };
}

function verifyLinks({ links }, version, available = packages) {
  for (const link of links) {
    const name = [link.dataset.releaseAsset, link.dataset.releaseFallback].find(asset => available.includes(asset));
    assert.equal(link.href, name ?
      `${releases}/download/${version}/${name}` : `${releases}/tag/${version}`);
  }
}

async function check() {
  const current = release("v1.2.3", [...packages, macZip]);
  const partial = release("v1.2.3", [windows, portable, checksums]);
  let result = await render(current);
  assert.deepEqual(result.calls, [`${api}/latest`]);
  verifyLinks(result, "v1.2.3");
  assert.equal(result.status.textContent, "DB Cowboy v1.2.3");

  const legacyPackages = packages.map(name => name === mac ? macZip : name);
  const legacy = release("v1.2.2", legacyPackages);
  result = await render(legacy);
  assert.deepEqual(result.calls, [`${api}/latest`]);
  verifyLinks(result, "v1.2.2", legacyPackages);
  assert.equal(result.status.textContent, "DB Cowboy v1.2.2");

  result = await render(partial, [partial, release("v1.2.4", packages, { draft: true }),
    release("v1.2.5", packages, { prerelease: true }), release("v1.2.2")]);
  assert.deepEqual(result.calls, [`${api}/latest`, `${api}?per_page=30`]);
  verifyLinks(result, "v1.2.2");

  result = await render(partial, [partial]);
  verifyLinks(result, "v1.2.3", [windows, portable, checksums]);
  assert.match(result.status.textContent, /No package in this release for macOS, Linux/);

  const withoutChecksums = release("v1.2.4", [windows, portable, mac, linux]);
  result = await render(withoutChecksums, [withoutChecksums, current]);
  assert.deepEqual(result.calls, [`${api}/latest`, `${api}?per_page=30`]);
  verifyLinks(result, "v1.2.3");

  result = await render(withoutChecksums, [withoutChecksums]);
  verifyLinks(result, "v1.2.4", [windows, portable, mac, linux]);
  assert.match(result.status.textContent, /SHA-256 checksums unavailable/);

  current.assets.find(asset => asset.name === mac).browser_download_url = "https://example.invalid/app.dmg";
  result = await render(current);
  assert.deepEqual(result.calls, [`${api}/latest`]);
  verifyLinks(result, "v1.2.3", legacyPackages);

  current.assets.find(asset => asset.name === linux).size = 0;
  result = await render(current, new Error("unavailable"));
  verifyLinks(result, "v1.2.3", [windows, portable, macZip, checksums]);

  result = await render(new Error("unavailable"));
  assert.ok(result.links.every(link => link.href === `${releases}/latest`));
  assert.equal(result.status.hidden, true);
  console.log("Nine download-page scenarios passed.");
}

check().catch(error => {
  console.error(error);
  process.exitCode = 1;
});
