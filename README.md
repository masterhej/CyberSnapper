![CyberSnapper — native open-source website screenshot studio for macOS, Windows, and Linux](docs/images/github-social-preview.png)

<div align="center">
  <img src="assets/logo.png" width="190" alt="CyberSnapper camera logo">
  <h1>CyberSnapper</h1>
  <p><strong>Capture your work. Build your portfolio.</strong></p>
  <p>Native, open-source website screenshot tool and portfolio mockup generator for macOS, Windows, and Linux.</p>

  <p>
    <a href="https://github.com/Alex9001/CyberSnapper/actions/workflows/ci.yml"><img alt="Build status" src="https://img.shields.io/github/actions/workflow/status/Alex9001/CyberSnapper/ci.yml?branch=master&style=for-the-badge&logo=githubactions&logoColor=white&label=Build"></a>
    <a href="https://github.com/Alex9001/CyberSnapper/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/Alex9001/CyberSnapper?style=for-the-badge&color=19bce8"></a>
    <a href="LICENSE"><img alt="GPL-3.0-only license" src="https://img.shields.io/badge/license-GPL--3.0--only-8b65ff?style=for-the-badge"></a>
  </p>

  <p>
    <a href="https://masterhej.github.io/CyberSnapper/"><strong>Explore the website</strong></a>
    ·
    <a href="https://github.com/Alex9001/CyberSnapper/releases/latest"><strong>Download CyberSnapper</strong></a>
    ·
    <a href="docs/BUILDING.md"><strong>Build from source</strong></a>
  </p>
</div>

![CyberSnapper Capture workspace creating portfolio screenshots across desktop, tablet, and mobile](docs/images/app-capture.png)

CyberSnapper is a local-first, cross-platform website screenshot tool for designers and developers who need polished portfolio images and device mockups of their work. Give it one project or an entire portfolio, choose the exact desktop, tablet, and mobile views, and create a consistent set of full-page, viewport, or element screenshots in one run.

The finished files are normal PNG, WebP, AVIF, or PDF files in a portable folder you control. It is not a web UI wrapped in a desktop shell: the interface is a native C++20 Nuski desktop application, and a private Playwright worker exists only to render and capture your pages.

## Agency portfolio demo

[Watch the 14-second portfolio demo](docs/media/cybersnapper-agency-portfolio-14s.mp4): from client URLs to matching desktop, tablet and phone images.

[Video provenance and music license](docs/media/README.md).

## Download

