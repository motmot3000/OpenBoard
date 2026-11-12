/*
 * Copyright (C) 2026 OpenBoard contributors
 *
 * This file is part of OpenBoard, licensed under GPLv3 with the OpenSSL
 * linking exception. See the LICENSE file for the full license text.
 */

/* French strings of the guided tutorial. Values may contain inline HTML. */
(function () {
    "use strict";

    window.__tutorialStrings = window.__tutorialStrings || {};
    window.__tutorialStrings.fr = Object.freeze({
        "lesson.title": "Ma leçon interactive sur OpenBoard",
        "progress.nav": "Progression de la leçon",
        "progress.label": "Étape {position} sur {count} : {title}",

        "button.quit": "Quitter",
        "button.start": "C'est parti !",
        "button.next": "Suivant",
        "button.continue": "Continuer",
        "button.clear": "Effacer",
        "button.createExercise": "Créer l'exercice",
        "button.pause": "Faire une pause",
        "button.resume": "Reprendre",
        "button.restart": "Recommencer",
        "button.close": "Fermer",

        "resume.title": "Content de te revoir !",
        "resume.body": "<p>Tu t'étais arrêté à l'étape <strong>{position} sur {count}</strong> de ta leçon : « {title} ». Tu peux reprendre là où tu en étais ou tout recommencer.</p>",
        "completed.title": "Leçon terminée",
        "completed.body": "<p>Tu as déjà terminé ta première leçon. Tu peux la recommencer depuis le début.</p>",
        "comingSoon.title": "La suite arrive bientôt",
        "comingSoon.body": "<p>Les prochaines étapes du tutoriel sont en préparation. Ta progression est enregistrée.</p>",
        "error.title": "Le tutoriel a rencontré un problème",
        "error.body": "<p>{message}</p>",

        "welcome.title": "Bienvenue dans le tutoriel OpenBoard",
        "welcome.body": "<p>Ici, tu vas apprendre à utiliser OpenBoard à son plein potentiel pédagogique.</p><p>On va créer ensemble une leçon interactive pour commencer à explorer.</p>",

        "selectPen.title": "Le stylo",
        "selectPen.body": "<p>Commence par prendre le <strong>stylo</strong> pour écrire ton titre.</p>",
        "selectPen.done": "Bravo, le stylo est prêt.",
        "selectPen.already": "Le stylo est déjà sélectionné.",

        "writeTitle.title": "Écris ton titre",
        "writeTitle.body": "<p>Écris le titre <strong>« Ma leçon de maths »</strong> dans la zone éclairée.</p>",
        "writeTitle.waiting": "Écris dans la zone éclairée.",
        "writeTitle.dot": "Écris ton titre en traçant les lettres.",
        "writeTitle.done": "Tu peux effacer pour recommencer. Clique sur <strong>Continuer</strong> quand tu as terminé.",
        "writeTitle.cleared": "La zone est effacée : écris à nouveau ton titre.",

        "selectLine.title": "L'outil ligne",
        "selectLine.body": "<p>Souligne ton titre avec l'outil <strong>ligne</strong>. Clique dessus.</p>",
        "selectLine.done": "C'est l'outil ligne.",
        "selectLine.already": "L'outil ligne est déjà sélectionné.",

        "underline.title": "Souligne ton titre",
        "underline.body": "<p>Maintenant, <strong>souligne ton titre</strong> en traçant une ligne juste en dessous.</p>",
        "underline.waiting": "Trace une ligne sous ton titre.",
        "underline.tool": "Utilise l'outil ligne pour souligner.",
        "underline.done": "Tu peux effacer pour recommencer. Clique sur <strong>Continuer</strong> quand tu as terminé.",
        "underline.cleared": "La ligne est effacée : souligne à nouveau ton titre.",

        "background.title": "Un fond quadrillé",
        "background.body": "<p>On fait des maths : quadrillons le tableau. Clique sur <strong>Fond</strong> et choisis un fond <strong>quadrillé blanc</strong>.</p>",
        "background.waiting": "Ouvre les fonds et choisis le quadrillage sur fond blanc.",
        "background.wrong": "Ce n'est pas celui-là : il faut un fond quadrillé blanc.",
        "background.dark": "Il faut un fond blanc : choisis le quadrillage sur fond clair.",
        "background.done": "Ton tableau est quadrillé.",

        "exercise.title": "Un coup de pouce",
        "exercise.body": "<p>Je prépare l'exercice pour toi : une droite graduée de 0 à 1, trois repères en V et trois nombres à placer.</p>",
        "exercise.creating": "Création de l'exercice…",
        "exercise.failed": "L'exercice n'a pas pu être créé : {message}",

        "ready.title": "L'exercice est prêt",
        "ready.body": "<p>Voilà ton exercice. Tu vas maintenant prendre la place de l'élève et placer les nombres sur la droite graduée.</p>",

        "interact.title": "Le doigt magique",
        "interact.body": "<p>Pour manipuler des éléments sur le tableau, prends le <strong>doigt magique</strong> : il déplace un élément sans toucher ni modifier les autres. Parfait pour les élèves !</p><p>Clique sur le doigt.</p>",
        "interact.done": "Le doigt magique est prêt.",
        "interact.already": "Le doigt magique est déjà sélectionné.",

        "place.title": "Place les nombres",
        "place.body": "<p>Fais glisser chaque nombre sur le bon <strong>V</strong> au-dessus de la droite graduée.</p>",
        "place.mark": "Dépose le nombre sur un des V.",
        "place.progress": "{placed} nombre(s) sur 3 bien placé(s).",
        "place.wrong": "{number} n'est pas encore au bon endroit.",
        "place.missing": "Un nombre a disparu : annule ta dernière action pour le retrouver.",
        "place.done": "Bravo, tous les nombres sont bien placés !",

        "done.title": "Bravo pour ta première leçon !",
        "done.body": "<p>Avec OpenBoard, les leçons deviennent plus visuelles et plus interactives !</p>",

        "next.title": "Bravo pour cette première étape !",
        "next.body": "<p>On peut maintenant explorer plus en détail les fonctionnalités du logiciel, ou reprendre plus tard.</p>",
        "todo.1": "Ma première leçon interactive",
        "todo.2": "À définir",
        "todo.3": "À définir",
        "todo.4": "À définir",
        "todo.5": "À définir"
    });
})();
