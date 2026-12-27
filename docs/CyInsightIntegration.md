# CyInsightLib dans CyAudioCore

`CYAUDIOCORE_ENABLE_INSIGHT=ON` instrumente les implémentations de Core, Devices,
Files, Sources et Plugins. L'application, CyAudioCore et CyDSP peuvent ainsi
produire des portées dans une seule session. Les bibliothèques de production
restent statiques. L'option vaut `OFF` par défaut, sans en-tête, recherche CMake,
runtime ou téléchargement CyInsightLib. Les API publiques restent identiques.

## Dépendance commune

Cette intégration suit le [guide amont figé](https://github.com/MrMybal/CyInsightLib/blob/bc844721f2c1be0d037cc506be4f7d0d921329a4/docs/Integration.md)
et utilise la même révision que CyDSP 0.4.7 : CyInsightLib
[0.1.1 (`v0.1.1`)](https://github.com/MrMybal/CyInsightLib/tree/v0.1.1),
épinglée au commit
[`bc844721f2c1be0d037cc506be4f7d0d921329a4`](https://github.com/MrMybal/CyInsightLib/commit/bc844721f2c1be0d037cc506be4f7d0d921329a4).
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
cmake -S . -B build/insight -G "Visual Studio 17 2022" -A x64 "-DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP" -DCMAKE_PREFIX_PATH=D:/deps/cyinsight -DCYAUDIOCORE_ENABLE_INSIGHT=ON -DCYDSP_ENABLE_INSIGHT=ON -DCYAUDIOCORE_BUILD_INSIGHT_EXAMPLE=ON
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
find_package(CyInsightLib 0.1.1 CONFIG REQUIRED)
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

CyInsightLib 0.1.1 ajoute les sites créés à l'exécution, les portées explicites et
les pistes logiques qui peuvent reprendre sur un autre thread. Les portées C++
de Core suivent la piste courante de l'application. Préparer `MakeSite` et
`TrackCreate` sur le contrôle : ces opérations peuvent allouer ou verrouiller.
Core conserve ses métadonnées statiques et ne crée pas implicitement de piste.
L'exemple affiche aussi `scope_errors`, à surveiller avec les autres diagnostics.
Les captures utilisent le format 1.1 ; un lecteur 1.1 conserve les informations
de piste et de suspension. Le lecteur amont accepte aussi les anciens fichiers 1.0.
Reconstruire tous les modules instrumentés et le runtime ensemble : la mise à jour
modifie notamment les structures de snapshots et ne promet pas d'ABI binaire stable.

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
Chaque consommateur résout explicitement les packages nouvellement installés et
vérifie la version CyDSP attendue. Un ancien chemin CMake conservé dans le cache
ne doit pas faire valider les archives d'une campagne précédente.

Le banc vérifie aussi la hiérarchie des portées et frames dans un fichier relu
par `ReadTrace`, les compteurs d'erreur, les premières émissions sur de nouveaux
threads, la collecte concurrente, les capacités épuisées, les sessions successives,
l'échec d'ouverture de capture et le traitement sans session. Une tâche audio
reprend sur deux threads successifs dans une piste logique : ses portées Core et
CyDSP, sa catégorie et ses temps de suspension sont relus dans `tracks.cytrace`.
Les reprises et l'émission sont auditées pour les allocations/libérations C++,
y compris au premier appel sur ces threads. Les capacités
volontairement insuffisantes doivent signaler des pertes sans empêcher l'audio.

Les artefacts et journaux sont conservés sous `build/cyinsight`, ignoré par Git.
`report.json` identifie les sources, la dépendance et les empreintes audio.
Aucun preset de production, périphérique physique, push ou CI n'est impliqué.
L'audit intercepte les `new/delete` C++ normaux et alignés du programme ; le runtime
statique y participe. Il ne couvre pas toutes les allocations CRT/système ni les
allocations internes de la DLL. Cette validation ne prouve pas le temps réel dur
de Windows et ne mesure pas un surcoût maximal de traçage.

## Résultats du 4 décembre 2026

La campagne Windows x64 Release de CyAudioCore 0.2.1 utilise CyDSP 0.4.7 au commit
`9eb42b93b2491b9acfd0d57c7bad31269e19bd28` et CyInsightLib 0.1.1 au commit
`bc844721f2c1be0d037cc506be4f7d0d921329a4`. Les 63 contrôles du rapport
`build/cyinsight/report.json` réussissent, soit 96 entrées CTest. Les empreintes
des sources Core et CyDSP sont restées identiques pendant la campagne.

| Contrôle | Résultat |
| --- | --- |
| 28 entrées Core et intégration, pour ON statique, ON partagé et OFF | Réussies dans les trois configurations |
| Tests amont 0.1.1 et conservation exacte de sa licence installée | Réussis en statique et partagé |
| Application et portées Core/CyDSP, capture complète au format 1.1 | Réussies, zéro perte et zéro erreur de portée |
| Piste logique reprise sur deux threads, catégorie, suspension et relecture | Réussies ; appels préparés audités pour les allocations/libérations C++ |
| Packages déplacés et consommateurs complets/Core seul | Réussis avec la version CyDSP 0.4.7 contrôlée |
| Ancien package 0.4.6 fourni à une validation demandant 0.4.7 | Rejeté explicitement dans un contrôle de configuration complémentaire |
| Runtime fourni par le parent ; production et consommateur OFF sans recherche CyInsightLib | Réussis ; zéro référence runtime dans les cinq archives OFF |
| Manuel bilingue régénéré, ancres et exemples antérieurs conservés | Réussi, 13 pages par langue |

Les cinq sorties audio sont identiques entre ON statique, ON partagé, leurs
consommateurs installés et OFF. Elles restent aussi identiques à la campagne
précédente :
`9b531e31f9ef4babd78d087c9a87ba24c567e709d358c06eea6d995c40df8c8a` (SHA-256).
Le bloc de référence reste stéréo, avec 32 blocs de 128 échantillons par précision,
float puis double. Les deux exemples produisent chacun 644 événements,
`dropped=0`, `oversized=0`, `live_dropped=0` et `scope_errors=0`.

Les fichiers `build/cyinsight/validation-shared/integration.cytrace` et
`build/cyinsight/validation-shared/tracks.cytrace` contiennent les captures
normale et avec migration de piste. L'exemple produit
`build/cyinsight/validation-shared/cyaudio.cytrace`. Cette campagne utilise
les chemins en mémoire, les fichiers de test et les fixtures de plugins.

## Historique : résultats du 2 décembre 2026

Validation native Windows x64, MSVC 19.40 Release et CMake 3.31.6, avec CyDSP
0.4.6 au commit `5ed7ba941c208768fb630fc15ce3ba9e9e0bc041`.
Cette campagne utilisait CyInsightLib 0.1.0 au commit
`fc67532b4e4d4a848820e537b594ccb003ef3895`. Son rapport comptait 63 contrôles réussis et
sa matrice exécutait 96 entrées CTest. Ses empreintes de sources CyAudioCore et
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
