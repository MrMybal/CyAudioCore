# CyInsightLib dans CyAudioCore

`CYAUDIOCORE_ENABLE_INSIGHT=ON` instrumente les implémentations de Core, Devices,
Files, Sources et Plugins. L'application, CyAudioCore et CyDSP peuvent ainsi
produire des portées dans une seule session. Les bibliothèques de production
restent statiques. L'option vaut `OFF` par défaut, sans en-tête, recherche CMake,
runtime ou téléchargement CyInsightLib. Les API publiques restent identiques.

## Dépendance commune

Cette intégration suit le [guide amont figé](https://github.com/MrMybal/CyInsightLib/blob/3f8c9f4273372006e6fb051f60b3a90e4671e704/docs/Integration.md)
et utilise la même révision que CyDSP : CyInsightLib 0.1.0,
[`fc67532b4e4d4a848820e537b594ccb003ef3895`](https://github.com/MrMybal/CyInsightLib/commit/fc67532b4e4d4a848820e537b594ccb003ef3895).
Le runtime est une dépendance séparée sous MIT, copyright (c) 2026 Cyberalien.
Aucun fichier amont n'est copié ou modifié dans CyAudioCore. Conserver sa notice
exacte `share/CyInsightLib/LICENSE` avec les distributions instrumentées.

Installer cette dépendance avec le même compilateur, ABI, architecture et runtime
C/C++ que l'application et CyDSP. Pour un exécutable et des archives statiques,
un runtime commun statique ou partagé convient. Pour plusieurs DLL ou plugins
instrumentés dans un processus, utiliser une seule bibliothèque partagée résolue
vers le même fichier par tous les modules. Sous Windows, déployer une seule
`CyInsightLib.dll` de la bonne configuration à côté de l'exécutable.

CyAudioCore consomme un package installé, ou une cible
`CyInsightLib::CyInsightLib` déjà fournie par le CMake parent. Le parent peut
utiliser la recette FetchContent figée du guide amont. L'intégration CyDSP actuelle
recherche son package installé lorsque son option est activée ; l'installation
commune est donc la recette directe pour les deux bibliothèques.

## Compiler et capturer

Depuis un checkout CyAudioCore voisin de CyDSP, avec un package CyInsightLib
compatible déjà installé :

```powershell
cmake -S . -B build/insight -G "Visual Studio 17 2022" -A x64 -DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP -DCMAKE_PREFIX_PATH=D:/deps/cyinsight -DCYAUDIOCORE_ENABLE_INSIGHT=ON -DCYDSP_ENABLE_INSIGHT=ON -DCYAUDIOCORE_BUILD_INSIGHT_EXAMPLE=ON
cmake --build build/insight --config Release
```

Avec un runtime partagé sous Windows, copier explicitement sa DLL dans
`build/insight/Release`, puis lancer l'exemple depuis un répertoire de capture :

```powershell
./build/insight/Release/cyaudio_insight_capture.exe capture.cytrace
```

L'[exemple](../examples/InsightCapture.cpp) rend 128 blocs en mémoire, sans
périphérique ni plugin étranger. Il crée la session, prépare un synthétiseur et
un Gain CyDSP, encadre chaque bloc par une frame et une portée applicative, puis
collecte hors du callback. Si la session ne démarre pas, le calcul audio continue
et l'erreur est signalée. `CYDSP_ENABLE_INSIGHT` est indépendant : l'activer pour
voir ses traitements internes dans la même capture. Les deux options doivent
être appliquées à la compilation de leurs archives ; un consommateur ne peut pas
retirer ou ajouter l'instrumentation d'une archive déjà construite.

Depuis une application utilisant les packages installés :

```cmake
find_package(CyAudioCore 0.2 CONFIG REQUIRED COMPONENTS Core)
find_package(CyInsightLib 0.1.0 CONFIG REQUIRED)
add_executable(MyAudioApp main.cpp)
target_link_libraries(MyAudioApp PRIVATE CyAudioCore::Core CyInsightLib::CyInsightLib)
```

Chaque module exporte sa dépendance statique transitive. Les packages instrumentés
exposent `CyAudioCore_INSIGHT_ENABLED=ON` et résolvent CyInsightLib ; les packages
ordinaires n'en ont pas besoin. L'application lie explicitement le runtime
lorsqu'elle utilise ses macros ou `cyi::Session`. Aucun mode de trace n'est imposé
aux en-têtes publics de CyAudioCore.

## Portées et responsabilités

| Module | Portées principales |
| --- | --- |
| Core | `AudioTransport` et `Synthesizer` : prepare/process/reset ; `MidiEventCollector` : prepare/collect/reset |
| Devices | Préparation et rendu de `AudioCallbackAdapter`, commun à miniaudio et PortAudio |
| Files | Ouverture, lecture, écriture, flush et fermeture des fichiers |
| Sources | Préparation, prefill, readAt et fermeture du read-ahead ; prepare/push/finish de l'enregistrement |
| Plugins | Activation, start/process/stop/reset, état et pompe du thread principal ; échanges hôte du worker |

Les noms commencent par `CyAudioCore.`. Les compteurs cumulés sur la session
`CyAudioCore.audio.callbacks`, `.errors`, `.xruns` et
`CyAudioCore.transport.underruns` agrègent toutes les instances du processus.
Un compteur d'erreurs correspond à une tranche de callback refusée ou à un échec
d'interleave ; le compteur de callbacks correspond au callback natif complet.
Les noms statiques ne contiennent ni chemin de fichier ni identifiant d'instance.
Ces portées ciblent les appels de service, sans événement par échantillon ou voix.

L'application possède l'unique `cyi::Session` du processus et décide de ses frames.
Les frames du runtime sont communes au processus : désigner un coordinateur de
frames et laisser les autres producteurs émettre leurs portées sans démarrer
des horloges de frames indépendantes.
Elle réalise `Start`, `Stop`, `Pump`, `Read` et les E/S sur le contrôle. Une chaîne
vide dans `Config::file` active seulement la collecte directe. Avec
`background_thread=true`, le collecteur appartient à la session de l'application ;
avec `false`, pomper depuis le contrôle. Fermer les portées et rejoindre les
producteurs, y compris les workers de sources/enregistrement, avant `Stop` et
avant de décharger des modules instrumentés. Ne pas piloter une session depuis
`DllMain` ou un destructeur statique de DLL.

Le callback préparé émet uniquement des événements à métadonnées statiques vers
les buffers préalloués du runtime figé. Il n'effectue ni collecte, ni formatage,
ni accès fichier. Les horodatages et atomiques ajoutent néanmoins un coût :
dimensionner `events_per_thread` pour le pic entre deux collectes et `max_threads`
pour le nombre total de threads observés sur la session. Surveiller `dropped`,
`oversized`, `live_dropped` et `Snapshot::error` hors audio. Les premières émissions
sur de nouveaux threads sont comprises dans l'audit d'allocations du banc.

La durée d'une portée de plugin inclut l'appel au plugin étranger ; elle ne lui
confère aucune garantie temps réel. Les portées `PluginWorker` mesurent le côté
hôte des échanges. Le processus worker est indépendant : sa session éventuelle
et son fichier appartiennent à son application. Il n'est pas fusionné
automatiquement dans la session de l'hôte.

## Validation explicite

Fournir un checkout amont non modifié à la révision indiquée, avec CMake et
Visual Studio 2022 sous Windows x64 :

```powershell
python scripts/validate_cyinsight.py --insight-source D:/deps/CyInsightLib
```

Le script ne télécharge rien. Il construit les runtimes statique et partagé,
exécute les tests amont puis le banc et toutes les régressions CyAudioCore,
compile chaque en-tête public, teste les packages installés déplacés et un
consommateur liant seulement Core. Une application parente fournit aussi un runtime
source non installé, avec les modules optionnels désactivés, et vérifie ses portées
Core dans sa session. Le mode OFF interdit la recherche CyInsightLib
et vérifie les symboles des cinq archives sous Windows. Les sorties float/double
des configurations ON/OFF et des consommateurs installés doivent être identiques
octet pour octet. `--runtime static` ou `--runtime shared` réduit la matrice.

Le banc vérifie aussi la hiérarchie des portées et frames dans un fichier relu
par `ReadTrace`, les compteurs d'erreur, les premières émissions sur de nouveaux
threads, la collecte concurrente, les capacités épuisées, les sessions successives,
l'échec d'ouverture de capture et le traitement sans session. Les capacités
volontairement insuffisantes doivent signaler des pertes sans empêcher l'audio.

Les artefacts et journaux sont conservés sous `build/cyinsight`, ignoré par Git.
`report.json` identifie les sources, la dépendance et les empreintes audio.
Aucun preset de production, périphérique physique, push ou CI n'est impliqué.
L'audit intercepte les `new/delete` C++ normaux et alignés du programme ; le runtime
statique y participe. Il ne couvre pas toutes les allocations CRT/système ni les
allocations internes de la DLL. Cette validation ne prouve pas le temps réel dur
de Windows et ne mesure pas un surcoût maximal de traçage.

## Résultats du 2 décembre 2026

Validation native Windows x64, MSVC 19.40 Release et CMake 3.31.6, avec CyDSP
0.4.6 au commit `5ed7ba941c208768fb630fc15ce3ba9e9e0bc041`.
Le rapport local `build/cyinsight/report.json` contient 63 contrôles réussis et
la matrice exécute 96 entrées CTest. Ses empreintes de sources CyAudioCore et
CyDSP ont été vérifiées à la fin de l'exécution.

| Contrôle | Résultat |
| --- | --- |
| 28 entrées CyAudioCore et intégration, pour ON statique, ON partagé et OFF | Réussies dans les trois configurations |
| Tests amont des deux runtimes et notices installées exactes | Réussis |
| Packages déplacés, consommateurs complets et Core seul | Réussis |
| Runtime source non installé fourni par le parent, Core seul | Réussi, portées visibles dans la session applicative |
| Production et consommateur OFF avec recherche CyInsightLib interdite | Réussis ; zéro référence runtime dans les cinq archives |
| Capture normale, hiérarchie, compteurs, sessions, saturation, collecte concurrente et audits C++ d'allocations/libérations | Réussis |

Les cinq sorties audio, comprenant chacune 32 blocs stéréo de 128 échantillons
en float puis en double, sont identiques octet pour octet :
`9b531e31f9ef4babd78d087c9a87ba24c567e709d358c06eea6d995c40df8c8a` (SHA-256).
Les captures normales ne signalent aucune perte ; les tests de capacité
insuffisante signalent les pertes attendues. Les exemples statique et partagé
produisent chacun 644 événements sans perte.

La capture complète est `build/cyinsight/validation-shared/integration.cytrace`.
L'exemple applicatif produit `build/cyinsight/validation-shared/cyaudio.cytrace`.
Cette exécution couvre les chemins en mémoire, les fichiers de test et les
fixtures de plugins ; aucun périphérique physique n'a été ouvert.
