/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

/* Native integration checks; loaded only by the optional development host. */
(function () {
    "use strict";

    function assert(condition, message) {
        if (!condition) throw new Error(message);
    }

    async function success(result) {
        const value = await result;
        assert(value.ok, "Object check failed: " + JSON.stringify(value));
        return value.data;
    }

    window.runOpenBoardObjectChecks = async function (api, fixture, events) {
        const initial = await success(api.getState());
        const pages = await success(api.getPages({documentId: initial.documentId}));
        const page = await success(api.insertPage({documentId: initial.documentId, index: pages.pages.length, expectedRevision: pages.documentRevision}));
        const target = {documentId: initial.documentId, pageId: page.pageId};
        const rectangle = {shape: "rect", geometry: {x: -12.375, y: -60.125, width: 95.25, height: 59.5}};
        const inactive = await api.addShape(Object.assign({}, target, rectangle));
        assert(!inactive.ok && inactive.error.code === "CONTEXT_CHANGED", "Shape insertion must use the active page's native history.");
        await success(api.goToPage(target));
        const objects = async function () { return (await success(api.getObjects(target))).objects; };
        const interaction = async function (name) {
            const result = await new Promise(function (resolve) { fixture.runContentInteraction(name, resolve); });
            assert(result, "The native interaction could not run: " + name);
        };
        const contentEvents = function (type, start) {
            return events.slice(start || 0).filter(function (event) { return event.pageId === page.pageId && event.type === type; });
        };

        assert((await objects()).length === 0, "A blank page exposes internal graphics as objects.");
        let start = events.length;
        await interaction("beginPen");
        const pending = await api.getObjects(target);
        const pendingState = await api.getState();
        const pendingShape = await api.addShape(Object.assign({}, target, rectangle));
        assert(!pendingShape.ok && pendingShape.error.code === "BUSY", "Shape insertion interrupted an unfinished native gesture.");
        assert(!pending.ok && pending.error.code === "BUSY" && !pendingState.ok && pendingState.error.code === "BUSY", "An unfinished native gesture was exposed as a committed snapshot.");
        assert(contentEvents("strokeCommitted", start).length === 0, "A stroke was committed before release.");
        await interaction("finishPen");
        let drawn = await objects();
        assert(drawn.length === 1 && drawn[0].type === "stroke" && drawn[0].tool === "pen", "A pen gesture must expose exactly one logical stroke: " + JSON.stringify(drawn));
        const pen = drawn[0];
        assert(pen.style.width > 0 && /^#[0-9A-F]{6}$/.test(pen.style.color.rgb), "The native stroke settings are missing.");
        const committed = contentEvents("strokeCommitted", start);
        assert(committed.length === 1 && committed[0].origin === "user" && committed[0].requestId === null && committed[0].data.objects[0].objectId === pen.objectId, "The finished gesture lost its native provenance or identity.");
        const single = await success(api.getObject(Object.assign({objectId: pen.objectId}, target)));
        assert(JSON.stringify(single.object) === JSON.stringify(pen), "Single-object and page snapshots disagree.");
        const unknown = await api.getObject(Object.assign({objectId: "00000000-0000-4000-8000-000000000999"}, target));
        assert(!unknown.ok && unknown.error.code === "NOT_FOUND", "An unknown object was not rejected.");

        await interaction("marker");
        drawn = await objects();
        const marker = drawn.find(function (object) { return object.tool === "marker"; });
        assert(drawn.length === 2 && marker && marker.objectId !== pen.objectId, "Marker and pen identities were merged.");
        const beforeErase = new Map(drawn.map(function (object) { return [object.objectId, object]; }));
        start = events.length;
        await interaction("erase");
        const erased = await objects();
        assert(erased.length === 2 && erased.every(function (object) {
            const original = beforeErase.get(object.objectId);
            return original && object.contourRevision !== original.contourRevision && JSON.stringify(object.bounds) === JSON.stringify(original.bounds);
        }), "Partial erasing must retain logical identities and detect changed contours inside unchanged bounds.");
        assert(contentEvents("eraseCommitted", start).length === 1 && contentEvents("eraseCommitted", start)[0].data.objects.length === 2, "The eraser did not report the affected logical strokes.");
        assert(contentEvents("objectChanged", start).every(function (event) {
            return event.data.phase === "end" && event.data.interaction === "edit" && event.data.changedProperties.includes("contourRevision");
        }), "Partial erasing must be reported as an edit of the stroke contours.");

        start = events.length;
        await interaction("undo");
        assert((await objects()).every(function (object) { return object.contourRevision === beforeErase.get(object.objectId).contourRevision; }), "Undo did not restore the original stroke contours.");
        assert(contentEvents("objectChanged", start).every(function (event) { return event.origin === "user" && event.cause === "undo"; }), "Native undo lost its origin or cause.");
        await interaction("redo");
        assert(JSON.stringify(await objects()) === JSON.stringify(erased), "Redo did not restore the erased contours and identities.");
        await interaction("undo");
        start = events.length;
        await interaction("undo");
        drawn = await objects();
        const removed = contentEvents("objectRemoved", start);
        assert(drawn.length === 1 && drawn[0].objectId === pen.objectId && removed.length === 1 && removed[0].data.object.objectId === marker.objectId && removed[0].cause === "undo", "Removing a stroke through undo lost its tombstone.");
        await interaction("redo");
        assert((await objects()).some(function (object) { return object.objectId === marker.objectId; }), "Redo created a different logical stroke identity.");

        start = events.length;
        await interaction("selectPen");
        const selected = (await objects()).find(function (object) { return object.objectId === pen.objectId; });
        assert(selected.selected && contentEvents("selectionChanged", start).length === 1 && contentEvents("objectChanged", start).length === 0, "Selection was confused with a content edit.");
        start = events.length;
        await interaction("movePen");
        const moved = (await objects()).find(function (object) { return object.objectId === pen.objectId; });
        assert(Math.abs(moved.bounds.x - pen.bounds.x - 30) < 0.01 && Math.abs(moved.bounds.y - pen.bounds.y - 25) < 0.01, "A native group movement was not reflected in stroke geometry.");
        const penMoves = contentEvents("objectChanged", start);
        assert(penMoves.length === 1 && penMoves[0].data.phase === "end" && penMoves[0].data.interaction === "move" && penMoves[0].data.changedProperties.includes("bounds"), "A stroke movement was not reported as a move: " + JSON.stringify(penMoves));
        await interaction("undo");
        const restored = (await objects()).find(function (object) { return object.objectId === pen.objectId; });
        assert(JSON.stringify(restored.bounds) === JSON.stringify(pen.bounds), "Undo did not restore the moved stroke geometry.");

        await window.runOpenBoardEditChecks(api, fixture, target, [pen.objectId, marker.objectId], events);

        const beforeShapes = JSON.stringify(await objects());
        start = events.length;
        const invalidShapes = [
            {shape: "star", geometry: rectangle.geometry},
            {shape: "rect", geometry: {x: 0, y: 0, width: 0, height: 20}},
            {shape: "rect", geometry: {x: 0, y: 0, width: -10, height: 20}},
            {shape: "ellipse", geometry: {x: 0, y: 0, width: 10}},
            {shape: "triangle", geometry: {x: 0, y: 0, width: 10, height: -5}},
            {shape: "line", geometry: rectangle.geometry},
            {shape: "arrow", geometry: {x1: 0, y1: 0, x2: 0, y2: 0}},
            {shape: "polygon", geometry: {points: [{x: 0, y: 0}, {x: 20, y: 10}]}},
            {shape: "polygon", geometry: {points: [{x: 5, y: 5}, {x: 5, y: 5}, {x: 5, y: 5}]}},
            {shape: "polyline", geometry: {points: [{x: 0, y: 0}]}},
            {shape: "polyline", geometry: {points: [{x: 5, y: 5}, {x: 5, y: 5}]}},
            {shape: "circle", geometry: {cx: 0, cy: 0, radius: 0}},
            {shape: "circle", geometry: {cx: 0, cy: 0, radius: -10}},
            {shape: "arc", geometry: {cx: 0, cy: 0, radius: 40, startAngle: 0, spanAngle: 0}},
            {shape: "arc", geometry: {cx: 0, cy: 0, radius: 40, startAngle: 0, spanAngle: 400}},
            {shape: "arc", geometry: {cx: 0, cy: 0, radius: 40}},
            Object.assign({}, rectangle, {geometry: Object.assign({x1: 3}, rectangle.geometry)}),
            Object.assign({}, rectangle, {style: {thickness: 0}}),
            Object.assign({}, rectangle, {style: {outline: {rgb: "red", opacity: 1}}}),
            Object.assign({}, rectangle, {style: {fill: {rgb: "#F2AA37", opacity: 1.1}}}),
            Object.assign({}, rectangle, {style: {fill: {rgb: "#80F2AA37", opacity: 0.5}}})
        ];
        for (const parameters of invalidShapes) {
            const result = await api.addShape(Object.assign({}, target, parameters));
            assert(!result.ok && result.error.code === "INVALID_ARGUMENT", "Malformed shape parameters were accepted: " + JSON.stringify(result));
        }
        for (const noFill of [
            {shape: "line", geometry: {x1: 0, y1: 0, x2: 100, y2: 0}},
            {shape: "polyline", geometry: {points: [{x: 0, y: 0}, {x: 40, y: 20}]}},
            {shape: "arc", geometry: {cx: 0, cy: 0, radius: 30, startAngle: 0, spanAngle: 90}}
        ]) {
            const unsupported = await api.addShape(Object.assign({}, target, noFill, {style: {fill: {rgb: "#000000", opacity: 1}}}));
            assert(!unsupported.ok && unsupported.error.code === "UNSUPPORTED", noFill.shape + " fill must fail explicitly.");
        }
        assert(JSON.stringify(await objects()) === beforeShapes && contentEvents("objectCreated", start).length === 0, "A failed insertion changed page content.");

        const shapeFixtures = [
            {kind: "rect", fill: true, geometry: rectangle.geometry},
            {kind: "ellipse", fill: true, geometry: rectangle.geometry},
            {kind: "triangle", fill: true, geometry: {x: -20.5, y: -50.25, width: 92, height: 64}},
            {kind: "line", fill: false, geometry: {x1: -12.375, y1: -60.125, x2: 83.875, y2: -60.125}},
            {kind: "arrow", fill: false, geometry: {x1: -12.375, y1: -60.125, x2: 83.875, y2: -0.625}},
            {kind: "polygon", fill: true, geometry: {points: [{x: 0, y: -40}, {x: 45.5, y: -8.25}, {x: 28, y: 36}, {x: -28, y: 36}, {x: -45.5, y: -8.25}]}},
            {kind: "polyline", fill: false, geometry: {points: [{x: -50, y: 10}, {x: -10, y: -30}, {x: 30, y: 20}, {x: 70, y: -15}]}},
            {kind: "circle", fill: true, geometry: {cx: 18.25, cy: -14.5, radius: 38.5}},
            {kind: "arc", fill: false, geometry: {cx: -24.5, cy: 12.25, radius: 44, startAngle: 30, spanAngle: 225}}
        ];
        const createdByKind = {};
        for (const spec of shapeFixtures) {
            const kind = spec.kind;
            const geometry = spec.geometry;
            const style = {outline: {rgb: "#2356A0", opacity: 0.37193}, thickness: 3.375};
            if (spec.fill) style.fill = {rgb: "#F2AA37", opacity: 0.61427};
            start = events.length;
            const result = await api.addShape(Object.assign({}, target, {shape: kind, geometry: geometry, style: style}));
            assert(result.ok, "Cannot add " + kind + ": " + JSON.stringify(result));
            const shape = result.data.object;
            createdByKind[kind] = shape;
            const readShape = async function () { return (await success(api.getObject(Object.assign({objectId: shape.objectId}, target)))).object; };
            assert(shape.type === "shape" && shape.shape === kind && shape.geometry.coordinateSpace === "local", "Shape readback is incomplete.");
            assert(Object.keys(geometry).every(function (key) { return JSON.stringify(shape.geometry[key]) === JSON.stringify(geometry[key]); }), "Shape geometry changed during insertion for " + kind + ".");
            assert(Math.abs(shape.style.outline.opacity - style.outline.opacity) < 0.00002 && shape.style.thickness === style.thickness, "Shape styling was not applied.");
            assert(spec.fill ? Boolean(shape.style.fill) : !("fill" in shape.style), "Shape fill presence mismatch for " + kind + ".");
            assert(JSON.stringify(await readShape()) === JSON.stringify(shape), "Insertion and readback disagree.");
            const created = contentEvents("objectCreated", start);
            assert(created.length === 1 && created[0].origin === "api" && created[0].requestId === result.requestId && created[0].data.object.objectId === shape.objectId, "Shape insertion lost its request provenance.");
            await interaction("undo");
            const missing = await api.getObject(Object.assign({objectId: shape.objectId}, target));
            assert(!missing.ok && missing.error.code === "NOT_FOUND", "Native undo did not remove the shape.");
            await interaction("redo");
            assert(JSON.stringify(await readShape()) === JSON.stringify(shape), "Native redo changed the shape or its identity.");

            for (const action of ["select", "move", "resize", "rotate"]) {
                start = events.length;
                const applied = await new Promise(function (resolve) { fixture.runShapeInteraction(shape.objectId, action, resolve); });
                assert(applied, "Cannot " + action + " the native " + kind + " shape.");
                if (action === "select") {
                    const edited = await readShape();
                    assert(edited.selected && contentEvents("selectionChanged", start).length === 1 && contentEvents("objectChanged", start).length === 0, "Shape selection was confused with editing.");
                    const selection = (await success(api.getState())).selection;
                    assert(JSON.stringify(selection) === JSON.stringify([shape.objectId]), "getState does not report the native selection: " + JSON.stringify(selection));
                } else {
                    // The manipulation stays open like a drag: its start is reported before the board accepts requests again.
                    const busy = await api.getObjects(target);
                    assert(!busy.ok && busy.error.code === "BUSY", "Objects were read during a native manipulation.");
                    assert(await new Promise(function (resolve) { fixture.runShapeInteraction(shape.objectId, "release", resolve); }), "Cannot release the native " + action + '.');
                    const edited = await readShape();
                    assert(JSON.stringify(edited.bounds) !== JSON.stringify(shape.bounds), "Native " + action + " did not update the shape bounds.");
                    const changes = contentEvents("objectChanged", start);
                    assert(changes.length === 2 && changes.every(function (change) {
                        return change.origin === "user" && change.requestId === null && change.data.object.objectId === shape.objectId
                            && change.data.interaction === action && JSON.stringify(change.data.changedProperties) === '["bounds","geometry"]';
                    }), "Native shape editing lost its provenance or interaction: " + JSON.stringify(changes));
                    assert(changes[0].data.phase === "start" && JSON.stringify(changes[0].data.object.bounds) === JSON.stringify(shape.bounds)
                        && changes[1].data.phase === "end" && JSON.stringify(changes[1].data.object) === JSON.stringify(edited), "A native " + action + " must report its start, then its end.");
                    await interaction("undo");
                    assert(JSON.stringify((await readShape()).bounds) === JSON.stringify(shape.bounds), "Undo did not restore the shape geometry after " + action + '.');
                    await interaction("redo");
                    assert(JSON.stringify((await readShape()).bounds) === JSON.stringify(edited.bounds), "Redo did not restore the edited shape.");
                    await interaction("undo");
                }
            }
        }

        // Editing the extended shape kinds via updateObject (and rejecting fill on open shapes).
        const editedPolygon = (await success(api.updateObject(Object.assign({}, target, {
            objectId: createdByKind.polygon.objectId,
            changes: {geometry: {points: [{x: 0, y: -50}, {x: 60, y: 20}, {x: -60, y: 20}]}, style: {fill: {rgb: "#44AA66", opacity: 0.8}}}
        })))).object;
        assert(editedPolygon.geometry.points.length === 3 && editedPolygon.style.fill.rgb === "#44AA66", "Polygon updateObject failed.");
        const editedCircle = (await success(api.updateObject(Object.assign({}, target, {
            objectId: createdByKind.circle.objectId,
            changes: {geometry: {cx: 30, radius: 52.5}}
        })))).object;
        assert(editedCircle.geometry.cx === 30 && editedCircle.geometry.cy === -14.5 && editedCircle.geometry.radius === 52.5, "Circle updateObject failed.");
        const editedArc = (await success(api.updateObject(Object.assign({}, target, {
            objectId: createdByKind.arc.objectId,
            changes: {geometry: {startAngle: 45, spanAngle: -180}}
        })))).object;
        assert(editedArc.geometry.startAngle === 45 && editedArc.geometry.spanAngle === -180 && editedArc.geometry.radius === 44, "Arc updateObject failed.");
        await interaction("undo");
        assert((await success(api.getObject(Object.assign({objectId: createdByKind.arc.objectId}, target)))).object.geometry.spanAngle === 225, "Arc updateObject undo failed.");
        await interaction("redo");
        for (const openKind of ["polyline", "arc"]) {
            const badFill = await api.updateObject(Object.assign({}, target, {
                objectId: createdByKind[openKind].objectId,
                changes: {style: {fill: {rgb: "#112233", opacity: 1}}}
            }));
            assert(!badFill.ok && badFill.error.code === "UNSUPPORTED", openKind + " updateObject accepted fill.");
        }

        const defaults = (await success(api.addShape(Object.assign({}, target, rectangle)))).object;
        assert(defaults.style.outline.rgb === "#000000" && defaults.style.outline.opacity === 1 && defaults.style.fill.opacity === 0 && defaults.style.thickness === 2, "Shape defaults are not deterministic.");

        const descriptors = (await success(api.getCapabilities())).objectDescriptors;
        assert(descriptors.shape.operations.includes("lock") && descriptors.shape.operations.includes("unlock")
            && descriptors.shape.operations.includes("background") && descriptors.image.operations.includes("background")
            && descriptors.shape.operations.includes("group") && descriptors.group.operations.includes("ungroup")
            && !descriptors.group.operations.includes("group")
            && !descriptors.text.operations.includes("background")
            && !descriptors.stroke.operations.includes("lock"), "The test host must be offered locking, unlocking, grouping and background editing.");
        const sorted = function (values) { return JSON.stringify(values.slice().sort()); };
        const described = new Set();
        (await objects()).forEach(function (object) {
            const descriptor = descriptors[object.type];
            assert(descriptor && sorted(Object.keys(object)) === sorted(descriptor.readable), "Capabilities do not declare the keys of a " + object.type + " descriptor.");
            const isProtected = object.protection.locked || object.protection.background;
            const editable = isProtected ? [] : object.type === "shape" ? descriptor.editableByShape[object.shape] : descriptor.editable;
            assert(sorted(object.editableProperties) === sorted(editable), "Capabilities do not declare the changes accepted for a " + object.type + '.');
            // Only a locked object offers to be unlocked, and grouped items cannot become the page background or join another group.
            const operations = descriptor.operations.filter(function (operation) {
                return operation !== "unlock"
                    && !((operation === "background" || operation === "group") && object.parentId !== null);
            });
            assert(sorted(object.operations) === sorted(isProtected ? [] : operations), "Capabilities do not declare the operations accepted for a " + object.type + '.');
            described.add(object.type);
        });
        assert(["text", "shape", "stroke", "group"].every(function (type) { return described.has(type); }), "The descriptor check did not cover every edited object type.");

        const ids = function (list) { return list.map(function (object) { return object.objectId; }); };
        const stacked = await objects();
        stacked.forEach(function (object, index) {
            assert(object.zOrder === index && object.role === "content", "Objects must be listed from the bottom of the stacking order with their role: " + JSON.stringify(object));
            const members = stacked.filter(function (candidate) { return candidate.parentId === object.objectId; });
            assert(JSON.stringify(object.childIds) === JSON.stringify(ids(members)), "A group must list its members from bottom to top.");
            assert(object.parentId === null || ids(stacked.slice(0, index)).includes(object.parentId), "A member must be stacked above its group.");
        });
        assert(stacked.some(function (object) { return object.type === "group" && object.childIds.length > 1; }), "The stacking check did not cover a native group.");
        const topShapes = function (list) { return list.filter(function (object) { return object.type === "shape" && object.parentId === null; }); };
        const restack = async function (action) {
            const before = await objects();
            const shapes = topShapes(before);
            assert(shapes.length > 2, "The restacking check needs several shapes.");
            const moved = action === "front" ? shapes[0] : shapes[shapes.length - 1];
            start = events.length;
            assert(await new Promise(function (resolve) { fixture.runObjectInteraction([moved.objectId], action, resolve); }), "Cannot run " + action);
            const after = await objects();
            const order = ids(topShapes(after));
            assert(order.indexOf(moved.objectId) === (action === "front" ? order.length - 1 : 0), "The native " + action + " action did not restack the shape.");
            const others = function (list) { return ids(list).filter(function (id) { return id !== moved.objectId; }); };
            assert(JSON.stringify(others(after)) === JSON.stringify(others(before)), "Restacking one object reordered the others.");
            const changes = contentEvents("objectChanged", start);
            assert(changes.length === 1 && changes[0].origin === "user" && changes[0].data.object.objectId === moved.objectId
                && changes[0].data.interaction === "reorder" && JSON.stringify(changes[0].data.changedProperties) === '["zOrder"]', "Restacking must report the moved object only: " + JSON.stringify(changes));
        };
        await restack("front");
        await restack("back");

        const reorder = function (objectId, zOrder) {
            return api.updateObject(Object.assign({}, target, {objectId: objectId, changes: {zOrder: zOrder}}));
        };
        const topLevel = function (list) { return list.filter(function (object) { return object.parentId === null; }); };
        const beforeApi = await objects();
        const lowest = topShapes(beforeApi)[0];
        assert(lowest.operations.includes("reorder"), "A shape must announce its restacking.");
        start = events.length;
        const raised = (await success(reorder(lowest.objectId, "front"))).object;
        const afterApi = await objects();
        const raisedOrder = ids(topLevel(afterApi));
        assert(raisedOrder[raisedOrder.length - 1] === lowest.objectId && raised.zOrder === afterApi.findIndex(function (object) { return object.objectId === lowest.objectId; }), "The API did not bring the shape to the front.");
        const others = function (list) { return ids(list).filter(function (id) { return id !== lowest.objectId; }); };
        assert(JSON.stringify(others(afterApi)) === JSON.stringify(others(beforeApi)), "Restacking through the API reordered the other objects.");
        const raisedChanges = contentEvents("objectChanged", start);
        assert(raisedChanges.length === 1 && raisedChanges[0].origin === "api" && raisedChanges[0].data.object.objectId === lowest.objectId
            && raisedChanges[0].data.phase === "end" && raisedChanges[0].data.interaction === "reorder", "API restacking must report the moved object only: " + JSON.stringify(raisedChanges));
        assert(contentEvents("selectionChanged", start).length === 0, "API restacking changed the selection.");
        await interaction("undo");
        assert(JSON.stringify(ids(await objects())) === JSON.stringify(ids(beforeApi)), "Undo did not restore the stacking order.");
        await interaction("redo");
        assert(JSON.stringify(ids(await objects())) === JSON.stringify(ids(afterApi)), "Redo did not restack the shape again.");

        const shift = async function (zOrder) {
            const before = topLevel(await objects());
            const from = ids(before).indexOf(lowest.objectId);
            const to = zOrder === "forward" ? from + 1 : from - 1;
            assert(before[to] && before[to].type === "shape", "The restacking check needs a neighbouring shape.");
            start = events.length;
            await success(reorder(lowest.objectId, zOrder));
            const expected = ids(before);
            expected.splice(from, 1);
            expected.splice(to, 0, lowest.objectId);
            assert(JSON.stringify(ids(topLevel(await objects()))) === JSON.stringify(expected), "The API did not move the shape " + zOrder + '.');
            const moved = contentEvents("objectChanged", start).map(function (event) { return event.data.object.objectId; }).sort();
            assert(JSON.stringify(moved) === JSON.stringify([lowest.objectId, before[to].objectId].sort()), "Swapping neighbours must report both objects: " + JSON.stringify(moved));
        };
        await shift("backward");
        await shift("forward");
        const stroke = (await objects()).find(function (object) { return object.type === "stroke"; });
        assert(!stroke.operations.includes("reorder"), "A stroke must not announce restacking.");
        for (const invalid of [reorder(lowest.objectId, "sideways"),
                               api.updateObject(Object.assign({}, target, {objectId: lowest.objectId, changes: {zOrder: "front", geometry: {x: 0}}})),
                               reorder(stroke.objectId, "front")]) {
            const result = await invalid;
            assert(!result.ok && result.error.code === "INVALID_ARGUMENT", "An invalid restacking was accepted: " + JSON.stringify(result));
        }

        const savedOrder = ids(await objects());
        const savedShapes = (await objects()).filter(function (object) { return object.type === "shape"; });
        const savedRichTexts = (await objects()).filter(function (object) { return object.type === "text" && object.runs.length > 1; });
        const savedStrokes = (await objects()).filter(function (object) { return object.type === "stroke"; });
        assert(savedRichTexts.length > 0 && savedStrokes.length >= 4, "Expected rich text and strokes before page reload.");
        await success(api.goToPage({documentId: initial.documentId, pageId: initial.pageId}));
        await success(api.goToPage(target));
        assert(JSON.stringify(ids(await objects())) === JSON.stringify(savedOrder), "Page navigation changed the stacking order.");
        const reopened = (await objects()).filter(function (object) { return object.type === "shape"; });
        assert(reopened.length === savedShapes.length && reopened.every(function (object) {
            const saved = savedShapes.find(function (candidate) { return candidate.objectId === object.objectId; });
            return saved && saved.shape === object.shape && JSON.stringify(saved.bounds) === JSON.stringify(object.bounds) && JSON.stringify(saved.style) === JSON.stringify(object.style);
        }), "Page navigation lost shape content, styles or identities.");
        const reopenedStrokes = (await objects()).filter(function (object) { return object.type === "stroke"; });
        assert(reopenedStrokes.length === savedStrokes.length && reopenedStrokes.every(function (object) {
            const saved = savedStrokes.find(function (candidate) { return candidate.objectId === object.objectId; });
            return saved && saved.tool === object.tool && saved.style.width === object.style.width
                && saved.style.color.rgb === object.style.color.rgb
                && Math.abs(saved.style.color.opacity - object.style.color.opacity) < 0.02
                && Math.abs(saved.bounds.x - object.bounds.x) < 0.05
                && Math.abs(saved.bounds.y - object.bounds.y) < 0.05
                && Math.abs(saved.bounds.width - object.bounds.width) < 0.05
                && Math.abs(saved.bounds.height - object.bounds.height) < 0.05;
        }), "Page navigation lost stroke attributes, bounds or identities.");
        const reopenedRichTexts = (await objects()).filter(function (object) { return object.type === "text" && object.runs.length > 1; });
        assert(reopenedRichTexts.length === savedRichTexts.length && reopenedRichTexts.every(function (object) {
            const saved = savedRichTexts.find(function (candidate) { return candidate.objectId === object.objectId; });
            return saved && saved.text === object.text && saved.style.align === object.style.align
                && saved.runs.length === object.runs.length
                && saved.runs.every(function (run, idx) {
                    const reloadedRun = object.runs[idx];
                    return run.text === reloadedRun.text
                        && run.style.bold === reloadedRun.style.bold
                        && run.style.italic === reloadedRun.style.italic
                        && run.style.underline === reloadedRun.style.underline
                        && run.style.fontFamily === reloadedRun.style.fontFamily
                        && Math.abs(run.style.fontSize - reloadedRun.style.fontSize) < 0.01
                        && run.style.color.rgb === reloadedRun.style.color.rgb;
                });
        }), "Page navigation lost rich text runs or formatting.");

        const state = await success(api.getState());
        assert(events.every(function (event) { return event.sequence <= state.sequence; }), "Object events exceed the snapshot sequence.");
        await success(api.goToPage({documentId: initial.documentId, pageId: initial.pageId}));
        const finalPages = await success(api.getPages({documentId: initial.documentId}));
        await success(api.deletePage(Object.assign({expectedRevision: finalPages.documentRevision, confirmation: "none"}, target)));

        // clearPage and the getObjects filters run on a page of their own: the page above holds native groups.
        const clearPages = await success(api.getPages({documentId: initial.documentId}));
        const clearingPage = await success(api.insertPage({documentId: initial.documentId, index: clearPages.pages.length,
            expectedRevision: clearPages.documentRevision}));
        const clearTarget = {documentId: initial.documentId, pageId: clearingPage.pageId};
        const onClearPage = function (parameters) { return Object.assign({}, clearTarget, parameters); };
        const same = function (first, second) { return JSON.stringify(first) === JSON.stringify(second); };
        const sortedIds = function (list) { return list.slice().sort(); };
        const listed = async function (filters) { return ids((await success(api.getObjects(onClearPage(filters)))).objects); };
        const historyIndex = async function () { return (await success(api.getState())).history.index; };
        const refused = async function (call, code, message) {
            const result = await call;
            assert(!result.ok && result.error.code === code, message + ": " + JSON.stringify(result));
        };
        await success(api.goToPage(clearTarget));
        const kept = (await success(api.addShape(onClearPage(rectangle)))).object;
        const loose = (await success(api.addShape(onClearPage({shape: "rect", geometry: {x: 400, y: 300, width: 80, height: 40}})))).object;
        await interaction("beginPen");
        await interaction("finishPen");
        const seeded = (await success(api.getObjects(clearTarget))).objects;
        const seededIds = ids(seeded);
        const drawnStroke = seeded.find(function (object) { return object.type === "stroke"; });
        const shapeIds = ids(seeded.filter(function (object) { return object.type === "shape"; }));
        assert(seeded.length === 3 && drawnStroke && same(sortedIds(shapeIds), sortedIds([kept.objectId, loose.objectId])),
            "The page for clearPage does not hold two shapes and one stroke.");

        assert(same(await listed({types: ["stroke"]}), [drawnStroke.objectId]), "The type filter did not keep only the stroke.");
        assert(same(await listed({types: ["shape"]}), shapeIds), "The type filter lost shapes or their order.");
        assert(same(await listed({types: ["shape", "stroke"]}), seededIds), "Several types did not keep every object in order.");
        await success(api.setSelection(onClearPage({objectIds: [loose.objectId]})));
        assert(same(await listed({selectedOnly: true}), [loose.objectId]), "The selection filter did not keep only the selected shape.");
        assert(same(await listed({types: ["stroke"], selectedOnly: true}), []), "The getObjects filters do not combine.");
        assert(same(await listed({selectedOnly: false}), seededIds), "selectedOnly: false filtered objects out.");
        await success(api.setSelection(onClearPage({objectIds: []})));
        const looseBox = seeded.find(function (object) { return object.objectId === loose.objectId; }).bounds;
        assert(same(await listed({area: {x: looseBox.x, y: looseBox.y, width: looseBox.width, height: looseBox.height}}), [loose.objectId]),
            "The area filter did not keep only the object inside it.");
        assert(same(await listed({area: {x: looseBox.x + looseBox.width, y: looseBox.y, width: 10, height: looseBox.height}}), [loose.objectId]),
            "The area filter dropped an object touching its edge.");
        assert(same(await listed({area: {x: 100000, y: 100000, width: 1, height: 1}}), []), "A distant area kept objects.");
        await refused(api.getObjects(onClearPage({types: []})), "INVALID_ARGUMENT", "An empty type filter was accepted");
        await refused(api.getObjects(onClearPage({types: ["unknown"]})), "INVALID_ARGUMENT", "An unknown object type was accepted");
        await refused(api.getObjects(onClearPage({area: {x: 0, y: 0, width: 0, height: 10}})), "INVALID_ARGUMENT", "An empty area was accepted");
        await refused(api.getObjects(onClearPage({selectedOnly: "yes"})), "INVALID_ARGUMENT", "A text selection filter was accepted");
        await refused(api.getObject(onClearPage({objectId: loose.objectId, types: ["shape"]})), "INVALID_ARGUMENT", "getObject accepted a filter");

        // Each clear reports its removals and records one history step, or none when nothing is removed.
        const clearScope = async function (scope, expected) {
            const before = await historyIndex();
            start = events.length;
            const cleared = (await success(api.clearPage(onClearPage({scope: scope})))).objectIds;
            const removed = events.slice(start).filter(function (event) {
                return event.pageId === clearingPage.pageId && event.type === "objectRemoved";
            });
            assert(same(sortedIds(cleared), sortedIds(expected)) && removed.every(function (event) { return event.origin === "api"; })
                && same(sortedIds(removed.map(function (event) { return event.data.object.objectId; })), sortedIds(expected)),
                "clearPage removed the wrong objects with scope " + scope + ": " + JSON.stringify(cleared));
            assert(await historyIndex() === before + (expected.length > 0 ? 1 : 0), "clearPage did not record one history step: " + scope);
        };
        await refused(api.clearPage(onClearPage({scope: "everything"})), "INVALID_ARGUMENT", "An unknown clear scope was accepted");
        await success(api.updateObject(onClearPage({objectId: kept.objectId, changes: {locked: true}})));
        await clearScope("objects", [loose.objectId]);
        assert(same(await listed({}), seededIds.filter(function (objectId) { return objectId !== loose.objectId; })),
            "Clearing the objects removed the stroke or the protected shape.");
        await clearScope("annotations", [drawnStroke.objectId]);
        assert(same(await listed({}), [kept.objectId]), "Clearing the annotations removed the protected shape.");
        await clearScope("annotations", []);
        await interaction("undo");
        await interaction("undo");
        assert(same(sortedIds(await listed({})), sortedIds(seededIds)), "Undo did not restore the cleared objects.");
        await clearScope("all", [loose.objectId, drawnStroke.objectId]);
        assert(same(await listed({}), [kept.objectId]), "Clearing the page removed the protected shape.");
        await interaction("undo");
        assert(same(sortedIds(await listed({})), sortedIds(seededIds)), "Undo did not restore the cleared page.");
        await success(api.updateObject(onClearPage({objectId: kept.objectId, changes: {locked: false}})));
        await success(api.goToPage({documentId: initial.documentId, pageId: initial.pageId}));
        await refused(api.clearPage(onClearPage({scope: "all"})), "CONTEXT_CHANGED", "clearPage changed a page that is not shown");
        const clearedPages = await success(api.getPages({documentId: initial.documentId}));
        await success(api.deletePage(Object.assign({expectedRevision: clearedPages.documentRevision, confirmation: "none"}, clearTarget)));
    };
}());
