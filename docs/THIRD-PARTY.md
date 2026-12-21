# Third-party notices

CyberSnapper is licensed under the **GNU General Public License v3.0**
(`GPL-3.0-only`, see `LICENSE`) and bundles or depends on the following
third-party materials. This file is distributed with release artifacts alongside
`LICENSE` and `LICENSES/Unicode-3.0.txt`.

## Nuski (native C++20 UI framework)

CyberSnapper's native desktop interface, event loop, rendering backend, and
cross-platform windowing use **Nuski** (`GPL-3.0-only OR LicenseRef-Nuski-Commercial`),
Copyright (c) 2026 Cyber System Technologies LLC.

### Derived Unicode & CLDR data (`Unicode-3.0`)

Nuski incorporates derived Unicode character property, BiDi, line-break,
grapheme, and CLDR plural tables licensed under the **Unicode License v3**
(`Unicode-3.0`).

Nuski also includes normalization and case-mapping tables derived from the
[Unicode 16.0.0 Character Database](https://www.unicode.org/Public/16.0.0/ucd/ReadMe.txt)
under the same license. © 2024 Unicode, Inc.

> Copyright © 2004-2023 Unicode, Inc. All rights reserved.
> Licensed under the Unicode License v3 reproduced in `LICENSES/Unicode-3.0.txt`.

## Native C/C++ libraries

- **SQLite3** — Public Domain (<https://sqlite.org/copyright.html>). Used for
  portable project databases (`project.sqlite`).
- **cpp-httplib** (`v0.52.0`) — MIT License
  (<https://github.com/yhirose/cpp-httplib>). Used for the opt-in localhost
  REST v1 API server.
- **libcurl** — curl License (MIT/X-style, <https://curl.se/docs/copyright.html>).
  Used by the background agent for SSRF-hardened community filter-list refreshes.

## @ghostery/adblocker (worker)

The capture worker uses [@ghostery/adblocker](https://github.com/ghostery/adblocker)
to parse EasyList-style filter syntax. It is licensed under the
**Mozilla Public License 2.0**. A local copy of the license text is available
in `node_modules/@ghostery/adblocker/LICENSE` inside the source distribution.
CyberSnapper uses the library's rule-matching engine only; it does not use its
browser-extension routing wrappers.

## Community filter lists

Curated subscription lists are downloaded at runtime from their official
publishers and remain the property of their authors:

| Subscription | Publisher | License |
| --- | --- | --- |
| EasyList Cookie, EasyList, EasyPrivacy | [EasyList](https://easylist.to/) authors | Creative Commons Attribution-ShareAlike 3.0 Unported |
| uBlock Cookie Notices, uBlock Annoyances | [uAssets](https://github.com/uBlockOrigin/uAssets) contributors | GNU General Public License v3.0 |

Subscription metadata follows the official uBlock list catalog:
<https://github.com/gorhill/uBlock/blob/master/assets/assets.json>. Filter-list
licenses are documented by uBlock at
<https://github.com/gorhill/uBlock/wiki/Filter-list-licenses>.

Lists are cached locally after download; CyberSnapper never modifies or
redistributes list content. Custom rulesets authored by users belong to the
user.

## Other runtime dependencies

`playwright` (Apache-2.0) and `sharp` (Apache-2.0) retain their own licenses as
distributed. Consult each package for full notices.
