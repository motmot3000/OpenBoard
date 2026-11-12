/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

/*
 * Lesson engine of the OpenBoard guided tutorial.
 *
 * Runs a declarative lesson (js/lessons/) step by step on the real board:
 * prepares each step through the OpenBoard API, designates its target with
 * the TourGuide adapter, observes the learner's native actions and moves on
 * once the step's validation is met. Progress is stored natively, outside the
 * lesson document, so that a paused lesson resumes on the first unfinished
 * step.
 *
 * The scenario can only use the actions and validations implemented here:
 * nothing in the lesson data reaches arbitrary API commands.
 *
 * Validation still runs in the page for now; it is meant to move to the
 * native tutorial controller together with the manifest loader.
 */
(function () {
    "use strict";

    var LESSON_ID = "getting-started";
    var ADVANCE_DELAY = 700;
    var VIEW_FOLLOW_DELAY = 150;
    var EVALUATE_DELAY = 120;

    var guide = window.__tutorialGuide;
    var targets = window.__tutorialTargets;
    var lesson = window.__tutorialLessons[LESSON_ID];
    var strings = window.__tutorialStrings.fr;

    var session = {
        phase: "idle",
        context: null,
        view: null,
        index: -1,
        // Every step entry gets a new attempt: late answers and timers of a
        // previous attempt are ignored.
        attempt: 0,
        validated: false,
        // Met as soon as the step started (the tool was already selected):
        // the learner's own action still moves the lesson on.
        validatedOnEntry: false,
        resumeIndex: -1,
        // Furthest step validated and furthest step entered: the progress
        // dots lead back to any step already reached, never beyond.
        furthestDone: -1,
        reached: -1,
        // Offered by the resume prompt: where to restart, last validated step.
        pendingResume: -1,
        pendingDone: -1,
        busy: false
    };
    // Steps shown as progress dots (the closing summary has its own list).
    var progressSteps = lesson.steps.filter(function (step) {
        return !step.hideProgress;
    });
    var evaluateTimer = null;
    var viewTimer = null;

    // ---------------------------------------------------------------- helpers

    function text(key, values) {
        var value = strings[key];
        if (value === undefined) {
            return key;
        }
        return value.replace(/\{(\w+)\}/g, function (match, name) {
            return values && values[name] !== undefined ? String(values[name]) : match;
        });
    }

    function escapeHtml(value) {
        return String(value).replace(/[&<>"']/g, function (character) {
            return { "&": "&amp;", "<": "&lt;", ">": "&gt;", "\"": "&quot;", "'": "&#39;" }[character];
        });
    }

    function failureMessage(error) {
        return error && error.message ? error.message : String(error);
    }

    // OpenBoard API call returning the result data or throwing its error.
    function api(command, parameters) {
        return window.openboardReady.then(function (services) {
            return services.openboard[command](parameters || {});
        }).then(function (result) {
            if (!result.ok) {
                var error = new Error(result.error.message);
                error.code = result.error.code;
                throw error;
            }
            return result.data;
        });
    }

    function tutorialApi(command, parameters) {
        return window.__tutorialIntegration.invoke(command, parameters || {});
    }

    function pageParameters(extra) {
        var parameters = { documentId: session.context.documentId, pageId: session.context.pageId };
        Object.keys(extra || {}).forEach(function (key) {
            parameters[key] = extra[key];
        });
        return parameters;
    }

    function currentStep() {
        return session.index >= 0 ? lesson.steps[session.index] : null;
    }

    // Only what the learner did counts: preparation done by the tutorial
    // itself goes through the API and carries another origin.
    function isLearnerEvent(event) {
        return event && event.origin === "user";
    }

    function isAttempt(attempt) {
        return session.phase === "active" && attempt === session.attempt;
    }

    function setState(value) {
        session.phase = value;
        document.documentElement.dataset.tutorialState = value;
    }

    // ------------------------------------------------------- scene geometry

    function readState() {
        return api("getState").then(function (state) {
            session.view = state.view;
            session.context = { documentId: state.documentId, pageId: state.pageId };
            return state;
        });
    }

    function viewportCss() {
        var info = targets.target("board.viewport");
        return info && info.rect ? targets.logicalToCss(info.rect) : null;
    }

    // Scene units to CSS pixels of the overlay page: the view centre and its
    // scene-to-view scale come from getState, the board position from the
    // native target registry.
    function sceneToCss(rect) {
        var viewport = viewportCss();
        var view = session.view;
        if (!viewport || !view || !view.scale || !view.center) {
            return null;
        }
        var surface = targets.surface;
        var scaleX = view.scale * window.innerWidth / Math.max(1, surface.width);
        var scaleY = view.scale * window.innerHeight / Math.max(1, surface.height);
        return {
            x: viewport.x + viewport.width / 2 + (rect.x - view.center.x) * scaleX,
            y: viewport.y + viewport.height / 2 + (rect.y - view.center.y) * scaleY,
            width: rect.width * scaleX,
            height: rect.height * scaleY
        };
    }

    function placeSceneTargets() {
        var viewport = viewportCss();
        var step = currentStep();
        Object.keys(lesson.layout.zones).forEach(function (name) {
            var targetId = "scene." + name;
            var rect = sceneToCss(lesson.layout.zones[name]);
            targets.setVirtualTarget(targetId, rect);
            if (!rect || !viewport) {
                targets.clearPointOverride(targetId);
                targets.clearDialogPoint(targetId);
                return;
            }
            var bottom = rect.y + rect.height;
            var viewportBottom = viewport.y + viewport.height;
            // The pointer touches the edge of the area facing the bubble. The
            // dialog reference covers the board on the other side, so the
            // only free side left to the bubble is the requested one.
            if (step && step.target === targetId && step.bubble === "above") {
                targets.setPointOverride(targetId, { x: rect.x + rect.width / 2, y: rect.y });
                targets.setDialogPoint(targetId, {
                    x: viewport.x,
                    y: rect.y,
                    width: Math.max(1, viewport.width),
                    height: Math.max(1, viewportBottom - rect.y)
                });
                return;
            }
            targets.setPointOverride(targetId, { x: rect.x + rect.width / 2, y: bottom });
            targets.setDialogPoint(targetId, {
                x: viewport.x,
                y: viewport.y,
                width: Math.max(1, viewport.width),
                height: Math.max(1, bottom - viewport.y)
            });
        });
    }

    // Fit a scene area in the board, whatever the screen.
    function fitView(area) {
        return readState().then(function (state) {
            var viewport = targets.target("board.viewport");
            var view = state.view || {};
            if (!viewport || !viewport.rect || !view.scale || !view.zoom) {
                return state;
            }
            var scale = 0.95 * Math.min(viewport.rect.width / area.width, viewport.rect.height / area.height);
            var zoom = Math.max(0.1, Math.min(20, scale * view.zoom / view.scale));
            return api("setView", pageParameters({
                zoom: zoom,
                center: { x: area.x + area.width / 2, y: area.y + area.height / 2 }
            })).then(readState);
        });
    }

    // ------------------------------------------------------------------ pages
    //
    // The lesson is written on the first page of the tutorial document; the
    // closing examples get a page of their own, created when first shown.

    function pageView(kind) {
        return kind === "showcase" ? lesson.showcase.view : lesson.layout.view;
    }

    // Shows the page of `kind` and answers whether the board changed page.
    function showPage(kind) {
        return readState().then(function (state) {
            return api("getPages", { documentId: state.documentId }).then(function (info) {
                var pages = info.pages || [];
                if (kind !== "showcase") {
                    return pages[0].pageId;
                }
                if (pages.length > 1) {
                    return pages[1].pageId;
                }
                return api("insertPage", {
                    documentId: state.documentId,
                    expectedRevision: info.documentRevision,
                    index: pages.length
                }).then(function (inserted) {
                    return inserted.pageId;
                });
            }).then(function (pageId) {
                if (pageId === state.pageId) {
                    return false;
                }
                return api("goToPage", { documentId: state.documentId, pageId: pageId }).then(function () {
                    return true;
                });
            });
        });
    }

    // After a page change, the view is fitted again and the page observed
    // anew: without a read of its objects no event would be published.
    function enterPage(kind) {
        return showPage(kind).then(function (changed) {
            if (!changed) {
                return readState();
            }
            return fitView(pageView(kind)).then(readObjects).then(readState);
        });
    }

    function intersects(a, b) {
        return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
    }

    function union(boxes) {
        if (!boxes.length) {
            return null;
        }
        var left = Infinity, top = Infinity, right = -Infinity, bottom = -Infinity;
        boxes.forEach(function (box) {
            left = Math.min(left, box.x);
            top = Math.min(top, box.y);
            right = Math.max(right, box.x + box.width);
            bottom = Math.max(bottom, box.y + box.height);
        });
        return { x: left, y: top, width: right - left, height: bottom - top };
    }

    function readObjects() {
        return api("getObjects", pageParameters()).then(function (data) {
            return data.objects || [];
        });
    }

    // Straight lines drawn with the shapes palette, or with the stylus line
    // tool when a profile still exposes it.
    function linesIn(objects) {
        return objects.filter(function (object) {
            return object.bounds && ((object.type === "drawnShape" && object.shape === "line") ||
                (object.type === "stroke" && object.tool === "line"));
        });
    }

    function strokesIn(objects, tool, zone) {
        return objects.filter(function (object) {
            return object.type === "stroke" && object.tool === tool && object.bounds &&
                (!zone || intersects(object.bounds, zone));
        });
    }

    // What the learner drew in the zone of a drawing step: pen strokes for
    // the title, lines for the underline.
    function drawingIn(objects, step) {
        var zone = lesson.layout.zones[step.validation.zone];
        if (step.validation.type === "underline") {
            return linesIn(objects).filter(function (line) {
                return intersects(line.bounds, zone);
            });
        }
        return strokesIn(objects, "pen", zone);
    }

    // ------------------------------------------------------------ validation
    //
    // Each validation evaluates the current board state and answers
    // { done, message, values }. `events` lists the learner events that make
    // it evaluate again; it is also evaluated when the step starts, so a
    // resumed lesson recognises work that is already there.

    function titleState(objects, validation) {
        var zone = lesson.layout.zones[validation.zone];
        var strokes = strokesIn(objects, "pen", zone);
        var real = strokes.filter(function (stroke) {
            return Math.max(stroke.bounds.width, stroke.bounds.height) >= (validation.minimumLength || 15);
        });
        return { strokes: strokes, real: real, bounds: union(real.map(function (stroke) { return stroke.bounds; })) };
    }

    function numberLine(objects) {
        var layout = lesson.layout.numberLine;
        var lines = objects.filter(function (object) {
            return object.type === "shape" && object.shape === "line" && object.bounds;
        });
        lines.sort(function (a, b) { return b.bounds.width - a.bounds.width; });
        var main = lines[0];
        // Ticks and V strokes are short: the axis is the long line.
        var expected = layout.graduation * (layout.to - layout.from) / layout.step;
        if (!main || main.bounds.width < 0.5 * expected) {
            return null;
        }
        var ends = lineEnds(main);
        if (ends) {
            return { start: Math.min(ends[0].x, ends[1].x), end: Math.max(ends[0].x, ends[1].x), y: ends[0].y };
        }
        // Without its end points, the bounds also count the stroke width.
        return {
            start: main.bounds.x,
            end: main.bounds.x + main.bounds.width,
            y: main.bounds.y + main.bounds.height / 2
        };
    }

    // Scene end points of an API line: local coordinates through the
    // object's scene transform (row-major 3x3, as reported by the API).
    function lineEnds(object) {
        var geometry = object.geometry || {};
        var m = geometry.sceneTransform;
        if (!m || m.length !== 9 || !isFinite(geometry.x1) || !isFinite(geometry.x2)) {
            return null;
        }
        function map(x, y) {
            return { x: m[0] * x + m[3] * y + m[6], y: m[1] * x + m[4] * y + m[7] };
        }
        return [map(geometry.x1, geometry.y1), map(geometry.x2, geometry.y2)];
    }

    function center(box) {
        return { x: box.x + box.width / 2, y: box.y + box.height / 2 };
    }

    // Where the line lies once laid on the background grid.
    function gridLine(gridSize) {
        var layout = lesson.layout.numberLine;
        var cell = gridSize > 0 ? gridSize : layout.graduation;
        var spacing = Math.max(1, Math.round(layout.graduation / cell)) * cell;
        var count = Math.round((layout.to - layout.from) / layout.step);
        var start = -Math.round(count / 2) * spacing;
        return { start: start, end: start + count * spacing, y: Math.round(layout.y / cell) * cell };
    }

    // V mark above the graduation of `value`, on the current line.
    function markFor(value, line) {
        var layout = lesson.layout.numberLine;
        var unit = (line.end - line.start) / (layout.to - layout.from);
        var tip = line.y - layout.mark.gap;
        return {
            value: value,
            x: line.start + (value - layout.from) * unit,
            tip: tip,
            top: tip - layout.mark.height,
            spacing: layout.step * unit
        };
    }

    function marksOn(line) {
        return lesson.layout.numberLine.numbers.map(function (number) {
            return markFor(number.value, line);
        });
    }

    // Centre of a number resting on its mark.
    function restingPoint(mark, box) {
        return { x: mark.x, y: mark.top - 2 - box.height / 2 };
    }

    // A number dropped near a mark settles right above it, so it ends
    // exactly on its graduation. The move is the tutorial's (API origin).
    function snapOntoMark(object, line) {
        var layout = lesson.layout.numberLine;
        var position = center(object.bounds);
        var mark = marksOn(line).filter(function (candidate) {
            return Math.abs(position.x - candidate.x) <= layout.mark.snap * candidate.spacing &&
                position.y >= candidate.top - 110 && position.y <= line.y;
        }).sort(function (a, b) {
            return Math.abs(position.x - a.x) - Math.abs(position.x - b.x);
        })[0];
        if (!mark) {
            return Promise.resolve(false);
        }
        var target = restingPoint(mark, object.bounds);
        var x = target.x - object.bounds.width / 2;
        var y = target.y - object.bounds.height / 2;
        if (Math.abs(x - object.bounds.x) < 0.5 && Math.abs(y - object.bounds.y) < 0.5) {
            return Promise.resolve(true);
        }
        return api("updateObject", pageParameters({
            objectId: object.objectId,
            changes: { geometry: { x: x, y: y } }
        })).then(function () {
            return true;
        });
    }

    function numberObjects(objects) {
        var found = {};
        objects.forEach(function (object) {
            if (object.type === "text" && object.bounds) {
                var value = (object.text || "").trim();
                lesson.layout.numberLine.numbers.forEach(function (number) {
                    if (number.text === value && !found[number.text]) {
                        found[number.text] = object;
                    }
                });
            }
        });
        return found;
    }

    var validations = {
        click: {
            events: [],
            evaluate: function () {
                return Promise.resolve({ done: false });
            }
        },

        tool: {
            // Clicking the tool that is already active is an activation,
            // not a change: both mean the learner picked it.
            events: ["toolChanged", "toolActivated"],
            evaluate: function (step, event) {
                // One tool, or the accepted alternatives.
                var expected = [].concat(step.validation.tool);
                var key = step.titleKey.split(".")[0];
                if (event) {
                    return Promise.resolve(event.data && expected.indexOf(event.data.tool) !== -1
                        ? { done: true, message: key + ".done" } : { done: false });
                }
                return readState().then(function (state) {
                    return expected.indexOf(state.tool) !== -1
                        ? { done: true, message: key + ".already", quiet: true } : { done: false };
                });
            }
        },

        // Handwriting is not recognised: once a real stroke is in the zone,
        // the learner decides when the title is done.
        titleStroke: {
            events: ["strokeCommitted", "eraseCommitted", "objectRemoved"],
            evaluate: function (step, event) {
                return readObjects().then(function (objects) {
                    var title = titleState(objects, step.validation);
                    if (title.real.length) {
                        return { done: true, message: "writeTitle.done", kind: "note" };
                    }
                    return { done: false, message: title.strokes.length ? "writeTitle.dot" : (event ? "writeTitle.waiting" : null) };
                });
            }
        },

        // Where the line lies is not checked either: once a line is in the
        // zone, the learner decides when the title is underlined.
        underline: {
            events: ["strokeCommitted", "eraseCommitted", "objectCreated", "objectChanged", "objectRemoved"],
            evaluate: function (step, event) {
                return readObjects().then(function (objects) {
                    if (drawingIn(objects, step).length) {
                        return { done: true, message: "underline.done", kind: "note" };
                    }
                    var message = event ? "underline.waiting" : null;
                    if (event && event.type === "strokeCommitted" && !linesIn(event.data.objects || []).length) {
                        message = "underline.tool";
                    }
                    return { done: false, message: message };
                });
            }
        },

        background: {
            events: ["backgroundChanged"],
            evaluate: function (step, event) {
                var expected = step.validation;
                var read = event ? Promise.resolve(event.data || {}) : readState().then(function (state) {
                    return state.background || {};
                });
                return read.then(function (background) {
                    if (!!background.crossed === expected.crossed && !!background.dark === expected.dark) {
                        return { done: true, message: "background.done" };
                    }
                    if (!event) {
                        return { done: false };
                    }
                    return { done: false, message: background.crossed ? "background.dark" : "background.wrong" };
                });
            }
        },

        numbersPlaced: {
            events: ["objectChanged", "objectRemoved"],
            evaluate: function (step, event) {
                var layout = lesson.layout.numberLine;
                var moved = event && event.data && event.data.object ? event.data.object.objectId : null;
                var snapped = false;
                return readObjects().then(function (objects) {
                    var line = numberLine(objects);
                    var found = numberObjects(objects);
                    var number = moved && Object.keys(found).map(function (key) {
                        return found[key];
                    }).find(function (object) {
                        return object.objectId === moved;
                    });
                    if (!line || !number) {
                        return objects;
                    }
                    return snapOntoMark(number, line).then(function (onMark) {
                        snapped = onMark;
                        return onMark ? readObjects() : objects;
                    });
                }).then(function (objects) {
                    var line = numberLine(objects);
                    var found = numberObjects(objects);
                    if (!line || Object.keys(found).length < layout.numbers.length) {
                        return { done: false, message: "place.missing" };
                    }
                    var unit = (line.end - line.start) / (layout.to - layout.from);
                    var tolerance = layout.tolerance * layout.step * unit;
                    var placed = 0;
                    var wrong = null;
                    layout.numbers.forEach(function (number) {
                        var object = found[number.text];
                        var position = center(object.bounds);
                        var resting = restingPoint(markFor(number.value, line), object.bounds);
                        if (Math.abs(position.x - resting.x) <= tolerance &&
                            Math.abs(position.y - resting.y) <= 20) {
                            placed += 1;
                        } else if (snapped && object.objectId === moved) {
                            wrong = number.text;
                        }
                    });
                    if (placed === layout.numbers.length) {
                        return { done: true, message: "place.done" };
                    }
                    if (wrong) {
                        return { done: false, message: "place.wrong", values: { number: wrong } };
                    }
                    if (moved && !snapped) {
                        return { done: false, message: "place.mark" };
                    }
                    return { done: false, message: placed ? "place.progress" : null, values: { placed: placed } };
                });
            }
        }
    };

    // A step that waits for the learner's "Continuer" stays open to changes:
    // erasing the title after writing it locks the button again.
    function isReversible(step) {
        return !step.autoAdvance && step.validation.type !== "click";
    }

    // Still listening: a step met on entry (the pen was already selected)
    // moves on once the learner does it anyway.
    function isListening(step) {
        return !session.validated || isReversible(step) || session.validatedOnEntry;
    }

    function evaluate(event) {
        var step = currentStep();
        var validation = step ? validations[step.validation.type] : null;
        var attempt = session.attempt;
        if (!validation || !isListening(step)) {
            return Promise.resolve();
        }
        return validation.evaluate(step, event).then(function (result) {
            if (!isAttempt(attempt) || !isListening(step)) {
                return;
            }
            if (result.message) {
                showFeedback(text(result.message, result.values), result.kind || (result.done ? "success" : "hint"));
            } else if (!result.done) {
                showFeedback("", "hint");
            }
            if (result.done && (!session.validated || (session.validatedOnEntry && !result.quiet))) {
                completeStep(!result.quiet);
            } else if (!result.done) {
                session.validated = false;
                refreshControls();
            }
        }).catch(function (error) {
            if (isAttempt(attempt)) {
                showFeedback(escapeHtml(failureMessage(error)), "error");
            }
        });
    }

    function scheduleEvaluate(event) {
        clearTimeout(evaluateTimer);
        evaluateTimer = setTimeout(function () {
            evaluate(event);
        }, EVALUATE_DELAY);
    }

    function completeStep(advance) {
        var step = currentStep();
        var attempt = session.attempt;
        session.validated = true;
        session.validatedOnEntry = !advance;
        markDone(session.index);
        refreshControls();
        if (advance && step.autoAdvance) {
            setTimeout(function () {
                if (isAttempt(attempt)) {
                    goNext();
                }
            }, ADVANCE_DELAY);
        }
    }

    // Going back to an earlier step and validating it again must not move
    // the saved progress backwards.
    function markDone(index) {
        if (index <= session.furthestDone) {
            return;
        }
        session.furthestDone = index;
        saveProgress(lesson.steps[index].id, false);
    }

    function saveProgress(stepId, completed) {
        return tutorialApi("saveProgress", {
            tutorialId: lesson.id,
            version: lesson.version,
            stepId: stepId,
            completed: completed
        }).catch(function (error) {
            console.warn("OpenBoard tutorial progress was not saved", error);
        });
    }

    // --------------------------------------------------------------- actions
    //
    // Closed list of what a step may run when it starts (`enter`), when the
    // lesson leaves it (`leave`), when a paused lesson restarts on it
    // (`resume`), or from one of its buttons.

    var actions = {
        setTool: function (parameters) {
            return api("setTool", { tool: parameters.tool });
        },

        closePalette: function (parameters) {
            return tutorialApi("closePalette", { targetId: parameters.targetId });
        },

        // Plays in the background while the bubble stays readable: the step
        // does not wait for it.
        showcase: function () {
            playShowcase();
            return Promise.resolve();
        },

        // Empties the zone of the current drawing step.
        clearDrawing: function () {
            var step = currentStep();
            return readObjects().then(function (objects) {
                return drawingIn(objects, step).reduce(function (chain, drawn) {
                    return chain.then(function () {
                        return api("removeObject", pageParameters({ objectId: drawn.objectId }));
                    });
                }, Promise.resolve());
            }).then(function () {
                return evaluate(null);
            }).then(function () {
                showFeedback(text(step.titleKey.split(".")[0] + ".cleared"), "hint");
            });
        },

        createExercise: function () {
            showFeedback(text("exercise.creating"), "hint");
            return Promise.all([readObjects(), readState()]).then(function (results) {
                var objects = results[0];
                if (numberLine(objects) && Object.keys(numberObjects(objects)).length === lesson.layout.numberLine.numbers.length) {
                    return null;
                }
                var background = results[1].background || {};
                return buildNumberLine(background.gridSize);
            }).then(function () {
                goNext();
            }, function (error) {
                showFeedback(text("exercise.failed", { message: escapeHtml(failureMessage(error)) }), "error");
            });
        }
    };

    function runActions(list) {
        return (list || []).reduce(function (chain, entry) {
            return chain.then(function () {
                var action = actions[entry.name];
                if (!action) {
                    throw new Error("Unknown tutorial action: " + entry.name);
                }
                return action(entry);
            });
        }, Promise.resolve());
    }

    function buildNumberLine(gridSize) {
        var layout = lesson.layout.numberLine;
        var line = gridLine(gridSize);
        var ink = { rgb: "#1F2937", opacity: 1 };
        var markInk = { rgb: "#3B82F6", opacity: 1 };
        var count = Math.round((layout.to - layout.from) / layout.step);
        var spacing = (line.end - line.start) / count;
        var operations = [function () {
            return api("addShape", pageParameters({
                shape: "line",
                geometry: { x1: line.start, y1: line.y, x2: line.end, y2: line.y },
                style: { outline: ink, thickness: 3 }
            }));
        }];
        for (var index = 0; index <= count; index += 1) {
            (function (index) {
                var edge = index === 0 || index === count;
                var half = edge ? 14 : (2 * index === count ? 16 : 8);
                var x = line.start + index * spacing;
                operations.push(function () {
                    return api("addShape", pageParameters({
                        shape: "line",
                        geometry: { x1: x, y1: line.y - half, x2: x, y2: line.y + half },
                        style: { outline: ink, thickness: 2 }
                    }));
                });
            })(index);
        }
        // Each V is two strokes meeting above the graduation. Like the
        // line, shapes stay in place under the magic finger.
        marksOn(line).forEach(function (mark) {
            var half = layout.mark.width / 2;
            [-half, half].forEach(function (side) {
                operations.push(function () {
                    return api("addShape", pageParameters({
                        shape: "line",
                        geometry: { x1: mark.x + side, y1: mark.top, x2: mark.x, y2: mark.tip },
                        style: { outline: markInk, thickness: 3 }
                    }));
                });
            });
        });
        layout.labels.forEach(function (label) {
            var x = line.start + (label.value - layout.from) / layout.step * spacing;
            operations.push(function () {
                return api("addText", pageParameters({
                    text: label.text,
                    geometry: { x: x - 20, y: line.y + 22, width: 40, height: 40 },
                    style: { fontFamily: "Sans Serif", fontSize: 24, align: "center", color: ink }
                }));
            });
        });
        layout.numbers.forEach(function (number) {
            operations.push(function () {
                return api("addText", pageParameters({
                    text: number.text,
                    geometry: { x: number.x, y: number.y, width: layout.numberWidth, height: 44 },
                    style: { fontFamily: "Sans Serif", fontSize: 26, bold: true, align: "center",
                             color: { rgb: "#1D4ED8", opacity: 1 } }
                }));
            });
        });
        return operations.reduce(function (chain, operation) {
            return chain.then(operation);
        }, Promise.resolve());
    }

    // Every call goes through `call`, bound to one page: a page change in
    // the meantime can never redirect the removals to another page.
    function clearPage(call) {
        return call("getObjects").then(function (data) {
            return (data.objects || []).reduce(function (chain, object) {
                return chain.then(function () {
                    return call("removeObject", { objectId: object.objectId });
                });
            }, Promise.resolve());
        });
    }

    function onCurrentPage() {
        var page = pageParameters();
        return function (command, extra) {
            var request = { documentId: page.documentId, pageId: page.pageId };
            Object.keys(extra || {}).forEach(function (key) {
                request[key] = extra[key];
            });
            return api(command, request);
        };
    }

    // ------------------------------------------------------------- showcase
    //
    // A few things a lesson can do, played live through the API around the
    // closing bubble: a headline with the OpenBoard logo, a highlighted word
    // and cursive handwriting, an interactive map from the library clicked
    // on Africa, and a compass drawing a circle. Each call is made on the page
    // captured at the start and stops as soon as the learner moves on.

    function wait(milliseconds) {
        return new Promise(function (resolve) {
            setTimeout(resolve, milliseconds);
        });
    }

    // The examples keep playing while the board shows their page (the
    // closing steps), and stop for good when it is left or replayed.
    var showcaseRun = 0;

    function showcaseAlive(run) {
        var step = currentStep();
        return run === showcaseRun && session.phase === "active" && !!step && step.page === "showcase";
    }

    function playShowcase() {
        var run = ++showcaseRun;
        var page = { documentId: session.context.documentId, pageId: session.context.pageId };
        function call(command, parameters) {
            if (!showcaseAlive(run)) {
                return Promise.reject(new Error("The showcase was left."));
            }
            var request = { documentId: page.documentId, pageId: page.pageId };
            Object.keys(parameters || {}).forEach(function (key) {
                request[key] = parameters[key];
            });
            return api(command, request);
        }
        function quietly(promise) {
            return promise.catch(function (error) {
                if (showcaseAlive(run)) {
                    console.warn("OpenBoard tutorial showcase example failed", error);
                }
            });
        }
        // One example after the other, in reading order: each one stays
        // smooth instead of sharing the API with the others. The map shows
        // up at once and is clicked once the handwriting is done.
        var map = null;
        return clearPage(call).then(function () {
            return wait(400);
        }).then(function () {
            map = quietly(showMap(call));
            return quietly(showHeadline(call));
        }).then(function () {
            return map;
        }).then(function (mapId) {
            return mapId ? quietly(clickMap(mapId, run)) : null;
        }).then(function () {
            // Lets the map open on Africa before the compass starts.
            return wait(800);
        }).then(function () {
            return quietly(showCompass(call));
        }).catch(function () {});
    }

    var TEXT_INK = "#0F172A";

    // Adds one word of the headline at `x`, then fits its frame to the
    // width its letters really take; answers that width.
    function placeWord(call, word, x, y, text) {
        return call("addText", {
            text: text,
            geometry: { x: x, y: y + word.dy, width: 1600, height: 90 },
            style: {
                fontFamily: word.fontFamily || "Sans Serif",
                fontSize: word.fontSize,
                bold: !!word.bold,
                color: { rgb: word.color || TEXT_INK, opacity: 1 }
            }
        }).then(function (created) {
            var object = created.object;
            var width = Math.ceil(object.contentWidth || object.bounds.width) + 2;
            return call("updateObject", { objectId: object.objectId, changes: { geometry: { width: width } } })
                .then(function () {
                    return { objectId: object.objectId, x: x, y: y + word.dy, width: width, height: object.bounds.height };
                });
        });
    }

    // A highlighter sweeps over a placed word.
    function sweepHighlight(call, placed) {
        var margin = 4;
        return call("addShape", {
            shape: "rect",
            geometry: { x: placed.x + margin, y: placed.y + 10, width: 4, height: placed.height - 22 },
            style: { outline: { rgb: "#FDE047", opacity: 0 }, fill: { rgb: "#FDE047", opacity: 0.55 }, thickness: 1 }
        }).then(function (created) {
            var steps = 12;
            var chain = Promise.resolve();
            for (var index = 1; index <= steps; index += 1) {
                (function (index) {
                    chain = chain.then(function () {
                        return call("updateObject", {
                            objectId: created.object.objectId,
                            changes: { geometry: { width: (placed.width - 2 * margin) * index / steps } }
                        });
                    }).then(function () {
                        return wait(30);
                    });
                })(index);
            }
            return chain;
        });
    }

    // A word written letter after letter.
    function writeWord(call, word, x, y) {
        return placeWord(call, word, x, y, word.text.charAt(0)).then(function (placed) {
            var chain = call("updateObject", { objectId: placed.objectId, changes: { geometry: { width: 1200 } } });
            for (var length = 2; length <= word.text.length; length += 1) {
                (function (length) {
                    chain = chain.then(function () {
                        return wait(75);
                    }).then(function () {
                        return call("updateObject", {
                            objectId: placed.objectId,
                            changes: { text: word.text.slice(0, length) }
                        });
                    });
                })(length);
            }
            return chain;
        });
    }

    // The OpenBoard logo, then the words of the headline, one after the other.
    function showHeadline(call) {
        var headline = lesson.showcase.headline;
        var x = headline.x;
        return tutorialApi("assetUrl", { assetId: headline.logo.assetId }).then(function (asset) {
            return call("addObject", {
                source: { url: asset.url },
                geometry: { x: x, y: headline.y, width: headline.logo.width, height: headline.logo.height }
            });
        }).then(function () {
            x += headline.logo.width + headline.logo.gap;
            return headline.words.reduce(function (chain, word) {
                return chain.then(function () {
                    if (word.handwritten) {
                        return writeWord(call, word, x, headline.y);
                    }
                    return placeWord(call, word, x, headline.y, word.text).then(function (placed) {
                        x += placed.width + headline.gap;
                        return word.highlight ? sweepHighlight(call, placed) : null;
                    });
                });
            }, Promise.resolve());
        });
    }

    // Scene transform turning (and scaling) the compass around its needle.
    // The board inserts a compass by moving its local frame, not its
    // position: inserted half an arm to the right of (x, y), its needle is
    // at (x, y) in local coordinates too, so the transform pivots there.
    function compassTransform(example, angle) {
        var radians = angle * Math.PI / 180;
        var cos = Math.cos(radians) * example.scale;
        var sin = Math.sin(radians) * example.scale;
        return [cos, sin, 0, -sin, cos, 0,
                example.x - (cos * example.x - sin * example.y),
                example.y - (sin * example.x + cos * example.y), 1];
    }

    function pencilPoint(example, angle) {
        var radians = angle * Math.PI / 180;
        var radius = example.arm * example.scale;
        return { x: example.x + radius * Math.cos(radians), y: example.y + radius * Math.sin(radians) };
    }

    // The compass appears, marks its centre and turns around its needle,
    // drawing a circle.
    function showCompass(call) {
        var example = lesson.showcase.compass;
        var start = 90;
        var chalk = { rgb: "#DC2626", opacity: 1 };
        var segment = function (x1, y1, x2, y2) {
            return call("addShape", {
                shape: "line",
                geometry: { x1: x1, y1: y1, x2: x2, y2: y2 },
                style: { outline: chalk, thickness: 4 }
            });
        };
        return call("addObject", {
            source: { url: "openboardtool://compass" },
            geometry: { x: example.x + example.arm / 2, y: example.y }
        }).then(function (created) {
            var compassId = created.object.objectId;
            var turn = function (angle) {
                return call("updateObject", {
                    objectId: compassId,
                    changes: { geometry: { sceneTransform: compassTransform(example, angle) } }
                });
            };
            var cross = example.cross;
            var chain = turn(start).then(function () {
                return wait(300);
            }).then(function () {
                return segment(example.x - cross, example.y - cross, example.x + cross, example.y + cross);
            }).then(function () {
                return segment(example.x - cross, example.y + cross, example.x + cross, example.y - cross);
            }).then(function () {
                return wait(300);
            });
            for (var angle = start + example.step; angle <= start + example.sweep; angle += example.step) {
                (function (angle) {
                    chain = chain.then(function () {
                        var from = pencilPoint(example, angle - example.step);
                        var to = pencilPoint(example, angle);
                        return Promise.all([turn(angle), segment(from.x, from.y, to.x, to.y)]);
                    }).then(function () {
                        return wait(20);
                    });
                })(angle);
            }
            return chain;
        });
    }

    // A library application, placed and scaled; answers its object id.
    function showMap(call) {
        var example = lesson.showcase.widget;
        return api("getResources", { search: example.search }).then(function (data) {
            var resource = (data.resources || []).find(function (candidate) {
                return candidate.type === "widget" && candidate.availability === "available";
            });
            if (!resource) {
                throw new Error("The showcase application is not in the library: " + example.search);
            }
            return call("addObject", {
                source: { resourceId: resource.resourceId },
                geometry: { x: example.x, y: example.y }
            });
        }).then(function (created) {
            var objectId = created.object.objectId;
            return call("updateObject", {
                objectId: objectId,
                changes: { geometry: { sceneTransform: [example.scale, 0, 0, 0, example.scale, 0, example.x, example.y, 1] } }
            }).then(function () {
                return objectId;
            });
        });
    }

    // Second time of the map: a click shows it reacts.
    function clickMap(objectId, run) {
        var click = lesson.showcase.widget.click;
        return wait(click.pause).then(function () {
            if (!showcaseAlive(run)) {
                return null;
            }
            return tutorialApi("demoClick", { objectId: objectId, x: click.x, y: click.y });
        });
    }

    // A fresh lesson starts on an empty white page, without the examples page.
    function resetLesson() {
        return enterPage("lesson").then(function () {
            return clearPage(onCurrentPage());
        }).then(function () {
            return api("setBackground", pageParameters({ dark: false, ruling: "none" }));
        }).then(function () {
            return api("getPages", { documentId: session.context.documentId });
        }).then(function (info) {
            var extra = (info.pages || []).slice(1).map(function (page) {
                return page.pageId;
            });
            if (!extra.length) {
                return null;
            }
            return api("deletePages", {
                documentId: session.context.documentId,
                pageIds: extra,
                expectedRevision: info.documentRevision,
                confirmation: "none"
            });
        });
    }

    // ---------------------------------------------------------- presentation

    function dialog() {
        return document.querySelector(".tg-dialog");
    }

    function showFeedback(message, kind) {
        var element = document.querySelector(".tg-dialog [data-lesson-feedback]");
        if (!element) {
            return;
        }
        element.innerHTML = message || "";
        element.setAttribute("data-kind", kind || "hint");
        document.documentElement.dataset.tutorialFeedback = element.textContent;
    }

    function refreshControls() {
        var step = currentStep();
        var root = dialog();
        if (!root || !step) {
            return;
        }
        root.querySelectorAll("[data-lesson-action]").forEach(function (button) {
            var requires = button.getAttribute("data-requires");
            button.disabled = session.busy || (requires === "validated" && !session.validated);
        });
        refreshDots(root);
    }

    // The dot of the current step grows; reached steps stay clickable.
    function refreshDots(root) {
        root.querySelectorAll("[data-lesson-goto]").forEach(function (dot) {
            var index = Number(dot.getAttribute("data-lesson-goto"));
            var current = index === session.index;
            dot.classList.toggle("is-current", current);
            dot.classList.toggle("is-done", index <= session.furthestDone);
            dot.disabled = current || session.busy || index > session.reached;
            if (current) {
                dot.setAttribute("aria-current", "step");
            } else {
                dot.removeAttribute("aria-current");
            }
        });
    }

    function renderDots(step) {
        if (step.hideProgress) {
            return "";
        }
        return "<nav class=\"tutorial-dots\" aria-label=\"" + escapeHtml(text("progress.nav")) + "\">" +
            progressSteps.map(function (candidate, position) {
                return "<button type=\"button\" class=\"tutorial-dot\" data-lesson-goto=\"" +
                    lesson.steps.indexOf(candidate) + "\" aria-label=\"" + escapeHtml(text("progress.label", {
                        position: position + 1,
                        count: progressSteps.length,
                        title: text(candidate.titleKey)
                    })) + "\"></button>";
            }).join("") + "</nav>";
    }

    function renderButtons(buttons) {
        return "<div class=\"tg-nav\">" + buttons.map(function (button) {
            return "<button type=\"button\"" +
                (button.primary ? " class=\"tutorial-primary\"" : " class=\"tutorial-quiet\"") +
                " data-lesson-action=\"" + button.action + "\"" +
                (button.requires ? " data-requires=\"" + button.requires + "\"" : "") + ">" +
                escapeHtml(text(button.label)) + "</button>";
        }).join("") + "</div>";
    }

    function renderChecklist(checklist) {
        return "<ol class=\"tutorial-checklist\">" + checklist.keys.map(function (key, index) {
            var done = index < checklist.done;
            return "<li" + (done ? " class=\"is-done\"" : "") + "><span class=\"tutorial-check\" aria-hidden=\"true\">" +
                (done ? "✓" : "") + "</span>" + escapeHtml(text(key)) + "</li>";
        }).join("") + "</ol>";
    }

    function buildTourStep(step) {
        var content = text(step.bodyKey) +
            (step.checklist ? renderChecklist(step.checklist) : "") +
            "<p class=\"tutorial-feedback\" data-lesson-feedback role=\"status\"></p>" +
            renderDots(step) +
            renderButtons(step.buttons);
        return {
            id: step.id,
            targetId: step.target || null,
            spotlight: step.spotlight || false,
            title: text(step.titleKey),
            content: content
        };
    }

    // A one-step visit outside the lesson (resume prompt, error, end).
    function showMessage(titleKey, bodyKey, values, buttons) {
        var step = {
            id: "message",
            hideProgress: true,
            titleKey: titleKey,
            bodyKey: bodyKey,
            buttons: buttons,
            validation: { type: "click" }
        };
        session.index = -1;
        var built = buildTourStep(step);
        built.title = text(titleKey, values);
        built.content = text(bodyKey, values) +
            "<p class=\"tutorial-feedback\" data-lesson-feedback role=\"status\"></p>" + renderButtons(buttons);
        setState("prompt");
        return guide.showTour([built], {
            onStep: function () {
                applyDialogSize(false);
            }
        });
    }

    function applyDialogSize(wide) {
        var root = dialog();
        if (root) {
            root.classList.toggle("tutorial-wide", !!wide);
        }
    }

    // ------------------------------------------------------------- step flow

    function prepareStep(index) {
        var previous = currentStep();
        var leaving = previous && previous !== lesson.steps[index] ? runActions(previous.leave) : Promise.resolve();
        session.index = index;
        session.reached = Math.max(session.reached, index);
        session.attempt += 1;
        session.validated = false;
        session.validatedOnEntry = false;
        session.busy = false;
        clearTimeout(evaluateTimer);
        var page = lesson.steps[index].page || "lesson";
        return leaving.catch(function (error) {
            console.warn("OpenBoard tutorial step cleanup failed", error);
        }).then(function () {
            return enterPage(page);
        }).then(placeSceneTargets).catch(function (error) {
            console.warn("OpenBoard tutorial step preparation failed", error);
        });
    }

    function enterStep(index, tourStep) {
        var step = lesson.steps[index];
        var attempt = session.attempt;
        document.documentElement.dataset.tutorialStep = step.id;
        retargetStep();
        applyDialogSize(step.wide);
        showFeedback("", "hint");
        // One frame later, so the new dot visibly grows into place.
        requestAnimationFrame(refreshControls);
        var resumed = session.resumeIndex === index;
        session.resumeIndex = -1;
        runActions(resumed ? step.resume : null).then(function () {
            return runActions(step.enter);
        }).then(function () {
            if (isAttempt(attempt)) {
                return evaluate(null);
            }
        }).catch(function (error) {
            if (isAttempt(attempt)) {
                showFeedback(escapeHtml(failureMessage(error)), "error");
            }
        });
    }

    // The first available target of `targets` is designated.
    function retargetStep() {
        var step = currentStep();
        if (!step || !step.targets) {
            return;
        }
        var chosen = step.targets.find(function (targetId) {
            var info = targets.target(targetId);
            return info && info.available && info.visible;
        }) || step.target;
        guide.retarget(chosen);
    }

    function followLayout() {
        if (session.phase !== "active") {
            return;
        }
        readState().then(function () {
            placeSceneTargets();
            retargetStep();
            guide.reposition();
        }).catch(function () {});
    }

    function goNext() {
        var step = currentStep();
        if (!step) {
            return;
        }
        if (session.index >= lesson.steps.length - 1) {
            return;
        }
        if (!session.validated && step.validation.type === "click") {
            session.validated = true;
            markDone(session.index);
        }
        guide.next();
    }

    function goToStep(index) {
        if (index < 0 || index > session.reached || index === session.index) {
            return;
        }
        clearTimeout(evaluateTimer);
        guide.goTo(index);
    }

    function startLesson(index) {
        setState("active");
        session.resumeIndex = index > 0 ? index : -1;
        // Board areas must have their anchors before the visit is built.
        placeSceneTargets();
        return guide.showTour(lesson.steps.map(buildTourStep), {
            onBeforeStep: prepareStep,
            onStep: enterStep,
            onLayout: followLayout,
            onExit: function () {
                if (session.phase === "active") {
                    setState("idle");
                }
            }
        }, index);
    }

    function startFresh() {
        setState("preparing");
        session.furthestDone = -1;
        session.reached = -1;
        return tutorialApi("clearProgress", { tutorialId: lesson.id })
            .then(resetLesson)
            .then(function () {
                return fitView(lesson.layout.view);
            })
            .then(function () {
                return startLesson(0);
            });
    }

    function resume(index) {
        setState("preparing");
        session.furthestDone = session.pendingDone;
        session.reached = Math.max(index, session.pendingDone + 1);
        return enterPage(lesson.steps[index].page || "lesson").then(function () {
            return fitView(pageView(lesson.steps[index].page));
        }).then(function () {
            return startLesson(index);
        });
    }

    function leave(completed) {
        var save = completed ? saveProgress(lesson.steps[lesson.steps.length - 1].id, true) : Promise.resolve();
        setState("closing");
        return save.then(function () {
            return guide.requestClose();
        }).catch(function (error) {
            console.warn("OpenBoard tutorial could not close", error);
        });
    }

    function showError(error) {
        setState("error");
        return showMessage("error.title", "error.body", { message: escapeHtml(failureMessage(error)) },
            [{ action: "quit", label: "button.close", primary: true }]);
    }

    // --------------------------------------------------------------- buttons

    var buttonHandlers = {
        next: goNext,
        quit: function () {
            return leave(false);
        },
        pause: function () {
            return leave(true);
        },
        continue: function () {
            return saveProgress(lesson.steps[lesson.steps.length - 1].id, true).then(function () {
                return showMessage("comingSoon.title", "comingSoon.body", null,
                    [{ action: "quit", label: "button.close", primary: true }]);
            });
        },
        resume: function () {
            return resume(session.pendingResume);
        },
        restart: startFresh,
        clearDrawing: function () {
            return actions.clearDrawing();
        },
        createExercise: function () {
            return actions.createExercise();
        }
    };

    document.addEventListener("click", function (event) {
        var dot = event.target && event.target.closest ? event.target.closest("[data-lesson-goto]") : null;
        if (dot) {
            if (!dot.disabled && !session.busy) {
                goToStep(Number(dot.getAttribute("data-lesson-goto")));
            }
            return;
        }
        var button = event.target && event.target.closest ? event.target.closest("[data-lesson-action]") : null;
        if (!button || button.disabled || session.busy) {
            return;
        }
        var handler = buttonHandlers[button.getAttribute("data-lesson-action")];
        if (!handler) {
            return;
        }
        session.busy = true;
        refreshControls();
        Promise.resolve(handler()).catch(function (error) {
            showFeedback(escapeHtml(failureMessage(error)), "error");
        }).then(function () {
            session.busy = false;
            refreshControls();
        });
    });

    // ---------------------------------------------------------------- events

    function handleEvent(event) {
        if (!event || session.phase !== "active") {
            return;
        }
        if (event.type === "viewChanged") {
            clearTimeout(viewTimer);
            viewTimer = setTimeout(followLayout, VIEW_FOLLOW_DELAY);
            return;
        }
        var step = currentStep();
        var validation = step ? validations[step.validation.type] : null;
        if (!validation || !isListening(step) || !isLearnerEvent(event) ||
            validation.events.indexOf(event.type) === -1) {
            return;
        }
        scheduleEvaluate(event);
    }

    // --------------------------------------------------------------- startup

    function nativeTargetIds() {
        var ids = ["board.viewport"];
        lesson.steps.forEach(function (step) {
            [step.target].concat(step.targets || []).forEach(function (targetId) {
                if (targetId && targetId.indexOf("scene.") !== 0 && ids.indexOf(targetId) === -1) {
                    ids.push(targetId);
                }
            });
        });
        return ids;
    }

    // First unfinished step after `stepId`, or the step it asks to restart on.
    function resumeIndex(stepId) {
        var last = lesson.steps.findIndex(function (step) { return step.id === stepId; });
        if (last < 0 || last + 1 >= lesson.steps.length) {
            return -1;
        }
        var step = lesson.steps[last + 1];
        var restart = step.resumeAt ? lesson.steps.findIndex(function (candidate) {
            return candidate.id === step.resumeAt;
        }) : -1;
        return restart >= 0 ? restart : last + 1;
    }

    function boot() {
        setState("preparing");
        return guide.initialize().then(function () {
            return guide.watch(nativeTargetIds());
        }).then(function () {
            return window.openboardReady;
        }).then(function (services) {
            services.openboard.onEvent(handleEvent);
            return readState();
        }).then(function () {
            // Reading the page starts the native observation of its objects:
            // without it no stroke or object event would be published.
            return readObjects();
        }).then(function () {
            return tutorialApi("getProgress", { tutorialId: lesson.id, version: lesson.version });
        }).then(function (progress) {
            if (progress.completed) {
                return showMessage("completed.title", "completed.body", null, [
                    { action: "quit", label: "button.close" },
                    { action: "restart", label: "button.restart", primary: true }
                ]);
            }
            var next = resumeIndex(progress.stepId);
            if (next > 0) {
                session.pendingResume = next;
                session.pendingDone = lesson.steps.findIndex(function (step) { return step.id === progress.stepId; });
                return showMessage("resume.title", "resume.body", {
                    position: progressSteps.indexOf(lesson.steps[next]) + 1,
                    count: progressSteps.length,
                    title: text(lesson.steps[next].titleKey)
                }, [
                    { action: "restart", label: "button.restart" },
                    { action: "resume", label: "button.resume", primary: true }
                ]);
            }
            return startFresh();
        }).catch(showError);
    }

    window.__tutorialLesson = Object.freeze({
        restart: startFresh,
        resume: resume,
        next: goNext,
        goTo: goToStep,
        // Read-only geometry helper for automated tests (CDP).
        sceneToCss: sceneToCss,
        get state() {
            var step = currentStep();
            return {
                phase: session.phase,
                stepId: step ? step.id : null,
                index: session.index,
                validated: session.validated,
                attempt: session.attempt,
                furthestDone: session.furthestDone,
                reached: session.reached
            };
        }
    });

    // Called by the native host when the overlay is torn down.
    window.__tutorialExit = function () {
        setState("closed");
        return guide.close().catch(function () {}).then(function () {
            guide.release();
        });
    };

    boot();
})();
