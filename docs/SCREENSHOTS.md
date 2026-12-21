# Native screenshot provenance

The native application images were generated on 2026-12-20 directly from the
native C++20 Nuski desktop application (`CyberSnapper` 2.5.0) using
`npm run screenshots:docs`.

The screenshots show the actual Nuski application views and framed modals
rendered through Nuski's deterministic headless software backend (`SoftwareBackend`)
and losslessly compressed with Sharp — not an HTML or painted interface
recreation. Capture, Targets, History, Review, Dashboard, and Schedules are
captured at 1280 × 800 pixels; the Presentation modal is cropped to the framed
dialog bounds (780 × 520 pixels). No application image is enlarged after capture.

The repository's `cybersnapper-doc-fixture` seeds the demonstration SQLite
project alongside the committed public CYBER BRAND website captures, and
`cybersnapper-agent --headless` serves the isolated local IPC socket during
capture. Profile settings, completed-job history, and browser/service readiness
are synthetic demonstration state. No personal project, credentials, or private
customer data are included.

Running `npm run screenshots:docs` twice into separate output directories
produces byte-for-byte identical outputs without touching the live network or
requiring a display server.
