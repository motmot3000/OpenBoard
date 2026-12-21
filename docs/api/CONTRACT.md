# OpenBoard Native API v2.0.0 — Contract Reference

This reference describes the implementation in this checkout (`apiVersion: "2.0.0"`).
Use `getCapabilities()` to discover which commands, actions and events the
current host and platform expose. See the [first request](README.md#first-request).

## 1. Initialization and transport

```js
const { openboard, tutorial } = await window.openboardReady;
```

- `window.openboardReady` resolves to a frozen `{ openboard, tutorial }` object
  once Qt WebChannel connects (`tutorial` is `null` in v2.0.0).
- `window.channel` is **not** exposed.
- Initialization timeout: **10 s** (`INITIALIZATION_TIMEOUT`).
- Request timeout: **60 s** (`REQUEST_TIMEOUT`). A timeout indicates lost
  confirmation; it does **not** cancel or automatically retry the native
  operation. Query `getRequestStatus({ requestId })` before retrying.
- Back-pressure: up to **128** pending requests (`BUSY` above the limit).
- Result retention: last **256** completed request results per connection.
- Maximum parameter payload: **64 KiB** serialized JSON by default
  (**512 KiB** for `addStroke`, **2 MiB** for `setWidgetData`, **8 MiB** for
  `addObject` and `addObjects` with inline `data:image/*` URLs); maximum schema
  nesting depth: **16**; maximum command name length: **128**.

### Result envelope

Every command resolves to a structured result:

```ts
type Result<T> =
  | { ok: true; requestId: string; data: T }
  | {
      ok: false;
      requestId: string;
      error: { code: string; message: string; details?: Record<string, unknown> };
    };
```

Application error codes:

`INVALID_ARGUMENT`, `NOT_FOUND`, `OUT_OF_RANGE`, `CONTEXT_CHANGED`,
`UNSUPPORTED`, `PERMISSION_DENIED`, `UNAVAILABLE`, `BUSY`,
`PROTECTED_CONTENT`, `CANCELLED`, `IO_ERROR`, `INTERNAL_ERROR`.

Transport errors reject the Promise with `OpenBoardTransportError` and one of:

`INITIALIZATION_TIMEOUT`, `INITIALIZATION_ERROR`, `CONTEXT_CLOSED`,
`IDENTIFIER_EXHAUSTED`, `REQUEST_TIMEOUT`, `TRANSPORT_ERROR`, `PROTOCOL_ERROR`.

## 2. Host profiles

| Profile | Intended host | Access summary |
|---|---|---|
| `test-host` | Optional isolated development host (`--api-test`) | Full API, including `confirmation: "none"` on page deletion |
| `tutorial` | Embedded tutorial overlay | Full `Internal` API; page deletion always requires confirmation (`confirmation: "none"` returns `PERMISSION_DENIED`) |
| `widget-page` | Board page widget (`UBGraphicsWidgetItem`) | Board reads/writes on the page that contains it, objects, tools, background, view, widget services, `library.showMetadata`; no page management, global settings, mode/panel switches, internal actions or web overlay |
| `widget-tool` | Floating tool widget (`UBToolWidget`) | Same permission set as `widget-page`, scoped to the whole active board document |
| `widget-html` | HTML widget (`Html.wgt`, page or tool mode) | Widget permissions plus `web.show` and `web.hide` child overlay actions; on a page, scoped to that page like `widget-page` |
| `startup-hints` | Startup hints dialog (`UBStartupHintsPalette`) | Minimal read-only: `getCapabilities`, `getSettings`, `getRequestStatus`, `showNotification`, `settingsChanged` |
| `library-search` | Library search view (`UBFeaturesWebView`) | Minimal: `getCapabilities`, `getSettings`, `getRequestStatus`, `showNotification`, `triggerAction("library.showMetadata")` |

Disallowed commands and actions are omitted from `getCapabilities()` and fail
with `PERMISSION_DENIED` if invoked directly.

A host only reaches the documents and pages of its native work scope. A widget
placed on a page reads and edits only that page: a command that targets another
page fails with `NOT_FOUND` without loading it, `setTool` fails with
`CONTEXT_CHANGED` while another page is shown, `getState().selection` is `null`
there, and object events only come from its own page. The shared board state
stays readable: context, page count, mode, tool, view, history, background of
the shown page and `pagesChanged`. A tool widget reaches every page of the
active document.

## 3. Units, identities and revisions

- **Identifiers:** opaque UUID strings without braces (`documentId`, `pageId`,
  `objectId`, `folderId`, `resourceId`, `widgetId`).
- **Page indexes:** zero-based (`[0, count - 1]`; insertion accepts `[0, count]`).
- **Revisions:** structural page mutations require `expectedRevision`; stale
  revisions fail with `CONTEXT_CHANGED`.
- **Coordinates:** finite OpenBoard scene units; boxes use upper-left `{ x, y, width, height }`.
  Input frame coordinates, shape coordinates (including points, centers, radii and arc angles),
  thickness, view centers and transform translations
  have absolute value at most 1,000,000. Dimensions and thickness must be positive.
  `geometry.sceneTransform` is an invertible affine matrix `[a,b,0,c,d,0,x,y,1]`.
  Each axis vector of the matrix and its inverse has length at most 10,000. This scale limit
  also applies to transforms computed when resizing objects, strokes and resources.
  Out-of-range geometry returns `INVALID_ARGUMENT` before the edit enters the undo stack.
- **Colors:** `{ rgb: "#RRGGBB", opacity: 0..1 }` (never CSS `#RRGGBBAA` or Qt `#AARRGGBB`).

## 4. Commands (46)

### Capabilities, state, settings and notifications

| Command | Profiles | Notes |
|---|---|---|
| `getCapabilities()` | All | Returns 24 keys (`apiVersion`, `openboardVersion`, `hostProfile`, `methods`, `commandSchemas`, `events`, `objectTypes`, `objectDescriptors`, `tools`, `toolSettings`, `backgrounds`, `actions`, `modes`, `panels`, `panelTabs`, `persistence`, `resourceCategories`, `exportFormats`, `importFormats`, `stateFields`, `pages`, `settings`, `units`, `transport`) |
| `getState()` | Board | Coherent snapshot with monotonic `sequence`, context, page count, size and selection, mode, tool, tool settings, history, recording state, settings, view, background, panels, work folders |
| `getSettings()` | All | Returns `{ toolbarPosition, language, theme }` (`language` BCP-47 string, `theme` `"light" \| "dark"`, both read-only) |
| `setSettings({ changes, persistence })` | Internal | Writable keys only (`toolbarPosition`); `persistence`: `"session"` or `"user"` |
| `getRequestStatus({ requestId })` | All | Returns `pending`, `finished` (with result), or `unknown` |
| `showNotification({ message, sticky? })` | All | Displays a board notification banner (`message` ≤ 1024 chars) |

For the active page, `getState()` reports `pageCount` (pages of its document,
`null` while the document is loading), `pageSize: { width, height }` (the nominal
page format; the page is centered on the scene origin, so its frame is
`{ x: -width / 2, y: -height / 2, width, height }`), and `selection` (identities of
the selected objects, as in `selectionChanged`; `null` when the page is outside
the work scope of the host). `recording` is `idle`, `recording`, `paused`, or
`stopping` while a recording is being finished. `view` gives `zoom`, `scale`,
`center` (the scene point under the middle pixel of the viewport, up to one view
pixel from the exact middle) and `visibleBounds`, the scene box shown in the
viewport; `viewChanged` carries the same object. Resizing the window can change
`visibleBounds` without an event: read `getState()` again when it matters.

### Tools, background, view, modes and panels

| Command | Profiles | Notes |
|---|---|---|
| `setTool({ tool })` | Board | `pen`, `eraser`, `marker`, `selector`, `interact`, `hand`, `zoomIn`, `zoomOut`, `pointer`, `line`, `text`, `capture` |
| `setToolSettings({ tool, settings, persistence? })` | Board | `pen`, `marker`, `eraser`; `presetIndex` (`0..2`) or free `width` (`widthRange` per tool in `getCapabilities().toolSettings`, session-only, mutually exclusive with `presetIndex`, reported as `presetIndex: null`), `color` (`{ rgb, opacity }` for both backgrounds or `{ onLight?, onDark? }`, not on eraser; reported as active `color` plus `colors: { onLight, onDark }`), and `opacity` (`0..1` on `marker` only, backed by `boardMarkerAlpha`); `persistence` defaults to `"session"` (restored when the host closes without modifying user preferences), `"user"` is restricted to `tutorial` and `test-host` (`PERMISSION_DENIED` otherwise) |
| `setBackground({ documentId, pageId, dark?, ruling?, type?, intermediateLines?, gridSize? })` | Board | Requires at least one of `dark`, `ruling` (an `id` from `getCapabilities().backgrounds`), `type` (`"plain"`, `"ruled"` or `"crossed"`, optionally qualified by `intermediateLines`, default `false`; mutually exclusive with `ruling`), or `gridSize` (integer within the bounds of `UBBackgroundPalette`, declared in `commandSchemas.setBackground.properties.gridSize`). Omitted fields preserve the current scene values; returns `{ dark, ruling, type, intermediateLines, crossed, ruled, gridSize }` |
| `setView({ documentId, pageId, zoom?, center?, fit? })` | Board | Either absolute `zoom` (`0.1..20`) together with scene `center: { x, y }`, or `fit` (`"page"` restores the nominal page view; `"content"` frames the visible page annotations with margin, falling back to `"page"` on an empty page); `fit` cannot be combined with `zoom` or `center` |
| `setMode({ mode })` | Internal | `board`, `documents`, `desktop`, `web` |
| `setPanel({ panelId, visible?, tab? })` | Internal | `panelId`: `"left"` or `"right"`; requires `visible` (expand/collapse), `tab` (an available tab name from `panels[panelId].tabs`; registered tab names per panel are listed in `getCapabilities().panelTabs`; registered-but-hidden tabs fail with `UNAVAILABLE`, unknown names with `INVALID_ARGUMENT`), or both; returns `{ visible, available, activeTab, tabs }` |

`getCapabilities().backgrounds` lists the rulings in the order of the native
background palette. Each entry is `{ id, name, type, intermediateLines, custom }`:
`id` is `"none"` or a background UUID, `name` is the native name in the interface
language, `type` is `plain`, `ruled` or `crossed`, and `custom` marks a background
provided by the user or a document. The first entry, `"none"`, is a page without
ruling; the native palette does not list it, so its `name` is `null`.

### Pages

| Command | Profiles | Notes |
|---|---|---|
| `getPages({ documentId })` | Internal | Ordered pages with `canMove`, `canCopy`, `canDelete` and `documentRevision` |
| `getPageThumbnail({ documentId, pageId })` | Internal | Returns `data:image/png;base64,...` URL |
| `goToPage({ documentId, pageId })` | Internal | Activates target page by identity |
| `nextPage({ documentId, fromPageId })` | Internal | Fails with `CONTEXT_CHANGED` or `OUT_OF_RANGE` |
| `previousPage({ documentId, fromPageId })` | Internal | Symmetric backward navigation |
| `insertPage({ documentId, index, expectedRevision, background? })` | Internal | Preserves active page by identity. `background` takes the fields of `setBackground` (`dark`, `ruling`, `type`, `intermediateLines`, `gridSize`) with the same rules; an omitted or empty object and omitted fields keep the default of a new page. The page is saved with it before `pagesChanged` |
| `movePage({ documentId, pageId, toIndex, expectedRevision })` | Internal | Final index in `[0, count - 1]` |
| `copyPage({ documentId, pageId, toIndex, expectedRevision })` | Internal | Returns `pageId`, `index`, `documentRevision`, `objectIdMap` |
| `deletePage({ documentId, pageId, expectedRevision, confirmation? })` | Internal | `confirmation` defaults to `"ask"`; `"none"` is `test-host` only |
| `deletePages({ documentId, pageIds, expectedRevision, confirmation? })` | Internal | Atomic multi-page deletion with rollback on storage failure |

### Objects and resources

| Command | Profiles | Notes |
|---|---|---|
| `getObjects({ documentId, pageId, types?, area?, selectedOnly? })` | Board | Snapshot of page objects and logical strokes, bottom to top. The optional filters keep the objects whose `type` is in `types` (1 or more `objectTypes`), whose `bounds` touch `area` (`{ x, y, width, height }` in scene coordinates, positive size, edges included) and, with `selectedOnly: true`, that are selected; filters combine and keep the order |
| `getObject({ documentId, pageId, objectId })` | Board | Single object descriptor; see `operations` below for the exceptions that let protected objects be unlocked or returned to the content layer |
| `addShape({ documentId, pageId, shape, geometry, style? })` | Board | `rect`/`ellipse`/`triangle` (`{ x, y, width, height }`), `line`/`arrow` (`{ x1, y1, x2, y2 }`), `polygon` (`{ points }` with 3..1024 vertices), `polyline` (`{ points }` with 2..1024 vertices), `circle` (`{ cx, cy, radius }`), or `arc` (`{ cx, cy, radius, startAngle, spanAngle }` in degrees, 0° at 3 o'clock, counter-clockwise positive, `0 < \|spanAngle\| <= 360`); style `{ outline?, fill?, thickness? }` (`fill` is `UNSUPPORTED` on `line`, `arrow`, `polyline` and `arc`) |
| `addText({ documentId, pageId, text? \| runs?, geometry, style? })` | Board | Frame `{ x, y, width, height }`, either plain `text` or structured `runs: [{ text, style? }]` (1..1024 runs, mutually exclusive with `text`; plain strings only, never HTML), optional base `style` (`fontFamily`, `fontSize`, `bold`, `italic`, `underline`, `color`, `align`: `left`, `center`, `right`, `justify`); each run inherits omitted properties from base `style` |
| `addStroke({ documentId, pageId, points, tool?, color?, width? })` | Board | Native freehand stroke from 2..4096 bounded scene points `{ x, y }` (`\|x\|, \|y\| <= 1000000`), optional `tool` (`"pen"` default or `"marker"`), `color` (defaults to the active tool color for the page background) and `width` (`0 < width <= 1000`, defaults to the active tool width); integrates with native undo, selection, grouping, eraser and persistence, and emits `objectCreated` and `strokeCommitted` with `origin: "api"` |
| `addObject({ documentId, pageId, source, geometry, background?, widgetData? })` | Board | Exactly one of `resourceId` or `url` (local regular file ≤ 64 MiB, HTTP/HTTPS, `data:image/*`, or `openboardtool:`); omit `width`/`height` for natural size; `background: true` sets an image or SVG as the scene background (replacing any prior background in one undo step; `UNSUPPORTED` on widgets, media and native tools); `widgetData` sets initial widget string preferences (0..128 keys, keys 1..256 chars, ≤ 2 MiB) before the widget first loads (`UNSUPPORTED` on non-widget objects) |
| `addObjects({ documentId, pageId, objects })` | Board | All-or-nothing batch creation of 1..128 objects on the active page, each entry carrying `type: "shape" \| "text" \| "stroke" \| "object"` plus the same fields as `addShape` (plus optional `background`), `addText`, `addStroke`, or `addObject` (without `documentId`/`pageId`; `openboardtool:` is `UNSUPPORTED` and at most one entry may set `background: true`). Validates and loads every entry before mutating the scene, records one native undo entry, and returns `{ objects, sequence }` in request order |
| `updateObject({ documentId, pageId, objectId, changes })` | Board | Type-validated update integrated with native undo; rejects locked items with `PROTECTED_CONTENT`. Editable properties include geometry, style, text (`text` or `runs`, mutually exclusive; `style.underline`; `style.align` takes `left`, `center`, `right`, `justify`, applied to every paragraph within the same undo entry; changing specific `style` keys or `align` keeps unrelated per-run formatting) and `hiddenOnDisplay` (boolean, hides or shows the object and its group children on the extended projector screen while keeping them visible on the control screen; available on unprotected delegate-backed objects, not strokes or delegate-less instruments). Standalone operations: `changes: { zOrder }` alone restacks the object among the siblings of its native layer (`front`, `back`, `forward` or `backward`), keeping the selection and adding one undo entry (not for strokes or the page background); `changes: { locked }` alone sets the native lock, which also covers group members and stays visible in the native menu where the user can still unlock (`true` needs an unprotected delegate-backed object, `false` is reserved to `tutorial` and `test-host`, `PERMISSION_DENIED` otherwise, and only frees an object locked itself; no-op when already in state, not for strokes); `changes: { background }` alone promotes an unlocked top-level `image`, `svg` or `shape` to the page background (`true`, replacing any prior background in place) or returns a background `image`, `svg` or `shape` to the content layer (`false`; no-op when already in state; `UNSUPPORTED` on grouped items, PDFs, texts, widgets, media and tools) |
| `updateObjects({ documentId, pageId, updates })` | Board | All-or-nothing batch of 1..128 distinct `{ objectId, changes }` updates on the active page, using the same rules as `updateObject`; validates every entry before changing anything, records one native undo entry when at least one change occurs, and returns `{ objects, sequence }` in request order |
| `removeObject({ documentId, pageId, objectId })` | Board | Removes editable object or logical stroke |
| `removeObjects({ documentId, pageId, objectIds })` | Board | All-or-nothing batch removal of 1..128 distinct editable objects or logical strokes on the active page, validated before changing anything, recorded as one native undo entry, returning `{ objectIds, sequence }` |
| `clearPage({ documentId, pageId, scope })` | Internal | Clears the active page like the native Clear actions: `scope` `"annotations"` removes the strokes, `"objects"` the other objects and `"all"` both. Protected objects and the page background stay. Records one native undo entry and returns `{ objectIds, sequence }` with the removed objects; when nothing can be removed it returns `objectIds: []` without a history step |
| `setSelection({ documentId, pageId, objectIds })` | Board | Replaces the native selection on the active page with 0..256 distinct selectable objects (`[]` clears selection), emitting `selectionChanged` with `origin: "api"` when the selection changes and returning `{ objectIds, sequence }` |
| `groupObjects({ documentId, pageId, objectIds })` | Board | Groups 2..128 distinct unlocked top-level delegate-backed objects (excluding existing groups and PDF backgrounds; strokes sharing a native stroke group must be passed together, and at least two distinct top-level native items are required) into a native group while preserving every child `objectId`, recording one native undo entry and returning `{ object, sequence }` |
| `ungroupObject({ documentId, pageId, objectId })` | Board | Dissolves an unprotected native group into top-level objects while preserving every child `objectId` and scene placement, recording one native undo entry and returning `{ objectIds, objects, sequence }` in bottom-to-top order |
| `duplicateObject({ documentId, pageId, objectId, offset? })` | Board | Allocates new instance identity while preserving scene placement, or shifted in scene coordinates by optional `offset: { x, y }` (`\|x\|, \|y\| <= 1000000`) |
| `getResources({ categoryId?, search?, offset?, limit? })` | Board | Bounded catalog query (`limit` 1..100) |
| `triggerAction({ actionId, parameters })` | Board, `library-search` | Dispatches registered application actions filtered by per-action profile |

### Object descriptors

Object commands and object events return one descriptor shape.
`getCapabilities().objectDescriptors[type]` declares it: `readable` lists the
keys of every descriptor of that type, `editable` lists every change that
`updateObject` accepts for at least one object of that type. Shapes add `editableByShape` (`rect`, `ellipse`, `line`, `arrow`, `polygon`,
`triangle`, `polyline`, `circle`, `arc`), as each kind takes its own local
coordinates and fill support. `operations` lists the operations an object of
that type accepts from this host, `unlock` included for internal hosts only. The
`editableProperties` and `operations` of a
descriptor list what is accepted for that object now; edits also require its
page to be the current page.

| Key | Content |
|---|---|
| `objectId`, `type` | Identity and one of `objectTypes` |
| `role` | `content`, `background` (the page background object) or `tool` (native instrument: ruler, compass, protractor, triangle, axes, curtain, mask, magnifier) |
| `zOrder` | Stacking rank in this snapshot, `0` at the bottom |
| `parentId`, `childIds` | API object that contains this one, or `null`; API objects it contains, bottom to top |
| `bounds` | Scene bounding box |
| `geometry` | Objects: `localFrame`, `sceneTransform` (9 numbers, row by row) and the scene `x`, `y`, `width`, `height`; shapes replace the latter with their `coordinateSpace: "local"` box, `x1`/`y1`/`x2`/`y2`, `points`, `cx`/`cy`/`radius` or `cx`/`cy`/`radius`/`startAngle`/`spanAngle`; strokes: scene box with `coordinateSpace: "scene"` and `extent` |
| `selected`, `visible`, `hiddenOnDisplay`, `opacity` | Native state; `hiddenOnDisplay` is `true` when hidden on the extended display (`Control` layer); `opacity` is the effective opacity |
| `protection` | `{ locked, background }` |
| `resourceId`, `resourceOrigin` | Library resource and source URL, or `null` |
| `editableProperties` | Accepted changes; empty when the object is protected: locked itself or through a parent, page background, or group holding a protected object |
| `operations` | Accepted operations: `move`, `resize`, `rotate`, `reorder`, `lock` and `background` through `updateObject` (strokes neither rotate, reorder, lock nor become background; native instruments other than the curtain do not lock; only top-level `image`, `svg` and `shape` objects offer `background`), `group` through `groupObjects` (top-level delegate-backed objects other than groups and PDFs), `ungroup` through `ungroupObject` (groups), `remove` through `removeObject` (not for native instruments other than the curtain), `duplicate` through `duplicateObject`. A protected object offers none, except `unlock` to `tutorial` and `test-host` when it is locked itself (not through its group nor as the page background), and `background` when an unlocked `image`, `svg` or `shape` is the page background |
| `text`, `runs`, `contentWidth`, `style` | Text: plain text, merged formatted runs `[{ text, style: { fontFamily, fontSize, bold, italic, underline, color } }]` (empty when text is empty; concatenated `text` equals `text`), width taken by the lines, style of the first character `{ fontFamily, fontSize, bold, italic, underline, color }` and `align` of the first paragraph (`left`, `center`, `right`, `justify`) |
| `shape`, `style` | Shape: kind and `{ outline, thickness }`, plus `fill` for closed shapes (`rect`, `ellipse`, `triangle`, `polygon`, `circle`) |
| `tool`, `style`, `contourRevision` | Stroke: drawing tool or `null`, `{ color, width }`, outline hash |
| `media` | Audio and video: `{ state, position, duration, muted }` |

`getObjects` lists objects from the bottom of the native stacking order to the
top; a group comes before its members. A rank shifts without any event when an
object is added or removed below it. When objects are restacked among their
siblings, `objectChanged` reports those whose position changed; read
`getObjects` again for the new ranks.

### Widget services

| Command | Profiles | Notes |
|---|---|---|
| `getWidgetContext()` | Widgets, `test-host` | Returns `{ widgetId, id, name, version, description, author, authorEmail, authorHref, width, height, placement, pageId }` |
| `getWidgetData({ key? })` | Widgets, `test-host` | Returns `{ key, exists, value }` for one key or `{ entries, keys }` for all persisted widget preferences |
| `setWidgetData({ key, value } \| { entries })` | Widgets, `test-host` | Persists string values (`null` deletes a key); up to 128 keys/call, 2 MiB payload |
| `setWidgetDropEnabled({ enabled, processFileDrop? })` | Widgets, `test-host` | Configures drop acceptance and optional asset extraction into `<widget>/objects/` |
| `removeWidgetFile({ path })` | Widgets, `test-host` | Deletes a regular file strictly inside the widget's own directory (rejects `..`, absolute paths, symlinks, `config.xml`, main HTML) |
| `resizeWidget({ width, height })` | Widgets, `test-host` | Positive bounded dimensions (`1..16384`); resizes both page item and floating `UBToolWidget` frame |

## 5. Actions (`triggerAction`, 28)

- **Documents & folders (`Internal`):** `folder.create`, `document.create`, `document.move`, `document.import`, `document.export({ documentId, format, pageIds?, url? })` (`format`: `"pdf"`, `"openboard"`, or `"png"`; `pageIds` selects a distinct ordered subset of pages for `"pdf"`, is required with length `1` for `"png"` full-page export, and is `UNSUPPORTED` for `"openboard"`), `document.rename`, `document.duplicate`, `folder.rename`
  - `document.rename({ documentId, name })` and `folder.rename({ folderId, name })` follow the rename editor of the documents interface: root, built-in or trashed items answer `PROTECTED_CONTENT`, and a name already used by an item of the same kind in the same folder answers `INVALID_ARGUMENT`. A renamed folder keeps its `folderId`.
  - `document.duplicate({ documentId })` saves the document, copies it into the same folder like the documents interface and returns the copy `{ documentId, name, pageIds, documentRevision }`; a document in the trash answers `UNAVAILABLE`.
- **Library (`Internal`):** `library.import`, `library.setFavorite`, `library.saveObject`
- **Library metadata (`Board`, `library-search`):** `library.showMetadata({ metadata })` — displays key/value metadata in the library inspector (1..64 string entries)
- **Capture & media (`Internal`):** `capture.start`, `media.play`, `media.pause`, `media.stop`
  - `media.seek({ documentId, pageId, objectId, position })` — moves to `position` milliseconds (`UNSUPPORTED` when the media is not seekable, `OUT_OF_RANGE` beyond its duration)
  - `media.mute({ documentId, pageId, objectId, muted })` — same effect as the mute button of the media toolbar, which also sets the default for media added afterwards
  - Media actions answer `UNSUPPORTED` on other objects and return `{ object }`; seeking and muting publish no event
- **Web browser (`Internal`):** `web.open`, `web.addApplication`
- **Web overlay (`widget-html`, `test-host`):**
  - `web.show({ url?, area: { x, y, width, height } })` — shows an `http`/`https` page (with host) in a child `UBWebEngineView` with zero OpenBoard API injected, or resizes the active overlay without reloading when `url` is omitted
  - `web.hide({})` — hides and destroys the child web view
- **Recording & camera (`Internal`):** `recording.start`, `recording.stop`, `recording.pause`, `recording.resume`, `webcam.open`, `webcam.close`
  - `recording.stop`, `recording.pause` and `recording.resume` act only on the recording started by the same connection (`UNAVAILABLE` otherwise); pausing answers `UNSUPPORTED` when the recording encoder cannot pause (only the Windows encoder can)

## 6. Events (`openboard.onEvent`, up to 22)

Each event carries `{ sequence, type, sessionId, attemptId, documentId, pageId, pageIndex?, origin, cause, requestId, data }`:

- **All profiles:** `settingsChanged`
- **Board profiles:** `contextChanged`, `pagesChanged`, `toolChanged`,
  `toolActivated`, `toolSettingsChanged`, `backgroundChanged`, `viewChanged`,
  `panelChanged`, `objectCreated`, `objectChanged`, `objectRemoved`,
  `selectionChanged`, `strokeCommitted`, `eraseCommitted`, `historyChanged`,
  `operationFinished`, `mediaStateChanged`
- **Widget-capable profiles (scoped strictly to the owning widget bridge):**
  `widgetEntered`, `widgetLeft`, `widgetRemoving`, `widgetDropped`

Automatic view adjustments during layout emit `viewChanged` with origin
`system` and a null `requestId`. A resize triggered synchronously by an API
command retains that command's origin and request ID.

`objectChanged` carries `{ object, phase, interaction, changedProperties }`.
`phase` is `end` once the change is committed by a gesture, a command, an undo
or a redo. A user manipulation on the board (drag, resize, rotate) also reports
`start` as soon as it changes the object, with `object` as it was before the
gesture; exactly one `end` follows it. `interaction` is `move`, `resize`,
`rotate`, `reorder` or `edit`. `changedProperties` lists the descriptor keys
that changed, `zOrder` included when the object was restacked; it is empty only
in an `end` whose manipulation brought the object back.

`operationFinished` carries `{ action, status, result }`. `status` is
`succeeded`, `cancelled` or `failed`; closing a dialog is a cancellation, not a
success. For an action requested through `triggerAction`, `result` is its
Result envelope. Operations started from OpenBoard's own interface (document
export and import, folder creation, placing or discarding a capture, recording)
are reported to Internal profiles only, with origin `user` and the action name
of their `triggerAction` equivalent: `result` holds what they produced
(`{ url, bytes }` for an export, the recording state) or is empty.

`mediaStateChanged` carries `{ objectId, state, position }` when an audio or
video object starts playing, pauses or stops (`state` as in its `media`
descriptor, `position` in milliseconds). Its origin is that of the request:
`api` for `media.play`, `media.pause` and `media.stop`, `user` for the media toolbar; a media
that ends by itself reports `system`. Playback never produces `objectChanged`.

`toolSettingsChanged` carries the tool settings of `getState().toolSettings`
and, in `previous`, the settings they replaced.

`openboard.onEvent(handler)` receives every event; `openboard.onEvent(types,
handler)` receives only the events whose `type` is in `types`, a non-empty
array of event names. Both return a function that unsubscribes.

Subscribe before requesting an initial snapshot (`getState`, `getPages`,
`getObjects`), buffer incoming events, apply the snapshot at its returned
`sequence`, and replay buffered events with strictly greater `sequence`.

## 7. Legacy compatibility shim (`sankore-compat.js`)

For widget, startup hints and library search views, `UBWebController::injectScripts`
injects a JSON preload snapshot and `:/api/sankore-compat.js` at `DocumentCreation`:

- Exposes frozen `window.sankore` (and `window.widget` for widget items)
  synchronously before page scripts execute.
- Translates legacy calls (`lang`, `locale()`, `isDarkMode`, `themeChanged`,
  `preference`/`setPreference`/`preferenceKeys`/`async.*`, `enableDropOnWidget`,
  `dropData`/`dropDataChanged`, `removeFile`, `resize`, `showMessage`,
  `sendFileMetadata`, `setTool`, `setPenColor`, `setMarkerColor`, `addObject`,
  `setBackground`, and `showWebPage`/`setWebPageArea`/`hideWebPage` for
  `widget-html`) onto `window.openboard`.
- Frozen: no new legacy methods will be added; planned for removal in v3.0 once
  bundled widgets migrate to `window.openboard`.
