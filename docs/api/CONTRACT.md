# OpenBoard Native API v2.0.0 — Contract Reference

This document summarizes the contract implemented on branch `update-api`
(`apiVersion: "2.0.0"`). Runtime discovery via `getCapabilities()` is the
authoritative source for the active host profile and platform availability.

## 1. Initialization and transport

```js
const { openboard, tutorial } = await window.openboardReady;
```

- `window.openboardReady` resolves to a frozen `{ openboard, tutorial }` object
  once Qt WebChannel connects (`tutorial` is `null` in v2.0.0).
- Initialization timeout: **10 s** (`INITIALIZATION_TIMEOUT`).
- Request timeout: **60 s** (`REQUEST_TIMEOUT`). A timeout indicates lost
  confirmation; it does **not** cancel or automatically retry the native
  operation. Query `getRequestStatus({ requestId })` before retrying.
- Back-pressure: up to **128** pending requests (`BUSY` above the limit).
- Result retention: last **256** completed request results per connection.
- Maximum parameter payload: **64 KiB** serialized JSON; maximum schema nesting
  depth: **16**; maximum command name length: **128**.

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
| `tutorial` | Embedded tutorial overlay | Full API; page deletion always requires confirmation (`confirmation: "none"` returns `PERMISSION_DENIED`) |
| `widget-page` | Board page widget (Phase 2 integration) | Shared board reads/writes, objects, tools, background, view; no page management, global settings, mode/panel switches or internal actions |
| `widget-tool` | Floating tool widget (Phase 2 integration) | Same permission set as `widget-page` |
| `widget-html` | HTML widget (Phase 2 integration) | Widget permissions plus future `web.show` / `web.hide` actions |

Disallowed commands and actions are omitted from `getCapabilities()` and fail
with `PERMISSION_DENIED` if invoked directly.

## 3. Units, identities and revisions

- **Identifiers:** opaque UUID strings without braces (`documentId`, `pageId`,
  `objectId`, `folderId`, `resourceId`).
- **Page indexes:** zero-based (`[0, count - 1]`; insertion accepts `[0, count]`).
- **Revisions:** structural page mutations require `expectedRevision`; stale
  revisions fail with `CONTEXT_CHANGED`.
- **Coordinates:** finite OpenBoard scene units; boxes use upper-left `{ x, y, width, height }`.
- **Colors:** `{ rgb: "#RRGGBB", opacity: 0..1 }` (never CSS `#RRGGBBAA` or Qt `#AARRGGBB`).

## 4. Commands (31)

### Capabilities, state and settings

| Command | Profiles | Notes |
|---|---|---|
| `getCapabilities()` | All | Returns 22 keys (`apiVersion`, `openboardVersion`, `hostProfile`, `methods`, `commandSchemas`, `events`, `objectTypes`, `objectDescriptors`, `tools`, `toolSettings`, `actions`, `modes`, `panels`, `persistence`, `resourceCategories`, `exportFormats`, `importFormats`, `stateFields`, `pages`, `settings`, `units`, `transport`) |
| `getState()` | All | Coherent snapshot with monotonic `sequence`, context, mode, tool, tool settings, history, settings, view, background, panels, work folders |
| `getSettings()` | All | Reads exposed settings (`toolbarPosition`) |
| `setSettings({ changes, persistence })` | Internal | `persistence`: `"session"` or `"user"` |
| `getRequestStatus({ requestId })` | All | Returns `pending`, `finished` (with result), or `unknown` |

### Tools, background, view, modes and panels

| Command | Profiles | Notes |
|---|---|---|
| `setTool({ tool })` | All | `pen`, `eraser`, `marker`, `selector`, `interact`, `hand`, `zoomIn`, `zoomOut`, `pointer`, `line`, `text`, `capture` |
| `setToolSettings({ tool, settings })` | All | `pen`, `marker`, `eraser`; `presetIndex` (`0..2`) and `color` (not on eraser) |
| `setBackground({ documentId, pageId, dark, ruling })` | All | `ruling`: `"none"` or a known background UUID |
| `setView({ documentId, pageId, zoom, center })` | All | Absolute `zoom` (`0.1..20`) and scene `center: { x, y }` |
| `setMode({ mode })` | Internal | `board`, `documents`, `desktop`, `web` |
| `setPanel({ panelId, visible })` | Internal | `left`, `right` |

