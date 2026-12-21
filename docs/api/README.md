# OpenBoard Native JavaScript API (`window.openboard`)

This directory documents the unified native JavaScript API exposed to trusted
embedded Qt WebEngine pages through Qt WebChannel (`openboardBridge`).

## First request

Wait for the bridge and check the host's capabilities before reading the board.
For example, a page widget can read board state, but startup hints cannot.

```js
async function showPageCount() {
    const { openboard } = await window.openboardReady;
    const capabilities = await openboard.getCapabilities();
    if (!capabilities.ok) throw new Error(capabilities.error.message);
    if (!capabilities.data.methods.includes("getState")) return;

    const state = await openboard.getState();
    if (!state.ok) throw new Error(state.error.message);
    console.log("Page count:", state.data.pageCount);
}

showPageCount().catch(console.error);
```

Commands return a result with `ok`, while transport failures reject the promise.
See [the contract](CONTRACT.md) for the result format, host permissions,
commands, actions, events and legacy compatibility rules.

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
DESTDIR="$PWD/build/stage" cmake --install build
cd build
env OPENBOARD_BASE="$PWD/stage" \
  QT_QPA_PLATFORM=offscreen QT_OPENGL=software \
  QTWEBENGINE_CHROMIUM_FLAGS=--disable-gpu \
  ./openboard --api-test-smoke
```

Run from the build directory. If Qt is installed outside the system search
path, use its library directory in `LD_LIBRARY_PATH` on Linux. Wait for
`API test passed` and exit code `0`. The smoke host uses a temporary profile.

### Production builds (test host excluded)

Production builds (`OPENBOARD_ENABLE_API_TEST_HOST=OFF` in CMake, or qmake
without `CONFIG+=api_test_host`) omit `UBAPITestHost` and reject
`--api-test-smoke` with exit code `1`.

## Compatibility checks

Keep `getCapabilities()`, `CONTRACT.md` and the corresponding tests in sync.
Run the unit tests and smoke suite on both Qt 5.15 and Qt 6. Check these
cases separately before release:

| Area | Manual check | Limits of automated coverage |
|---|---|---|
| Documents | Edit a copy of a historical `.ubz`, undo, redo, save, close and reopen. Compare page contents and object properties. | The synthetic 4.2 archive (`writeLegacyDocument` in the extended smoke suite) lacks a table of contents and a text object ID, but **has** a page UUID. It cannot test missing page UUIDs. |
| Widgets | Exercise the HTML editor, paper generator, camera, color picker, image drops and file removal. | A Slider drop and `removeFile` check the bridge, not camera hardware. |
| Startup and search | Open startup hints in both themes and run a real Pixabay search. | An empty offline response checks the handler, not the live service. |
| Profile recovery | After an interrupted smoke run, start another isolated run. Check that it reclaims abandoned profiles and leaves active profiles, favorites and interactive content intact. | A clean exit alone does not exercise recovery. |
