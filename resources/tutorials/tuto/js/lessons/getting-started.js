/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

/*
 * Scenario of the first lesson: "Ma leçon de maths".
 *
 * Data only. Every `enter`, `action` and `validation` name refers to the
 * closed list implemented by lesson-engine.js; text is referenced by key and
 * lives in locales/. Scene geometry is in board scene units around the
 * origin; the engine fits the view on `layout.view` when the lesson starts.
 *
 * Step fields:
 *   id          stable identifier, stored as progress
 *   number      reference of the step in the specification (TUTO-DEV2);
 *               the learner sees progress dots instead
 *   hideProgress the step has no progress dot (closing summary)
 *   target      native target id, "scene.<zone>" for a board area, or null
 *               for a bubble centred on the board
 *   bubble      "above" keeps the bubble above a board area (default below)
 *   page        "lesson" (default) or "showcase": the page shown on the board
 *   targets     ordered alternatives, the first available one is designated
 *   spotlight   dims everything but the target (input only reaches it);
 *               "veil" dims everything, target included (no input)
 *   validation  { type, ... } fact that completes the step
 *   autoAdvance moves on by itself once validated
 *   enter       actions run when the step starts
 *   leave       actions run when the lesson moves to another step
 *   resume      actions run only when a paused lesson restarts on this step
 *   resumeAt    step on which a paused lesson restarts instead of this one
 *   buttons     { action, label, primary, requires: "validated" }
 */
