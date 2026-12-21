/* Copyright (C) 2015-2026 Département de l'Instruction Publique (DIP-SEM). GPLv3 with the OpenSSL linking exception. */
(function () {
    "use strict";

    assert(window.__openboardPreload === undefined, "Preload global was not cleaned up");
    assert(window.sankore.lang === "fr-CH", "Synchronous sankore.lang mismatch");
    assert(window.sankore.locale() === "fr_CH", "Synchronous sankore.locale mismatch");
    assert(window.sankore.isDarkMode === true, "Synchronous sankore.isDarkMode mismatch");
    assert(window.sankore.preference("saved") === "initial", "Synchronous preference read failed");
    assert(window.sankore.preference("missing", "def") === "def", "Default preference fallback failed");
    assert(window.widget.name === "Html Editor" && window.widget.width === 542, "Widget metadata mismatch");
    assert(typeof window.sankore.showWebPage === "function" && typeof window.sankore.hideWebPage === "function",
        "Web overlay helpers missing for allowWebOverlay=true");

    const eventsSeen = [];
    window.sankore.themeChanged.connect(function (dark) { eventsSeen.push("theme:" + dark); });
    window.sankore.dropDataChanged.connect(function (xml) { eventsSeen.push("drop:" + xml); });
    window.widget.onenter.connect(function () { eventsSeen.push("enter"); });
    window.widget.onleave = function () { eventsSeen.push("leave"); };
    window.widget.onremove.connect(function () { eventsSeen.push("remove"); });

    // Local write before bridge connection must not be clobbered by initial getWidgetData sync.
    window.sankore.setPreference("saved", "updated");
    window.sankore.setTool("arrow");
    window.sankore.setTool("compass");
    window.sankore.setPenColor("#f00");
    window.sankore.setMarkerColor("rgba(0, 255, 0, 0.4)");
    window.sankore.enableDropOnWidget(true, true);
    window.sankore.resize(640, 480);
    window.sankore.showMessage("Hello");
    window.sankore.removeFile("objects/sample.png");
    window.sankore.sendFileMetadata("<metadata><data><key>Title</key><value>Cat</value></data></metadata>");
    window.sankore.addObject("data:image/png;base64,AAAA", 0, 0, 10, 20, true);
    window.sankore.setBackground(true, true);
    window.sankore.setBackground(false, false);

    let webShownResult = null;
    window.sankore.showWebPage("https://example.org", 0, 40, 500, 300, function (ok) { webShownResult = ok; });
    window.sankore.setWebPageArea(0, 50, 500, 290);
    window.sankore.hideWebPage();

    const native = nativeBridge();
    native.commandNames = [
        "getCapabilities", "getState", "getSettings", "getRequestStatus",
        "setTool", "setToolSettings", "setBackground", "addObject", "triggerAction",
        "getWidgetContext", "getWidgetData", "setWidgetData",
        "setWidgetDropEnabled", "removeWidgetFile", "resizeWidget", "showNotification"
    ];
    native.execute = function (id, command, parameters) {
        native.requests.push({id: id, command: command, parameters: parameters});
        let data = {};
        if (command === "getWidgetData") {
            data = {entries: {saved: "stale", fromNative: "ok"}, keys: ["saved", "fromNative"]};
        } else if (command === "getState") {
            data = {documentId: "doc-1", pageId: "page-1"};
        }
        native.requestFinished.send(id, {ok: true, requestId: id, data: data});
    };
    __openboardIntegration.connect(native);

    check(Promise.all([
        window.sankore.async.preference("saved", ""),
        window.sankore.async.preference("fromNative", ""),
        window.sankore.async.preferenceKeys()
    ]).then(function (values) {
        native.eventPublished.send({type: "settingsChanged", data: {language: "fr-CH", theme: "light"}});
        native.eventPublished.send({type: "widgetEntered", data: {widgetId: "w-1"}});
        native.eventPublished.send({type: "widgetLeft", data: {widgetId: "w-1"}});
        native.eventPublished.send({type: "widgetRemoving", data: {widgetId: "w-1"}});
        native.eventPublished.send({type: "widgetDropped", data: {widgetId: "w-1", xml: "<mimedata/>"}});
        return values;
    }), function (error, values) {
        assert(!error, error && error.message);
        assert(values[0] === "updated", "Local setPreference was overwritten by native sync");
        assert(values[1] === "ok", "Native preference was not merged");
        assert(values[2].indexOf("fromNative") >= 0, "preferenceKeys missed native entry");
        assert(window.sankore.isDarkMode === false, "settingsChanged did not update isDarkMode");
        assert(window.sankore.dropData === "<mimedata/>", "widgetDropped did not update dropData");
        assert(eventsSeen.join(",") === "theme:false,enter,leave,remove,drop:<mimedata/>",
            "Unexpected legacy event sequence: " + eventsSeen.join(","));
        assert(webShownResult === true, "showWebPage callback was not invoked with true");

        function findReq(cmd, pred) {
            return native.requests.find(function (r) { return r.command === cmd && (!pred || pred(r.parameters)); });
        }
        assert(findReq("setTool", function (p) { return p.tool === "selector"; }), "arrow was not mapped to selector");
        assert(!findReq("setTool", function (p) { return p.tool === "compass"; }), "Unknown legacy tool should be ignored");
        assert(findReq("setToolSettings", function (p) { return p.tool === "pen" && p.settings.color.rgb === "#ff0000"; }), "setPenColor failed");
        assert(findReq("setToolSettings", function (p) { return p.tool === "marker" && p.settings.color.rgb === "#00ff00"; }), "setMarkerColor failed");
        assert(findReq("setWidgetDropEnabled", function (p) { return p.enabled === true && p.processFileDrop === true; }), "enableDropOnWidget failed");
        assert(findReq("resizeWidget", function (p) { return p.width === 640 && p.height === 480; }), "resize failed");
        assert(findReq("showNotification", function (p) { return p.message === "Hello"; }), "showMessage failed");
        assert(findReq("removeWidgetFile", function (p) { return p.path === "objects/sample.png"; }), "removeFile failed");
        assert(findReq("triggerAction", function (p) { return p.actionId === "library.showMetadata" && p.parameters.metadata.Title === "Cat"; }), "sendFileMetadata failed");
        assert(findReq("addObject", function (p) { return p.documentId === "doc-1" && p.background === true && p.geometry.width === undefined; }), "addObject failed");
        assert(findReq("setBackground", function (p) { return p.documentId === "doc-1" && p.pageId === "page-1" && p.dark === true && p.type === "crossed" && p.intermediateLines === false && p.ruling === undefined; }), "setBackground(true, true) did not request crossed ruling");
        assert(findReq("setBackground", function (p) { return p.documentId === "doc-1" && p.pageId === "page-1" && p.dark === false && p.type === "plain" && p.intermediateLines === false && p.ruling === undefined; }), "setBackground(false, false) did not request plain ruling");
        assert(findReq("triggerAction", function (p) { return p.actionId === "web.show" && p.parameters.url === "https://example.org"; }), "showWebPage failed");
        assert(findReq("triggerAction", function (p) { return p.actionId === "web.show" && p.parameters.url === undefined && p.parameters.area.y === 50; }), "setWebPageArea failed");
        assert(findReq("triggerAction", function (p) { return p.actionId === "web.hide"; }), "hideWebPage failed");
    });
}());
