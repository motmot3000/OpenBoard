/* Copyright (C) 2026 OpenBoard contributors. GPLv3 with the OpenSSL linking exception. */
(function () {
    "use strict";

    const output = document.getElementById("output");
    const status = document.getElementById("status");
    const command = document.getElementById("command");
    const entries = [];

    function log(value) {
        entries.push(JSON.stringify(value, null, 2));
        if (entries.length > 100) {
            entries.shift();
        }
        output.textContent = entries.join("\n\n");
    }

    function assert(condition, message) {
        if (!condition) {
            throw new Error(message);
        }
    }

    async function pageChecks(api, nativeHost, events) {
        async function successful(promise, description) {
            const result = await promise;
            assert(result.ok, description + ": " + JSON.stringify(result));
            return result.data;
        }
        function fixture(method, value) {
            return new Promise(function (resolve) {
                if (value === undefined) {
                    nativeHost[method](resolve);
                } else {
                    nativeHost[method](value, resolve);
                }
            });
        }
        const initial = await successful(api.getState(), "Read the initial page context");
        const documentId = initial.documentId;
        const before = await successful(api.getPages({documentId: documentId}), "Read the page list");
        assert(before.documentRevision === initial.documentRevision, "Page and state revisions disagree.");
        const originalIds = before.pages.map(function (page) { return page.pageId; });
        const foreign = await api.getPages({documentId: "10000000-0000-0000-0000-000000000001"});
        assert(!foreign.ok && foreign.error.code === "NOT_FOUND", "A foreign document was authorized.");
        const negative = await api.insertPage({documentId: documentId, index: -1, expectedRevision: before.documentRevision});
        assert(!negative.ok && negative.error.code === "OUT_OF_RANGE", "Negative page positions were accepted.");

        const inserted = await successful(api.insertPage({documentId: documentId, index: 0,
            expectedRevision: before.documentRevision}), "Insert before the active page");
        assert(originalIds.indexOf(inserted.pageId) === -1 && inserted.index === 0, "Insertion reused a page identity.");
        const afterInsertion = await successful(api.getState(), "Read state after insertion");
        assert(afterInsertion.pageId === initial.pageId && afterInsertion.pageIndex === initial.pageIndex + 1,
            "Insertion changed the active page instead of preserving its identity.");
        const stale = await api.insertPage({documentId: documentId, index: 0, expectedRevision: before.documentRevision});
        assert(!stale.ok && stale.error.code === "CONTEXT_CHANGED", "A stale structural revision was accepted.");
        const appended = await successful(api.insertPage({documentId: documentId, index: before.pages.length + 1,
            expectedRevision: inserted.documentRevision}), "Append a page");
        const moved = await successful(api.movePage({documentId: documentId, pageId: inserted.pageId,
            toIndex: before.pages.length + 1, expectedRevision: appended.documentRevision}), "Move to the final index");
        const reordered = await successful(api.getPages({documentId: documentId}), "Read the reordered pages");
        assert(reordered.pages[reordered.pages.length - 1].pageId === inserted.pageId,
            "Move did not use the final-index convention.");
        assert(reordered.documentRevision === moved.documentRevision, "Move returned an inconsistent revision.");
        const afterMove = await successful(api.getState(), "Read state after reorder");
        assert(afterMove.pageId === initial.pageId && afterMove.pageIndex === initial.pageIndex,
            "Reordering lost the active page identity.");
        const unchanged = await successful(api.movePage({documentId: documentId, pageId: inserted.pageId,
            toIndex: reordered.pages.length - 1, expectedRevision: moved.documentRevision}), "Move a page to its current index");
        assert(unchanged.documentRevision === moved.documentRevision, "A no-op changed the document revision.");

        const thumbnail = await successful(api.getPageThumbnail({documentId: documentId, pageId: inserted.pageId}), "Read a thumbnail");
        assert(thumbnail.url.indexOf("data:image/png;base64,") === 0, "The thumbnail is not directly usable.");
        await successful(api.goToPage({documentId: documentId, pageId: inserted.pageId}), "Navigate by identity");
        const boundary = await api.nextPage({documentId: documentId, fromPageId: inserted.pageId});
        assert(!boundary.ok && boundary.error.code === "OUT_OF_RANGE", "Navigation wrapped past the last page.");
        const previous = await successful(api.previousPage({documentId: documentId, fromPageId: inserted.pageId}), "Navigate to the previous page");
        assert(previous.pageId === appended.pageId, "Previous page navigation used stale ordering.");
        const obsolete = await api.nextPage({documentId: documentId, fromPageId: inserted.pageId});
        assert(!obsolete.ok && obsolete.error.code === "CONTEXT_CHANGED", "Navigation accepted a source which is no longer active.");
        await successful(api.goToPage({documentId: documentId, pageId: initial.pageId}), "Restore the original page");

        const stored = await fixture("pageStorageState");
        assert(stored.toc.revision === moved.documentRevision, "The revision was not persisted before success.");
        assert(await fixture("setPageStorageBlocked", true), "Could not install the storage failure fixture.");
        try {
            const eventCount = events.filter(function (event) { return event.type === "pagesChanged"; }).length;
            const failedInsert = await api.insertPage({documentId: documentId, index: 0, expectedRevision: moved.documentRevision});
            assert(!failedInsert.ok && failedInsert.error.code === "IO_ERROR", "An uncommitted insertion reported success.");
            const failedMove = await api.movePage({documentId: documentId, pageId: inserted.pageId,
                toIndex: 0, expectedRevision: moved.documentRevision});
            assert(!failedMove.ok && failedMove.error.code === "IO_ERROR", "An uncommitted move reported success.");
            const intact = await successful(api.getPages({documentId: documentId}), "Read pages after failed writes");
            assert(JSON.stringify(intact.pages) === JSON.stringify(reordered.pages) && intact.documentRevision === moved.documentRevision,
                "A failed write changed the in-memory page order or revision.");
            const files = await fixture("pageStorageState");
            assert(JSON.stringify(files.pageFiles) === JSON.stringify(stored.pageFiles), "Failed insertion left an uncommitted page file.");
            assert(events.filter(function (event) { return event.type === "pagesChanged"; }).length === eventCount,
                "An unsuccessful operation published a page mutation.");
        } finally {
            assert(await fixture("setPageStorageBlocked", false), "Could not restore the storage fixture.");
        }
        const recovered = await fixture("pageStorageState");
        assert(recovered.toc.revision === moved.documentRevision, "Recovery changed the persisted revision.");
        assert(events.some(function (event) { return event.type === "pagesChanged" && event.origin === "api" && event.documentId === documentId; }),
            "Page mutation provenance was not observed.");

        await successful(api.goToPage({documentId: documentId, pageId: inserted.pageId}), "Select the page-copy source");
        const objectId = await fixture("seedPageContent");
        assert(objectId, "Could not create native page-copy content.");
        const content = await fixture("pageContent", inserted.pageId);
        const history = (await successful(api.getState(), "Read the source history")).history;
        const copied = await successful(api.copyPage({documentId: documentId, pageId: inserted.pageId,
            toIndex: 0, expectedRevision: recovered.toc.revision}), "Copy before the source page");
        assert(copied.pageId !== inserted.pageId && copied.index === 0 && copied.objectIdMap[objectId] !== objectId,
            "Copying reused a page or object identity.");
        const copiedContent = await fixture("pageContent", copied.pageId);
        const copiedObject = copiedContent.objects.find(function (item) { return item.objectId === copied.objectIdMap[objectId]; });
        const originalObject = content.objects.find(function (item) { return item.objectId === objectId; });
        assert(copiedObject && copiedObject.text === originalObject.text && copiedObject.x === originalObject.x && copiedObject.y === originalObject.y,
            "Copying before the source changed the content or geometry: " + JSON.stringify({source: originalObject, copy: copiedObject, page: copiedContent}));
        const afterCopy = await successful(api.getState(), "Read state after copying");
        assert(afterCopy.pageId === inserted.pageId && JSON.stringify(afterCopy.history) === JSON.stringify(history),
            "Copying changed the active scene or cleared its history.");
        const copyOrder = await successful(api.getPages({documentId: documentId}), "Read the copied page order");
        const appendedCopy = await successful(api.copyPage({documentId: documentId, pageId: inserted.pageId,
            toIndex: copyOrder.pages.length, expectedRevision: copied.documentRevision}), "Append a copied page");
        assert(appendedCopy.index === copyOrder.pages.length && appendedCopy.objectIdMap[objectId] !== copied.objectIdMap[objectId],
            "Appending a copy did not create independent identities.");
        const beforeFailure = await successful(api.getPages({documentId: documentId}), "Read pages before a failed copy");
        const filesBeforeFailure = await fixture("pageStorageState");
        assert(await fixture("setPageStorageBlocked", true), "Could not block the copied-page commit.");
        try {
            const eventCount = events.filter(function (event) { return event.type === "pagesChanged"; }).length;
            const failedCopy = await api.copyPage({documentId: documentId, pageId: inserted.pageId,
                toIndex: 1, expectedRevision: appendedCopy.documentRevision});
            assert(!failedCopy.ok && failedCopy.error.code === "IO_ERROR", "An uncommitted copy reported success.");
            const afterFailure = await successful(api.getPages({documentId: documentId}), "Read pages after a failed copy");
            assert(JSON.stringify(afterFailure) === JSON.stringify(beforeFailure), "A failed copy changed page state or event sequence.");
            const filesAfterFailure = await fixture("pageStorageState");
            assert(JSON.stringify(filesAfterFailure.pageFiles) === JSON.stringify(filesBeforeFailure.pageFiles), "A failed copy left an orphan page.");
            assert(events.filter(function (event) { return event.type === "pagesChanged"; }).length === eventCount,
                "A failed copy published a page mutation.");
        } finally {
            assert(await fixture("setPageStorageBlocked", false), "Could not restore storage after the failed copy.");
        }
        await deletionChecks(api, fixture, events, documentId, initial.pageId, inserted.pageId);
        await successful(api.goToPage({documentId: documentId, pageId: initial.pageId}), "Restore the original page after copies");
    }

    async function deletionChecks(api, fixture, events, documentId, originalPageId, contentPageId) {
        async function successful(promise, description) {
            const result = await promise;
            assert(result.ok, description + ": " + JSON.stringify(result));
            return result.data;
        }
        async function pages() {
            return successful(api.getPages({documentId: documentId}), "Read pages for deletion");
        }
        function pageEventCount() {
            return events.filter(function (event) { return event.type === "pagesChanged"; }).length;
        }
        let current = await pages();
        const baseline = JSON.stringify(current);
        const foreignPageId = "20000000-0000-0000-0000-000000000001";
        for (const invalid of [
            {ids: [], code: "INVALID_ARGUMENT"},
            {ids: [contentPageId, contentPageId], code: "INVALID_ARGUMENT"},
            {ids: [contentPageId, foreignPageId], code: "NOT_FOUND"},
            {ids: [contentPageId, current.pages[0].pageId], code: "PROTECTED_CONTENT"},
            {ids: current.pages.map(function (page) { return page.pageId; }), code: "PROTECTED_CONTENT"}
        ]) {
            const result = await api.deletePages({documentId: documentId, pageIds: invalid.ids,
                expectedRevision: current.documentRevision, confirmation: "none"});
            assert(!result.ok && result.error.code === invalid.code, "Invalid batch deletion: " + JSON.stringify(result));
            assert(JSON.stringify(await pages()) === baseline, "An invalid batch deleted part of its input.");
        }

        assert(await fixture("armPageConfirmation", "cancel"), "Could not arm native cancellation.");
        const cancelled = await api.deletePage({documentId: documentId, pageId: contentPageId,
            expectedRevision: current.documentRevision});
        assert(!cancelled.ok && cancelled.error.code === "CANCELLED", "The default confirmation did not report cancellation.");
        assert(JSON.stringify(await pages()) === baseline, "Cancellation changed the page list.");

        assert(await fixture("armPageConfirmation", "changeRevision"), "Could not arm a concurrent revision change.");
        const obsolete = await api.deletePage({documentId: documentId, pageId: contentPageId,
            expectedRevision: current.documentRevision});
        assert(!obsolete.ok && obsolete.error.code === "CONTEXT_CHANGED", "Deletion ignored a revision change during confirmation.");
        const refreshed = await pages();
        assert(JSON.stringify(refreshed.pages) === JSON.stringify(current.pages) && refreshed.documentRevision !== current.documentRevision,
            "The confirmation revision fixture did not preserve the page identities.");
        current = refreshed;

        const beforeState = await successful(api.getState(), "Read state before failed deletion");
        const beforeContent = await fixture("pageContent", contentPageId);
        const beforeFiles = await fixture("pageStorageState");
        const lastPage = current.pages[current.pages.length - 1].pageId;
        assert(await fixture("setPageStorageBlocked", true), "Could not block the removal commit.");
        try {
            const eventCount = pageEventCount();
            const failed = await api.deletePages({documentId: documentId, pageIds: [contentPageId, lastPage],
                expectedRevision: current.documentRevision, confirmation: "none"});
            assert(!failed.ok && failed.error.code === "IO_ERROR", "An uncommitted deletion reported success: " + JSON.stringify(failed));
            assert(JSON.stringify(await pages()) === JSON.stringify(current), "A failed deletion changed pages, revision or event sequence.");
            const afterState = await successful(api.getState(), "Read state after failed deletion");
            assert(afterState.pageId === beforeState.pageId && JSON.stringify(afterState.history) === JSON.stringify(beforeState.history),
                "Deletion rollback changed the active page or its history.");
            assert(JSON.stringify(await fixture("pageContent", contentPageId)) === JSON.stringify(beforeContent), "Deletion rollback lost native content.");
            const afterFiles = await fixture("pageStorageState");
            assert(JSON.stringify(afterFiles.pageFiles) === JSON.stringify(beforeFiles.pageFiles), "Deletion rollback lost page files.");
            assert(pageEventCount() === eventCount, "A failed deletion published a mutation.");
            await successful(api.goToPage({documentId: documentId, pageId: contentPageId}), "Revisit the rolled-back active page");
            const revisited = await successful(api.getState(), "Read retained active history");
            assert(JSON.stringify(revisited.history) === JSON.stringify(beforeState.history), "Rollback discarded the active native scene instance.");
        } finally {
            assert(await fixture("setPageStorageBlocked", false), "Could not restore storage after failed deletion.");
        }

        // Append independent fixtures so the active page can be removed from a noncontiguous batch.
        const removable = [];
        for (let index = 0; index < 3; ++index) {
            const created = await successful(api.insertPage({documentId: documentId, index: current.pages.length,
                expectedRevision: current.documentRevision}), "Prepare batch deletion pages");
            removable.push(created.pageId);
            current = await pages();
        }
        await successful(api.goToPage({documentId: documentId, pageId: removable[0]}), "Select a page in a deletion batch");
        const eventCount = pageEventCount();
        const removed = await successful(api.deletePages({documentId: documentId, pageIds: [removable[2], removable[0]],
            expectedRevision: current.documentRevision, confirmation: "none"}), "Delete a noncontiguous batch");
        assert(removed.activePage.pageId === removable[1], "Batch deletion did not choose the next surviving page.");
        current = await pages();
        assert(!current.pages.some(function (page) { return page.pageId === removable[0] || page.pageId === removable[2]; }),
            "A successful batch retained a removed page.");
        assert(pageEventCount() === eventCount + 1, "Batch deletion did not publish exactly one page-list change.");
        const preceding = current.pages[current.pages.length - 2].pageId;
        assert(await fixture("armPageConfirmation", "accept"), "Could not arm native acceptance.");
        const lastRemoved = await successful(api.deletePage({documentId: documentId, pageId: removable[1],
            expectedRevision: current.documentRevision}), "Delete the active last page with confirmation");
        assert(lastRemoved.activePage.pageId === preceding, "Deleting the last page did not choose its predecessor.");

        await successful(api.goToPage({documentId: documentId, pageId: originalPageId}), "Select the preserved original page");
        await fixture("seedPageContent");
        const preservedHistory = (await successful(api.getState(), "Read history before inactive deletion")).history;
        current = await pages();
        await successful(api.deletePage({documentId: documentId, pageId: contentPageId,
            expectedRevision: current.documentRevision, confirmation: "none"}), "Delete an inactive page");
        const finalState = await successful(api.getState(), "Read state after inactive deletion");
        assert(finalState.pageId === originalPageId && JSON.stringify(finalState.history) === JSON.stringify(preservedHistory),
            "Deleting an inactive page changed the displayed scene or its history.");
    }

    async function checks(api, nativeHost) {
        const events = [];
        const unsubscribe = api.onEvent(function (event) { events.push(event); });
        try {
            const capabilities = await api.getCapabilities();
            assert(capabilities.ok && capabilities.data.methods.indexOf("getState") !== -1, "Capabilities are unavailable.");
            const initial = await api.getState();
            assert(initial.ok && initial.data.documentId && initial.data.pageId, "The native board has no active context.");
            assert(window.tutorial === undefined, "The tutorial facade must not be exposed before implementation.");

            const invalid = await api.setTool({tool: "not-a-tool"});
            assert(!invalid.ok && invalid.error.code === "INVALID_ARGUMENT", "Invalid tools must fail explicitly.");
            const unknownArgument = await api.getState({unexpected: true});
            assert(!unknownArgument.ok && unknownArgument.error.code === "INVALID_ARGUMENT", "Unknown parameters must be rejected.");

            const changed = await api.setTool({tool: "marker"});
            assert(changed.ok && changed.data.tool === "marker", "The native tool was not changed.");
            const snapshot = await api.getState();
            assert(snapshot.ok && snapshot.data.tool === "marker", "The snapshot does not reflect the native tool.");
            assert(events.some(function (event) { return event.type === "toolChanged" && event.origin === "api" && event.requestId === changed.requestId; }), "API provenance or request correlation was lost.");

            const repeated = await api.setTool({tool: "marker"});
            assert(events.some(function (event) { return event.type === "toolActivated" && event.requestId === repeated.requestId; }), "Repeated activation was not observed.");
            assert(!events.some(function (event) { return event.type === "toolChanged" && event.requestId === repeated.requestId; }), "Repeated activation fabricated a state change.");

            await new Promise(function (resolve) { nativeHost.activatePen(resolve); });
            const userState = await api.getState();
            assert(userState.ok && userState.data.tool === "pen", "The native QAction path did not update the tool.");
            assert(events.some(function (event) { return event.type === "toolChanged" && event.origin === "user" && event.requestId === null; }), "The native QAction path was not observed independently of the API.");
            assert(events.every(function (event, index) { return event.sequence > initial.data.sequence && (index === 0 || event.sequence > events[index - 1].sequence); }), "Event sequences are not strictly increasing.");
            assert(events.every(function (event) { return event.sequence <= userState.data.sequence; }), "The snapshot sequence is behind its native events.");

            assert(window.channel === undefined, "Legacy window.channel global must not be exposed.");
            const settings = await api.getSettings();
            assert(settings.ok && typeof settings.data.language === "string"
                && (settings.data.theme === "light" || settings.data.theme === "dark"),
                "getSettings did not expose language and theme.");
            const request = await api.getRequestStatus({requestId: changed.requestId});
            assert(request.ok && request.data.status === "finished" && request.data.result.ok, "The completed request cannot be inspected.");
            await pageChecks(api, nativeHost, events);
            const identities = await new Promise(function (resolve) { nativeHost.checkItemIdentity(resolve); });
            assert(identities.ok, identities.message || "Native object identity checks failed.");
            const shapes = await new Promise(function (resolve) { nativeHost.checkShapes(resolve); });
            assert(shapes.ok, shapes.message || "Native shape persistence checks failed.");
            await window.runOpenBoardObjectChecks(api, nativeHost, events);
            await window.runOpenBoardIntegrationChecks(api, nativeHost, events);
            unsubscribe();
            unsubscribe();
            const count = events.length;
            await api.setTool({tool: "pen"});
            assert(events.length === count, "Unsubscription is not effective.");
            log({checks: "passed", connectionId: changed.requestId.split(":")[0]});
            nativeHost.report(true, "Transport, shapes, native editing, identities, persistence, failure recovery and lifecycle checks passed.");
        } catch (error) {
            log({checks: "failed", message: error.message});
            nativeHost.report(false, error.message);
        } finally {
            unsubscribe();
        }
    }

    window.openboardReady.then(async function (services) {
        const api = services.openboard;
        const capabilities = await api.getCapabilities();
        assert(capabilities.ok, "Cannot read API capabilities.");
        capabilities.data.methods.forEach(function (name) {
            const option = document.createElement("option");
            option.value = name;
            option.textContent = name;
            command.appendChild(option);
        });
        command.value = "getState";
        command.disabled = false;
        document.getElementById("execute").disabled = false;
        document.getElementById("checks").disabled = false;
        status.textContent = "Connected · API " + capabilities.data.apiVersion;
        api.onEvent(log);
        log(capabilities);

        document.getElementById("command-form").addEventListener("submit", async function (event) {
            event.preventDefault();
            try {
                log(await api[command.value](JSON.parse(document.getElementById("parameters").value)));
            } catch (error) {
                log({error: error.message, code: error.code, requestId: error.requestId});
            }
        });
        document.getElementById("checks").addEventListener("click", function () { checks(api, window.__openboardTestHost); });
        if (window.__openboardTestHost && window.__openboardTestHost.smokeMode) {
            await checks(api, window.__openboardTestHost);
        }
    }).catch(function (error) {
        status.textContent = error.message;
        log({error: error.message, code: error.code});
    });
}());