### Pages

| Command | Profiles | Notes |
|---|---|---|
| `getPages({ documentId })` | Internal | Ordered pages with `canMove`, `canCopy`, `canDelete` and `documentRevision` |
| `getPageThumbnail({ documentId, pageId })` | Internal | Returns `data:image/png;base64,...` URL |
| `goToPage({ documentId, pageId })` | Internal | Activates target page by identity |
| `nextPage({ documentId, fromPageId })` | Internal | Fails with `CONTEXT_CHANGED` or `OUT_OF_RANGE` |
| `previousPage({ documentId, fromPageId })` | Internal | Symmetric backward navigation |
| `insertPage({ documentId, index, expectedRevision })` | Internal | Preserves active page by identity |
| `movePage({ documentId, pageId, toIndex, expectedRevision })` | Internal | Final index in `[0, count - 1]` |
| `copyPage({ documentId, pageId, toIndex, expectedRevision })` | Internal | Returns `pageId`, `index`, `documentRevision`, `objectIdMap` |
| `deletePage({ documentId, pageId, expectedRevision, confirmation? })` | Internal | `confirmation` defaults to `"ask"`; `"none"` is `test-host` only |
| `deletePages({ documentId, pageIds, expectedRevision, confirmation? })` | Internal | Atomic multi-page deletion with rollback on storage failure |

### Objects and resources

| Command | Profiles | Notes |
|---|---|---|
| `getObjects({ documentId, pageId })` | All | Snapshot of page objects and logical strokes |
| `getObject({ documentId, pageId, objectId })` | All | Single object descriptor (`editableProperties` is empty when locked) |
| `addShape({ documentId, pageId, shape, geometry, style? })` | All | `rect`/`ellipse` (`{ x, y, width, height }`) or `line`/`arrow` (`{ x1, y1, x2, y2 }`); style `{ outline?, fill?, thickness? }` |
| `addText({ documentId, pageId, text, geometry, style? })` | All | Frame `{ x, y, width, height }`, optional font/size/bold/italic/color/align |
| `addObject({ documentId, pageId, source, geometry })` | All | Exactly one of `resourceId` or `url` (local regular file ≤ 64 MiB, HTTP/HTTPS, or `openboardtool:`); omit `width`/`height` for natural size |
| `updateObject({ documentId, pageId, objectId, changes })` | All | Type-validated update integrated with native undo; rejects locked items with `PROTECTED_CONTENT` |
| `removeObject({ documentId, pageId, objectId })` | All | Removes editable object or logical stroke |
| `duplicateObject({ documentId, pageId, objectId })` | All | Allocates new instance identity while preserving scene placement |
| `getResources({ categoryId?, search?, offset?, limit? })` | All | Bounded catalog query (`limit` 1..100) |
| `triggerAction({ actionId, parameters })` | All (per-action profile) | Dispatches registered application actions |

## 5. Actions (`triggerAction`, 17)

All 17 v2.0.0 actions are restricted to `Internal` profiles (`test-host`, `tutorial`):

- **Documents & folders:** `folder.create`, `document.create`, `document.move`, `document.import`, `document.export`
- **Library:** `library.import`, `library.setFavorite`, `library.saveObject`
- **Capture & media:** `capture.start`, `media.play`, `media.pause`
- **Web:** `web.open`, `web.addApplication`
- **Recording & camera:** `recording.start`, `recording.stop`, `webcam.open`, `webcam.close`

## 6. Events (`openboard.onEvent`, 17)

Each event carries `{ sequence, type, sessionId, attemptId, documentId, pageId, pageIndex?, origin, cause, requestId, data }`:

`contextChanged`, `pagesChanged`, `toolChanged`, `toolActivated`,
`toolSettingsChanged`, `backgroundChanged`, `viewChanged`, `panelChanged`,
`settingsChanged`, `objectCreated`, `objectChanged`, `objectRemoved`,
`selectionChanged`, `strokeCommitted`, `eraseCommitted`, `historyChanged`,
`operationFinished`.

Subscribe before requesting an initial snapshot (`getState`, `getPages`,
`getObjects`), buffer incoming events, apply the snapshot at its returned
`sequence`, and replay buffered events with strictly greater `sequence`.