(function () {
    "use strict";

    window.__tutorialLessons = window.__tutorialLessons || {};
    window.__tutorialLessons["getting-started"] = Object.freeze({
        id: "getting-started",
        version: 1,
        titleKey: "lesson.title",
        layout: {
            // Scene area kept visible during the whole lesson.
            view: { x: -460, y: -330, width: 920, height: 520 },
            zones: {
                title: { x: -360, y: -310, width: 720, height: 120 },
                // The underline is drawn below the letters: the lit area
                // reaches a little lower than the writing area.
                titleUnderline: { x: -360, y: -310, width: 720, height: 170 },
                exercise: { x: -440, y: -130, width: 880, height: 280 }
            },
            // The line is laid on the background grid (scene origin, one
            // cell = gridSize): it lies on the horizontal grid line nearest
            // `y` and each graduation spans the whole number of cells nearest
            // `graduation`, so every tick falls on a vertical grid line. The
            // middle value sits on x = 0.
            numberLine: {
                y: 60,
                graduation: 66,
                from: 0,
                to: 1,
                step: 0.1,
                // Labels written under the line.
                labels: [{ value: 0, text: "0" }, { value: 1, text: "1" }],
                // Numbers the learner places, in their starting order above
                // the line. `value` is where each one belongs; each value
                // gets a V mark right above its graduation.
                numbers: [
                    { text: "0,5", value: 0.5, x: -250, y: -118 },
                    { text: "0,9", value: 0.9, x: -38, y: -118 },
                    { text: "0,1", value: 0.1, x: 174, y: -118 }
                ],
                numberWidth: 76,
                // V mark drawn with two strokes: its tip is `gap` units above
                // the line. A number dropped near a mark (within `snap`
                // graduations) settles right above it.
                mark: { width: 34, height: 22, gap: 20, snap: 1 },
                // Horizontal tolerance, as a share of one graduation.
                tolerance: 0.4
            }
        },
        // Examples played around the bubble at the end of the lesson, on
        // their own page, in scene units around the origin.
        showcase: {
            view: { x: -1000, y: -560, width: 2000, height: 1120 },
            // Top line, laid out word after word from (x, y) so that it reads
            // "OpenBoard pour une leçon visuelle et interactive": the
            // OpenBoard logo and name, "pour une leçon", "visuelle"
            // highlighted, then "et interactive" handwritten in Geneva's
            // cursive school font (GE Typo Libre, bundled). `dy` aligns each
            // text with the name in the logo.
            headline: {
                x: -700, y: -430, gap: 10,
                logo: { assetId: "openboard-wordmark", width: 430, height: 80, gap: 22 },
                words: [
                    { text: "pour une leçon", fontSize: 40, dy: 1 },
                    { text: "visuelle", fontSize: 40, bold: true, dy: 1, highlight: true },
                    { text: "et interactive", fontSize: 54, dy: -17, fontFamily: "GE Typo Libre",
                      color: "#2563EB", handwritten: true }
                ]
            },
            // Bottom left: the offline world map of the library (GeoInfo).
            // It appears first; once the handwriting is done, a click on
            // Africa is shown at (x, y) inside the application.
            widget: { search: "GeoInfo", x: -990, y: -10, scale: 1.1, click: { x: 330, y: 175, pause: 600 } },
            // Bottom right: the compass turns around its needle, set on
            // (x, y), and draws a full circle after marking its centre.
            // OpenBoard's compass is `arm` units long, needle on the left end.
            compass: { x: 680, y: 130, scale: 1.15, sweep: 360, step: 10, arm: 300, cross: 10 }
        },
        steps: [
            {
                id: "welcome",
                number: "1.1",
                target: null,
                titleKey: "welcome.title",
                bodyKey: "welcome.body",
                validation: { type: "click" },
                buttons: [
                    { action: "quit", label: "button.quit" },
                    { action: "next", label: "button.start", primary: true }
                ]
            },
            {
                id: "select-pen",
                number: "1.2",
                target: "tool.pen",
                spotlight: true,
                titleKey: "selectPen.title",
                bodyKey: "selectPen.body",
                validation: { type: "tool", tool: "pen" },
                autoAdvance: true,
                buttons: [
                    { action: "quit", label: "button.quit" },
                    { action: "next", label: "button.next", primary: true, requires: "validated" }
                ]
            },
            {
                id: "write-title",
                number: "1.3",
                target: "scene.title",
                spotlight: true,
                titleKey: "writeTitle.title",
                bodyKey: "writeTitle.body",
                validation: { type: "titleStroke", zone: "title", minimumLength: 15 },
                resume: [{ name: "setTool", tool: "pen" }],
                buttons: [
                    { action: "quit", label: "button.quit" },
                    { action: "clearDrawing", label: "button.clear" },
                    { action: "next", label: "button.continue", primary: true, requires: "validated" }
                ]
            },
            {
                id: "select-line",
                number: "1.4",
                target: "tool.line",
                spotlight: true,
                titleKey: "selectLine.title",
                bodyKey: "selectLine.body",
                // With the shapes palette, the line is its default shape and
                // the palette reports the "shape" tool; without it, the
                // stylus palette has a plain "line" tool.
                validation: { type: "tool", tool: ["shape", "line"] },
                autoAdvance: true,
                buttons: [
                    { action: "quit", label: "button.quit" },
                    { action: "next", label: "button.next", primary: true, requires: "validated" }
                ]
            },
            {
                id: "underline-title",
                number: "1.5",
                target: "scene.titleUnderline",
                spotlight: true,
                titleKey: "underline.title",
                bodyKey: "underline.body",
                // A line in the lit area; the learner judges the result.
                validation: { type: "underline", zone: "titleUnderline" },
                // Leaves the shapes tool, whose style palette would cover
                // the title for the rest of the lesson.
                leave: [{ name: "setTool", tool: "selector" }],
                // The shapes tool cannot be selected for the learner: a
                // resumed lesson asks for it again.
                resumeAt: "select-line",
                buttons: [
                    { action: "quit", label: "button.quit" },
                    { action: "clearDrawing", label: "button.clear" },
                    { action: "next", label: "button.continue", primary: true, requires: "validated" }
                ]
            },
            {
                id: "grid-background",
                number: "1.6",
                target: "toolbar.background",
                // Once the learner opened it, the palette is what to look at.
                targets: ["palette.background", "toolbar.background"],
                spotlight: true,
                titleKey: "background.title",
                bodyKey: "background.body",
                validation: { type: "background", crossed: true, dark: false },
                leave: [{ name: "closePalette", targetId: "palette.background" }],
                buttons: [
                    { action: "quit", label: "button.quit" },
                    { action: "next", label: "button.continue", primary: true, requires: "validated" }
                ]
            },
            {
                id: "create-exercise",
                number: "1.7",
                // Same place and veil as the next step: the whole board is
                // dimmed, so the exercise cannot be touched before the magic
                // finger is picked (1.9).
                target: "scene.exercise",
                bubble: "above",
                spotlight: "veil",
                titleKey: "exercise.title",
                bodyKey: "exercise.body",
                validation: { type: "click" },
                buttons: [
                    { action: "quit", label: "button.quit" },
                    { action: "createExercise", label: "button.createExercise", primary: true }
                ]
            },
            {
                id: "exercise-ready",
                number: "1.8",
                // The bubble points at the new exercise from above, away from
                // the stylus palette; the exercise shows under the veil.
                target: "scene.exercise",
                bubble: "above",
                spotlight: "veil",
                titleKey: "ready.title",
                bodyKey: "ready.body",
                validation: { type: "click" },
                buttons: [
                    { action: "quit", label: "button.quit" },
                    { action: "next", label: "button.next", primary: true }
                ]
            },
            {
                id: "select-interact",
                number: "1.9",
                target: "tool.interact",
                spotlight: true,
                titleKey: "interact.title",
                bodyKey: "interact.body",
                validation: { type: "tool", tool: "interact" },
                autoAdvance: true,
                buttons: [
                    { action: "quit", label: "button.quit" },
                    { action: "next", label: "button.next", primary: true, requires: "validated" }
                ]
            },
            {
                id: "place-numbers",
                number: "1.10",
                target: "scene.exercise",
                bubble: "above",
                spotlight: true,
                titleKey: "place.title",
                bodyKey: "place.body",
                validation: { type: "numbersPlaced" },
                resume: [{ name: "setTool", tool: "interact" }],
                buttons: [
                    { action: "quit", label: "button.quit" },
                    { action: "next", label: "button.continue", primary: true, requires: "validated" }
                ]
            },
            {
                id: "lesson-done",
                number: "1.11",
                target: null,
                // A fresh page: the board shows what lessons can become while
                // the learner's lesson stays untouched on the first page.
                page: "showcase",
                titleKey: "done.title",
                bodyKey: "done.body",
                enter: [{ name: "showcase" }],
                validation: { type: "click" },
                buttons: [
                    { action: "next", label: "button.next", primary: true }
                ]
            },
            {
                id: "what-next",
                number: "1.12",
                target: null,
                page: "showcase",
                wide: true,
                hideProgress: true,
                titleKey: "next.title",
                bodyKey: "next.body",
                checklist: { keys: ["todo.1", "todo.2", "todo.3", "todo.4", "todo.5"], done: 1 },
                validation: { type: "click" },
                buttons: [
                    { action: "pause", label: "button.pause" },
                    { action: "continue", label: "button.continue", primary: true }
                ]
            }
        ]
    });
})();
