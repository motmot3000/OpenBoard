/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

/* Real native services, isolated files and a loopback HTTP fixture. */
(function () {
    "use strict";
    function assert(value, message) { if (!value) throw new Error(message); }
    async function success(promise) {
        const result = await promise;
        assert(result.ok, "Integration command failed: " + JSON.stringify(result));
        return result.data;
    }
    async function error(promise, code) {
        const result = await promise;
        assert(!result.ok && result.error.code === code, "Expected " + code + ": " + JSON.stringify(result));
    }
    window.runOpenBoardIntegrationChecks = async function (api, fixture, events) {
        const native = (name, ...args) => new Promise(resolve => fixture[name](...args, resolve));
        const action = (actionId, parameters) => api.triggerAction({actionId, parameters});
        const files = await native("prepareIntegrationFixtures");
        assert(files.image, "Integration fixtures could not be prepared.");
        const initial = await success(api.getState());
        const capabilities = await success(api.getCapabilities());
        assert(capabilities.objectDescriptors.text && capabilities.objectDescriptors.shape, "Object descriptors are incomplete.");
        const backgrounds = capabilities.backgrounds;
        assert(Array.isArray(backgrounds) && backgrounds[0].id === "none" && backgrounds[0].type === "plain" && backgrounds[0].name === null,
            "The background catalog must start with the page without ruling.");
        for (const entry of backgrounds) {
            assert(["plain", "ruled", "crossed"].indexOf(entry.type) >= 0 && typeof entry.intermediateLines === "boolean"
                && typeof entry.custom === "boolean" && (entry.id === "none" || typeof entry.name === "string"),
                "Background entry is incomplete: " + JSON.stringify(entry));
        }
        assert(backgrounds.some(entry => entry.type === "ruled") && backgrounds.some(entry => entry.type === "crossed"),
            "The bundled ruled and crossed backgrounds are missing.");
        assert(JSON.stringify(backgrounds.map(entry => entry.id).sort())
            === JSON.stringify(capabilities.commandSchemas.setBackground.properties.ruling.enum.slice().sort()),
            "The background catalog and the setBackground rulings differ.");
        assert(capabilities.modes.indexOf("board") >= 0 && capabilities.panels.indexOf("left") >= 0
            && capabilities.panelTabs && Array.isArray(capabilities.panelTabs.left)
            && capabilities.panelTabs.left.includes("PageNavigator")
            && Array.isArray(capabilities.panelTabs.right)
            && capabilities.panelTabs.right.includes("FeaturesWidget"),
            "Modes, panels or panelTabs are missing.");
        assert(capabilities.resourceCategories.length >= 4 && capabilities.exportFormats.indexOf("pdf") >= 0
            && capabilities.exportFormats.indexOf("openboard") >= 0 && capabilities.exportFormats.indexOf("png") >= 0,
            "Resource categories or export formats are missing.");
        for (const [actionId, descriptor] of Object.entries(capabilities.actions)) {
            assert(descriptor.parameters && descriptor.result && descriptor.availability,
                "Action descriptor is incomplete: " + actionId);
            assert(typeof descriptor.availability.available === "boolean", "Action availability is not explicit: " + actionId);
            assert(descriptor.availability.available || descriptor.availability.reason,
                "Unavailable actions must give a reason: " + actionId);
        }
        const documentId = initial.documentId;
        const pages = await success(api.getPages({documentId}));
        const page = await success(api.insertPage({documentId, index: pages.pages.length, expectedRevision: pages.documentRevision}));
        assert(events.some(event => event.type === "pagesChanged" && event.data.operation === "insert" && event.data.affectedPageIds.indexOf(page.pageId) >= 0),
            "The page insertion event is missing its operation or affected page.");
        const target = {documentId, pageId: page.pageId};
        await success(api.goToPage(target));
        const pageState = await success(api.getState());
        assert(capabilities.stateFields.every(field => field in pageState), "getState lacks a declared state field.");
        assert(pageState.pageCount === pages.pages.length + 1 && pageState.pageSize.width > 0 && pageState.pageSize.height > 0,
            "getState does not report the page count or size.");
        assert(["idle", "recording", "paused", "stopping"].indexOf(pageState.recording) >= 0 && Array.isArray(pageState.selection),
            "getState does not report the recording state or the selection.");
        const geometry = {x: -100.25, y: -50.5, width: 240, height: 160};
        const objects = async () => (await success(api.getObjects(target))).objects;
        const get = async objectId => (await success(api.getObject({...target, objectId}))).object;
        const add = source => api.addObject({...target, source, geometry});
        const natural = await success(api.addObject({...target, source: {url: files.image}, geometry: {x: 20, y: 30}}));
        assert(natural.object.geometry.width > 0 && natural.object.geometry.height > 0 && Math.abs(natural.object.geometry.x - 20) < 0.01,
            "Omitting dimensions did not use the natural size at the requested position.");
        assert(natural.resource && natural.resource.resourceId, "The insertion result lost the resource identity.");
        await error(api.addObject({...target, source: {url: files.image}, geometry: {x: 0, y: 0, width: 100}}), "INVALID_ARGUMENT");
        // Verify data:image/png URL insertion and showNotification / library.showMetadata.
        const tinyPng = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8BQDwAEhQGAhKmMIQAAAABJRU5ErkJggg==";
        const inlineImg = await success(api.addObject({...target, source: {url: tinyPng}, geometry: {x: 15, y: 25}}));
        assert(inlineImg.object && inlineImg.object.type === "image", "Inline data:image/png addObject failed.");
        const oversized = {source: {url: tinyPng}, geometry: {x: 0, y: 0, width: 500000, height: 20}};
        const beforeOversized = (await success(api.getState())).history.index;
        await error(api.addObject({...target, ...oversized}), "INVALID_ARGUMENT");
        await error(api.addObjects({...target, objects: [
            {type: "object", source: {url: files.image}, geometry}, {type: "object", ...oversized}
        ]}), "INVALID_ARGUMENT");
        assert((await objects()).length === 2 && (await success(api.getState())).history.index === beforeOversized,
            "Out-of-range image scaling changed the page or history.");
        await error(api.addObject({...target, source: {url: "data:text/plain;base64,aGVsbG8="}, geometry: {x: 0, y: 0}}), "UNSUPPORTED");
        await success(api.showNotification({message: "API smoke notification"}));
        await success(api.triggerAction({actionId: "library.showMetadata", parameters: {metadata: {Title: "Smoke"}}}));

        for (const tool of ["pen", "marker", "eraser"]) {
            const caps = capabilities.toolSettings[tool];
            assert(caps && Array.isArray(caps.persistence) && caps.persistence.includes("session") && caps.persistence.includes("user")
                && caps.widthRange && caps.widthRange.min > 0 && caps.widthRange.max > caps.widthRange.min
                && typeof caps.opacity === "boolean",
                "Tool settings capabilities are incomplete for: " + tool);
        }
        assert(capabilities.toolSettings.marker.opacity === true && capabilities.toolSettings.pen.opacity === false
            && capabilities.toolSettings.pen.colorThemes.includes("onLight") && capabilities.toolSettings.pen.colorThemes.includes("onDark"),
            "Tool theme or marker opacity capabilities mismatch.");
        const presetIndex = (initial.toolSettings.pen.presetIndex + 1) % 3;
        const settings = await success(api.setToolSettings({tool: "pen", settings: {presetIndex, color: {rgb: "#4278A6", opacity: 0.7}}}));
        assert(settings.presetIndex === presetIndex && settings.color.rgb === "#4278A6"
            && settings.colors.onLight.rgb === "#4278A6" && settings.colors.onDark.rgb === "#4278A6",
            "Tool settings do not reflect native ink settings.");
        // Separate light/dark colors and free session width.
        const themedPen = await success(api.setToolSettings({
            tool: "pen",
            settings: {color: {onLight: {rgb: "#112244", opacity: 1}, onDark: {rgb: "#DDEEFF", opacity: 1}}, width: 12.5}
        }));
        assert(themedPen.presetIndex === null && Math.abs(themedPen.width - 12.5) < 0.001
            && themedPen.colors.onLight.rgb === "#112244" && themedPen.colors.onDark.rgb === "#DDEEFF",
            "Themed pen color or custom width failed: " + JSON.stringify(themedPen));
        // Updating only one theme preserves the other; restoring a preset clears custom width.
        const darkOnlyPen = await success(api.setToolSettings({
            tool: "pen",
            settings: {color: {onDark: {rgb: "#99EECC", opacity: 1}}, presetIndex}
        }));
        assert(darkOnlyPen.presetIndex === presetIndex && darkOnlyPen.colors.onLight.rgb === "#112244"
            && darkOnlyPen.colors.onDark.rgb === "#99EECC",
            "Partial themed color update clobbered the other theme or failed to clear custom width: "
            + JSON.stringify({presetIndex, darkOnlyPen}));
        // Marker opacity (session and user) and free eraser width.
        const markerBefore = (await success(api.getState())).toolSettings.marker;
        const settingsFrom = events.length;
        const sessionMarker = await success(api.setToolSettings({tool: "marker", settings: {opacity: 0.3, width: 22}}));
        assert(sessionMarker.presetIndex === null && Math.abs(sessionMarker.width - 22) < 0.001
            && Math.abs(sessionMarker.opacity - 0.3) < 0.001 && Math.abs(sessionMarker.color.opacity - 0.3) < 0.01,
            "Marker session opacity or custom width failed: " + JSON.stringify(sessionMarker));
        const settingsChanges = events.slice(settingsFrom).filter(event => event.type === "toolSettingsChanged");
        assert(settingsChanges.length > 0 && settingsChanges.every(event => event.origin === "api")
            && JSON.stringify(settingsChanges[0].data.previous.marker) === JSON.stringify(markerBefore)
            && Math.abs(settingsChanges[settingsChanges.length - 1].data.marker.width - 22) < 0.001,
            "Tool settings changes must carry the settings they replace.");
        const durableOpacity = await success(api.setToolSettings({tool: "marker", settings: {opacity: 0.4}, persistence: "user"}));
        assert(Math.abs(durableOpacity.opacity - 0.4) < 0.001, "Durable marker opacity failed.");
        await success(api.setToolSettings({tool: "marker", settings: {opacity: initial.toolSettings.marker.opacity}, persistence: "user"}));
        const freeEraser = await success(api.setToolSettings({tool: "eraser", settings: {width: 40}}));
        assert(freeEraser.presetIndex === null && Math.abs(freeEraser.width - 40) < 0.001, "Free eraser width failed.");
        const durablePreset = (initial.toolSettings.eraser.presetIndex + 1) % 3;
        assert((await success(api.setToolSettings({tool: "eraser", settings: {presetIndex: durablePreset}, persistence: "user"}))).presetIndex === durablePreset,
            "Durable eraser presetIndex was not applied.");
        assert((await success(api.setToolSettings({tool: "eraser", settings: {presetIndex: initial.toolSettings.eraser.presetIndex}, persistence: "user"}))).presetIndex === initial.toolSettings.eraser.presetIndex,
            "Durable eraser presetIndex could not be restored.");
        await error(api.setToolSettings({tool: "pen", settings: {presetIndex: 0}, persistence: "permanent"}), "INVALID_ARGUMENT");
        await error(api.setToolSettings({tool: "pen", settings: {presetIndex: 0, width: 4}}), "INVALID_ARGUMENT");
        await error(api.setToolSettings({tool: "pen", settings: {width: 80}}), "INVALID_ARGUMENT");
        await error(api.setToolSettings({tool: "pen", settings: {color: {}}}), "INVALID_ARGUMENT");
        await error(api.setToolSettings({tool: "pen", settings: {color: {rgb: "#112233", opacity: 1, onLight: {rgb: "#112233", opacity: 1}}}}), "INVALID_ARGUMENT");
        await error(api.setToolSettings({tool: "pen", settings: {opacity: 0.5}}), "UNSUPPORTED");
        await error(api.setToolSettings({tool: "eraser", settings: {opacity: 0.5}}), "UNSUPPORTED");
        await error(api.setToolSettings({tool: "pen", settings: {width: 5}, persistence: "user"}), "UNSUPPORTED");
        await error(api.setToolSettings({tool: "eraser", settings: {color: {rgb: "#123456", opacity: 1}}}), "UNSUPPORTED");
        await error(api.setSettings({changes: {toolbarPosition: "top"}}), "INVALID_ARGUMENT");
        await error(api.setSettings({changes: {toolbarPosition: "top", theme: "dark"}, persistence: "session"}), "INVALID_ARGUMENT");
        const position = initial.settings.toolbarPosition === "top" ? "bottom" : "top";
        assert((await success(api.setSettings({changes: {toolbarPosition: position}, persistence: "user"}))).toolbarPosition === position,
            "The toolbar preference was not applied.");
        await success(api.setSettings({changes: {toolbarPosition: initial.settings.toolbarPosition}, persistence: "user"}));
        const gridSchema = capabilities.commandSchemas.setBackground.properties.gridSize;
        assert(gridSchema && gridSchema.type === "integer" && gridSchema.minimum > 0 && gridSchema.maximum > gridSchema.minimum,
            "setBackground schema must declare gridSize bounds.");
        const background = await success(api.setBackground({...target, dark: !initial.background.dark, ruling: "none"}));
        assert(background.dark !== initial.background.dark && background.ruling === "none"
            && background.type === "plain" && background.intermediateLines === false,
            "The background did not change.");
        const crossedBg = await success(api.setBackground({...target, dark: false, type: "crossed", intermediateLines: true, gridSize: 48}));
        assert(crossedBg.dark === false && crossedBg.type === "crossed" && crossedBg.crossed === true
            && crossedBg.intermediateLines === true && crossedBg.gridSize === 48 && crossedBg.ruling !== "none",
            "Setting background by type, intermediateLines and gridSize failed: " + JSON.stringify(crossedBg));
        const ruledBg = await success(api.setBackground({...target, type: "ruled"}));
        assert(ruledBg.dark === false && ruledBg.type === "ruled" && ruledBg.ruled === true
            && ruledBg.intermediateLines === false && ruledBg.gridSize === 48,
            "Setting ruled background did not preserve dark or gridSize: " + JSON.stringify(ruledBg));
        const resizedGrid = await success(api.setBackground({...target, gridSize: 36}));
        assert(resizedGrid.type === "ruled" && resizedGrid.gridSize === 36, "Updating gridSize alone changed the ruling.");
        // Verify background type and gridSize survive page switch/reload.
        await success(api.goToPage({documentId, pageId: initial.pageId}));
        await success(api.goToPage(target));
        const reloadedBg = (await success(api.getState())).background;
        assert(reloadedBg.type === "ruled" && reloadedBg.ruling === ruledBg.ruling && reloadedBg.gridSize === 36,
            "Background type or gridSize did not survive page reload: " + JSON.stringify(reloadedBg));
        await error(api.setBackground({...target}), "INVALID_ARGUMENT");
        await error(api.setBackground({...target, ruling: "none", type: "plain"}), "INVALID_ARGUMENT");
        await error(api.setBackground({...target, intermediateLines: true}), "INVALID_ARGUMENT");
        await error(api.setBackground({...target, type: "plain", intermediateLines: true}), "NOT_FOUND");
        await error(api.setBackground({...target, gridSize: gridSchema.minimum - 1}), "INVALID_ARGUMENT");
        await error(api.setBackground({...target, gridSize: gridSchema.maximum + 1}), "INVALID_ARGUMENT");
        // A page is inserted with its background; a refused background inserts nothing.
        const backgroundPages = await success(api.getPages({documentId}));
        const backgroundInsertion = {documentId, index: backgroundPages.pages.length, expectedRevision: backgroundPages.documentRevision};
        await error(api.insertPage({...backgroundInsertion, background: {ruling: "none", type: "plain"}}), "INVALID_ARGUMENT");
        assert((await success(api.getPages({documentId}))).documentRevision === backgroundPages.documentRevision,
            "A refused page background still inserted a page.");
        const defaultBackgroundPage = await success(api.insertPage({...backgroundInsertion, background: {}}));
        const defaultBackgroundTarget = {documentId, pageId: defaultBackgroundPage.pageId};
        const defaultBackgroundPages = await success(api.getPages({documentId}));
        await success(api.deletePage({...defaultBackgroundTarget,
            expectedRevision: defaultBackgroundPages.documentRevision, confirmation: "none"}));
        const effectiveBackgroundInsertion = await success(api.getPages({documentId}));
        const backgroundPage = await success(api.insertPage({documentId, index: effectiveBackgroundInsertion.pages.length,
            expectedRevision: effectiveBackgroundInsertion.documentRevision,
            background: {dark: !reloadedBg.dark, type: "crossed", gridSize: 40}}));
        const backgroundTarget = {documentId, pageId: backgroundPage.pageId};
        await success(api.goToPage(backgroundTarget));
        const insertedBg = (await success(api.getState())).background;
        assert(insertedBg.dark === !reloadedBg.dark && insertedBg.type === "crossed" && insertedBg.gridSize === 40,
            "The inserted page lost its background: " + JSON.stringify(insertedBg));
        await success(api.goToPage(target));
        const backgroundCleanup = await success(api.getPages({documentId}));
        await success(api.deletePage({...backgroundTarget, expectedRevision: backgroundCleanup.documentRevision, confirmation: "none"}));
        const view = await success(api.setView({...target, zoom: 1.5, center: {x: 50, y: 40}}));
        assert(Math.abs(view.zoom - 1.5) < 0.001, "Zoom is not absolute.");
        const visible = view.visibleBounds;
        // The center is the scene point under the middle pixel, at most one view pixel from the exact middle.
        const pixel = 1.01 / view.scale;
        assert(visible.width > 0 && visible.height > 0 && Math.abs(visible.x + visible.width / 2 - view.center.x) < pixel
            && Math.abs(visible.y + visible.height / 2 - view.center.y) < pixel, "The visible bounds do not surround the view center: " + JSON.stringify(view));
        const pageFit = await success(api.setView({...target, fit: "page"}));
        assert(Math.abs(pageFit.zoom - 1.0) < 0.001 && Math.abs(pageFit.center.x) < 2 / pageFit.scale
            && Math.abs(pageFit.center.y) < 2 / pageFit.scale,
            "setView({fit: 'page'}) did not restore the page view: " + JSON.stringify(pageFit));
        // Empty-page fit: "content" falls back to page fit; populated page frames content cleanly.
        const fitPages = await success(api.getPages({documentId}));
        const fitPage = await success(api.insertPage({documentId, index: fitPages.pages.length, expectedRevision: fitPages.documentRevision}));
        const fitTarget = {documentId, pageId: fitPage.pageId};
        await success(api.goToPage(fitTarget));
        await success(api.setView({...fitTarget, zoom: 2.0, center: {x: 120, y: -90}}));
        const emptyFit = await success(api.setView({...fitTarget, fit: "content"}));
        assert(Math.abs(emptyFit.zoom - 1.0) < 0.001 && Math.abs(emptyFit.center.x) < 2 / emptyFit.scale
            && Math.abs(emptyFit.center.y) < 2 / emptyFit.scale,
            "Empty page fit: 'content' did not fall back to page fit: " + JSON.stringify(emptyFit));
        const fitShapeA = (await success(api.addShape({...fitTarget, shape: "rect", geometry: {x: 420, y: 260, width: 180, height: 120}}))).object;
        const fitShapeB = (await success(api.addShape({...fitTarget, shape: "ellipse", geometry: {x: 620, y: 340, width: 120, height: 100}}))).object;
        await success(api.setSelection({...fitTarget, objectIds: [fitShapeA.objectId, fitShapeB.objectId]}));
        const viewEventIndex = events.length;
        const contentFit = await success(api.setView({...fitTarget, fit: "content"}));
        const fitBounds = contentFit.visibleBounds;
        const fitCenterTol = Math.max(5, 2 / contentFit.scale);
        assert(fitBounds.x <= 420 && fitBounds.y <= 260
            && fitBounds.x + fitBounds.width >= 740 && fitBounds.y + fitBounds.height >= 440
            && Math.abs(contentFit.center.x - 580) < fitCenterTol
            && Math.abs(contentFit.center.y - 350) < fitCenterTol,
            "setView({fit: 'content'}) did not frame page annotations: " + JSON.stringify(contentFit));
        assert(events.slice(viewEventIndex).some(event => event.type === "viewChanged" && event.origin === "api"),
            "setView({fit: 'content'}) did not publish an API viewChanged event.");
        const resizeFrom = events.length;
        assert(await native("runContentInteraction", "resizeView"), "Cannot resize the board view.");
        const resizeEvents = events.slice(resizeFrom).filter(event => event.type === "viewChanged");
        assert(resizeEvents.length && resizeEvents.every(event => event.origin === "system" && event.requestId === null),
            "Automatic viewport adjustment must have system origin.");
        await success(api.goToPage(target));
        const fitCleanupPages = await success(api.getPages({documentId}));
        await success(api.deletePage({...fitTarget, expectedRevision: fitCleanupPages.documentRevision, confirmation: "none"}));
        await error(api.setView({...target}), "INVALID_ARGUMENT");
        await error(api.setView({...target, zoom: 1.2}), "INVALID_ARGUMENT");
        await error(api.setView({...target, center: {x: 0, y: 0}}), "INVALID_ARGUMENT");
        await error(api.setView({...target, fit: "page", zoom: 1.2}), "INVALID_ARGUMENT");
        await error(api.setView({...target, fit: "content", center: {x: 0, y: 0}}), "INVALID_ARGUMENT");
        await error(api.setView({...target, fit: "width"}), "INVALID_ARGUMENT");
        const panels = (await success(api.getState())).panels;
        for (const panelId of Object.keys(panels)) {
            assert(Array.isArray(panels[panelId].tabs), "Panel state is missing its tabs array: " + panelId);
            if (panels[panelId].available) {
                const activeTab = panels[panelId].activeTab;
                const expanded = await success(api.setPanel({panelId, visible: true, tab: activeTab}));
                assert(expanded.visible && expanded.activeTab === activeTab, "The dock did not expand with active tab.");
                const tabOnly = await success(api.setPanel({panelId, tab: activeTab}));
                assert(tabOnly.visible && tabOnly.activeTab === activeTab, "Tab-only setPanel altered panel visibility.");
                assert(!(await success(api.setPanel({panelId, visible: false}))).visible, "The dock did not collapse.");
            }
        }
        await error(api.setPanel({panelId: "right"}), "INVALID_ARGUMENT");
        await error(api.setPanel({panelId: "right", tab: "NoSuchTab"}), "INVALID_ARGUMENT");
        await error(api.setPanel({panelId: "left", tab: "FeaturesWidget"}), "INVALID_ARGUMENT");
        await error(api.setPanel({panelId: "right", tab: "DownloadWidget"}), "UNAVAILABLE");
        await error(api.setPanel({panelId: "right", visible: true, tab: "DownloadWidget"}), "UNAVAILABLE");
        assert(!(await success(api.getState())).panels.right.visible,
            "Failed setPanel with unavailable tab must not expand the panel.");
        await success(api.setMode({mode: "documents"}));
        await success(api.setMode({mode: "board"}));
        await success(api.goToPage(target));

        const catalog = await success(api.getResources({search: "Worldmap", limit: 10}));
        assert(catalog.resources.length > 0, "The bundled Worldmap resource is missing.");
        const map = catalog.resources[0];
        const cleanup = await native("checkSessionCleanup", map.resourceId, files.image);
        assert(cleanup.ok, cleanup.message);
        const themeFrom = events.length;
        const widgetCheck = await new Promise(resolve => {
            const onDone = result => {
                fixture.bundledWidgetCheckFinished.disconnect(onDone);
                resolve(result);
            };
            fixture.bundledWidgetCheckFinished.connect(onDone);
            fixture.startBundledWidgetCheck();
        });
        assert(widgetCheck.ok, widgetCheck.message || "Live bundled widget checks failed.");
        assert(events.slice(themeFrom).some(event => event.type === "settingsChanged" && event.data.theme === "dark"
            && event.origin === "system" && event.requestId === null), "Theme change lost its system origin.");
        const historyAction = async act => assert(await native("runContentInteraction", act), "Cannot " + act);
        const vector = (await success(add({resourceId: map.resourceId}))).object;
        assert(vector.type === "svg" && vector.resourceId === map.resourceId && vector.resourceOrigin === map.url,
            "Catalog insertion lost its source identity.");
        await historyAction("undo");
        await error(api.getObject({...target, objectId: vector.objectId}), "NOT_FOUND");
        await historyAction("redo");
        assert((await get(vector.objectId)).resourceId === map.resourceId, "Redo lost the resource identity.");
        const start = events.length;
        assert(await native("insertNativeResource", map.resourceId), "Native library insertion failed.");
        const nativeMap = (await objects()).find(object => object.objectId !== vector.objectId && object.resourceId === map.resourceId);
        assert(nativeMap && events.slice(start).some(event => event.type === "objectCreated" && event.origin === "user"),
            "Native library insertion lost its identity or user provenance.");
        let nativeTool = null;
        for (const category of capabilities.resourceCategories) {
            const listed = await api.getResources({categoryId: category, limit: 100});
            if (!listed.ok) continue;
            nativeTool = listed.data.resources.find(resource => resource.origin === "nativeTool");
            if (nativeTool) break;
        }
        assert(nativeTool && nativeTool.type === "tool" && nativeTool.availability === "available",
            "Native tools are missing from the resource catalog.");
        const toolResult = await success(add({resourceId: nativeTool.resourceId}));
        const tool = toolResult.object;
        assert(["ruler", "compass", "protractor", "triangle", "axes", "mask", "magnifier"].indexOf(tool.type) >= 0,
            "The native tool resource did not create a native tool object.");
        assert(toolResult.geometry && toolResult.geometry.width > 0 && toolResult.geometry.height > 0,
            "The native tool insertion did not report its effective geometry.");
        assert(tool.role === "tool" && !tool.operations.includes("remove")
            && JSON.stringify(tool.operations) === JSON.stringify(capabilities.objectDescriptors[tool.type].operations),
            "A native instrument must announce exactly the operations the API accepts.");
        await error(api.removeObject({...target, objectId: tool.objectId}), "UNSUPPORTED");
        await error(api.updateObject({...target, objectId: tool.objectId, changes: {hiddenOnDisplay: true}}), "UNSUPPORTED");
        assert(vector.operations.includes("remove"), "An inserted resource must announce its removal.");
        const image = (await success(add({url: files.image}))).object;
        assert(image.type === "image", "A raster resource has the wrong type.");
        await success(api.updateObject({...target, objectId: image.objectId, changes: {hiddenOnDisplay: true}}));
        assert((await get(image.objectId)).hiddenOnDisplay === true, "Image hiddenOnDisplay did not take effect.");
        await success(api.goToPage({documentId, pageId: initial.pageId}));
        await success(api.goToPage(target));
        assert((await get(image.objectId)).hiddenOnDisplay === true, "Image hiddenOnDisplay did not survive page reload.");
        await success(api.updateObject({...target, objectId: image.objectId, changes: {hiddenOnDisplay: false}}));
        // Adding background resources replaces any prior background with clean undo/redo and persistence.
        const bgImg = (await success(api.addObject({...target, source: {url: files.image}, geometry: {x: 0, y: 0}, background: true}))).object;
        assert(bgImg.role === "background" && bgImg.protection.background
            && JSON.stringify(bgImg.operations) === JSON.stringify(["background"]),
            "addObject({background: true}) did not set image as page background.");
        const bgSvg = (await success(api.addObject({...target, source: {resourceId: map.resourceId}, geometry, background: true}))).object;
        assert(bgSvg.role === "background" && !(await api.getObject({...target, objectId: bgImg.objectId})).ok,
            "Second background resource did not replace the previous background.");
        await historyAction("undo");
        assert((await get(bgImg.objectId)).role === "background" && !(await api.getObject({...target, objectId: bgSvg.objectId})).ok,
            "Undoing second background did not restore the first background.");
        await historyAction("undo");
        assert(!(await api.getObject({...target, objectId: bgImg.objectId})).ok,
            "Undoing first background did not clear the page background.");
        await historyAction("redo");
        assert((await get(bgImg.objectId)).role === "background", "Redoing first background failed.");
        await historyAction("redo");
        assert((await get(bgSvg.objectId)).role === "background" && !(await api.getObject({...target, objectId: bgImg.objectId})).ok,
            "Redoing second background failed.");
        await success(api.goToPage({documentId, pageId: initial.pageId}));
        await success(api.goToPage(target));
        assert((await get(bgSvg.objectId)).role === "background", "Background object did not survive page reload.");
        await success(api.updateObject({...target, objectId: bgSvg.objectId, changes: {background: false}}));
        assert((await get(bgSvg.objectId)).role === "content", "Unsetting loaded background SVG failed.");
        await success(api.removeObject({...target, objectId: bgSvg.objectId}));
        await error(api.addObject({...target, source: {url: files.audio}, geometry, background: true}), "UNSUPPORTED");
        await error(api.addObject({...target, source: {url: files.widget}, geometry, background: true}), "UNSUPPORTED");
        await error(api.addObject({...target, source: {resourceId: nativeTool.resourceId}, geometry, background: true}), "UNSUPPORTED");
        await success(add({url: files.remote}));
        await error(add({url: files.broken}), "UNSUPPORTED");
        const before = (await objects()).length;
        const pending = add({url: files.delayed});
        await success(api.goToPage({documentId, pageId: initial.pageId}));
        await error(pending, "CONTEXT_CHANGED");
        await success(api.goToPage(target));
        assert((await objects()).length === before, "A delayed import left a partial object.");
        for (let index = 0; index < 2; ++index)
            await success(api.updateObject({...target, objectId: image.objectId, changes: {geometry: {width: 360}}}));
        assert(Math.abs((await get(image.objectId)).geometry.width - 360) < 0.01, "Repeated resizing compounds the scale.");

        const imported = await success(action("library.import", {url: files.image, persistence: "user"}));
        assert((await success(action("library.setFavorite", {resourceId: imported.resourceId, favorite: true, persistence: "user"}))).favorite,
            "The favorite was not saved.");
        const saved = await success(action("library.saveObject", {...target, objectId: vector.objectId, name: "Saved map", persistence: "session"}));
        assert((await success(add({resourceId: saved.resourceId}))).object.type === "svg", "Saved library content cannot be inserted.");
        const web = await success(action("web.open", {url: files.html}));
        assert(web.loaded && web.title === "OpenBoard API fixture", "Web completion preceded loading.");
        await success(api.setMode({mode: "board"}));
        const application = await success(action("web.addApplication", {url: files.html, name: "Web & test <API>", persistence: "session"}));
        const widget = (await success(add({resourceId: application.resourceId}))).object;
        assert(widget.type === "widget", "The web application was not loaded as a native widget.");
        // Adding a widget with initial widgetData populates preferences before the widget first loads.
        const seededWidget = (await success(api.addObject({...target, source: {url: files.widget}, geometry,
            widgetData: {seed: "hello-init", count: "42"}}))).object;
        assert(seededWidget.type === "widget", "Seeded widget insertion did not create a widget.");
        let prefs = await native("widgetPreferences", seededWidget.objectId);
        assert(prefs.seed === "hello-init" && prefs.count === "42",
            "Initial widgetData was not stored on the widget: " + JSON.stringify(prefs));
        for (let attempt = 0; attempt < 50 && prefs.verified !== "hello-init|hello-init"; ++attempt) {
            await new Promise(resolve => window.setTimeout(resolve, 50));
            prefs = await native("widgetPreferences", seededWidget.objectId);
        }
        assert(prefs.verified === "hello-init|hello-init",
            "Widget did not observe initial widgetData on first load: " + JSON.stringify(prefs));
        await success(api.goToPage({documentId, pageId: initial.pageId}));
        await success(api.goToPage(target));
        const reopenedPrefs = await native("widgetPreferences", seededWidget.objectId);
        assert(reopenedPrefs.seed === "hello-init" && reopenedPrefs.count === "42" && reopenedPrefs.verified === "hello-init|hello-init",
            "Initial widgetData did not survive page reload: " + JSON.stringify(reopenedPrefs));
        await error(api.addObject({...target, source: {url: files.image}, geometry, widgetData: {seed: "no"}}), "UNSUPPORTED");
        await error(api.addObject({...target, source: {resourceId: nativeTool.resourceId}, geometry, widgetData: {seed: "no"}}), "UNSUPPORTED");
        for (const badData of [{"": "empty"}, {bad: 42}, {bad: null}]) {
            await error(api.addObject({...target, source: {url: files.widget}, geometry, widgetData: badData}), "INVALID_ARGUMENT");
        }
        // Mixed async addObjects batch (shape, text, data URL, image, seeded widget, background SVG) + rollback on failure.
        const countBeforeBatch = (await objects()).length;
        const historyBeforeBatch = (await success(api.getState())).history.index;
        await error(api.addObjects({...target, objects: [
            {type: "shape", shape: "rect", geometry: {x: 10, y: 10, width: 60, height: 40}},
            {type: "object", source: {url: files.broken}, geometry}
        ]}), "UNSUPPORTED");
        await error(api.addObjects({...target, objects: [
            {type: "shape", shape: "rect", geometry: {x: 10, y: 10, width: 60, height: 40}},
            {type: "object", source: {resourceId: nativeTool.resourceId}, geometry}
        ]}), "UNSUPPORTED");
        const pendingBatch = api.addObjects({...target, objects: [
            {type: "shape", shape: "rect", geometry: {x: 10, y: 10, width: 60, height: 40}},
            {type: "object", source: {url: files.delayed}, geometry}
        ]});
        await success(api.goToPage({documentId, pageId: initial.pageId}));
        await error(pendingBatch, "CONTEXT_CHANGED");
        await success(api.goToPage(target));
        assert((await objects()).length === countBeforeBatch
            && (await success(api.getState())).history.index === historyBeforeBatch,
            "Failed async addObjects left partial objects or undo history.");

        const mixedBatch = await success(api.addObjects({...target, objects: [
            {type: "shape", shape: "ellipse", geometry: {x: -80, y: 80, width: 70, height: 40}},
            {type: "text", text: "Mixed batch", geometry: {x: 0, y: 80, width: 160, height: 45}},
            {type: "object", source: {url: tinyPng}, geometry: {x: 10, y: 140}},
            {type: "object", source: {url: files.image}, geometry: {x: 60, y: 140, width: 80, height: 60}},
            {type: "object", source: {url: files.widget}, geometry: {x: 160, y: 140, width: 120, height: 80},
             widgetData: {seed: "batch-seed"}},
            {type: "object", source: {resourceId: map.resourceId}, geometry: {x: 0, y: 0}, background: true}
        ]}));
        assert(mixedBatch.objects.length === 6
            && mixedBatch.objects[0].type === "shape"
            && mixedBatch.objects[1].type === "text" && mixedBatch.objects[1].text === "Mixed batch"
            && mixedBatch.objects[2].type === "image"
            && mixedBatch.objects[3].type === "image"
            && mixedBatch.objects[4].type === "widget"
            && mixedBatch.objects[5].type === "svg" && mixedBatch.objects[5].role === "background",
            "Mixed addObjects returned unexpected descriptors: " + JSON.stringify(mixedBatch));
        assert((await success(api.getState())).history.index === historyBeforeBatch + 1,
            "Mixed addObjects must record exactly one undo step.");
        const batchWidgetPrefs = await native("widgetPreferences", mixedBatch.objects[4].objectId);
        assert(batchWidgetPrefs.seed === "batch-seed",
            "Widget inside addObjects did not receive initial widgetData: " + JSON.stringify(batchWidgetPrefs));
        await historyAction("undo");
        assert((await objects()).length === countBeforeBatch,
            "Single undo did not revert the entire mixed addObjects batch.");
        await historyAction("redo");
        assert((await objects()).length === countBeforeBatch + 6
            && (await get(mixedBatch.objects[5].objectId)).role === "background",
            "Single redo did not restore the entire mixed addObjects batch.");
        await historyAction("undo");
        const audio = (await success(add({url: files.audio}))).object;
        // Playback is reported with the origin of its request, never as an object change.
        const mediaFrom = events.length;
        const mediaState = (from, origin, state) => events.slice(from).some(event => event.type === "mediaStateChanged"
            && event.origin === origin && (origin === "api") === Boolean(event.requestId)
            && event.data.objectId === audio.objectId && event.data.state === state);
        await success(action("media.play", {...target, objectId: audio.objectId}));
        assert(mediaState(mediaFrom, "api", "playing"), "API playback lost its provenance.");
        let mediaStep = events.length;
        await success(action("media.pause", {...target, objectId: audio.objectId}));
        assert(mediaState(mediaStep, "api", "paused"), "API pause lost its provenance.");
        for (const state of ["playing", "paused"]) {
            mediaStep = events.length;
            assert(await native("runObjectInteraction", [audio.objectId], "playback"), "Cannot toggle the native media playback.");
            for (let attempt = 0; attempt < 200 && !mediaState(mediaStep, "user", state); ++attempt)
                await new Promise(resolve => window.setTimeout(resolve, 50));
            assert(mediaState(mediaStep, "user", state), "Native playback was not reported as " + state + ".");
        }
        assert(!events.slice(mediaFrom).some(event => event.type === "objectChanged" && event.data.object.objectId === audio.objectId
            && event.data.changedProperties.includes("media")), "Playback was reported as an object change.");
        for (const name of ["media.stop", "media.seek", "media.mute", "recording.pause", "recording.resume"])
            assert(capabilities.actions[name], "Missing action: " + name);
        const readMedia = async () => (await success(api.getObject({...target, objectId: audio.objectId}))).object.media;
        const sought = (await success(action("media.seek", {...target, objectId: audio.objectId, position: 2000}))).object;
        assert(sought.media.duration > 2000, "The media duration is unknown.");
        let media = await readMedia();
        for (let attempt = 0; attempt < 100 && Math.abs(media.position - 2000) > 500; ++attempt) {
            await new Promise(resolve => window.setTimeout(resolve, 50));
            media = await readMedia();
        }
        assert(Math.abs(media.position - 2000) <= 500 && media.state === "paused", "Seeking did not move the paused media.");
        await error(action("media.seek", {...target, objectId: audio.objectId, position: sought.media.duration + 1000}), "OUT_OF_RANGE");
        const muted = (await success(action("media.mute", {...target, objectId: audio.objectId, muted: true}))).object;
        const unmuted = (await success(action("media.mute", {...target, objectId: audio.objectId, muted: false}))).object;
        assert(muted.media.muted === true && unmuted.media.muted === false, "Muting is not reflected by the media descriptor.");
        mediaStep = events.length;
        const stopped = (await success(action("media.stop", {...target, objectId: audio.objectId}))).object;
        assert(stopped.media.state === "stopped" && mediaState(mediaStep, "api", "stopped"), "API stop lost its provenance.");
        const still = (await success(add({url: files.image}))).object;
        for (const [actionId, extra] of [["media.stop", {}], ["media.seek", {position: 0}], ["media.mute", {muted: true}]])
            await error(action(actionId, {...target, objectId: still.objectId, ...extra}), "UNSUPPORTED");
        for (const actionId of ["recording.pause", "recording.resume"])
            await error(action(actionId, {}), "UNAVAILABLE");
        await success(action("capture.start", {...target, source: "board", selection: "full", destination: "page", geometry}));

        const folderId = initial.folders[0].folderId;
        const folder = await success(action("folder.create", {folderId, name: "API checks"}));
        const document = await success(action("document.create", {folderId, name: "API document"}));
        await error(action("document.move", {documentId: document.documentId, folderId: folder.folderId,
            expectedFolderId: folder.folderId, expectedRevision: "00000000-0000-0000-0000-000000000000"}), "CONTEXT_CHANGED");
        await error(action("document.move", {documentId: document.documentId, folderId: initial.folders[0].folderId,
            expectedFolderId: folder.folderId}), "CONTEXT_CHANGED");
        const movedPages = await success(api.getPages({documentId: document.documentId}));
        const moved = await success(action("document.move", {documentId: document.documentId, folderId: folder.folderId,
            expectedFolderId: initial.folders[0].folderId, expectedRevision: movedPages.documentRevision}));
        assert(moved.folderId === folder.folderId, "The document move result lost its parent identity.");
        // Renaming and duplicating follow the documents interface.
        for (const actionId of ["document.rename", "document.duplicate", "folder.rename"]) {
            assert(capabilities.actions[actionId], "Missing action capability: " + actionId);
        }
        const renamed = await success(action("document.rename", {documentId: document.documentId, name: "API renamed"}));
        assert(renamed.documentId === document.documentId && renamed.name === "API renamed", "The document was not renamed.");
        await error(action("document.rename", {documentId: document.documentId, name: "a/b"}), "INVALID_ARGUMENT");
        const copy = await success(action("document.duplicate", {documentId: document.documentId}));
        assert(copy.documentId !== document.documentId && copy.pageIds.length === document.pageIds.length
            && copy.name !== renamed.name, "The duplicate is not a separate copy of the document.");
        await error(action("document.rename", {documentId: copy.documentId, name: renamed.name}), "INVALID_ARGUMENT");
        // The suite runs twice in one session: keep the renamed folder name unique.
        const folderName = "API renamed " + folder.folderId;
        const renamedFolder = await success(action("folder.rename", {folderId: folder.folderId, name: folderName}));
        const renamedFolders = (await success(api.getState())).folders;
        assert(renamedFolder.folderId === folder.folderId && renamedFolder.name === folderName
            && renamedFolders.some(entry => entry.folderId === folder.folderId && entry.name === folderName),
            "The renamed folder lost its identity or its name.");
        const legacy = await success(action("document.import", {folderId: folder.folderId, url: files.legacy}));
        assert(legacy.pageIds.length === 1 && legacy.pageIds[0] === "11111111-2222-4333-8444-555555555555",
            "Legacy archive without a TOC lost its page identity.");
        const legacyPage = await success(api.getObjects({documentId: legacy.documentId, pageId: legacy.pageIds[0]}));
        assert(legacyPage.objects.some(item => item.type === "text" && item.text === "Legacy text" && item.objectId),
            "The legacy text was not restored as an addressable text object.");
        const unauthorized = new URL("unauthorized.pdf", new URL("../", files.pdf)).toString();
        await error(action("document.export", {documentId, format: "pdf", url: unauthorized}), "INVALID_ARGUMENT");
        for (const format of ["pdf", "openboard"]) {
            const exported = await success(action("document.export", {documentId, format, url: files[format]}));
            assert(exported.bytes > 100, "Export reported success without a file.");
            const loaded = await success(action("document.import", {folderId: folder.folderId, url: exported.url}));
            assert(loaded.documentId !== documentId, "Import reused the source document identity.");
            const originals = (await success(api.getPages({documentId}))).pages;
            assert(originals.some(page => page.pageId === target.pageId), "The source page is missing before import comparison.");
            assert(loaded.pageIds.length === originals.length, "Document import lost pages.");
            for (const [index, pageId] of loaded.pageIds.entries()) {
                const restored = await success(api.getObjects({documentId: loaded.documentId, pageId}));
                if (format === "openboard" && originals[index].pageId === target.pageId) {
                    assert(restored.objects.some(item => item.objectId === seededWidget.objectId && item.type === "widget"),
                        "The imported archive lost the seeded widget.");
                    assert(restored.objects.some(item => item.objectId === image.objectId && item.type === "image"
                        && Math.abs(item.geometry.width - 360) < 0.01), "The imported archive lost the resized image.");
                    assert(restored.objects.some(item => item.objectId === audio.objectId && item.type === "audio"),
                        "The imported archive lost the audio object.");
                }
            }
        }
        // Selected-page PDF export and full-resolution single-page PNG export.
        const pdfSubset = await success(action("document.export", {
            documentId, format: "pdf", pageIds: [target.pageId], url: files.pdfSubset
        }));
        assert(pdfSubset.bytes > 100, "Subset PDF export produced an empty file.");
        const loadedSubset = await success(action("document.import", {folderId: folder.folderId, url: pdfSubset.url}));
        assert(loadedSubset.pageIds.length === 1, "Subset PDF export did not contain exactly one page: " + JSON.stringify(loadedSubset));
        const exportedPng = await success(action("document.export", {
            documentId, format: "png", pageIds: [target.pageId], url: files.png
        }));
        assert(exportedPng.bytes > 100, "PNG page export produced an empty file.");
        const reinsertedPng = (await success(api.addObject({...target, source: {url: exportedPng.url}, geometry: {x: 0, y: 0}}))).object;
        assert(reinsertedPng.type === "image" && reinsertedPng.geometry.width >= 800 && reinsertedPng.geometry.height >= 600,
            "Exported PNG is not a valid full-resolution page image: " + JSON.stringify(reinsertedPng));
        await success(api.removeObject({...target, objectId: reinsertedPng.objectId}));
        await error(action("document.export", {documentId, format: "openboard", pageIds: [target.pageId], url: files.openboard}), "UNSUPPORTED");
        await error(action("document.export", {documentId, format: "png", url: files.png}), "INVALID_ARGUMENT");
        await error(action("document.export", {documentId, format: "png", pageIds: [initial.pageId, target.pageId], url: files.png}), "INVALID_ARGUMENT");
        await error(action("document.export", {documentId, format: "pdf", pageIds: [], url: files.pdfSubset}), "INVALID_ARGUMENT");
        await error(action("document.export", {documentId, format: "pdf", pageIds: [target.pageId, target.pageId], url: files.pdfSubset}), "INVALID_ARGUMENT");
        await error(action("document.export", {documentId, format: "pdf", pageIds: ["not-a-uuid"], url: files.pdfSubset}), "INVALID_ARGUMENT");
        await error(action("document.export", {documentId, format: "pdf", pageIds: ["00000000-0000-4000-8000-000000000333"], url: files.pdfSubset}), "NOT_FOUND");
        await error(action("document.export", {documentId, format: "png", pageIds: ["00000000-0000-4000-8000-000000000333"], url: files.png}), "NOT_FOUND");
        for (const [actionId, parameters] of [["document.import", {folderId}], ["document.export", {documentId, format: "pdf"}],
            ["library.import", {persistence: "session"}]]) {
            assert(await native("armFileDialogCancellation"), "The cancellation fixture was not armed.");
            await error(action(actionId, parameters), "CANCELLED");
        }
        await error(action("unknown.action", {}), "UNSUPPORTED");
        const finished = (from, origin, actionId, status) => events.slice(from).filter(event => event.type === "operationFinished"
            && event.origin === origin && event.data.action === actionId && event.data.status === status);
        assert(finished(0, "api", "document.export", "succeeded").some(event => event.requestId && event.data.result.ok)
            && finished(0, "api", "document.export", "failed").some(event => event.data.result.error.code === "INVALID_ARGUMENT")
            && finished(0, "api", "document.import", "cancelled").some(event => event.data.result.error.code === "CANCELLED"),
            "Action completion events lost their status.");
        // Operations started from OpenBoard's own interface report how they ended; cancelling is not a success.
        for (const [operation, actionId, status] of [["import", "document.import", "cancelled"],
            ["export", "document.export", "cancelled"], ["capture", "capture.start", "succeeded"],
            ["discard", "capture.start", "cancelled"], ["folder", "folder.create", "succeeded"]]) {
            const from = events.length;
            assert(await native("runNativeOperation", operation), "Cannot run the native " + operation + " operation.");
            for (let attempt = 0; attempt < 200 && finished(from, "user", actionId, status).length === 0; ++attempt)
                await new Promise(resolve => window.setTimeout(resolve, 50));
            const reported = finished(from, "user", actionId, status);
            assert(reported.length === 1 && reported[0].requestId === null
                && events.slice(from).filter(event => event.type === "operationFinished").length === 1,
                "The native " + operation + " operation was not reported once as " + status + ".");
            if (operation === "capture")
                assert(events.slice(from, events.indexOf(reported[0])).some(event => event.type === "objectCreated"
                    && event.origin === "user" && event.pageId === target.pageId), "The placed capture lost its provenance.");
        }
        for (const type of ["toolSettingsChanged", "settingsChanged", "backgroundChanged", "viewChanged", "panelChanged"])
            assert(events.some(event => event.type === type && event.origin === "api"), "Missing native event: " + type);
        assert(events.some(event => event.type === "contextChanged" && event.data.previous),
            "Context changes must carry the previous context.");
        await success(api.goToPage({documentId, pageId: initial.pageId}));
        const finalPages = await success(api.getPages({documentId}));
        await success(api.deletePage({...target, expectedRevision: finalPages.documentRevision, confirmation: "none"}));
    };
}());
