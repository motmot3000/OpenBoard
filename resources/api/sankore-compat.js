/*
 * Copyright (C) 2015-2026 Département de l'Instruction Publique (DIP-SEM)
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

/*
 * Frozen compatibility shim translating legacy window.sankore and window.widget
 * calls onto the unified window.openboard v2.0.0 bridge.
 *
 * Preloaded state is injected synchronously at DocumentCreation via
 * window.__openboardPreload so legacy top-level scripts can read sankore.lang,
 * sankore.isDarkMode, sankore.preference(), and window.widget metadata/signals
 * without waiting for the asynchronous QWebChannel handshake.
 */
(function () {
    "use strict";

    const preload = (window.__openboardPreload && typeof window.__openboardPreload === "object")
        ? window.__openboardPreload
        : {};
    try {
        delete window.__openboardPreload;
    } catch (error) {
        window.__openboardPreload = undefined;
    }

    const TOOL_ALIASES = {
        pen: "pen",
        marker: "marker",
        eraser: "eraser",
        arrow: "selector",
        selector: "selector",
        play: "interact",
        interact: "interact",
        hand: "hand",
        zoomin: "zoomIn",
        zoomout: "zoomOut",
        pointer: "pointer",
        line: "line",
        text: "text",
        capture: "capture"
    };

    const PEN_INDEX_COLORS = ["#000000", "#cc0000", "#0000ff", "#009900"];
    const MARKER_INDEX_COLORS = ["#ffff00", "#00ff00", "#ff6600", "#ff00ff"];

    const NAMED_COLORS = {
        black: "#000000", white: "#ffffff", red: "#ff0000", green: "#008000",
        lime: "#00ff00", blue: "#0000ff", yellow: "#ffff00", cyan: "#00ffff",
        aqua: "#00ffff", magenta: "#ff00ff", fuchsia: "#ff00ff", orange: "#ffa500",
        purple: "#800080", pink: "#ffc0cb", brown: "#a52a2a", gray: "#808080",
        grey: "#808080", silver: "#c0c0c0", navy: "#000080", teal: "#008080",
        olive: "#808000", maroon: "#800000", transparent: "#000000"
    };

    let language = typeof preload.language === "string" ? preload.language : "";
    let isDarkMode = preload.theme === "dark";
    let dropData = "";
    const hasWidget = Boolean(preload.hasWidget);
    const allowWebOverlay = Boolean(preload.allowWebOverlay);
    const widgetContext = (preload.widgetContext && typeof preload.widgetContext === "object")
        ? preload.widgetContext
        : {};
    const widgetRootUrl = typeof preload.widgetRootUrl === "string"
        ? preload.widgetRootUrl.replace(/\/+$/, "")
        : "";

    const prefs = Object.create(null);
    const dirtyKeys = new Set();
    if (preload.widgetData && typeof preload.widgetData === "object") {
        Object.keys(preload.widgetData).forEach(function (key) {
            if (typeof preload.widgetData[key] === "string") {
                prefs[key] = preload.widgetData[key];
            }
        });
    }

    function createSignal() {
        const handlers = new Set();
        let legacyHandler = null;
        const pub = Object.freeze({
            connect: function (fn) {
                if (typeof fn === "function") {
                    handlers.add(fn);
                }
            },
            disconnect: function (fn) {
                handlers.delete(fn);
            }
        });
        return {
            pub: pub,
            setLegacy: function (fn) {
                if (legacyHandler) {
                    handlers.delete(legacyHandler);
                    legacyHandler = null;
                }
                if (typeof fn === "function") {
                    legacyHandler = fn;
                    handlers.add(fn);
                }
            },
            emit: function () {
                const args = arguments;
                Array.from(handlers).forEach(function (fn) {
                    try {
                        fn.apply(null, args);
                    } catch (error) {
                        console.error("Legacy signal handler failed", error);
                    }
                });
            }
        };
    }

    const themeChangedSignal = createSignal();
    const dropDataChangedSignal = createSignal();
    const onenterSignal = createSignal();
    const onleaveSignal = createSignal();
    const onremoveSignal = createSignal();

    function toHexByte(value) {
        const clamped = Math.max(0, Math.min(255, Math.round(value)));
        return (clamped < 16 ? "0" : "") + clamped.toString(16);
    }

    function parseLegacyColor(raw, isMarker) {
        if (raw === null || raw === undefined) {
            return null;
        }
        const trimmed = String(raw).trim();
        if (!trimmed) {
            return null;
        }
        const defaultOpacity = isMarker ? 0.5 : 1.0;

        // Legacy 1..4 palette index.
        if (/^[1-4]$/.test(trimmed)) {
            const palette = isMarker ? MARKER_INDEX_COLORS : PEN_INDEX_COLORS;
            return {rgb: palette[Number(trimmed) - 1], opacity: defaultOpacity};
        }

        const lower = trimmed.toLowerCase();
        if (Object.prototype.hasOwnProperty.call(NAMED_COLORS, lower)) {
            return {rgb: NAMED_COLORS[lower], opacity: lower === "transparent" ? 0 : defaultOpacity};
        }

        const hex3 = /^#([0-9a-f])([0-9a-f])([0-9a-f])$/i.exec(trimmed);
        if (hex3) {
            return {
                rgb: ("#" + hex3[1] + hex3[1] + hex3[2] + hex3[2] + hex3[3] + hex3[3]).toLowerCase(),
                opacity: defaultOpacity
            };
        }

        const hex6 = /^#([0-9a-f]{6})$/i.exec(trimmed);
        if (hex6) {
            return {rgb: "#" + hex6[1].toLowerCase(), opacity: defaultOpacity};
        }

        const hex8 = /^#([0-9a-f]{6})([0-9a-f]{2})$/i.exec(trimmed);
        if (hex8) {
            return {
                rgb: "#" + hex8[1].toLowerCase(),
                opacity: parseInt(hex8[2], 16) / 255
            };
        }

        const rgba = /^rgba?\(\s*(\d+(?:\.\d+)?)\s*,\s*(\d+(?:\.\d+)?)\s*,\s*(\d+(?:\.\d+)?)(?:\s*,\s*(\d*(?:\.\d+)?))?\s*\)$/i.exec(trimmed);
        if (rgba) {
            const alpha = rgba[4] !== undefined ? Math.max(0, Math.min(1, Number(rgba[4]))) : defaultOpacity;
            return {
                rgb: "#" + toHexByte(Number(rgba[1])) + toHexByte(Number(rgba[2])) + toHexByte(Number(rgba[3])),
                opacity: alpha
            };
        }

        return null;
    }

    function parseMetadataXml(xmlText) {
        const result = {};
        const text = String(xmlText || "");
        if (typeof DOMParser === "function") {
            try {
                const doc = new DOMParser().parseFromString(text, "application/xml");
                const root = doc && doc.documentElement;
                if (root && root.nodeName !== "parsererror") {
                    const children = root.childNodes;
                    for (let i = 0; i < children.length; ++i) {
                        const node = children[i];
                        if (!node || node.nodeType !== 1) {
                            continue;
                        }
                        const keyEl = node.getElementsByTagName("key")[0];
                        const valEl = node.getElementsByTagName("value")[0];
                        if (keyEl && keyEl.textContent) {
                            result[keyEl.textContent] = valEl ? valEl.textContent : "";
                        }
                    }
                    return result;
                }
            } catch (error) {
                // Fall through to lightweight tag parser.
            }
        }
        const entryPattern = /<key>([\s\S]*?)<\/key>\s*<value>([\s\S]*?)<\/value>/gi;
        let match;
        while ((match = entryPattern.exec(text)) !== null) {
            if (match[1]) {
                result[match[1]] = match[2];
            }
        }
        return result;
    }

    function normalizeWidgetRelativePath(rawPath) {
        const str = String(rawPath || "").trim();
        if (!str) {
            return "";
        }
        if (widgetRootUrl && typeof URL === "function" && window.location && window.location.href) {
            try {
                const resolved = new URL(str, window.location.href).href;
                const prefix = widgetRootUrl + "/";
                if (resolved.indexOf(prefix) === 0) {
                    return decodeURIComponent(resolved.slice(prefix.length));
                }
            } catch (error) {
                // Fall back to raw path so native validation rejects unsafe inputs.
            }
        }
        return str;
    }

    let apiPromise = null;
    if (window.openboardReady && typeof window.openboardReady.then === "function") {
        apiPromise = window.openboardReady.then(function (services) {
            const api = services && services.openboard;
            if (!api) {
                return null;
            }
            api.onEvent(function (event) {
                if (!event || !event.data) {
                    return;
                }
                if (event.type === "settingsChanged") {
                    if (typeof event.data.language === "string") {
                        language = event.data.language;
                    }
                    if (typeof event.data.theme === "string") {
                        const nextDark = event.data.theme === "dark";
                        if (nextDark !== isDarkMode) {
                            isDarkMode = nextDark;
                            themeChangedSignal.emit(isDarkMode);
                        }
                    }
                } else if (event.type === "widgetEntered") {
                    onenterSignal.emit();
                } else if (event.type === "widgetLeft") {
                    onleaveSignal.emit();
                } else if (event.type === "widgetRemoving") {
                    onremoveSignal.emit();
                } else if (event.type === "widgetDropped") {
                    const nextXml = typeof event.data.xml === "string" ? event.data.xml : "";
                    if (nextXml !== dropData) {
                        dropData = nextXml;
                        dropDataChangedSignal.emit(dropData);
                    }
                }
            });
            return api;
        }).catch(function () {
            return null;
        });
    } else {
        apiPromise = Promise.resolve(null);
    }

    const dataSynced = apiPromise.then(function (api) {
        if (!api || !hasWidget || typeof api.getWidgetData !== "function") {
            return;
        }
        return api.getWidgetData({}).then(function (res) {
            if (!res || !res.ok || !res.data || !res.data.entries) {
                return;
            }
            const entries = res.data.entries;
            Object.keys(entries).forEach(function (key) {
                if (!dirtyKeys.has(key) && typeof entries[key] === "string") {
                    prefs[key] = entries[key];
                }
            });
        }).catch(function () {
            // Keep preloaded preferences if native query fails.
        });
    });

    function runWithApi(fn) {
        return apiPromise.then(function (api) {
            if (!api) {
                return null;
            }
            return fn(api);
        }).catch(function () {
            return null;
        });
    }

    function readPreferenceValue(key, fallback) {
        const k = String(key);
        if (Object.prototype.hasOwnProperty.call(prefs, k)) {
            return prefs[k];
        }
        return fallback !== undefined && fallback !== null ? String(fallback) : "";
    }

    const sankore = {};
    Object.defineProperties(sankore, {
        lang: {
            enumerable: true,
            get: function () { return language; }
        },
        uuid: {
            enumerable: true,
            get: function () { return typeof widgetContext.widgetId === "string" ? widgetContext.widgetId : ""; }
        },
        isDarkMode: {
            enumerable: true,
            get: function () { return isDarkMode; }
        },
        themeChanged: {
            enumerable: true,
            get: function () { return themeChangedSignal.pub; }
        },
        dropData: {
            enumerable: true,
            get: function () { return dropData; }
        },
        dropDataChanged: {
            enumerable: true,
            get: function () { return dropDataChangedSignal.pub; }
        }
    });

    sankore.locale = function (callback) {
        const value = language.replace("-", "_");
        if (typeof callback === "function") {
            callback(value);
        }
        return value;
    };

    sankore.preference = function (key, fallback, callback) {
        if (typeof callback === "function") {
            dataSynced.then(function () {
                callback(readPreferenceValue(key, fallback));
            });
        }
        return readPreferenceValue(key, fallback);
    };

    sankore.preferenceKeys = function (callback) {
        if (typeof callback === "function") {
            dataSynced.then(function () {
                callback(Object.keys(prefs));
            });
        }
        return Object.keys(prefs);
    };

    sankore.setPreference = function (key, value) {
        const k = String(key || "");
        if (!k) {
            return;
        }
        const v = value === undefined || value === null ? "" : String(value);
        prefs[k] = v;
        dirtyKeys.add(k);
        runWithApi(function (api) {
            if (typeof api.setWidgetData === "function") {
                return api.setWidgetData({key: k, value: v});
            }
            return null;
        });
    };

    sankore.async = Object.freeze({
        preference: function (key, fallback) {
            return dataSynced.then(function () {
                return readPreferenceValue(key, fallback);
            });
        },
        preferenceKeys: function () {
            return dataSynced.then(function () {
                return Object.keys(prefs);
            });
        }
    });

    sankore.enableDropOnWidget = function (enable, processFileDrop) {
        const enabled = enable === undefined ? true : Boolean(enable);
        const processDrop = Boolean(processFileDrop);
        runWithApi(function (api) {
            if (typeof api.setWidgetDropEnabled === "function") {
                return api.setWidgetDropEnabled({enabled: enabled, processFileDrop: processDrop});
            }
            return null;
        });
    };

    sankore.removeFile = function (path) {
        const normalized = normalizeWidgetRelativePath(path);
        if (!normalized) {
            return;
        }
        runWithApi(function (api) {
            if (typeof api.removeWidgetFile === "function") {
                return api.removeWidgetFile({path: normalized});
            }
            return null;
        });
    };

    sankore.resize = function (width, height) {
        const w = Number(width);
        const h = Number(height);
        if (!Number.isFinite(w) || !Number.isFinite(h) || w <= 0 || h <= 0) {
            return;
        }
        runWithApi(function (api) {
            if (typeof api.resizeWidget === "function") {
                return api.resizeWidget({width: w, height: h});
            }
            return null;
        });
    };

    sankore.showMessage = function (message) {
        runWithApi(function (api) {
            if (typeof api.showNotification === "function") {
                return api.showNotification({message: String(message || "")});
            }
            return null;
        });
    };

    sankore.sendFileMetadata = function (metaDataXml) {
        const metadata = parseMetadataXml(metaDataXml);
        if (Object.keys(metadata).length === 0) {
            return;
        }
        runWithApi(function (api) {
            if (typeof api.triggerAction === "function") {
                return api.triggerAction({
                    actionId: "library.showMetadata",
                    parameters: {metadata: metadata}
                });
            }
            return null;
        });
    };

    sankore.setTool = function (toolString) {
        const mapped = TOOL_ALIASES[String(toolString || "").trim().toLowerCase()];
        if (!mapped) {
            return;
        }
        runWithApi(function (api) {
            if (typeof api.setTool === "function") {
                return api.setTool({tool: mapped});
            }
            return null;
        });
    };

    sankore.setPenColor = function (colorString) {
        const parsed = parseLegacyColor(colorString, false);
        if (!parsed) {
            return;
        }
        runWithApi(function (api) {
            if (typeof api.setToolSettings === "function") {
                return api.setToolSettings({tool: "pen", settings: {color: parsed}});
            }
            return null;
        });
    };

    sankore.setMarkerColor = function (colorString) {
        const parsed = parseLegacyColor(colorString, true);
        if (!parsed) {
            return;
        }
        runWithApi(function (api) {
            if (typeof api.setToolSettings === "function") {
                return api.setToolSettings({tool: "marker", settings: {color: parsed}});
            }
            return null;
        });
    };

    sankore.addObject = function (url, width, height, x, y, background) {
        const urlStr = String(url || "");
        if (!urlStr) {
            return;
        }
        const gx = Number.isFinite(Number(x)) ? Number(x) : 0;
        const gy = Number.isFinite(Number(y)) ? Number(y) : 0;
        const gw = Number(width);
        const gh = Number(height);
        const geometry = {x: gx, y: gy};
        if (Number.isFinite(gw) && Number.isFinite(gh) && gw > 0 && gh > 0) {
            geometry.width = gw;
            geometry.height = gh;
        }
        runWithApi(function (api) {
            if (typeof api.getState !== "function" || typeof api.addObject !== "function") {
                return null;
            }
            return api.getState({}).then(function (stateRes) {
                if (!stateRes || !stateRes.ok || !stateRes.data || !stateRes.data.documentId || !stateRes.data.pageId) {
                    return null;
                }
                return api.addObject({
                    documentId: stateRes.data.documentId,
                    pageId: stateRes.data.pageId,
                    source: {url: urlStr},
                    geometry: geometry,
                    background: Boolean(background)
                });
            });
        });
    };

    sankore.setBackground = function (isDark, isCrossed) {
        runWithApi(function (api) {
            if (typeof api.getState !== "function" || typeof api.setBackground !== "function") {
                return null;
            }
            return Promise.all([api.getState({}), api.getCapabilities({})]).then(function (results) {
                const stateRes = results[0];
                const capRes = results[1];
                if (!stateRes || !stateRes.ok || !stateRes.data || !stateRes.data.documentId || !stateRes.data.pageId) {
                    return null;
                }
                let ruling = "none";
                if (isCrossed && capRes && capRes.ok && capRes.data && capRes.data.commandSchemas
                    && capRes.data.commandSchemas.setBackground
                    && capRes.data.commandSchemas.setBackground.properties
                    && capRes.data.commandSchemas.setBackground.properties.ruling
                    && Array.isArray(capRes.data.commandSchemas.setBackground.properties.ruling.enum)) {
                    const rulings = capRes.data.commandSchemas.setBackground.properties.ruling.enum;
                    for (let i = 0; i < rulings.length; ++i) {
                        if (rulings[i] !== "none") {
                            ruling = rulings[i];
                            break;
                        }
                    }
                }
                return api.setBackground({
                    documentId: stateRes.data.documentId,
                    pageId: stateRes.data.pageId,
                    dark: Boolean(isDark),
                    ruling: ruling
                });
            });
        });
    };

    if (allowWebOverlay) {
        sankore.showWebPage = function (url, x, y, width, height, callback) {
            runWithApi(function (api) {
                if (typeof api.triggerAction !== "function") {
                    return null;
                }
                return api.triggerAction({
                    actionId: "web.show",
                    parameters: {
                        url: String(url || ""),
                        area: {x: Number(x), y: Number(y), width: Number(width), height: Number(height)}
                    }
                });
            }).then(function (res) {
                if (typeof callback === "function") {
                    callback(Boolean(res && res.ok));
                }
            });
        };

        sankore.setWebPageArea = function (x, y, width, height, callback) {
            runWithApi(function (api) {
                if (typeof api.triggerAction !== "function") {
                    return null;
                }
                return api.triggerAction({
                    actionId: "web.show",
                    parameters: {
                        area: {x: Number(x), y: Number(y), width: Number(width), height: Number(height)}
                    }
                });
            }).then(function (res) {
                if (typeof callback === "function") {
                    callback(Boolean(res && res.ok));
                }
            });
        };

        sankore.hideWebPage = function () {
            runWithApi(function (api) {
                if (typeof api.triggerAction === "function") {
                    return api.triggerAction({actionId: "web.hide", parameters: {}});
                }
                return null;
            });
        };
    }

    window.sankore = Object.freeze(sankore);

    if (hasWidget) {
        const widgetObj = {};
        Object.defineProperties(widgetObj, {
            uuid: {enumerable: true, value: typeof widgetContext.widgetId === "string" ? widgetContext.widgetId : ""},
            id: {enumerable: true, value: typeof widgetContext.id === "string" ? widgetContext.id : ""},
            name: {enumerable: true, value: typeof widgetContext.name === "string" ? widgetContext.name : ""},
            description: {enumerable: true, value: typeof widgetContext.description === "string" ? widgetContext.description : ""},
            author: {enumerable: true, value: typeof widgetContext.author === "string" ? widgetContext.author : ""},
            authorEmail: {enumerable: true, value: typeof widgetContext.authorEmail === "string" ? widgetContext.authorEmail : ""},
            authorHref: {enumerable: true, value: typeof widgetContext.authorHref === "string" ? widgetContext.authorHref : ""},
            version: {enumerable: true, value: typeof widgetContext.version === "string" ? widgetContext.version : ""},
            width: {enumerable: true, value: typeof widgetContext.width === "number" ? widgetContext.width : 0},
            height: {enumerable: true, value: typeof widgetContext.height === "number" ? widgetContext.height : 0},
            onenter: {
                enumerable: true,
                get: function () { return onenterSignal.pub; },
                set: function (fn) { onenterSignal.setLegacy(fn); }
            },
            onleave: {
                enumerable: true,
                get: function () { return onleaveSignal.pub; },
                set: function (fn) { onleaveSignal.setLegacy(fn); }
            },
            onremove: {
                enumerable: true,
                get: function () { return onremoveSignal.pub; },
                set: function (fn) { onremoveSignal.setLegacy(fn); }
            }
        });
        window.widget = Object.freeze(widgetObj);
    }
}());
