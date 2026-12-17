# OpenBoard Native JavaScript API (`window.openboard`)

This directory documents the native JavaScript API exposed to trusted embedded
Qt WebEngine pages through Qt WebChannel (`openboardBridge`).

See [CONTRACT.md](CONTRACT.md) for the exact v2.0.0 command, action, event,
error and capability reference.

## Architecture

```text
Embedded Qt WebEngine page
        |
        v
openboard-api.js  (window.openboardReady / window.openboard)
        |  Qt WebChannel ("openboardBridge")
        v
UBOpenBoardAPI  (extends UBAPIRequestDispatcher)
  - Host profile & permission registry  (UBAPIHostProfile)
  - Bounded request tracking & schema validation  (UBAPIRequestDispatcher)
  - Native work scope & destination confinement  (UBAPIWorkScope)
  - Scene snapshot & gesture observer  (UBAPIObjectObserver)
        |
        v
OpenBoard native controllers, documents, scenes, shapes and undo stack
```

### Key principles

- **Single C++ dispatcher:** every request travels through
  `execute(requestId, command, parameters)` and completes through
  `requestFinished(requestId, result)`.
- **Host-bound permissions:** the C++ host assigns a `UBAPIHostProfile`
  (`test-host`, `tutorial`, `widget-page`, `widget-tool`, `widget-html`) when
  creating the bridge. Commands, actions and `getCapabilities()` are filtered
  by that profile; pages cannot select or escalate their own profile.
- **Explicit work scope:** `UBAPIWorkScope` defines which documents, folders
  and export directories a bridge may touch. Closing the bridge invalidates
  the scope and runs registered session-cleanup callbacks.
- **Structured outcomes and observation:** every call returns
  `{ ok: true, requestId, data }` or `{ ok: false, requestId, error }`.
  Transport failures reject with `OpenBoardTransportError`. Native user and
  API mutations publish sequenced events with `origin` and `cause`.
- **Native undo integration:** API mutations participate in OpenBoard's native
  undo stack rather than exposing separate `undo`/`redo` commands.

## Source layout

| Path | Role |
|---|---|
| `src/api/core/UBAPIHostProfile.h` | Host profile enum, bitmask presets and profile names |
| `src/api/core/UBAPIRequestDispatcher.{h,cpp}` | Request lifecycle, JSON schema validation, idempotence, permission gating |
| `src/api/core/UBAPIWorkScope.{h,cpp}` | Authorized documents, folders, export paths, guards and cleanup hooks |
| `src/api/core/UBAPIObjectObserver.{h,cpp}` | Scene object snapshots, logical strokes, diffing and gesture events |
| `src/api/core/UBAPIValue.h` | Shared schema fragments and color/geometry conversions |
| `src/api/openboard/UBOpenBoardAPI.{h,cpp}` | Bridge root, capabilities, state, settings and native signal subscriptions |
| `src/api/openboard/UBOpenBoard*API.cpp` | Domain command groups (pages, objects, edits, strokes, resources, UI, actions) |
| `src/api/openboard/UBOpenBoard*Actions.cpp` | Application actions (`document.*`, `folder.*`, `library.*`, `capture.*`, `media.*`, `web.*`, `recording.*`, `webcam.*`) |
| `src/api/widget/` | Historical `window.sankore` / `window.widget` bridges (retained during v2.0.0) |
| `src/api/testhost/` | Optional isolated development/test host (`OPENBOARD_ENABLE_API_TEST_HOST=ON`) |
| `resources/api/openboard-api.js` | JavaScript facade (`window.openboardReady`, `window.openboard`) |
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

Install into a staging directory so runtime resources (`asyncAPI.js`, defaults)
resolve cleanly, then run the isolated test host in smoke mode:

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

## Staged roadmap

1. **v2.0.0 (current branch `update-api`):** core API (`window.openboard`),
   host profiles and permission gating, isolated test host, CTest suites,
   and legacy widget bridges kept intact.
2. **v2.1.0 (planned):** attach `openboardBridge` per widget host
   (`widget-page`, `widget-tool`, `widget-html`), add widget services
   (`getWidgetContext`, `getWidgetData`/`setWidgetData`, `setWidgetDropEnabled`,
   `removeWidgetFile`, `resizeWidget`, `showNotification`, `web.show`/`web.hide`,
   `library.showMetadata`, `language`/`theme`), inject a frozen
   `sankore-compat.js` adapter, remove legacy C++ bridges and `window.channel`.
3. **Widget migration & tutorial:** migrate bundled `.wgt` widgets to
   `window.openboard` and layer the guided tutorial overlay (`dev-tutorial`).
