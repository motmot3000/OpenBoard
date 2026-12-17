# OpenBoard Native JavaScript API (`window.openboard`)

This directory documents the unified native JavaScript API exposed to trusted
embedded Qt WebEngine pages through Qt WebChannel (`openboardBridge`).

See [CONTRACT.md](CONTRACT.md) for the exact v2.0.0 command, action, event,
error, capability, and compatibility shim reference.

## Architecture

```text
Embedded Qt WebEngine page (widget, startup hints, library search, tutorial, test host)
        |
        +--> window.openboardReady / window.openboard  (openboard-api.js)
        +--> window.sankore / window.widget            (sankore-compat.js, frozen legacy shim)
        |
        v  Qt WebChannel ("openboardBridge" — one instance per view)
UBOpenBoardAPI  (extends UBAPIRequestDispatcher)
  - Host profile & permission registry  (UBAPIHostProfile)
  - Bounded request tracking & schema validation  (UBAPIRequestDispatcher)
  - Native work scope & destination confinement  (UBAPIWorkScope)
  - QPointer-guarded widget host binding  (UBAPIWidgetHost)
  - Scene snapshot & gesture observer  (UBAPIObjectObserver)
        |
        v
OpenBoard native controllers, documents, scenes, widgets, shapes and undo stack
```

### Key principles

- **Single C++ engine:** every embedded WebEngine host (`UBGraphicsWidgetItem`,
  `UBToolWidget`, `UBStartupHintsPalette`, `UBFeaturesWebView`, `UBAPITestHost`)
  uses its own `UBOpenBoardAPI` instance published as `openboardBridge`. All
  legacy C++ widget bridges (`UBWidgetUniboardAPI`, `UBW3CWidgetAPI`,
  `UBWidgetMessageAPI`) and the raw `window.channel` global have been removed.
- **Host-bound least privilege:** the C++ host assigns a `UBAPIHostProfile`
  (`test-host`, `tutorial`, `widget-page`, `widget-tool`, `widget-html`,
  `startup-hints`, `library-search`) when creating the bridge. Commands, actions
  and `getCapabilities()` are filtered by that profile; pages cannot select or
  escalate their own profile.
- **Frozen legacy compatibility (`sankore-compat.js`):** bundled widgets keep
  working unchanged via `resources/api/sankore-compat.js` (compiled in
  `:/api/sankore-compat.js`), seeded synchronously at `DocumentCreation` via a
  JSON preload snapshot and forwarding all calls onto `window.openboard`.
- **Child web overlay isolation:** `web.show` opens external `http`/`https`
  pages in a child `UBWebEngineView` with **no** `QWebChannel` and **no** API
  scripts attached.
- **Explicit work scope & undo integration:** `UBAPIWorkScope` bounds document,
  folder and export destination access. Closing the bridge invalidates the scope
  and runs session cleanup callbacks. API edits participate in OpenBoard's native
  undo stack.

## Source layout

| Path | Role |
|---|---|
| `src/api/core/UBAPIHostProfile.h` | Host profile enum, bitmask presets and profile names |
| `src/api/core/UBAPIRequestDispatcher.{h,cpp}` | Request lifecycle, JSON schema validation, idempotence, permission gating |
| `src/api/core/UBAPIWorkScope.{h,cpp}` | Authorized documents, folders, export paths, guards and cleanup hooks |
| `src/api/core/UBAPIWidgetHost.h` | `QPointer`-guarded binding between a widget item/view and its bridge |
| `src/api/core/UBAPIObjectObserver.{h,cpp}` | Scene object snapshots, logical strokes, diffing and gesture events |
| `src/api/core/UBAPIValue.h` | Shared schema fragments and color/geometry conversions |
| `src/api/openboard/UBOpenBoardAPI.{h,cpp}` | Bridge root, capabilities, state, settings (`language`, `theme`, `toolbarPosition`) and native observers |
| `src/api/openboard/UBOpenBoard*API.cpp` | Domain command groups (pages, objects, edits, strokes, resources, UI, actions, widgets) |
| `src/api/openboard/UBOpenBoard*Actions.cpp` | Application actions (`document.*`, `folder.*`, `library.*`, `capture.*`, `media.*`, `web.*`, `recording.*`, `webcam.*`) |
| `src/api/testhost/` | Optional isolated development/test host (`OPENBOARD_ENABLE_API_TEST_HOST=ON`) |
| `resources/api/openboard-api.js` | JavaScript v2 facade (`window.openboardReady`, `window.openboard`) |
| `resources/api/sankore-compat.js` | Frozen legacy `window.sankore` / `window.widget` compatibility adapter |
| `resources/etc/asyncAPI.js` | QWebChannel bootstrap wiring `openboardBridge` without exposing `window.channel` |
| `tests/api/` | QtTest / CTest unit suites (`OPENBOARD_BUILD_TESTS=ON`) |

## Build and verification

### CMake Debug with unit tests and test host (Qt 6)

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DQT_VERSION=6 \
  -DOPENBOARD_ENABLE_API_TEST_HOST=ON \
  -DOPENBOARD_BUILD_TESTS=ON
ninja -C build
ctest --test-dir build --output-on-failure
```

### Offscreen native smoke suite

Install into a staging directory so runtime resources (`asyncAPI.js`, bundled
widgets, defaults) resolve cleanly, then run the isolated test host in smoke mode:

```bash
DESTDIR=build/stage cmake --install build
env OPENBOARD_BASE=build/stage \
  QT_QPA_PLATFORM=offscreen QT_OPENGL=software \
  QTWEBENGINE_CHROMIUM_FLAGS=--disable-gpu \
  ./build/openboard --api-test-smoke
```

### Production builds (test host excluded)

Production builds (`OPENBOARD_ENABLE_API_TEST_HOST=OFF` in CMake, or qmake
without `CONFIG+=api_test_host`) omit `UBAPITestHost` and reject
`--api-test-smoke` with exit code `1`.

## Roadmap

1. **PR 1 — Unified API v2.0.0 (`update-api`, current branch):** complete
   `window.openboard` engine + widget services + all hosts wired onto
   `openboardBridge` + frozen `sankore-compat.js` + removal of legacy C++ bridges
   and `window.channel`. All 42 bundled widgets run unchanged.

   This base is implemented. Before the PR is opened, the contract is extended
   in small batches, so that the tutorial and the widget migration do not need
   to reopen the API:
   - **Read:** background catalog, object role, stacking order and group
     relations, page count and size, selection, visible view bounds.
   - **Edit:** stacking order, lock state, alignment, background and display
     visibility through `updateObject`; selection; all-or-nothing batch edits
     with a single undo step; widgets created with initial data.
   - **Tools and view:** session-scoped tool settings, colors for light and
     dark backgrounds, background selection by ruling type and grid size, view
     fit, panel tabs.
   - **Events:** end of user interactions with the changed properties, results
     of native operations, event filters, media state.
   - **Media, pages and documents:** media stop, seek and mute; page insertion
     with a background; document and folder renaming, document duplication;
     recording pause and resume; page clearing; object filters.
   - **Optional graphic extensions:** grouping, rich text, strokes, polygons,
     single-page export.

   `CONTRACT.md` only documents what is implemented: each addition updates
   `getCapabilities()`, the contract and the tests in the same commit.
2. **PR 2 — Interactive tutorial (`dev-tutorial`):** guided tutorial overlay on
   top of the `tutorial` host profile.
3. **PR 3 — Progressive widget migration:** migrate bundled `.wgt` widgets
   directly to `window.openboard` (`Html.wgt` first), then retire
   `sankore-compat.js` in v3.0.
