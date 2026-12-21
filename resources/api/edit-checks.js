/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

/* Real-controller checks for object edits and native undo, including grouped strokes. */
(function () {
    "use strict";
    function assert(value, message) { if (!value) throw new Error(message); }
    async function success(promise) {
        const result = await promise;
        assert(result.ok, "Edit check failed: " + JSON.stringify(result));
        return result.data;
    }
    function near(a, b) {
        return ["x", "y", "width", "height"].every(key => Math.abs(a[key] - b[key]) < 0.01);
    }
    window.runOpenBoardEditChecks = async function (api, fixture, target, strokes) {
        const read = async id => (await success(api.getObject(Object.assign({objectId: id}, target)))).object;
        const edit = async (id, changes) => (await success(api.updateObject(Object.assign({objectId: id, changes}, target)))).object;
        const history = async action => assert(await new Promise(resolve => fixture.runContentInteraction(action, resolve)), "Cannot " + action);
        const native = async (ids, action) => assert(await new Promise(resolve => fixture.runObjectInteraction(ids, action, resolve)), "Cannot run " + action);

        const text = (await success(api.addText(Object.assign({}, target, {text: "Hello", geometry: {x: 20.25, y: -140.5, width: 240, height: 100},
            style: {fontFamily: "Sans Serif", fontSize: 20, color: {rgb: "#123456", opacity: 0.6}, align: "justify"}})))).object;
        assert(text.text === "Hello" && text.style.fontSize === 20 && text.style.align === "justify" && text.geometry.width === 240, "Text creation lost its frame or style.");
        await native([text.objectId], "type");
        assert((await read(text.objectId)).text === "Hello native", "Native typing failed.");
        const changed = await edit(text.objectId, {text: "API edit", style: {fontSize: 28, bold: true, color: {rgb: "#AA3300", opacity: 0.8}}, geometry: {x: -40, width: 280}});
        assert(changed.text === "API edit" && changed.style.bold && changed.style.fontSize === 28 && changed.style.align === "justify" && changed.geometry.x === -40, "Text editing lost typed properties.");
        await history("undo");
        const typed = await read(text.objectId);
        assert(typed.text === "Hello native" && typed.style.fontSize === 20 && near(typed.bounds, text.bounds), "API text undo did not preserve the earlier native edit.");
        await history("undo");
        assert((await read(text.objectId)).text === "Hello", "Native text undo was broken by API editing.");
        await history("redo");
        await history("redo");
        assert((await read(text.objectId)).text === "API edit", "Text redo failed.");
        const centered = await edit(text.objectId, {style: {align: "center"}});
        assert(centered.style.align === "center" && centered.style.bold && centered.style.fontSize === 28 && centered.text === "API edit", "Changing the alignment lost the text formatting.");
        await history("undo");
        assert((await read(text.objectId)).style.align === "justify", "Undo did not restore the text alignment.");
        await history("redo");
        assert((await read(text.objectId)).style.align === "center", "Redo did not apply the text alignment.");
        const unknownAlignment = await api.updateObject(Object.assign({objectId: text.objectId, changes: {style: {align: "middle"}}}, target));
        assert(!unknownAlignment.ok && unknownAlignment.error.code === "INVALID_ARGUMENT", "An unknown alignment must be rejected.");

        const shape = (await success(api.addShape(Object.assign({}, target, {shape: "rect", geometry: {x: 15, y: 30, width: 120, height: 60}})))).object;
        const styled = await edit(shape.objectId, {geometry: {width: 170.25}, style: {fill: {rgb: "#347856", opacity: 0.4}, thickness: 5}});
        assert(styled.geometry.width === 170.25 && styled.style.thickness === 5, "Shape update failed.");
        await history("undo");
        assert(near((await read(shape.objectId)).bounds, shape.bounds), "Shape edit undo failed.");
        await history("redo");

        await native(strokes, "group");
        const originalPen = await read(strokes[0]);
        const originalMarker = await read(strokes[1]);
        const pen = await edit(strokes[0], {geometry: {x: originalPen.bounds.x + 45, width: originalPen.bounds.width * 1.4}, style: {color: {rgb: "#673ABC", opacity: 0.7}}});
        assert(Math.abs(pen.bounds.x - originalPen.bounds.x - 45) < 0.01 && pen.style.color.rgb === "#673ABC", "Logical stroke edit failed.");
        assert(near((await read(strokes[1])).bounds, originalMarker.bounds), "Editing one grouped stroke changed another.");
        await history("undo");
        assert(near((await read(strokes[0])).bounds, originalPen.bounds), "Grouped stroke edit undo failed.");
        await history("redo");

        for (const id of [text.objectId, shape.objectId, strokes[0]]) {
            const original = await read(id);
            const copy = (await success(api.duplicateObject(Object.assign({objectId: id}, target)))).object;
            assert(copy.objectId !== id && copy.type === original.type && near(copy.bounds, original.bounds), "Duplicate lost native placement or identity.");
            await history("undo");
            assert(!(await api.getObject(Object.assign({objectId: copy.objectId}, target))).ok, "Duplicate undo failed.");
            await history("redo");
            assert(near((await read(copy.objectId)).bounds, copy.bounds), "Duplicate redo changed identity or placement.");
            await success(api.removeObject(Object.assign({objectId: id}, target)));
            assert(!(await api.getObject(Object.assign({objectId: id}, target))).ok, "Removal left the object visible.");
            await history("undo");
            const restored = await read(id);
            assert(near(restored.bounds, original.bounds), "Removal undo lost " + original.type + " placement: " + JSON.stringify({before: original.bounds, after: restored.bounds}));
            await history("redo");
            await history("undo");
        }
        const ungrouped = (await success(api.getObjects(target))).objects.map(object => object.objectId);
        await native([text.objectId, shape.objectId], "group");
        const group = (await success(api.getObjects(target))).objects.find(object => object.type === "group" && !ungrouped.includes(object.objectId));
        assert(group && group.editableProperties.length > 0 && group.operations.includes("remove"), "The native group is missing or not editable.");
        const grouped = await read(shape.objectId);
        await success(api.removeObject(Object.assign({objectId: shape.objectId}, target)));
        await history("undo");
        assert(near((await read(shape.objectId)).bounds, grouped.bounds), "Grouped shape removal undo lost its parent transform.");
        await history("redo");
        await history("undo");
        await native([shape.objectId], "lock");
        const lockedShape = await read(shape.objectId);
        const lockedGroup = await read(group.objectId);
        assert(lockedShape.editableProperties.length === 0 && JSON.stringify(lockedShape.operations) === JSON.stringify(["unlock"]),
            "A locked object must only offer an internal host to unlock it.");
        assert(lockedGroup.editableProperties.length === 0 && lockedGroup.operations.length === 0, "A group with a locked member must not advertise edits.");
        for (const id of [shape.objectId, group.objectId]) {
            for (const method of ["updateObject", "removeObject", "duplicateObject"]) {
                const result = await api[method](Object.assign({objectId: id}, target, method === "updateObject" ? {changes: {geometry: {width: 30}}} : {}));
                assert(!result.ok && result.error.code === "PROTECTED_CONTENT", "Protection was bypassed by " + method);
            }
        }
        await native([shape.objectId], "delete");
        assert(near((await read(shape.objectId)).bounds, grouped.bounds), "Native deletion bypassed protection.");
        await native([shape.objectId], "unlock");

        // The API uses the native lock, which also covers the members of a locked group.
        const apiLocked = await edit(shape.objectId, {locked: true});
        assert(apiLocked.protection.locked && apiLocked.editableProperties.length === 0
            && JSON.stringify(apiLocked.operations) === JSON.stringify(["unlock"]), "The API lock did not protect the object: " + JSON.stringify(apiLocked));
        for (const changes of [{geometry: {width: 30}}, {zOrder: "front"}]) {
            const result = await api.updateObject(Object.assign({objectId: shape.objectId, changes}, target));
            assert(!result.ok && result.error.code === "PROTECTED_CONTENT", "A locked object accepted " + JSON.stringify(changes));
        }
        assert((await edit(shape.objectId, {locked: true})).protection.locked, "Locking a locked object must succeed without change.");
        await history("undo");
        const undone = await read(shape.objectId);
        assert(!undone.protection.locked && undone.operations.includes("lock"), "Undo did not remove the API lock.");
        await history("redo");
        assert((await read(shape.objectId)).protection.locked, "Redo did not restore the API lock.");
        assert(!(await edit(shape.objectId, {locked: false})).protection.locked, "The API did not unlock the object.");
        const lockedByGroup = await edit(group.objectId, {locked: true});
        const member = await read(shape.objectId);
        assert(JSON.stringify(lockedByGroup.operations) === JSON.stringify(["unlock"]) && member.protection.locked && member.operations.length === 0,
            "A group lock must protect its members.");
        const memberUnlock = await api.updateObject(Object.assign({objectId: shape.objectId, changes: {locked: false}}, target));
        assert(!memberUnlock.ok && memberUnlock.error.code === "PROTECTED_CONTENT", "A member was unlocked out of its locked group.");
        assert(!(await edit(group.objectId, {locked: false})).protection.locked && !(await read(shape.objectId)).protection.locked,
            "Unlocking the group did not free its members.");
        for (const [id, changes] of [[shape.objectId, {locked: false, geometry: {width: 30}}], [shape.objectId, {locked: "yes"}], [strokes[0], {locked: true}]]) {
            const result = await api.updateObject(Object.assign({objectId: id, changes}, target));
            assert(!result.ok && result.error.code === "INVALID_ARGUMENT", "An invalid lock change was accepted: " + JSON.stringify(changes));
        }
        const invalid = await api.updateObject(Object.assign({objectId: text.objectId, changes: {style: {fontSize: -4}}}, target));
        assert(!invalid.ok && invalid.error.code === "INVALID_ARGUMENT", "Invalid text style was accepted.");
    };
}());
