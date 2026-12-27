---
id: live
title: Routage en direct et remplacement de modules
description: Suivre les notes tenues, renvoyer les valeurs aux contrôleurs et remplacer un effet à plusieurs ports.
section: Guides
order: 4.5
sourceRevision: 1
parent: midi
previous: midi
next: plugins
kind: guide
---

## Essayer le clavier sans périphérique {#keyboard}

Jouez la touche 48 avec une transposition de +12. La basse reçoit la note 60. Sans lâcher la touche, passez à +7 et changez le programme de voix. Quand vous relâchez la touche, la basse doit recevoir un relâchement pour la note **60**. Recalculer la note avec la nouvelle règle donnerait 55 et laisserait sonner la note 60.

L’exemple `cyaudio_live_keyboard` simule cette séquence par blocs de 10 ms. Il utilise uniquement `CyAudioCore::Core` et des [sources compatibles de CyDSP](doc:setup#requirements). Sous Windows x64, placez les dossiers CyDSP et CyAudioCore côte à côte et lancez ces commandes depuis le dossier CyAudioCore.

```sh
cmake -S . -B build/live -G "Visual Studio 17 2022" -A x64 "-DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP" -DCYAUDIOCORE_BUILD_LIVE_EXAMPLE=ON
cmake --build build/live --config Release --target cyaudio_live_keyboard
./build/live/Release/cyaudio_live_keyboard.exe
```

Repérez les messages `one 60, released` et `All as expected.` dans la console. Le rendu se fait en mémoire, sans son dans les haut-parleurs. Le scénario se trouve dans `examples/LiveKeyboard.cpp` et le moteur dans `examples/LiveKeyboard.h`.

## Acheminer les événements de chaque bloc {#routing}

Préparez les entrées, le tampon d’événements, le routeur, les règles et les instruments avant de lancer l’audio. Conservez le même `EventRouter` quand vous changez de règle. Il mémorise les destinations de chaque attaque.

1. Attribuez un seul producteur à chaque port de `MidiInputBank`. Horodatez les octets MIDI avec `ingest`, les paquets UMP avec `ingestUmp` et les commandes déjà décodées par l’application avec `ingestControl`.
2. Sur le thread audio, réinitialisez le `ProcessEventBuffer` préparé et appelez une fois `bank.collect(anchor, frames, events)`. Les événements sont ajoutés par trame, puis par port et par ordre d’arrivée. Si l’appel renvoie `update_queue_full`, traitez les événements recueillis. Les autres restent en file.
3. Appelez `router.begin(frames)` puis transmettez les événements à `EventChain::process` avec le routeur dans le contexte. Dans une règle, utilisez `send` pour les attaques, `follow` pour l’expression par note et `release` pour les relâchements. Passez chaque `router.output(i).events()` à la méthode `processEvents` de l’instrument correspondant.
4. À la déconnexion, appelez `invalidate(port)` depuis le producteur. Le flux d’événements typés transmet `sourceReleased` au routeur. Il libère les notes et pédales de ce port pendant que les autres musiciens continuent de jouer.

Pour les retours, videz `ControlOutbox` sur le thread de contrôle. Consultez `ControlFeedback::accept` avant d’appliquer un changement et publiez la valeur réellement utilisée par l’hôte. Conservez l’origine pour éviter un écho vers le contrôleur émetteur. Si l’hôte corrige la valeur, publiez la correction avec `hostOrigin` pour que l’émetteur la reçoive aussi.

## Remplacer un effet à plusieurs ports {#ports}

Pour un compresseur avec une entrée stéréo et une entrée latérale mono, déclarez deux ports d’entrée et une sortie stéréo. Utilisez `AudioPort::named` pour une disposition d’enceintes ou `AudioPort::discrete` pour des canaux indépendants. Conservez les tableaux de ports pendant toute la durée de vie du module.

| Étape | Action |
| --- | --- |
| Préparer l’hôte | Passez `ProcessModuleOptions` à `ProcessModuleHost::prepare`. Définissez `inputs`, `outputs` et la latence maximale `latencyFrames` de l’ensemble des versions. |
| Préparer chaque version | Faites correspondre `ProcessModule::inputs` et `outputs` aux ports de l’hôte dans le même ordre, avec les mêmes identifiants, nombres de canaux et formats. Indiquez la latence propre à la version dans `timing.latencyFrames`. |
| Traiter un bloc | Remplacez `view.input` et `view.output` par `view.inputs[0].audio` et `view.outputs[0].audio`. Vérifiez `view.inputs[1].connected` avant d’utiliser l’entrée latérale. Une entrée connectée peut être silencieuse (`silent`). |
| Publier un changement | Appelez `publish` avec un numéro de révision croissant sur le thread de contrôle. Si l’appel réussit, l’hôte prend possession de la version. Appelez régulièrement `collect` sur ce thread pour libérer les anciennes versions. |

Pendant le fondu, l’hôte aligne les deux sorties sur sa latence fixe. Seule la nouvelle version reçoit les événements. Si `publish` renvoie `channel_mismatch`, vérifiez les ports. Pour `block_too_large`, vérifiez la latence maximale. En cas de refus, la version en place continue de jouer et vous restez responsable de la destruction du module refusé.

Utilisez `EventModuleHost` pour les règles de routage et `VoiceModuleHost` pour les programmes de voix. Installez une seule fois le moteur de rendu de l’hôte de voix avant de jouer. Un appel à `Synthesizer::setRenderer` pendant que des voix sonnent renvoie `transition_in_progress`.

## Répartir les tâches de rendu indépendantes {#crew}

Démarrez `RenderCrew` sur le thread de contrôle quand l’audio est à l’arrêt. Prenez `recommendedHelpers()` comme point de départ. Dans `run`, confiez à chaque tâche un tampon de piste distinct et mélangez-les au retour de l’appel. Le thread appelant exécute lui aussi des tâches et leur ordre peut varier. Limitez la durée de chaque tâche et évitez toute allocation, tout verrou et toute entrée-sortie. Arrêtez l’équipe une fois le rendu terminé. Pour lire et écrire des fichiers, utilisez [StreamService](doc:sources#shared).
