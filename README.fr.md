<table width="100%">
  <tr>
    <td width="300" align="left" valign="top">
      <a href="https://mrmybal.github.io/CyAudioCore/#/fr/overview">Manuel</a><br>
      <a href="https://github.com/MrMybal/CyAudioCore">Dépôt</a><br><br>
      <sub>README</sub><br>
      <a href="README.md">English</a> · <a href="README.fr.md">Français</a>
    </td>
    <td width="400" align="center" valign="middle"><strong>CyAudioCore</strong><br><sub>C++20 audio</sub></td>
    <td width="300" align="right" valign="top">
      <p><sub>Licence de la bibliothèque</sub><br><a href="LICENSE"><strong>MIT</strong></a></p>
      <p><sub>Version</sub><br><a href="VERSION.fr.md"><strong>0.2.1</strong></a><br><strong><sub>En dévelop&shy;pement</sub></strong></p>
    </td>
  </tr>
</table>

<h1 align="center">CyAudioCore</h1>

Bibliothèque audio C++20 pour les développeurs de moteurs audio, de stations de travail et d’applications musicales. Elle fournit les périphériques, fichiers, MIDI, transport, instruments et hôtes de plugins, avec CyDSP pour le calcul numérique.

> **EN DÉVELOPPEMENT · 0.2.1**
>
> Vous pouvez désormais déplacer le point de partage d’un clavier pendant une note, remplacer un effet à plusieurs ports entre deux blocs et modifier la carte de temps d’un clip en pleine lecture. Les [notes de version](VERSION.fr.md) détaillent les changements d’API, les correctifs des codecs et les limites connues.
>
> **Avant la mise à jour**, vérifiez que vous disposez de CyDSP 0.6.x ou 0.7.x. Recompilez ensemble CyAudioCore, vos sources et processeurs d’étirement personnalisés, votre application et les workers de plugins du protocole 5. Suivez les [étapes de migration](https://mrmybal.github.io/CyAudioCore/#/fr/setup/upgrade) même si les numéros de version concordent. Certains anciens exports Ogg Vorbis multicanaux doivent être refaits.

## À propos de CyAudioCore

Assemblez un flux audio depuis une source en mémoire ou un fichier, pilotez sa lecture et son enregistrement, raccordez les entrées MIDI et hébergez des plugins. Les modules se lient comme des bibliothèques statiques ; l’application choisit son interface graphique et son ordonnanceur.

Les buffers, vues et traitements numériques sont ceux de CyDSP. Les SDK de périphériques, codecs et plugins restent privés. Préparez les ressources sur le thread de contrôle avant le traitement audio ; conservez les objets et buffers empruntés pendant toute leur utilisation.

## Prendre en main la bibliothèque

Commencez par [compiler et lier](https://mrmybal.github.io/CyAudioCore/#/fr/setup), puis suivez le tutoriel [Premier bloc audio](https://mrmybal.github.io/CyAudioCore/#/fr/quickstart). Il vérifie un rendu en mémoire avant de connecter l’audio ou de charger des plugins. Le [dépannage](https://mrmybal.github.io/CyAudioCore/#/fr/troubleshooting) part des erreurs CMake, du silence, des underruns et des problèmes de workers.

Essayez l’[exemple de clavier en direct](https://mrmybal.github.io/CyAudioCore/#/fr/live/keyboard) pour suivre le routage dans le journal des événements. Il utilise une horloge simulée et effectue le rendu en mémoire. Le [moteur de l’exemple](examples/LiveKeyboard.h) se lie uniquement à `CyAudioCore::Core`.

Ouvrez le [lecteur hors ligne](Documentation/Documentation.html#/fr/overview) depuis les sources ou une installation locale. Conservez le dossier `Documentation/` complet. La lecture ne nécessite ni serveur ni Node.js.

## Fonctionnalités

- **Périphériques audio** avec miniaudio ou PortAudio en option. [VirtualAudioIo](https://mrmybal.github.io/CyAudioCore/#/fr/audio/virtual) relie des appareils dotés d’horloges indépendantes à un même ensemble de canaux.
- **Jeu en direct** avec routage MIDI, retour vers les surfaces de contrôle et remplacement à chaud des règles, des voix et des [effets à plusieurs ports](https://mrmybal.github.io/CyAudioCore/#/fr/live/ports).
- **Threads partagés** pour répartir les tâches indépendantes d’un bloc avec `RenderCrew` et mutualiser les accès aux fichiers des lecteurs et enregistreurs avec [StreamService](https://mrmybal.github.io/CyAudioCore/#/fr/sources/shared).
- **MIDI** : périphériques et reconnexion, MIDI 1, MPE, UMP/MIDI 2, MIDI-CI et échange de propriétés.
- **Fichiers et sources** avec codecs, métadonnées, proxys PCM, cache de formes d’onde, [conversion multicanale](https://mrmybal.github.io/CyAudioCore/#/fr/sources/formats) et enregistrement en arrière-plan. `ReadAheadSource` suit les [modifications de la carte de temps](https://mrmybal.github.io/CyAudioCore/#/fr/sources/live-map) et intègre les modes `beats` et `texture` avec CyDSP 0.7.
- **Transport et instruments** : lecture, pause, recherche, boucles, tempo, synthèse polyphonique et orchestration des voix CyDSP.
- **Plugins** : CLAP principal, VST3/LV2/JSFX sur choix explicite ; paramètres, états, presets et éditeurs natifs. Veille automatique CLAP et effets VST3 compatibles ; politiques explicites pour les autres processeurs.
- **Isolation** : scans et instances de plugins dans des processus séparés. Le mode pipelined ajoute un bloc ; le mode même cycle utilise `submit`/`collect`/`discard` avec un ordonnanceur applicatif.

---

## Installation

Utilisez CMake 3.24+, un compilateur C++20 et les sources ou un paquet de CyDSP 0.6.x ou 0.7.x, à obtenir séparément. La compilation de référence sous Windows x64 utilise CyDSP 0.7.0 à la révision `1506065`.

**Vous compilez depuis les dépôts publics ?** Le 27 décembre 2026, le [dépôt CyDSP](https://github.com/MrMybal/CyDSP) proposait encore la version 0.4.7. Si vous ne disposez que de cette version, associez [CyAudioCore `b53c654`](https://github.com/MrMybal/CyAudioCore/tree/b53c65467db4f815b2e036e92d937cb67f035e14) à [CyDSP `478a171`](https://github.com/MrMybal/CyDSP/tree/478a1715ad2cb8857eb67b3444c92640e577c6b8). Ces révisions précèdent les nouveaux services de jeu en direct et les derniers correctifs des codecs.

Avec les paquets CyAudioCore et CyDSP installés dans le même préfixe, ajoutez ceci au `CMakeLists.txt` de votre application :

```cmake
cmake_minimum_required(VERSION 3.24)
project(MyAudioApp LANGUAGES CXX)

find_package(CyAudioCore 0.2 CONFIG REQUIRED)
add_executable(MyAudioApp main.cpp)
target_link_libraries(MyAudioApp PRIVATE CyAudioCore::CyAudioCore)
```

Fournissez le préfixe d’installation avec `CMAKE_PREFIX_PATH`. Vous pouvez aussi lier uniquement les cibles nécessaires : `CyAudioCore::Core`, `Files`, `Devices`, `Sources` ou `Plugins`. Voir les [modules](docs/Modules.md).

## Sources, compilation et bibliothèques nécessaires

Les sources sont dans le [dépôt CyAudioCore](https://github.com/MrMybal/CyAudioCore). Fournissez séparément un checkout de [CyDSP](https://github.com/MrMybal/CyDSP). Cet exemple Windows utilise deux dossiers voisins :

```sh
cmake -S . -B build/release -G "Visual Studio 17 2022" -A x64 "-DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP" -DCYAUDIOCORE_BUILD_PLUGIN_WORKER=ON
cmake --build build/release --config Release
cmake --install build/release --config Release --prefix build/install
```

La configuration ne télécharge aucune dépendance. Les bibliothèques de production sont statiques ; les tests, mesures et vérifications de compilation sont désactivés par défaut. Les backends natifs demandent leurs SDK système.

| Option CMake | Défaut | Utilisation |
| --- | --- | --- |
| `CYAUDIOCORE_CYDSP_SOURCE_DIR` | Vide | Checkout CyDSP explicite ; sinon paquet installé |
| `CYAUDIOCORE_CYDSP_SERIES` | `0.7;0.6` | Ordre de recherche des paquets CyDSP installés |
| `CYAUDIOCORE_BUILD_LIVE_EXAMPLE` | OFF | Construit l’exemple `cyaudio_live_keyboard` sans périphérique |
| `CYAUDIOCORE_WITH_PORTAUDIO` | OFF | Ajoute le fournisseur PortAudio à `Devices` |
| `CYAUDIOCORE_BUILD_PLUGIN_WORKER` | OFF | Construit et installe l’exécutable `cyaudio_plugin_worker` |
| `CYAUDIOCORE_ENABLE_INSIGHT` | OFF | Instrumente les implémentations avec une session CyInsightLib pilotée par l’application |
| `CYAUDIOCORE_BUILD_INSIGHT_EXAMPLE` | OFF | Construit l’exemple de capture sans périphérique ; nécessite insight ON |
| `CYAUDIOCORE_BUILD_FILES`, `CYAUDIOCORE_BUILD_DEVICES`, `CYAUDIOCORE_BUILD_SOURCES`, `CYAUDIOCORE_BUILD_PLUGINS` | ON | Active les modules correspondants |

Indiquez dans `PluginIsolationOptions::workerExecutable` le chemin absolu du nouvel exécutable `cyaudio_plugin_worker`. Les fournisseurs intégrés exigent un worker dont l’ABI et le protocole correspondent à ceux de la bibliothèque. Votre application gère les échéances audio. Un processus séparé isole les plantages sans garantir le temps d’exécution du code tiers.

Voir la [sélection miniaudio/PortAudio et les dépendances des backends](https://mrmybal.github.io/CyAudioCore/#/fr/audio/providers), les [contrats CLAP](https://mrmybal.github.io/CyAudioCore/#/fr/clap) et la [configuration des workers](https://mrmybal.github.io/CyAudioCore/#/fr/workers).

---

L’[intégration CyInsightLib](docs/CyInsightIntegration.md) réunit les temps de
l’application, de CyAudioCore et de CyDSP instrumenté dans une session commune.
L’application pilote la capture et la collecte hors du callback audio.
Les compilations instrumentées demandent CyInsightLib 0.1.1 ou ultérieur.

## Licence

CyAudioCore utilise la [licence MIT](LICENSE). Les dépendances conservent leurs propres conditions ; gardez les notices complètes lors de la distribution. Le [guide des licences](docs/Licensing.md) et le [manifeste de provenance](third_party/manifest.json) détaillent les composants et leurs révisions.

| Bibliothèque · sources | Licence · texte | Utilisation / périmètre |
| --- | --- | --- |
| [CyDSP](https://github.com/MrMybal/CyDSP) | MIT | Dépendance numérique séparée, nécessaire à tous les modules. |
| [miniaudio](https://github.com/mackron/miniaudio) | [MIT-0](third_party/licenses/miniaudio.txt) | Fournisseur privé d’entrées/sorties audio utilisé par défaut. |
| [PortAudio](https://github.com/PortAudio/portaudio) | [MIT](third_party/licenses/portaudio.txt) | Fournisseur privé d’entrées/sorties audio statique, optionnel. |
| [rtmidi](https://github.com/thestk/rtmidi) | [MIT](third_party/licenses/rtmidi.txt) | Backend privé des périphériques MIDI 1. |
| [choc](https://github.com/Tracktion/choc) | [ISC AND BSD-3-Clause AND LicenseRef-minimp3-Public-Domain](third_party/licenses/choc.txt) | Codecs audio privés et composants permissifs embarqués. |
| [windows-midi](https://github.com/microsoft/MIDI) | [MIT](third_party/licenses/windows-midi.txt) | Déclarations privées Windows MIDI Services et builders MIDI 2 portables. |
| [clap](https://github.com/free-audio/clap) | [MIT](third_party/licenses/clap.txt) | Interfaces privées CLAP 1.2.10 ; hôte de plugins principal. |
| [vst3-interfaces](https://github.com/steinbergmedia/vst3_pluginterfaces) | [MIT](third_party/licenses/vst3-interfaces.txt) | Interfaces privées VST3 et implémentation ABI minimale. |
| [lv2](https://github.com/lv2/lv2) | [ISC](third_party/licenses/lv2.txt) | Interfaces privées des plugins LV2. |
| [lilv](https://github.com/lv2/lilv) | [ISC](third_party/licenses/lilv.txt) | Découverte et hébergement LV2 privés. |
| [serd](https://github.com/drobilla/serd) | [ISC](third_party/licenses/serd.txt) | Analyse RDF/Turtle privée pour LV2. |
| [sord](https://github.com/drobilla/sord) | [ISC](third_party/licenses/sord.txt) | Indexation RDF privée pour LV2. |
| [sratom](https://github.com/lv2/sratom) | [ISC](third_party/licenses/sratom.txt) | Sérialisation Atom/RDF privée pour LV2. |
| [zix](https://github.com/drobilla/zix) | [ISC](third_party/licenses/zix.txt) | Primitives privées utilisées par LV2. |
| [ysfx](https://github.com/jpcima/ysfx) | [Apache-2.0 AND Zlib AND MIT AND ISC AND (GPL-2.0-or-later WITH Bison-exception-2.2)](third_party/licenses/ysfx.txt) | Runtime privé JSFX/EEL2 ; les composants embarqués et l’exception du parseur Bison conservent leurs notices complètes. |
| [CyDoc 0.2.0](https://github.com/MrMybal/CyDoc/tree/9837f815cdaa67e3206f68e15d04f4700f040dbf) | [MIT](Documentation/DocData/assets/licenses/CyDoc.txt) | Lecteur de documentation et génération uniquement ; indépendant du runtime audio. |

## Références et liens

- [Manuel](https://mrmybal.github.io/CyAudioCore/#/fr/overview)
- [Architecture](docs/Architecture.md)
- [Jeu en direct et remplacement à chaud](docs/LiveServices.fr.md)
- [Threads partagés, nombreux fichiers et plusieurs appareils](docs/SharedServices.fr.md)
- [Dépôt des sources](https://github.com/MrMybal/CyAudioCore)
- [Suivi des problèmes](https://github.com/MrMybal/CyAudioCore/issues)
