---
id: quickstart
title: Premier bloc audio
description: Compiler une petite application et vérifier son premier rendu sans périphérique.
section: Guides
order: 1.5
sourceRevision: 1
parent: setup
previous: setup
next: audio
kind: guide
---

## Objectif et prérequis {#goal}

Rendre 64 trames stéréo à 48 kHz depuis la mémoire, puis vérifier le premier échantillon de sortie. Il vous faut un compilateur C++20, CMake 3.24+ et les paquets CyAudioCore/CyDSP installés avec des versions compatibles, selon [Compiler et lier](doc:setup#build). Cet exercice n’ouvre aucun périphérique physique, fichier ou plugin. La réussite se traduit par un code de sortie `0` ; le programme n’affiche rien et ne produit aucun son.

## Créer l’application {#project}

```steps
{"items":[{"title":"Créer un dossier séparé","body":"Créez un dossier `MyAudioApp` hors des sources de la bibliothèque. Enregistrez-y l’[exemple CMake](doc:setup#link) sous le nom `CMakeLists.txt`.","result":"Le dossier contient la définition de compilation de votre application, liée à `CyAudioCore::CyAudioCore`.","troubleshooting":"Si CMake signale ensuite une source absente, vérifiez le nom `CMakeLists.txt` et exécutez les commandes depuis `MyAudioApp`."},{"title":"Ajouter l’exemple complet","body":"Copiez l’exemple complet [Rendre en mémoire](doc:setup#first-block) dans `main.cpp`, à côté de `CMakeLists.txt`.","result":"Le code prépare deux buffers, une source mémoire et un transport, demande la lecture et rend un bloc.","troubleshooting":"Utilisez l’exemple complet, avec son en-tête public. Recompilez les en-têtes et archives correspondants en cas d’erreur d’ABI ou de symbole non résolu."}]}
```

## Configurer, compiler et exécuter {#run}

Depuis `MyAudioApp`, utilisez cet exemple Windows x64. Remplacez `C:/SDK/CyAudio` par le préfixe d’installation absolu contenant les deux paquets. S’ils sont dans des préfixes distincts, fournissez les deux dans la valeur de `CMAKE_PREFIX_PATH`, entre guillemets et séparés par un point-virgule.

```sh
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_PREFIX_PATH="C:/SDK/CyAudio"
cmake --build build --config Release
```

Exécutez le programme et consultez son code de sortie dans PowerShell :

```powershell
.\build\Release\MyAudioApp.exe
$LASTEXITCODE
```

**Résultat attendu :** `0`. Le premier échantillon vaut `0.25f`. Le code `1` indique un échec de préparation des buffers, `2` l’échec d’une opération de la source ou du transport, et `3` un échantillon inattendu. Pendant le débogage, séparez les vérifications combinées et examinez le `Status` exact hors du traitement audio. Pour les erreurs de configuration, consultez le [dépannage des paquets](doc:troubleshooting#cmake).

## Comprendre le résultat {#understand}

```diagram
{"type":"flow","title":"Préparer une fois, rendre un bloc","description":"La préparation prend en charge l’allocation. La source emprunte des échantillons immuables ; le transport écrit dans une sortie déjà préparée.","nodes":[{"id":"samples","label":"Échantillons préparés","x":0,"y":0},{"id":"source","label":"MemoryAudioSource","x":260,"y":0},{"id":"transport","label":"AudioTransport","x":520,"y":0},{"id":"output","label":"Sortie préparée","x":780,"y":0}],"edges":[{"from":"samples","to":"source","label":"emprunt"},{"from":"source","to":"transport","label":"lecture"},{"from":"transport","to":"output","label":"rendu"}]}
```

La source contient 128 trames par canal et la sortie en contient 64. `enqueue(play)` demande la lecture ; `process` applique cette demande et rend le premier bloc. Les buffers d’échantillons vivent plus longtemps que la source et le transport ; la source reste valide pendant son utilisation par le transport. La préparation peut allouer ; les rendus préparés successifs réutilisent le stockage.

La valeur constante facilite l’inspection du résultat. Utilisez un signal audio adapté lorsque vous passez à un périphérique de sortie. L’[exemple de périphérique silencieux](doc:audio#callback) explique le cycle de vie du périphérique ; raccorder ce transport à son callback est une étape d’intégration applicative. Continuez avec les [périphériques audio](doc:audio), la [lecture de fichiers](doc:sources#playback) ou la [propriété des ressources et les erreurs](doc:lifecycle).
