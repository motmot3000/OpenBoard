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
    function matrixNear(a, b) {
        return a.length === 9 && b.length === 9 && a.every((value, index) => Math.abs(value - b[index]) < 0.001);
    }
    window.runOpenBoardEditChecks = async function (api, fixture, target, strokes, events) {
        const eventLog = events || [];
        const read = async id => (await success(api.getObject(Object.assign({objectId: id}, target)))).object;
        const edit = async (id, changes) => (await success(api.updateObject(Object.assign({objectId: id, changes}, target)))).object;
        const history = async action => assert(await new Promise(resolve => fixture.runContentInteraction(action, resolve)), "Cannot " + action);
        const native = async (ids, action) => assert(await new Promise(resolve => fixture.runObjectInteraction(ids, action, resolve)), "Cannot run " + action);
        const selectionEvents = start => eventLog.slice(start).filter(event => event.pageId === target.pageId && event.type === "selectionChanged");

        const text = (await success(api.addText(Object.assign({}, target, {text: "Hello", geometry: {x: 20.25, y: -140.5, width: 240, height: 100},
            style: {fontFamily: "Sans Serif", fontSize: 20, color: {rgb: "#123456", opacity: 0.6}, align: "justify"}})))).object;
        assert(text.text === "Hello" && text.style.fontSize === 20 && text.style.align === "justify" && text.geometry.width === 240, "Text creation lost its frame or style.");
        await history("undo");
        const missingText = await api.getObject({...target, objectId: text.objectId});
        assert(!missingText.ok && missingText.error.code === "NOT_FOUND", "Undo did not remove the new text.");
        await history("redo");
        const restoredText = await read(text.objectId);
        assert(restoredText.text === text.text && restoredText.style.align === "justify" && near(restoredText.bounds, text.bounds),
            "Redo changed the text, alignment or placement.");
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
        const shapeIndex = (await success(api.getState())).history.index;
        for (const geometry of [
            {sceneTransform: [1e200, 0, 0, 0, 1, 0, 0, 0, 1]},
            {sceneTransform: [1, 1, 0, 1, 1.00000001, 0, 0, 0, 1]},
            {sceneTransform: [1, 0, 0, 0, 1, 0, -1e200, 0, 1]},
            {x: 1e200}
        ]) {
            const rejected = await api.updateObject({...target, objectId: shape.objectId, changes: {geometry}});
            assert(!rejected.ok && rejected.error.code === "INVALID_ARGUMENT", "Unsafe geometry was accepted.");
        }
        assert((await success(api.getState())).history.index === shapeIndex
            && near((await read(shape.objectId)).bounds, shape.bounds), "Rejected geometry changed the scene.");
        const styled = await edit(shape.objectId, {geometry: {width: 170.25}, style: {fill: {rgb: "#347856", opacity: 0.4}, thickness: 5}});
        assert(styled.geometry.width === 170.25 && styled.style.thickness === 5, "Shape update failed.");
        await history("undo");
        assert(near((await read(shape.objectId)).bounds, shape.bounds), "Shape edit undo failed.");
        await history("redo");

        await native(strokes, "group");
        const originalPen = await read(strokes[0]);
        const originalMarker = await read(strokes[1]);
        const pen = await edit(strokes[0], {geometry: {x: originalPen.bounds.x + 45, width: originalPen.bounds.width * 1.4}, style: {color: {rgb: "#673ABC", opacity: 0.7}}});
        assert(Math.abs(pen.bounds.x - originalPen.bounds.x - 45) < 0.01 && pen.style.color.rgb === "#673ABC",
            "Logical stroke edit failed.");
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

        // Selection and all-or-nothing batch edits (updateObjects, removeObjects).
        const batchShape = (await success(api.addShape(Object.assign({}, target, {shape: "rect", geometry: {x: 200, y: -60, width: 80, height: 40}})))).object;
        const batchText = (await success(api.addText(Object.assign({}, target, {text: "Batch one", geometry: {x: 200, y: 20, width: 160, height: 50},
            style: {fontFamily: "Sans Serif", fontSize: 18, color: {rgb: "#112233", opacity: 1}, align: "left"}})))).object;
        const sortedIds = list => JSON.stringify(list.slice().sort());

        let eventStart = eventLog.length;
        const multiSelectRes = await api.setSelection(Object.assign({objectIds: [batchShape.objectId, batchText.objectId]}, target));
        assert(multiSelectRes.ok && sortedIds(multiSelectRes.data.objectIds) === sortedIds([batchShape.objectId, batchText.objectId]),
            "setSelection did not select both objects: " + JSON.stringify(multiSelectRes));
        assert(sortedIds((await success(api.getState())).selection) === sortedIds([batchShape.objectId, batchText.objectId]),
            "getState did not reflect setSelection.");
        const multiSelEvents = selectionEvents(eventStart);
        assert(multiSelEvents.length === 1 && multiSelEvents[0].origin === "api" && multiSelEvents[0].requestId === multiSelectRes.requestId,
            "setSelection must emit one selectionChanged event with origin api: " + JSON.stringify(multiSelEvents));
        eventStart = eventLog.length;
        await success(api.setSelection(Object.assign({objectIds: [batchShape.objectId, batchText.objectId]}, target)));
        assert(selectionEvents(eventStart).length === 0, "Repeating the same selection emitted a spurious selectionChanged event.");

        // Selecting a locked top-level item works; invalid requests leave the previous selection untouched.
        await edit(batchShape.objectId, {locked: true});
        await success(api.setSelection(Object.assign({objectIds: [batchShape.objectId]}, target)));
        assert(sortedIds((await success(api.getState())).selection) === sortedIds([batchShape.objectId]), "Locked top-level object must be selectable.");
        await edit(batchShape.objectId, {locked: false});

        // Grouped strokes cannot be selected separately; selecting their group or a top-level stroke succeeds.
        const strokeGroupId = (await read(strokes[0])).parentId;
        assert(strokeGroupId, "Expected strokes to be inside a native group.");
        const soloStroke = (await success(api.duplicateObject(Object.assign({objectId: strokes[0]}, target)))).object;
        for (const [ids, expectedCode] of [
            [[strokes[0]], "UNSUPPORTED"],
            [strokes, "UNSUPPORTED"],
            [[shape.objectId], "UNSUPPORTED"],
            [[batchShape.objectId, batchShape.objectId], "INVALID_ARGUMENT"],
            [["not-a-uuid"], "INVALID_ARGUMENT"],
            [["00000000-0000-4000-8000-000000000888"], "NOT_FOUND"]
        ]) {
            const rejected = await api.setSelection(Object.assign({objectIds: ids}, target));
            assert(!rejected.ok && rejected.error.code === expectedCode, "Invalid setSelection was not rejected properly: " + JSON.stringify(rejected));
        }
        assert(sortedIds((await success(api.getState())).selection) === sortedIds([batchShape.objectId]), "Failed setSelection altered the active selection.");
        await success(api.setSelection(Object.assign({objectIds: [soloStroke.objectId]}, target)));
        assert(sortedIds((await success(api.getState())).selection) === sortedIds([soloStroke.objectId]), "Top-level stroke must be selectable.");
        await success(api.setSelection(Object.assign({objectIds: [strokeGroupId]}, target)));
        assert(sortedIds((await success(api.getState())).selection) === sortedIds([strokeGroupId, strokes[0], strokes[1]]),
            "Selecting a group must report the group and its members as selected.");
        await success(api.removeObject(Object.assign({objectId: soloStroke.objectId}, target)));
        eventStart = eventLog.length;
        const cleared = await api.setSelection(Object.assign({objectIds: []}, target));
        assert(cleared.ok && cleared.data.objectIds.length === 0 && (await success(api.getState())).selection.length === 0, "Empty setSelection did not clear selection.");
        assert(selectionEvents(eventStart).length === 1 && selectionEvents(eventStart)[0].origin === "api", "Clearing selection must emit selectionChanged with origin api.");

        // updateObjects: all-or-nothing validation before any mutation.
        const beforeFailBatch = {
            shape: await read(batchShape.objectId),
            text: await read(batchText.objectId),
            historyIndex: (await success(api.getState())).history.index
        };
        for (const [updates, expectedCode] of [
            [[], "INVALID_ARGUMENT"],
            [[{objectId: batchShape.objectId, changes: {geometry: {width: 90}}},
              {objectId: batchText.objectId, changes: {geometry: {
                  sceneTransform: [1, 0, 0, 0, 1e200, 0, 0, 0, 1]
              }}}], "INVALID_ARGUMENT"],
            [[{objectId: batchShape.objectId, changes: {geometry: {width: 90}}}, {objectId: batchShape.objectId, changes: {geometry: {width: 100}}}], "INVALID_ARGUMENT"],
            [[{objectId: batchShape.objectId, changes: {geometry: {width: 90}}}, {objectId: batchText.objectId, changes: {style: {fontSize: -5}}}], "INVALID_ARGUMENT"],
            [[{objectId: batchShape.objectId, changes: {geometry: {width: 90}}}, {objectId: "00000000-0000-4000-8000-000000000777", changes: {geometry: {width: 40}}}], "NOT_FOUND"],
            [[{objectId: group.objectId, changes: {locked: true}}, {objectId: shape.objectId, changes: {geometry: {width: 30}}}], "PROTECTED_CONTENT"],
            [[{objectId: group.objectId, changes: {locked: true}}, {objectId: shape.objectId, changes: {locked: true}}], "INVALID_ARGUMENT"]
        ]) {
            const rejected = await api.updateObjects(Object.assign({updates}, target));
            assert(!rejected.ok && rejected.error.code === expectedCode, "Invalid updateObjects was not rejected: " + JSON.stringify(rejected));
        }
        assert(near((await read(batchShape.objectId)).bounds, beforeFailBatch.shape.bounds)
            && (await read(batchText.objectId)).text === beforeFailBatch.text.text
            && (await success(api.getState())).history.index === beforeFailBatch.historyIndex,
            "A rejected updateObjects partially modified objects or undo history.");

        // updateObjects: combined geometry, text+align, stroke and lock in a single undo entry.
        const strokeBefore = await read(strokes[0]);
        const historyBeforeBatch = (await success(api.getState())).history.index;
        const batchUpdated = await success(api.updateObjects(Object.assign({
            updates: [
                {objectId: batchShape.objectId, changes: {geometry: {width: 140}, style: {thickness: 6}}},
                {objectId: batchText.objectId, changes: {text: "Batch two", style: {align: "right"}}},
                {objectId: strokes[0], changes: {style: {color: {rgb: "#228844", opacity: 0.9}}}},
                {objectId: shape.objectId, changes: {locked: true}}
            ]
        }, target)));
        assert(batchUpdated.objects.length === 4
            && batchUpdated.objects[0].geometry.width === 140 && batchUpdated.objects[0].style.thickness === 6
            && batchUpdated.objects[1].text === "Batch two" && batchUpdated.objects[1].style.align === "right"
            && batchUpdated.objects[2].style.color.rgb === "#228844"
            && batchUpdated.objects[3].protection.locked,
            "updateObjects did not return all updated objects: " + JSON.stringify(batchUpdated));
        assert((await success(api.getState())).history.index === historyBeforeBatch + 1, "updateObjects must record exactly one undo step.");
        // A no-op batch must not add an empty undo step.
        await success(api.updateObjects(Object.assign({updates: [{objectId: shape.objectId, changes: {locked: true}}]}, target)));
        assert((await success(api.getState())).history.index === historyBeforeBatch + 1, "A no-op updateObjects must not push an undo entry.");
        await history("undo");
        assert(near((await read(batchShape.objectId)).bounds, beforeFailBatch.shape.bounds)
            && (await read(batchText.objectId)).text === "Batch one" && (await read(batchText.objectId)).style.align === "left"
            && (await read(strokes[0])).style.color.rgb === strokeBefore.style.color.rgb
            && !(await read(shape.objectId)).protection.locked,
            "Single undo did not revert the entire updateObjects batch.");
        await history("redo");
        assert((await read(batchShape.objectId)).geometry.width === 140
            && (await read(batchText.objectId)).text === "Batch two"
            && (await read(strokes[0])).style.color.rgb === "#228844"
            && (await read(shape.objectId)).protection.locked,
            "Single redo did not reapply the entire updateObjects batch.");
        await history("undo");

        // removeObjects: all-or-nothing validation and single undo step.
        await edit(batchShape.objectId, {locked: true});
        const historyBeforeRemoveFail = (await success(api.getState())).history.index;
        for (const [ids, expectedCode] of [
            [[], "INVALID_ARGUMENT"],
            [[batchText.objectId, batchText.objectId], "INVALID_ARGUMENT"],
            [[batchText.objectId, batchShape.objectId], "PROTECTED_CONTENT"],
            [[batchText.objectId, "00000000-0000-4000-8000-000000000666"], "NOT_FOUND"]
        ]) {
            const rejected = await api.removeObjects(Object.assign({objectIds: ids}, target));
            assert(!rejected.ok && rejected.error.code === expectedCode, "Invalid removeObjects was not rejected: " + JSON.stringify(rejected));
        }
        assert((await read(batchText.objectId)).text === "Batch one"
            && (await success(api.getState())).history.index === historyBeforeRemoveFail,
            "Failed removeObjects removed an object or pushed history.");
        await edit(batchShape.objectId, {locked: false});

        const historyBeforeRemove = (await success(api.getState())).history.index;
        const removedBatch = await success(api.removeObjects(Object.assign({objectIds: [batchShape.objectId, batchText.objectId]}, target)));
        assert(JSON.stringify(removedBatch.objectIds) === JSON.stringify([batchShape.objectId, batchText.objectId]),
            "removeObjects did not report removed objectIds.");
        assert(!(await api.getObject(Object.assign({objectId: batchShape.objectId}, target))).ok
            && !(await api.getObject(Object.assign({objectId: batchText.objectId}, target))).ok,
            "removeObjects left removed objects on the page.");
        assert((await success(api.getState())).history.index === historyBeforeRemove + 1, "removeObjects must record exactly one undo step.");
        await history("undo");
        assert(near((await read(batchShape.objectId)).bounds, beforeFailBatch.shape.bounds)
            && (await read(batchText.objectId)).text === "Batch one",
            "Single undo did not restore all objects removed by removeObjects.");
        await history("redo");
        assert(!(await api.getObject(Object.assign({objectId: batchShape.objectId}, target))).ok
            && !(await api.getObject(Object.assign({objectId: batchText.objectId}, target))).ok,
            "Single redo did not re-remove objects from removeObjects.");

        // Removing a group together with one of its members and a stroke undoes cleanly in one step.
        const historyBeforeGroupRemove = (await success(api.getState())).history.index;
        await success(api.removeObjects(Object.assign({objectIds: [shape.objectId, group.objectId, strokes[0]]}, target)));
        assert(!(await api.getObject(Object.assign({objectId: group.objectId}, target))).ok
            && !(await api.getObject(Object.assign({objectId: shape.objectId}, target))).ok
            && !(await api.getObject(Object.assign({objectId: strokes[0]}, target))).ok,
            "Batch removal of group, member and stroke left an object on the page.");
        assert((await success(api.getState())).history.index === historyBeforeGroupRemove + 1,
            "Batch removal of group, member and stroke must record one undo step.");
        await history("undo");
        const restoredMember = await read(shape.objectId);
        assert(restoredMember.parentId === group.objectId && near(restoredMember.bounds, grouped.bounds)
            && (await read(group.objectId)).childIds.includes(shape.objectId)
            && near((await read(strokes[0])).bounds, strokeBefore.bounds),
            "Undo of group+member+stroke batch removal broke group membership or stroke bounds.");

        // Background editing on existing objects (set, replace, unset, undo/redo, batch conflicts).
        const bgOne = (await success(api.addShape(Object.assign({}, target, {shape: "rect", geometry: {x: -300, y: -200, width: 160, height: 90}})))).object;
        const bgTwo = (await success(api.addShape(Object.assign({}, target, {shape: "ellipse", geometry: {x: -260, y: -170, width: 140, height: 80}})))).object;
        assert(bgOne.operations.includes("background") && !group.operations.includes("background")
            && !restoredMember.operations.includes("background"),
            "Only top-level background-capable objects may offer the background operation.");
        const historyBeforeBg = (await success(api.getState())).history.index;
        const asBgOne = await edit(bgOne.objectId, {background: true});
        assert(asBgOne.role === "background" && asBgOne.protection.background && asBgOne.editableProperties.length === 0
            && JSON.stringify(asBgOne.operations) === JSON.stringify(["background"])
            && near(asBgOne.bounds, bgOne.bounds),
            "Setting an existing shape as background lost bounds or descriptors: " + JSON.stringify(asBgOne));
        assert((await success(api.getState())).history.index === historyBeforeBg + 1, "Setting background must add one undo step.");
        // Repeating background: true is a no-op and does not add history.
        await edit(bgOne.objectId, {background: true});
        assert((await success(api.getState())).history.index === historyBeforeBg + 1, "No-op background edit must not push history.");
        // Reject other edits on the background object, and reject unsupported/invalid background edits.
        const editOnBg = await api.updateObject(Object.assign({objectId: bgOne.objectId, changes: {geometry: {width: 200}}}, target));
        assert(!editOnBg.ok && editOnBg.error.code === "PROTECTED_CONTENT", "Background object must reject geometry edits.");
        for (const [id, changes, expectedCode] of [
            [bgTwo.objectId, {background: true, geometry: {width: 200}}, "INVALID_ARGUMENT"],
            [bgTwo.objectId, {background: "yes"}, "INVALID_ARGUMENT"],
            [restoredMember.objectId, {background: true}, "UNSUPPORTED"],
            [text.objectId, {background: true}, "UNSUPPORTED"],
            [group.objectId, {background: true}, "UNSUPPORTED"],
            [strokes[0], {background: true}, "INVALID_ARGUMENT"]
        ]) {
            const rejected = await api.updateObject(Object.assign({objectId: id, changes}, target));
            assert(!rejected.ok && rejected.error.code === expectedCode, "Invalid background edit was not rejected: " + JSON.stringify(rejected));
        }
        await edit(bgTwo.objectId, {locked: true});
        const lockedBgReq = await api.updateObject(Object.assign({objectId: bgTwo.objectId, changes: {background: true}}, target));
        assert(!lockedBgReq.ok && lockedBgReq.error.code === "PROTECTED_CONTENT", "A locked object must not become the page background.");
        await edit(bgTwo.objectId, {locked: false});
        // Reject conflicting batch background edits.
        const conflictBatch = await api.updateObjects(Object.assign({updates: [
            {objectId: bgOne.objectId, changes: {background: false}},
            {objectId: bgTwo.objectId, changes: {background: true}}
        ]}, target));
        assert(!conflictBatch.ok && conflictBatch.error.code === "INVALID_ARGUMENT", "Conflicting replace+unset background batch was accepted.");
        // Replace bgOne with bgTwo, then undo restores bgOne as background and bgTwo as content.
        const asBgTwo = await edit(bgTwo.objectId, {background: true});
        assert(asBgTwo.role === "background" && !(await api.getObject(Object.assign({objectId: bgOne.objectId}, target))).ok,
            "Replacing the background did not remove the previous background.");
        await history("undo");
        assert((await read(bgOne.objectId)).role === "background" && (await read(bgTwo.objectId)).role === "content"
            && (await read(bgTwo.objectId)).editableProperties.length > 0,
            "Undoing background replacement did not restore the previous background and content item.");
        await history("redo");
        assert((await read(bgTwo.objectId)).role === "background" && !(await api.getObject(Object.assign({objectId: bgOne.objectId}, target))).ok,
            "Redoing background replacement failed.");
        // Unset bgTwo back to content layer, verify undo/redo and editability, then clean up.
        const restoredBgTwo = await edit(bgTwo.objectId, {background: false});
        assert(restoredBgTwo.role === "content" && !restoredBgTwo.protection.background
            && restoredBgTwo.editableProperties.length > 0 && restoredBgTwo.operations.includes("remove")
            && restoredBgTwo.operations.includes("background"),
            "Unsetting background did not restore content role and editability: " + JSON.stringify(restoredBgTwo));
        await history("undo");
        assert((await read(bgTwo.objectId)).role === "background", "Undoing background unset did not restore background state.");
        await history("redo");
        assert((await read(bgTwo.objectId)).role === "content", "Redoing background unset did not restore content state.");
        await success(api.removeObject(Object.assign({objectId: bgTwo.objectId}, target)));

        // Extended-display visibility (hiddenOnDisplay): single, combined with geometry, group propagation, undo/redo.
        const visShape = (await success(api.addShape(Object.assign({}, target, {shape: "rect", geometry: {x: -180, y: 120, width: 90, height: 50}})))).object;
        assert(visShape.hiddenOnDisplay === false && visShape.editableProperties.includes("hiddenOnDisplay")
            && (await read(group.objectId)).editableProperties.includes("hiddenOnDisplay")
            && !(await read(strokes[0])).editableProperties.includes("hiddenOnDisplay"),
            "hiddenOnDisplay descriptor or editability mismatch.");
        const historyBeforeVis = (await success(api.getState())).history.index;
        const hiddenShape = await edit(visShape.objectId, {hiddenOnDisplay: true});
        assert(hiddenShape.hiddenOnDisplay === true, "Setting hiddenOnDisplay: true on shape failed.");
        assert((await success(api.getState())).history.index === historyBeforeVis + 1, "Setting hiddenOnDisplay must push one undo entry.");
        // Selecting/deselecting must keep hiddenOnDisplay true, and repeating it is a no-op.
        await success(api.setSelection(Object.assign({objectIds: [visShape.objectId]}, target)));
        await success(api.setSelection(Object.assign({objectIds: []}, target)));
        assert((await read(visShape.objectId)).hiddenOnDisplay === true, "Selecting/deselecting cleared hiddenOnDisplay.");
        await edit(visShape.objectId, {hiddenOnDisplay: true});
        assert((await success(api.getState())).history.index === historyBeforeVis + 1, "No-op hiddenOnDisplay pushed an undo entry.");
        await history("undo");
        assert((await read(visShape.objectId)).hiddenOnDisplay === false, "Undo did not restore hiddenOnDisplay.");
        await history("redo");
        assert((await read(visShape.objectId)).hiddenOnDisplay === true, "Redo did not reapply hiddenOnDisplay.");
        await edit(visShape.objectId, {hiddenOnDisplay: false});
        assert((await read(visShape.objectId)).hiddenOnDisplay === false, "Setting hiddenOnDisplay: false did not show shape on display.");
        // Combining hiddenOnDisplay with geometry on a shape undoes both together.
        const movedHidden = await edit(visShape.objectId, {geometry: {x: -120}, hiddenOnDisplay: true});
        assert(movedHidden.hiddenOnDisplay === true && Math.abs(movedHidden.geometry.x - (-120)) < 0.01, "Combined geometry + hiddenOnDisplay edit failed.");
        await history("undo");
        const undoneVis = await read(visShape.objectId);
        assert(undoneVis.hiddenOnDisplay === false && Math.abs(undoneVis.geometry.x - (-180)) < 0.01, "Undo of combined geometry + hiddenOnDisplay failed.");
        // Hiding a group also hides its members (text and shape) and undoes cleanly.
        const hiddenGroup = await edit(group.objectId, {hiddenOnDisplay: true});
        assert(hiddenGroup.hiddenOnDisplay === true && (await read(shape.objectId)).hiddenOnDisplay === true
            && (await read(text.objectId)).hiddenOnDisplay === true,
            "Hiding a group did not propagate hiddenOnDisplay to its members.");
        await history("undo");
        assert((await read(group.objectId)).hiddenOnDisplay === false && (await read(shape.objectId)).hiddenOnDisplay === false
            && (await read(text.objectId)).hiddenOnDisplay === false,
            "Undoing group hiddenOnDisplay did not restore group and members.");
        // Reject invalid type, stroke, and locked item.
        const badVis = await api.updateObject(Object.assign({objectId: visShape.objectId, changes: {hiddenOnDisplay: "yes"}}, target));
        assert(!badVis.ok && badVis.error.code === "INVALID_ARGUMENT", "Non-boolean hiddenOnDisplay was accepted.");
        const strokeVis = await api.updateObject(Object.assign({objectId: strokes[0], changes: {hiddenOnDisplay: true}}, target));
        assert(!strokeVis.ok && strokeVis.error.code === "INVALID_ARGUMENT", "Stroke accepted hiddenOnDisplay.");
        await edit(visShape.objectId, {locked: true});
        const lockedVis = await api.updateObject(Object.assign({objectId: visShape.objectId, changes: {hiddenOnDisplay: true}}, target));
        assert(!lockedVis.ok && lockedVis.error.code === "PROTECTED_CONTENT", "Locked object accepted hiddenOnDisplay.");
        await edit(visShape.objectId, {locked: false});
        await success(api.removeObject(Object.assign({objectId: visShape.objectId}, target)));

        // Duplicating objects with an explicit scene-coordinate offset.
        const offset = {x: 42.5, y: -18.25};
        for (const id of [text.objectId, shape.objectId, strokes[0]]) {
            const original = await read(id);
            const shifted = (await success(api.duplicateObject(Object.assign({objectId: id, offset}, target)))).object;
            const expectedBounds = {
                x: original.bounds.x + offset.x,
                y: original.bounds.y + offset.y,
                width: original.bounds.width,
                height: original.bounds.height
            };
            assert(shifted.objectId !== id && near(shifted.bounds, expectedBounds),
                "duplicateObject with offset did not shift " + original.type + " bounds accurately: " + JSON.stringify({expectedBounds, actual: shifted.bounds}));
            await history("undo");
            assert(!(await api.getObject(Object.assign({objectId: shifted.objectId}, target))).ok,
                "Undo did not remove shifted duplicate.");
            await history("redo");
            assert(near((await read(shifted.objectId)).bounds, expectedBounds),
                "Redo did not restore shifted duplicate at offset bounds.");
            await history("undo");
        }
        for (const badOffset of [{x: 10}, {x: 2000000, y: 0}, {x: "10", y: 0}]) {
            const rejected = await api.duplicateObject(Object.assign({objectId: shape.objectId, offset: badOffset}, target));
            assert(!rejected.ok && rejected.error.code === "INVALID_ARGUMENT",
                "Invalid duplicateObject offset was accepted: " + JSON.stringify(rejected));
        }

        // Batch creation (addObjects): all-or-nothing validation and single undo step.
        const countBeforeAddBatch = (await success(api.getObjects(target))).objects.length;
        const historyBeforeAddBatch = (await success(api.getState())).history.index;
        for (const [objects, expectedCode] of [
            [[], "INVALID_ARGUMENT"],
            [[{type: "shape", shape: "rect", geometry: {x: 0, y: 0, width: 50, height: 30}},
              {type: "text", text: "Bad", geometry: {x: 0, y: 0, width: -10, height: 30}}], "INVALID_ARGUMENT"],
            [[{type: "shape", shape: "rect", geometry: {x: 0, y: 0, width: 50, height: 30}, background: true},
              {type: "shape", shape: "ellipse", geometry: {x: 10, y: 10, width: 40, height: 20}, background: true}], "INVALID_ARGUMENT"]
        ]) {
            const rejected = await api.addObjects(Object.assign({objects}, target));
            assert(!rejected.ok && rejected.error.code === expectedCode, "Invalid addObjects was accepted: " + JSON.stringify(rejected));
        }
        assert((await success(api.getObjects(target))).objects.length === countBeforeAddBatch
            && (await success(api.getState())).history.index === historyBeforeAddBatch,
            "A rejected addObjects modified the scene or undo history.");

        const createdBatch = await success(api.addObjects(Object.assign({
            objects: [
                {type: "shape", shape: "rect", geometry: {x: 240, y: -120, width: 90, height: 45},
                 style: {outline: {rgb: "#224488", opacity: 1}, thickness: 3}},
                {type: "text", text: "Batch created", geometry: {x: 240, y: -60, width: 180, height: 50},
                 style: {fontFamily: "Sans Serif", fontSize: 18, color: {rgb: "#222222", opacity: 1}, align: "center"}}
            ]
        }, target)));
        assert(createdBatch.objects.length === 2 && createdBatch.objects[0].type === "shape"
            && createdBatch.objects[1].type === "text" && createdBatch.objects[1].text === "Batch created"
            && createdBatch.objects[1].style.align === "center",
            "addObjects did not create all objects in order: " + JSON.stringify(createdBatch));
        assert((await success(api.getState())).history.index === historyBeforeAddBatch + 1,
            "addObjects must push exactly one undo entry.");
        await history("undo");
        assert(!(await api.getObject(Object.assign({objectId: createdBatch.objects[0].objectId}, target))).ok
            && !(await api.getObject(Object.assign({objectId: createdBatch.objects[1].objectId}, target))).ok,
            "Single undo did not remove all objects created by addObjects.");
        await history("redo");
        assert((await read(createdBatch.objects[0].objectId)).type === "shape"
            && (await read(createdBatch.objects[1].objectId)).text === "Batch created",
            "Single redo did not restore all objects created by addObjects.");
        await history("undo");

        // Native grouping and ungrouping (groupObjects, ungroupObject) with undo/redo and child identity preservation.
        const gShape = (await success(api.addShape(Object.assign({}, target, {shape: "rect", geometry: {x: -360, y: 180, width: 90, height: 50}})))).object;
        const gText = (await success(api.addText(Object.assign({}, target, {text: "Group member", geometry: {x: -240, y: 180, width: 140, height: 45},
            style: {fontFamily: "Sans Serif", fontSize: 16, color: {rgb: "#223344", opacity: 1}, align: "left"}})))).object;
        const gStroke = (await success(api.duplicateObject(Object.assign({objectId: strokes[0], offset: {x: 80, y: 120}}, target)))).object;
        assert(gShape.operations.includes("group") && gText.operations.includes("group") && gStroke.operations.includes("group")
            && !group.operations.includes("group") && group.operations.includes("ungroup")
            && !(await read(shape.objectId)).operations.includes("group"),
            "group/ungroup operations mismatch on groupable and grouped objects.");

        const historyBeforeGroupErrors = (await success(api.getState())).history.index;
        for (const [ids, expectedCode] of [
            [[gShape.objectId], "INVALID_ARGUMENT"],
            [[gShape.objectId, gShape.objectId], "INVALID_ARGUMENT"],
            [["not-a-uuid", gShape.objectId], "INVALID_ARGUMENT"],
            [[gShape.objectId, "00000000-0000-4000-8000-000000000555"], "NOT_FOUND"],
            [[shape.objectId, gShape.objectId], "UNSUPPORTED"],
            [[group.objectId, gShape.objectId], "UNSUPPORTED"],
            [[strokes[0], gShape.objectId], "UNSUPPORTED"]
        ]) {
            const rejected = await api.groupObjects(Object.assign({objectIds: ids}, target));
            assert(!rejected.ok && rejected.error.code === expectedCode, "Invalid groupObjects was accepted: " + JSON.stringify(rejected));
        }
        await edit(gShape.objectId, {locked: true});
        const lockedGroupReq = await api.groupObjects(Object.assign({objectIds: [gShape.objectId, gText.objectId]}, target));
        assert(!lockedGroupReq.ok && lockedGroupReq.error.code === "PROTECTED_CONTENT", "Locked object was accepted by groupObjects.");
        await edit(gShape.objectId, {locked: false});
        await history("undo");
        await history("undo");
        assert((await success(api.getState())).history.index === historyBeforeGroupErrors, "Rejected groupObjects altered history.");

        eventStart = eventLog.length;
        const historyBeforeGroup = (await success(api.getState())).history.index;
        const groupedRes = await api.groupObjects(Object.assign({objectIds: [gStroke.objectId, gShape.objectId, gText.objectId]}, target));
        assert(groupedRes.ok, "groupObjects failed: " + JSON.stringify(groupedRes));
        const apiGroup = groupedRes.data.object;
        assert(apiGroup.type === "group" && apiGroup.operations.includes("ungroup") && !apiGroup.operations.includes("group")
            && sortedIds(apiGroup.childIds) === sortedIds([gShape.objectId, gText.objectId, gStroke.objectId]),
            "groupObjects descriptor mismatch: " + JSON.stringify(apiGroup));
        for (const childId of [gShape.objectId, gText.objectId, gStroke.objectId]) {
            const child = await read(childId);
            assert(child.parentId === apiGroup.objectId && !child.operations.includes("group"),
                "Grouped child did not keep its identity or parentId: " + JSON.stringify(child));
        }
        const groupCreatedEvents = eventLog.slice(eventStart).filter(event => event.pageId === target.pageId
            && event.type === "objectCreated" && event.data.object.objectId === apiGroup.objectId);
        assert(groupCreatedEvents.length === 1 && groupCreatedEvents[0].origin === "api" && groupCreatedEvents[0].requestId === groupedRes.requestId,
            "groupObjects must emit objectCreated with origin api.");
        assert((await success(api.getState())).history.index === historyBeforeGroup + 1, "groupObjects must push one undo step.");

        await history("undo");
        assert(!(await api.getObject(Object.assign({objectId: apiGroup.objectId}, target))).ok
            && (await read(gShape.objectId)).parentId === null && (await read(gShape.objectId)).operations.includes("group")
            && near((await read(gShape.objectId)).bounds, gShape.bounds)
            && near((await read(gText.objectId)).bounds, gText.bounds)
            && near((await read(gStroke.objectId)).bounds, gStroke.bounds),
            "Undoing groupObjects did not restore top-level children and bounds.");
        await history("redo");
        assert((await read(apiGroup.objectId)).childIds.length === 3
            && (await read(gShape.objectId)).parentId === apiGroup.objectId
            && (await read(gStroke.objectId)).parentId === apiGroup.objectId,
            "Redoing groupObjects did not restore the group.");

        const transformedGroup = await edit(apiGroup.objectId, {
            geometry: {sceneTransform: [0, 1.25, 0, -1.5, 0, 0, 80, -30, 1]}
        });
        assert(matrixNear(transformedGroup.geometry.sceneTransform, [0, 1.25, 0, -1.5, 0, 0, 80, -30, 1]),
            "The group rotation and scale were not applied.");
        const groupedTextTransform = (await read(gText.objectId)).geometry.sceneTransform.slice();
        groupedTextTransform[6] += 17;
        groupedTextTransform[7] -= 11;
        const transformedText = await edit(gText.objectId, {geometry: {sceneTransform: groupedTextTransform}});
        assert(matrixNear(transformedText.geometry.sceneTransform, groupedTextTransform),
            "A child scene transform was composed with its transformed parent in the wrong order.");
        const groupedStroke = await read(gStroke.objectId);
        const transformedStroke = await edit(gStroke.objectId, {
            geometry: {x: groupedStroke.bounds.x + 23, y: groupedStroke.bounds.y - 9,
                       width: groupedStroke.bounds.width * 1.3, height: groupedStroke.bounds.height * 0.8}
        });
        assert(Math.abs(transformedStroke.bounds.x - groupedStroke.bounds.x - 23) < 0.01
            && Math.abs(transformedStroke.bounds.y - groupedStroke.bounds.y + 9) < 0.01
            && Math.abs(transformedStroke.bounds.width - groupedStroke.bounds.width * 1.3) < 0.01
            && Math.abs(transformedStroke.bounds.height - groupedStroke.bounds.height * 0.8) < 0.01,
            "A stroke was transformed in the wrong order relative to its parent.");

        // Move the API-created group, verify ungroupObject preserves transformed bounds and child identities.
        await edit(apiGroup.objectId, {geometry: {x: apiGroup.geometry.x + 35, y: apiGroup.geometry.y - 20}});
        const movedChildBounds = {
            shape: (await read(gShape.objectId)).bounds,
            text: (await read(gText.objectId)).bounds,
            stroke: (await read(gStroke.objectId)).bounds
        };
        const expectedChildOrder = (await read(apiGroup.objectId)).childIds;

        for (const [id, expectedCode] of [
            ["not-a-uuid", "INVALID_ARGUMENT"],
            ["00000000-0000-4000-8000-000000000444", "NOT_FOUND"],
            [gShape.objectId, "UNSUPPORTED"]
        ]) {
            const rejected = await api.ungroupObject(Object.assign({objectId: id}, target));
            assert(!rejected.ok && rejected.error.code === expectedCode, "Invalid ungroupObject was accepted: " + JSON.stringify(rejected));
        }
        await edit(apiGroup.objectId, {locked: true});
        const lockedUngroup = await api.ungroupObject(Object.assign({objectId: apiGroup.objectId}, target));
        assert(!lockedUngroup.ok && lockedUngroup.error.code === "PROTECTED_CONTENT", "Locked group was ungrouped.");
        await edit(apiGroup.objectId, {locked: false});

        eventStart = eventLog.length;
        const historyBeforeUngroup = (await success(api.getState())).history.index;
        const ungroupedRes = await api.ungroupObject(Object.assign({objectId: apiGroup.objectId}, target));
        assert(ungroupedRes.ok, "ungroupObject failed: " + JSON.stringify(ungroupedRes));
        assert(JSON.stringify(ungroupedRes.data.objectIds) === JSON.stringify(expectedChildOrder)
            && ungroupedRes.data.objects.length === 3
            && !(await api.getObject(Object.assign({objectId: apiGroup.objectId}, target))).ok,
            "ungroupObject did not release children in order or remove group: " + JSON.stringify(ungroupedRes));
        assert((await read(gShape.objectId)).parentId === null && (await read(gShape.objectId)).operations.includes("group")
            && near((await read(gShape.objectId)).bounds, movedChildBounds.shape)
            && near((await read(gText.objectId)).bounds, movedChildBounds.text)
            && near((await read(gStroke.objectId)).bounds, movedChildBounds.stroke),
            "ungroupObject lost child identities or transformed scene bounds.");
        const groupRemovedEvents = eventLog.slice(eventStart).filter(event => event.pageId === target.pageId
            && event.type === "objectRemoved" && event.data.objectId === apiGroup.objectId);
        assert(groupRemovedEvents.length === 1 && groupRemovedEvents[0].origin === "api" && groupRemovedEvents[0].requestId === ungroupedRes.requestId,
            "ungroupObject must emit objectRemoved with origin api.");
        assert((await success(api.getState())).history.index === historyBeforeUngroup + 1, "ungroupObject must push one undo step.");

        await history("undo");
        assert(sortedIds((await read(apiGroup.objectId)).childIds) === sortedIds([gShape.objectId, gText.objectId, gStroke.objectId])
            && (await read(gShape.objectId)).parentId === apiGroup.objectId
            && near((await read(gShape.objectId)).bounds, movedChildBounds.shape),
            "Undoing ungroupObject did not restore the group and member bounds.");
        await history("redo");
        assert(!(await api.getObject(Object.assign({objectId: apiGroup.objectId}, target))).ok
            && (await read(gShape.objectId)).parentId === null
            && near((await read(gShape.objectId)).bounds, movedChildBounds.shape),
            "Redoing ungroupObject did not dissolve the group again.");
        // Undo once more so apiGroup remains grouped for the page reload persistence check in object-checks.js.
        await history("undo");

        // Rich text runs: creation, literal HTML safety, partial style updates, updateObject({runs}), undo/redo, addObjects.
        const richText = (await success(api.addText(Object.assign({}, target, {
            geometry: {x: 120, y: 180, width: 320, height: 110},
            style: {fontFamily: "Sans Serif", fontSize: 18, color: {rgb: "#112233", opacity: 1}, align: "center"},
            runs: [
                {text: "Bold ", style: {bold: true, color: {rgb: "#CC2200", opacity: 1}}},
                {text: "italic ", style: {italic: true, underline: true, fontSize: 22}},
                {text: "<b>not html</b>\nLine 2", style: {color: {rgb: "#0055AA", opacity: 1}}}
            ]
        })))).object;
        assert(richText.text === "Bold italic <b>not html</b>\nLine 2"
            && richText.runs.length === 3
            && richText.runs.map(run => run.text).join("") === richText.text
            && richText.runs[0].style.bold === true && richText.runs[0].style.italic === false
            && richText.runs[0].style.color.rgb === "#CC2200" && richText.runs[0].style.fontSize === 18
            && richText.runs[1].style.italic === true && richText.runs[1].style.underline === true
            && richText.runs[1].style.fontSize === 22 && richText.runs[1].style.color.rgb === "#112233"
            && richText.runs[2].text === "<b>not html</b>\nLine 2" && richText.runs[2].style.color.rgb === "#0055AA"
            && richText.style.bold === true && richText.style.underline === false && richText.style.align === "center",
            "Rich text runs creation or readback mismatch: " + JSON.stringify(richText));

        // Partial style update (underline: true) preserves distinct per-run bold/italic/color formatting.
        const underlinedRich = await edit(richText.objectId, {style: {underline: true}});
        assert(underlinedRich.runs.length === 3
            && underlinedRich.runs.every(run => run.style.underline === true)
            && underlinedRich.runs[0].style.bold === true && underlinedRich.runs[0].style.color.rgb === "#CC2200"
            && underlinedRich.runs[1].style.italic === true && underlinedRich.runs[1].style.fontSize === 22
            && underlinedRich.runs[2].style.color.rgb === "#0055AA",
            "Partial underline style update clobbered per-run formatting: " + JSON.stringify(underlinedRich));
        await history("undo");
        assert((await read(richText.objectId)).runs[0].style.underline === false
            && (await read(richText.objectId)).runs[1].style.underline === true,
            "Undoing underline update did not restore per-run underline state.");

        // Updating runs via updateObject integrates with native undo/redo.
        const updatedRich = await edit(richText.objectId, {
            runs: [
                {text: "Title: ", style: {bold: true, underline: true, fontSize: 24, color: {rgb: "#334455", opacity: 1}}},
                {text: "Body", style: {italic: true, fontSize: 16, color: {rgb: "#667788", opacity: 1}}}
            ],
            style: {align: "right"}
        });
        assert(updatedRich.text === "Title: Body" && updatedRich.runs.length === 2
            && updatedRich.runs[0].style.bold && updatedRich.runs[0].style.underline
            && updatedRich.runs[0].style.fontSize === 24 && updatedRich.runs[0].style.color.rgb === "#334455"
            && updatedRich.runs[1].style.italic && !updatedRich.runs[1].style.underline
            && updatedRich.runs[1].style.fontSize === 16 && updatedRich.runs[1].style.color.rgb === "#667788"
            && updatedRich.style.align === "right",
            "Updating text runs failed: " + JSON.stringify(updatedRich));
        await history("undo");
        const revertedRich = await read(richText.objectId);
        assert(revertedRich.text === "Bold italic <b>not html</b>\nLine 2" && revertedRich.runs.length === 3
            && revertedRich.style.align === "center" && revertedRich.runs[0].style.color.rgb === "#CC2200",
            "Undoing updateObject({runs}) did not restore original runs: " + JSON.stringify(revertedRich));
        await history("redo");
        assert((await read(richText.objectId)).text === "Title: Body" && (await read(richText.objectId)).runs.length === 2,
            "Redoing updateObject({runs}) failed.");
        // Undo once more so the 3-run rich text (with literal HTML and newline) is verified across page reload in object-checks.js.
        await history("undo");

        // addObjects accepts rich text runs entries too.
        const richBatch = await success(api.addObjects(Object.assign({
            objects: [{
                type: "text",
                geometry: {x: 120, y: 310, width: 220, height: 50},
                runs: [{text: "Batch ", style: {bold: true}}, {text: "rich", style: {underline: true}}]
            }]
        }, target)));
        assert(richBatch.objects.length === 1 && richBatch.objects[0].runs.length === 2
            && richBatch.objects[0].runs[0].style.bold && richBatch.objects[0].runs[1].style.underline,
            "addObjects with rich text runs failed: " + JSON.stringify(richBatch));
        await history("undo");

        // Reject invalid rich text arguments on addText and updateObject.
        for (const badParams of [
            {geometry: {x: 0, y: 0, width: 100, height: 40}},
            {text: "both", runs: [{text: "both"}], geometry: {x: 0, y: 0, width: 100, height: 40}},
            {runs: [], geometry: {x: 0, y: 0, width: 100, height: 40}},
            {runs: [{text: "bad", style: {fontSize: -2}}], geometry: {x: 0, y: 0, width: 100, height: 40}},
            {runs: [{text: "bad", style: {color: {rgb: "red", opacity: 1}}}], geometry: {x: 0, y: 0, width: 100, height: 40}}
        ]) {
            const rejected = await api.addText(Object.assign({}, target, badParams));
            assert(!rejected.ok && rejected.error.code === "INVALID_ARGUMENT",
                "Invalid rich addText was accepted: " + JSON.stringify(rejected));
        }
        for (const badChanges of [
            {text: "a", runs: [{text: "a"}]},
            {runs: []},
            {runs: [{text: "bad", style: {fontSize: 0}}]}
        ]) {
            const rejected = await api.updateObject(Object.assign({objectId: richText.objectId, changes: badChanges}, target));
            assert(!rejected.ok && rejected.error.code === "INVALID_ARGUMENT",
                "Invalid rich updateObject was accepted: " + JSON.stringify(rejected));
        }

        // Native freehand strokes via addStroke and addObjects: pen, translucent marker, undo/redo, selection, eraser, reload.
        eventStart = eventLog.length;
        const historyBeforeStroke = (await success(api.getState())).history.index;
        const apiPenRes = await api.addStroke(Object.assign({}, target, {
            tool: "pen",
            color: {rgb: "#224499", opacity: 1},
            width: 5,
            points: [{x: -120, y: 220}, {x: -40, y: 220}, {x: 0, y: 220}, {x: 40, y: 220}, {x: 120, y: 220}]
        }));
        assert(apiPenRes.ok, "addStroke pen failed: " + JSON.stringify(apiPenRes));
        const apiPen = apiPenRes.data.object;
        assert(apiPen.type === "stroke" && apiPen.tool === "pen" && apiPen.style.width === 5
            && apiPen.style.color.rgb === "#224499" && apiPen.operations.includes("group")
            && apiPen.bounds.width >= 240,
            "addStroke pen descriptor mismatch: " + JSON.stringify(apiPen));
        const strokeEvents = eventLog.slice(eventStart).filter(event => event.pageId === target.pageId);
        assert(strokeEvents.some(event => event.type === "objectCreated" && event.origin === "api"
                && event.requestId === apiPenRes.requestId && event.data.object.objectId === apiPen.objectId)
            && strokeEvents.some(event => event.type === "strokeCommitted" && event.origin === "api"
                && event.requestId === apiPenRes.requestId
                && event.data.objects.some(obj => obj.objectId === apiPen.objectId)),
            "addStroke must emit objectCreated and strokeCommitted with origin api: " + JSON.stringify(strokeEvents));
        assert((await success(api.getState())).history.index === historyBeforeStroke + 1, "addStroke must push one undo step.");
        await history("undo");
        assert(!(await api.getObject(Object.assign({objectId: apiPen.objectId}, target))).ok, "Undoing addStroke did not remove stroke.");
        await history("redo");
        assert((await read(apiPen.objectId)).contourRevision === apiPen.contourRevision, "Redoing addStroke changed stroke contour.");

        // Selection and native eraser work identically on API-created strokes.
        await success(api.setSelection(Object.assign({objectIds: [apiPen.objectId]}, target)));
        assert(sortedIds((await success(api.getState())).selection) === sortedIds([apiPen.objectId]),
            "API stroke must be selectable via setSelection.");
        await success(api.setSelection(Object.assign({objectIds: []}, target)));
        await history("erase");
        const erasedApiPen = await read(apiPen.objectId);
        assert(erasedApiPen.contourRevision !== apiPen.contourRevision,
            "Native eraser did not modify the API-created stroke.");
        await history("undo");
        assert((await read(apiPen.objectId)).contourRevision === apiPen.contourRevision,
            "Undoing native erase did not restore the API-created stroke contour.");

        // Translucent marker stroke with > 20 points and a sharp corner, plus 2-point segment and collapsed dot.
        const markerPoints = [];
        for (let idx = 0; idx < 26; ++idx) {
            markerPoints.push({x: -160 + idx * 12, y: idx < 13 ? 280 + idx * 2 : 306 - (idx - 13) * 8});
        }
        const apiMarker = (await success(api.addStroke(Object.assign({}, target, {
            tool: "marker",
            color: {rgb: "#FFAA00", opacity: 0.45},
            width: 14,
            points: markerPoints
        })))).object;
        assert(apiMarker.type === "stroke" && apiMarker.tool === "marker" && apiMarker.style.width === 14
            && apiMarker.style.color.rgb === "#FFAA00" && Math.abs(apiMarker.style.color.opacity - 0.45) < 0.02,
            "addStroke marker descriptor mismatch: " + JSON.stringify(apiMarker));

        const defaultAndDotBatch = await success(api.addObjects(Object.assign({
            objects: [
                {type: "stroke", points: [{x: -80, y: 340}, {x: 80, y: 340}]},
                {type: "stroke", points: [{x: 110, y: 340}, {x: 110, y: 340}], width: 8, color: {rgb: "#338833", opacity: 1}}
            ]
        }, target)));
        assert(defaultAndDotBatch.objects.length === 2 && defaultAndDotBatch.objects[0].type === "stroke"
            && defaultAndDotBatch.objects[0].tool === "pen" && defaultAndDotBatch.objects[1].type === "stroke"
            && defaultAndDotBatch.objects[1].bounds.width > 0,
            "addObjects stroke entries failed: " + JSON.stringify(defaultAndDotBatch));
        await history("undo");

        for (const badStroke of [
            {points: [{x: 0, y: 0}]},
            {points: [{x: 0, y: 0}, {x: 2000000, y: 0}]},
            {points: [{x: 0, y: 0}, {x: 10, y: 10}], width: 0},
            {points: [{x: 0, y: 0}, {x: 10, y: 10}], width: 1001},
            {points: [{x: 0, y: 0}, {x: 10, y: 10}], tool: "eraser"},
            {points: [{x: 0, y: 0}, {x: 10, y: 10}], color: {rgb: "blue", opacity: 1}}
        ]) {
            const rejected = await api.addStroke(Object.assign({}, target, badStroke));
            assert(!rejected.ok && rejected.error.code === "INVALID_ARGUMENT",
                "Invalid addStroke was accepted: " + JSON.stringify(rejected));
        }
    };
}());