CyberSnapper 2.5.0 replaces Qt 6 with the native C++20 **Nuski** UI framework (zero Qt runtime libraries), adds native Linux D-Bus system tray and desktop notifications, updates to `GPL-3.0-only`, and refreshes the interface with tactile controls and framed dialogs. Every package bundles the native application, Node runtime, capture worker, and Chromium. Firefox and WebKit can be installed on demand from Settings with visible progress and launch verification. See the [2.5.0 release notes](docs/releases/v2.5.0.md) and [latest published release](https://github.com/Alex9001/CyberSnapper/releases/latest) for downloads.

| Platform | Recommended | Portable archive |
| --- | --- | --- |
| macOS · Apple silicon | [DMG](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-macos-arm64.dmg) | [ZIP](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-macos-arm64.zip) |
| macOS · Intel | [DMG](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-macos-x64.dmg) | [ZIP](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-macos-x64.zip) |
| Windows · x64 | [Setup](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-windows-x64-setup.exe) | [ZIP](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-windows-x64-portable.zip) |
| Windows · arm64 | [Setup](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-windows-arm64-setup.exe) | [ZIP](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-windows-arm64-portable.zip) |
| Linux · x64 | [AppImage](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-linux-x64.AppImage) | [tar.gz](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-linux-x64.tar.gz) |
| Linux · arm64 | [AppImage](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-linux-arm64.AppImage) | [tar.gz](https://github.com/Alex9001/CyberSnapper/releases/latest/download/CyberSnapper-linux-arm64.tar.gz) |

Linux AppImages from 2.4.2 onward support external AppImageUpdate-compatible tools. Close CyberSnapper before updating; stable builds follow the architecture-specific latest release. Older images need a one-time manual download of 2.4.2 or newer. See the [AppImage update and catalog notes](docs/PACKAGING.md#appimage-updates-and-catalog-submission).

Every release includes SHA-256 checksums and GitHub build-provenance attestations. macOS application bundles are ad-hoc signed but not notarized; Windows installers and Linux packages are currently unsigned. See the [packaging notes](docs/BUILDING.md#packages).

## Built for portfolio screenshots

- Capture full scrolling pages, exact viewports, or one CSS-selected element.
- Produce desktop, tablet, mobile, and custom-sized images together with explicit pixel density and mobile-browser controls.
- Wait for pages to settle, remove cookie banners with curated or custom rules, and hide chosen elements so overlays and animation do not spoil the shot.
- Create portfolio-ready copies with Clean, Aurora, Sunset, Midnight, Graphite, or custom-solid scenes; add browser, tablet, phone, or rounded-card frames; and target 16:9, 4:3, square, or content-fit canvases.
- Save labeled target sets for all the projects and pages in a portfolio, then recapture them as one batch.
- Export PNG, WebP, AVIF, and Chromium PDF with collision-safe names into ordinary folders.
- Render through Chromium, Firefox, or WebKit and keep a searchable history of every resulting file.

Visual comparison, baselines, recurring schedules, retries, the native CLI, and the authenticated localhost API are optional power tools. They support larger workflows without redefining the application’s primary job: making portfolio-ready website screenshots.

## Portfolio presentation scenes

Turn on **Portfolio style** to save two files for each raster capture: the untouched original and a polished `-portfolio` copy. Scenes and frames are rendered locally with vector graphics—there is no upload, account, template service, or downloaded mockup pack.

- Backgrounds: Clean, Aurora, Sunset, Midnight, Graphite, and a custom `#RRGGBB` solid color.
- Frames: automatic, none, rounded card, light/dark browser, light/dark tablet, and light/dark phone.
- Canvases: fit content, 16:9, 4:3, and square, with compact, balanced, or generous padding.
- Shadows: none, soft, or strong.

Automatic framing understands the capture: mobile-mode viewports at least 600 CSS pixels across their shorter dimension receive a tablet frame, smaller mobile-mode viewports receive a phone frame, other viewport captures receive browser chrome, and full-page or element captures receive a rounded card. Fixed ratios only expand the background—they never crop or upscale the screenshot. Original files remain the source for visual comparison.

![Six portfolio presentation combinations using real CYBER BRAND Clearnet and Darkweb captures](docs/images/portfolio-scene-gallery.png)

### Frame comparison

These are the actual eight explicit frame choices, demonstrated with real light and dark captures of [cyberbrand.net](https://cyberbrand.net/). **Auto** selects among them based on the capture: browser chrome for desktop viewports, tablet hardware for larger mobile-mode viewports, phone hardware for smaller mobile-mode viewports, and a rounded card for full-page or element captures.

![CyberSnapper frame comparison showing no frame, rounded card, and light and dark browser, tablet, and phone frames](docs/images/portfolio-frame-gallery.png)

| Presentation settings | Finished `-portfolio` file |
| --- | --- |
| The complete profile editor makes every choice explicit and explains automatic framing. | This 16:9 Aurora scene and browser frame came directly from the production renderer. |
| ![CyberSnapper Presentation profile settings](docs/images/app-presentation.png) | ![CYBER BRAND Darkweb capture on an Aurora scene with a dark browser frame](docs/images/portfolio-aurora-browser.png) |

The application and output images above are generated automatically by `npm run screenshots:docs`, using the same native Nuski interface and Sharp renderer that ship with CyberSnapper. The committed CYBER BRAND source captures keep normal docs and CI builds offline and deterministic; maintainers can explicitly refresh them from the live site with `npm run screenshots:sources`.

## The portfolio capture workflow

| Capture | Targets |
| --- | --- |
| Combine one-time URLs or a saved project set with exact viewports, capture modes, browsers, formats, and page clean-up rules. | Maintain labeled portfolio projects with paste, TXT/CSV import and export, ordering, and per-page enable controls. |
| ![CyberSnapper Capture workspace](docs/images/app-capture.png) | ![CyberSnapper target sets](docs/images/app-targets.png) |

| History | Optional Review |
| --- | --- |
| Find completed runs, open their screenshot files, retry a batch, and see exactly what succeeded. | The real CYBER BRAND Clearnet and Darkweb captures demonstrate synchronized pan/zoom, overlay, wipe, and generated differences. |
| ![CyberSnapper capture history](docs/images/app-history.png) | ![CyberSnapper optional visual Review workspace](docs/images/app-review.png) |

The Dashboard and Schedules pages summarize background activity for people who use those optional workflows; neither is required to capture a portfolio.

The native application screenshots were refreshed for 2.5.0 directly from the headless Nuski software renderer using the repository-owned demonstration project data. [Screenshot provenance](docs/SCREENSHOTS.md).

The screenshots above are generated automatically from a deterministic project built around committed captures of the public CYBER BRAND homepage. `npm run screenshots:docs` never contacts the live site. Run `npm run screenshots:sources` only when intentionally refreshing those source captures, then regenerate the docs after building the native test targets.

## How it fits together

```text
Native Nuski GUI ┐
CLI ───────────┼── private framed JSON RPC ── Agent ── portable SQLite project
REST v1 ───────┘                                │         captures / baselines / diffs
                                               ├── scheduler + durable job queue
                                               └── NDJSON ── Playwright worker ── browsers
```

The API is disabled by default, binds only to `127.0.0.1`, and stores only the SHA-256 digest of its generated bearer token. Navigation policy rejects non-HTTP protocols and embedded credentials, keeps private LAN destinations blocked, makes localhost a per-project opt-in, and resolves/pins outbound destinations so redirects and subresources cannot bypass the policy.

Read the deeper guides:

- [Architecture and security boundaries](docs/ARCHITECTURE.md)
- [Portable project format](docs/PROJECT_FORMAT.md)
- [REST API v1](docs/API.md)
- [Building and packaging](docs/BUILDING.md)

## Build from source

You need CMake 3.24+, a C++20 compiler, SQLite3, libcurl, Node.js 20.9.0+, and npm. CMake resolves Nuski from `-DCYBERSNAPPER_NUSKI_DIR`, a sibling `../nuski` checkout, an installed package, or `FetchContent`.

```bash
npm install
npm run typecheck:worker
npm run build:worker
npm run test:worker

cmake -S . -B build/native -DCMAKE_BUILD_TYPE=Release
cmake --build build/native --parallel
ctest --test-dir build/native --output-on-failure
```

Development binaries land in `build/native/native/`:

```bash
build/native/native/CyberSnapper
build/native/native/cybersnapper-cli agent status
build/native/native/cybersnapper-cli capture https://example.com
```

Install Chromium into the development browser cache with `npx playwright install chromium`, or install engines from the application’s Settings page.

## CLI in thirty seconds

```bash
# Capture two sites and wait for completion
cybersnapper-cli capture https://example.com https://example.org

# Batch targets, engines, and formats with a JSON result
cybersnapper-cli capture --file urls.txt \
  --engine chromium --engine firefox \
  --format png --format webp --json

# Reuse a saved target set and triage its results
cybersnapper-cli targets list --json
cybersnapper-cli capture --target-set TARGET_SET_ID --json
cybersnapper-cli review list --json
cybersnapper-cli review accept COMPARISON_ID --revision 0

cybersnapper-cli jobs --limit 25
cybersnapper-cli job show JOB_ID --json
cybersnapper-cli job retry JOB_ID
cybersnapper-cli schedules list
cybersnapper-cli schedules run SCHEDULE_ID

# Inspect, install, or re-check managed browser engines
cybersnapper-cli browsers status --json
cybersnapper-cli browsers install firefox --wait
cybersnapper-cli browsers verify webkit
```

Press Ctrl+C while waiting to request cancellation, or add `--no-wait` to return as soon as a capture job is queued. Browser installs are serialized by the agent; `--wait` streams progress until installation and launch verification finish.

## REST API

Enable the local API in Settings or with `cybersnapper-cli api enable`, then keep the one-time token somewhere safe.

```bash
curl -H "Authorization: Bearer $TOKEN" \
  -H 'Content-Type: application/json' \
  -d '{"urls":["https://example.com"],"profileId":"default"}' \
  http://127.0.0.1:39071/api/v1/jobs
```

The API supports target sets, dashboard summaries, capture submission, job inspection, comparison review, project discovery, and resumable server-sent job events. See [REST API v1](docs/API.md) for the full contract.

## CyberSnapper 1.x archive

CyberSnapper 2 is a clean break from the original script. It does not import, read, or depend on 1.x state, and no migration path is required. The final 1.x source and downloadable archive remain frozen in the [v1.0.0 release](https://github.com/Alex9001/CyberSnapper/releases/tag/v1.0.0) for anyone who still needs them.

If CyberSnapper improves your portfolio workflow, [star the repository](https://github.com/Alex9001/CyberSnapper) to help more designers and developers find it.

## License

CyberSnapper is open source under the [GNU General Public License v3.0](LICENSE) (`GPL-3.0-only`). Nuski, Unicode data, SQLite3, libcurl, cpp-httplib, Playwright, Chromium, and other packaged dependencies retain their own licenses; see [docs/THIRD-PARTY.md](docs/THIRD-PARTY.md).
