/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

// Executed in the live, unmodified widget. The native test checks the side effects.
(function (name) {
    if (!window.openboard || !window.sankore) {
        return "waiting";
    }
    if (window.channel !== undefined || (name !== "Html" && sankore.showWebPage !== undefined)) {
        return "Unexpected channel or web overlay";
    }
    if (name.startsWith("StartupHints-")) {
        const theme = name.split("-")[1];
        const sheet = document.getElementById("ob-theme-css");
        const frame = document.getElementById("source");
        return sankore.isDarkMode === (theme === "dark") && document.documentElement.dataset.theme === theme
            && sheet && sheet.sheet && sheet.href.endsWith("/" + theme + ".css")
            && frame && frame.src.includes("?theme=" + theme) ? "sent" : "waiting";
    }
    if (name === "Pixabay") {
        if (!document.getElementById("searchInput")) return "waiting";
        if (typeof sankore.sendFileMetadata !== "function" || !sankore.lang) return "Missing search bridge";
        // Exercise the bundled result handler without an external request.
        searchComplete({totalHits: 0, hits: []});
        return document.querySelector("#searchResult p").textContent ? "sent" : "Missing empty result";
    }
    if (name !== "ColorPicker" && !window.widget) return "waiting";
    switch (name) {
    case "Html":
        if (typeof sankore.lang !== "string" || sankore.lang.length < 2 || typeof sankore.showWebPage !== "function"
            || widget.id !== "http://uniboard.mnemis.com/widgets/htmleditor") {
            return "Missing HTML editor properties";
        }
        sankore.setPreference("smokeKey", "smokeVal");
        break;
    case "Stopwatch":
        sankore.setTool("pen");
        sankore.setPenColor("#112233");
        break;
    case "ColorPicker":
        // The widget selects the arrow while initializing its color controls.
        if (document.readyState !== "complete" || !document.querySelector(".colorpicker")) return "waiting";
        sankore.setTool("marker");
        sankore.setMarkerColor("#22aa44");
        break;
    case "Slider":
        // The entry point redirects to locales/<language>/index.html.
        if (!document.getElementById("wgt_edit") || document.readyState !== "complete") {
            return "waiting";
        }
        sankore.dropDataChanged.connect(xml => {
            const data = new DOMParser().parseFromString(xml, "application/xml");
            if (data.querySelector("ready").textContent === "true" && data.querySelector("type").textContent === "image/png") {
                sankore.removeFile("../../" + data.querySelector("path").textContent);
            }
        });
        sankore.enableDropOnWidget(true, true);
        break;
    case "Camera":
        if (typeof sankore.resize !== "function" || typeof sankore.addObject !== "function") {
            return "Missing camera methods";
        }
        sankore.async.preference("orientation", "0").then(value => sankore.setPreference("smokeKey", String(value)));
        break;
    case "Papier":
        if (typeof sankore.addObject !== "function" || widget.id !== "https://openedu.fr/widgets/papier") {
            return "Missing paper generator methods";
        }
        sankore.setPreference("smokeKey", "smokeVal");
        break;
    default:
        return "Unknown widget";
    }
    return "sent";
})("%1");
