---
id: setup
title: Compiler et lier
description: Installer les bibliothèques statiques et rendre un premier bloc.
section: Guides
order: 1
sourceRevision: 12
parent: overview
previous: overview
next: quickstart
kind: guide
---

Après l’installation, suivez [Premier bloc audio](doc:quickstart) pour compiler et exécuter l’exemple de cette page. Le rendu en mémoire permet de vérifier l’intégration avant de connecter un périphérique. Les [options HRTF/SOFA](doc:setup#hrtf) sont facultatives et peuvent attendre.



## Prérequis {#requirements}

Utilisez CMake 3.24+, un compilateur C++20 et CyDSP 0.6.x ou 0.7.x. Obtenez CyDSP séparément. La compilation de référence utilise CyDSP 0.7.0 à la révision `1506065`. Le 27 décembre 2026, cette révision n’était pas encore dans le [dépôt public de CyDSP](https://github.com/MrMybal/CyDSP), dont la 0.4.7 n’est plus acceptée.

Choisissez la 0.7 pour les [modes intégrés beats et texture](doc:sources#stretch). Les deux séries prennent en charge les [formats de canaux nommés](doc:sources#formats). Le paquet installé de Core demande la version exacte de CyDSP utilisée pour le compiler. Utilisez des en-têtes, des archives statiques, un runtime C++ et une architecture cible cohérents dans toute l’application.

Le traçage optionnel demande CyInsightLib 0.1.1 ou ultérieur dans une installation commune. Activez `CYAUDIOCORE_ENABLE_INSIGHT` et `CYDSP_ENABLE_INSIGHT` lors de la compilation des archives ; l’application possède la session et collecte hors du callback audio. Les deux options sont désactivées par défaut. Lors d’une mise à jour, recompilez tous les modules instrumentés avec les mêmes en-têtes et archives du runtime.

## Mettre à jour une installation existante {#upgrade}

CyDSP 0.3, 0.4 et 0.5 ne sont plus acceptés. Installez CyDSP 0.7, ou 0.6, puis recompilez ensemble les composants suivants. CMake cherche d’abord la 0.7. Un dossier de compilation déjà configuré garde l’ancienne liste dans son cache : donnez-lui une fois `-DCYAUDIOCORE_CYDSP_SERIES="0.7;0.6"`. Si vous venez de CyAudioCore 0.1, commencez par demander la version 0.2 du paquet dans CMake.

1. Recompilez CyDSP, par exemple à partir de la [révision de référence](doc:setup#requirements).
2. Recompilez Core, toutes les bibliothèques qui implémentent `AudioSource` et l’application. L’ajout de la méthode virtuelle [setLoop](doc:sources#loops) modifie l’interface binaire. Les méthodes `setLoop` et `skipUnderrun` sont vides par défaut. Les sources qui n’utilisent aucune de ces notifications peuvent donc conserver leur code.
3. Si vous hébergez des plugins, recompilez et remplacez [l’exécutable du worker](doc:plugins#load). Vérifiez que `PluginIsolationOptions::workerExecutable` pointe vers le nouveau binaire. Un worker compilé pour le protocole 4 est incompatible avec un hôte qui utilise le protocole 5.
4. Recompilez les implémentations personnalisées de `SourceStretchProcessor` pour les nouvelles méthodes virtuelles `inputLookahead` et `reset`. Les deux ont une implémentation par défaut. Recompilez aussi les composants qui utilisent `ProcessEvent`, `SynthVoiceRenderer`, `SynthVoiceInfo`, `ReadAheadOptions`, `ImpulseLoadOptions` ou `Synthesizer::setSample`.
5. Si vous utilisez `ProcessModule`, [déclarez les ports et adaptez les vues des blocs](doc:live#ports) avant de compiler. Vérifiez [l’ordre des canaux des fichiers multicanaux existants](doc:sources#formats) avant de les lire.

## Compiler les sources {#build}

Depuis le dossier CyAudioCore, avec un checkout CyDSP voisin sous Windows x64 :

```sh
cmake -S . -B build/release -G "Visual Studio 17 2022" -A x64 "-DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP" -DCYAUDIOCORE_BUILD_PLUGIN_WORKER=ON
cmake --build build/release --config Release
cmake --install build/release --config Release --prefix build/install
```

`CYAUDIOCORE_CYDSP_SOURCE_DIR` consomme explicitement ce checkout. Sans ce chemin, CMake cherche un paquet CyDSP installé ; le projet parent peut aussi fournir une cible `CyDSP::CyDSP` existante. La configuration ne télécharge rien. Les bibliothèques de production sont statiques ; tests et mesures restent optionnels. Les backends système demandent leurs SDK natifs.

`CYAUDIOCORE_BUILD_PLUGIN_WORKER=ON` construit et installe `cyaudio_plugin_worker` sans l’exécuter. Activez `CYAUDIOCORE_WITH_PORTAUDIO=ON` pour ajouter ce [fournisseur audio](doc:audio#providers). `Sources` exige `Files` et utilise la cible de stretching optionnelle de CyDSP quand elle est disponible.

## Lier une application {#link}

Avec les paquets installés dans un préfixe commun, placez ceci à côté de `main.cpp` :

```cmake
cmake_minimum_required(VERSION 3.24)
project(MyAudioApp LANGUAGES CXX)
find_package(CyAudioCore 0.2 CONFIG REQUIRED)
add_executable(MyAudioApp main.cpp)
target_link_libraries(MyAudioApp PRIVATE CyAudioCore::CyAudioCore)
```

Renseignez `CMAKE_PREFIX_PATH` avec le préfixe d’installation à la configuration de votre application. La cible d’agrégation lie les modules présents dans ce paquet. Demandez les modules nécessaires par `find_package(... COMPONENTS Core Files Devices Sources Plugins)` ou liez leurs [cibles individuelles](doc:api#modules).

## Rendre en mémoire {#first-block}

Ce `main.cpp` complet n’ouvre ni périphérique ni fichier. La préparation alloue le stockage ; le transport lit une source en mémoire empruntée.

```cpp
#include <cyaudio/sources/AudioTransport.h>

int main() {
    using namespace cyaudio;
    AudioBuffer<float> samples, output;
    if (samples.resize(2, 128) != Status::ok ||
        output.resize(2, 64) != Status::ok) return 1;
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (auto& sample : samples.block().channel(ch)) sample = .25f;
    MemoryAudioSource<float> source;
    AudioTransport<float> transport;
    if (source.prepare(samples.block(), 48000) != Status::ok ||
        transport.prepare({48000, 64, 2}, source) != Status::ok ||
        transport.enqueue({TransportAction::play}) != Status::ok ||
        transport.process(output.block()) != Status::ok) return 2;
    return output.block().channel(0)[0] == .25f ? 0 : 3;
}
```

La source doit vivre plus longtemps que le transport et ses échantillons doivent rester immuables. Dans un callback, réutilisez la sortie préparée et vérifiez chaque statut retourné. Continuez avec les [périphériques audio](doc:audio) ou la [lecture de fichiers](doc:sources).

## Assets HRTF et SOFA optionnels {#hrtf}

Avec CyDSP, préparez les banques HRTF, HRIR analytiques et décodeurs HOA par son API publique, puis utilisez leurs appels `process` dans vos callbacks de graphe. La préparation appartient au thread de contrôle. Transmettez au graphe la latence et la traîne annoncées par le processeur ; la conception HOA spectrale et les politiques de délai fractionnaire peuvent ajouter de la latence. Core ne choisit pas de profil de qualité spatiale et n’applique pas automatiquement de rendu.

La préparation des HRTF conserve les temps d’arrivée mesurés par défaut. Activez explicitement `HrtfPreparation::removeCommonDelay` pour retirer le délai acoustique minimal de toute la banque. `HrtfSet::removedCommonDelayFrames()` indique l’avance en trames à la fréquence d’échantillonnage cible, indépendamment de la latence du rendu. Retirer ce délai commun préserve les écarts de temps entre les oreilles et entre les directions. `HrirRenderConfig` sélectionne à la préparation une convolution directe, FFT ou automatique, sans ajouter de latence de bloc.

Le processeur expérimental `NeuralBinaural` utilise un `NeuralHrtfModel` chargé séparément ; Core ne choisit ni ne charge de modèle entraîné. Chargez les poids et préparez le rendu hors du traitement audio, gardez le taux du modèle cohérent et prévoyez le coût des mises à jour de design, y compris leur rejeu borné de l’historique.

Les assets HRTF décodés/cache et les lecteurs SOFA sont des cibles CyDSP séparées et optionnelles. Pour une compilation depuis les sources, `CYDSP_BUILD_HRTF_ASSETS=ON` active `CyDSP::HrtfAssets` ; `CYDSP_BUILD_SOFA=ON` active aussi `CyDSP::Sofa`. Les deux sont désactivés par défaut. Le lecteur compact se sélectionne par `CYDSP_SOFA_COMPACT` ; le lecteur complet exige l’option explicite `CYDSP_SOFA_COMPLETE` et les SDK externes HDF5/ZLIB. Obtenez les jeux de données séparément et conservez leurs licences ainsi que les notices distribuées avec CyDSP.

La sélection SADIE II fournie par CyDSP est séparée de ses archives statiques. `CYDSP_INSTALL_HRTF_DATA=ON` installe explicitement ces mesures sous Apache-2.0 avec leurs notices originales ; cette option est désactivée par défaut. Le paquet CyDSP installé expose alors `CyDSP_HRTF_DATA_DIR`. Ce choix n’active pas de lecteur SOFA et ne sélectionne pas de processeur spatial.

Pour un Core installé, compilé contre un CyDSP avec SOFA activé :

```cmake
find_package(CyAudioCore 0.2 CONFIG REQUIRED)
find_package(CyDSP ${CyAudioCore_CYDSP_VERSION} EXACT CONFIG REQUIRED COMPONENTS Sofa)
target_link_libraries(MyAudioApp PRIVATE CyAudioCore::CyAudioCore CyDSP::Sofa)
```

L’agrégat de Core ne lie pas le lecteur. L’hôte importe explicitement depuis la mémoire et prépare les données avant le traitement ; l’accès aux fichiers, la propriété et le choix du jeu de données restent sa responsabilité.
