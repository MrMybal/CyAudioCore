# Référence CyDSP courante — 23 décembre 2026

La compilation de référence de CyAudioCore utilise **CyDSP 0.4.7**, révision
[`478a1715ad2cb8857eb67b3444c92640e577c6b8`](https://github.com/MrMybal/CyDSP/tree/478a1715ad2cb8857eb67b3444c92640e577c6b8).
Elle inclut les corrections de `0ff7a86` pour les enveloppes ADSR, les boucles de
samples et les fondus de bypass des graphes. Seule la documentation de CyDSP a
changé entre ces deux révisions.

Core utilise les API publiques de la copie fournie par `CYAUDIOCORE_CYDSP_SOURCE_DIR`
ou du paquet installé. La version CMake 0.4.7 ne distingue pas la révision initiale
des révisions corrigées. Les signatures utilisées par Core restent identiques,
mais la disposition en mémoire de `Fir` et d’`Adsr` ainsi que le lissage exponentiel
dans `DspMath.h` ont changé depuis la 0.4.7 initiale. Recompilez ensemble CyDSP,
Core, les applications et les processus hôtes de plugins.

## Validation du 27 décembre 2026

CyAudioCore accepte **CyDSP 0.7.0** (`1506065`). Cette version ajoute des traitements et ne
retire aucune fonction. CyAudioCore en utilise un : `ClipStretch`, pour les modes `beats` et
`texture` de `ReadAheadSource`. Avec une série plus ancienne, ces deux modes sont annoncés comme
indisponibles et le reste ne change pas.

- **Windows x64 Release** : 38 suites sur 38 avec la 0.7.0, aussi avec AddressSanitizer. Le paquet
  a été installé, déplacé, puis utilisé par un projet séparé.
- **Linux x64** (WSL 2, GCC 13.3), sans Plugins : 30 suites sur 30 avec la 0.7.0.
- **Versions plus anciennes** : 38 suites avec la 0.4.7 publiée (`478a171`), et 15 suites avec la
  0.3.2 (`5aad486`) pour Core seul.

Avec les modes `beats` et `texture`, la bibliothèque complète a une suite de plus, `clipModes`. Ses
39 suites passent sous Windows x64 avec les versions 0.4.7, 0.5.0, 0.6.0 et 0.7.0.

La référence reste la 0.4.7 à la révision `478a171`, car la 0.7.0 n’était pas publiée à cette date.
Pour l’utiliser, donnez son dossier dans `CYAUDIOCORE_CYDSP_SOURCE_DIR` ou son paquet dans `CyDSP_DIR`.

## Validation du 26 décembre 2026

Sous Windows x64 Release, la bibliothèque complète passe ses **31 suites** avec CyDSP 0.4.7
(`5e932d5`) et avec CyDSP 0.5.0 (`c82cb40`). Core seul passe ses 13 suites avec la 0.4.7
publiée (`478a171`), avec la 0.3.2 (`5aad486`), et avec un paquet 0.4.7 installé. Il les
passe aussi sous Linux x64 (WSL 2, GCC 13.3) avec la 0.5.0.

La référence reste la 0.4.7 à la révision `478a171` : `5e932d5` et `c82cb40` n’étaient pas
publiées à cette date. Le détail se trouve dans le
[guide du jeu en direct](LiveServices.fr.md#compatibilité-avec-cydsp).

## Validation du 23 décembre 2026

Sous Windows x64, MSVC 19.40 en Release, les en-têtes publics et les archives
statiques ont été compilés avec CyDSP `478a171`. Les **27 suites CTest** ont réussi,
y compris la lecture FLAC, la composition DSP et les cinq suites de plugins qui
n’avaient pas pu être validées le 22 décembre. Les tests utilisent des périphériques
virtuels et les plugins de test du projet. PortAudio et le traçage étaient désactivés.

Après installation et déplacement des paquets, le consommateur a compilé et
fonctionné. CMake accepte aussi CyDSP chargé avant Core. Le contrôle facultatif
`--require-adsr-progress` vérifie que la phase de relâchement de `cyaudio::Adsr`
se termine après 24 trames à 48 kHz, même si les paramètres sont renvoyés à chaque
bloc de huit trames. Le même test a détecté le redémarrage de cette phase avec
l’ancien paquet 0.4.7.

Pour reproduire ces contrôles avec un dossier CyDSP voisin à la révision indiquée,
exécutez les commandes suivantes depuis la racine de CyAudioCore sous Windows x64.

```sh
cmake -S . -B build/check-dsp -G "Visual Studio 17 2022" -A x64 -DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP -DCYAUDIOCORE_COMPILE_CHECKS=ON -DCYAUDIOCORE_BUILD_TESTS=ON
cmake --build build/check-dsp --config Release
ctest --test-dir build/check-dsp -C Release --output-on-failure
python scripts/validate_dsp_package.py --build-dir build/check-dsp --cydsp-source ../CyDSP --require-prepared-optimizations --require-adsr-progress
```

## Validation du 22 décembre 2026

Windows x64 Release, copies des commits Core `42dfba1` et CyDSP `0ff7a86`, avec
`CYAUDIOCORE_COMPILE_CHECKS` et `CYAUDIOCORE_BUILD_TESTS` activés.

| Contrôle | Résultat |
| --- | --- |
| Compilation complète, en-têtes publics compris | Réussie |
| 22 des 27 tests | Réussis |
| `pluginSleep`, `clapExtensions`, `openPlugin`, `vstState`, `pluginWorker` | **Non validés** : `cydsp_plugin_worker_fixture.exe` est bloqué puis supprimé sur le poste de test, sans doute par l'antivirus |
| Linux x64, GCC 13.3 : archives Engine, Files, Devices, Sources et Plugins | Compilées, tests non lancés |

L'hébergement isolé de plugins est couvert indirectement par la suite de CyDaw,
construite avec les mêmes révisions. Windows x86, ARM64, Android et la matrice
CyInsightLib n'ont pas été relancés avec cette révision.

## Référence du 4 décembre 2026

CyAudioCore **0.2.1** utilisait **CyDSP 0.4.7**, révision
`9eb42b93b2491b9acfd0d57c7bad31269e19bd28`.
Le traçage optionnel utilise **CyInsightLib 0.1.1**, tag `v0.1.1`, commit
`bc844721f2c1be0d037cc506be4f7d0d921329a4`.

Depuis la révision CyDSP `5ed7ba941c208768fb630fc15ce3ba9e9e0bc041`
validée avec Core le 2 décembre, les changements d'implémentation concernent les
métadonnées de version et la dépendance de traçage. Les signatures et traitements
numériques utilisés par Core restent identiques. Les archives instrumentées et
leurs consommateurs doivent être reconstruits avec la même copie du runtime.

`CYAUDIOCORE_ENABLE_INSIGHT` et `CYDSP_ENABLE_INSIGHT` restent désactivés par
défaut. Les builds ordinaires ne recherchent pas CyInsightLib. Les builds
instrumentés et leurs packages installés demandent au moins sa version 0.1.1.
La session appartient à l'application. Voir le [guide d'intégration et de validation](CyInsightIntegration.md)
pour la matrice ON/OFF, les runtimes statique/partagé, les packages déplacés et
les pistes logiques du format 1.1.

Le minimum CyDSP compatible reste 0.3.0. Les exports de Core continuent à demander
la version exacte utilisée pour construire leurs archives, désormais 0.4.7 pour
cette référence. Les méthodes numériques et notices amont ne sont pas copiées
dans Core.

### Validation de la référence 0.4.7

Le 4 décembre 2026, la matrice Windows x64 Release avec CyInsightLib 0.1.1 passe
ses 96 entrées CTest et 63 contrôles, y compris les régressions Core ON/OFF,
les deux runtimes, les packages déplacés et le consommateur Core seul.
Le rapport `build/cyinsight/report.json` enregistre l'empreinte DSP
`940d6f8472f49b759c550c8152eedad95598765342b7cfbe0a3245d6f1e4a1dc`.
Les sorties float/double sont identiques à la référence précédente. Les portées
Core et CyDSP suivent aussi une piste logique reprise sur un autre thread,
sans erreur de portée et avec l'audit C++ d'allocations/libérations actif.

## Historique : référence du 18 novembre 2026

Les paragraphes et résultats qui suivent décrivent la campagne antérieure.
CyAudioCore **0.2.0** y utilisait **CyDSP 0.4.6**, révision
`4963fec91ffa4d4a8e60053edafa9070b3ecb6e5`.
L’empreinte SHA-256 des entrées de compilation figées est
`541186f2d5867298d560e4f40dba27d4e185e82e130b29ac2f9c8ff9ea419e0b`.
La référence précédente était CyDSP 0.4.5, commit
`68a423a5f97338697b97b3af7d59d735c961fc9d`.

## Changements entre 0.4.5 et 0.4.6

Les signatures publiques utilisées par Core restent compatibles. Pour les applications
qui relient leurs processeurs au transport ou au callback de Core, trois changements
concernent directement les buffers partagés et le rendu par blocs.

- `SourceBatch` lit correctement les grains à vitesse négative.
- `ModulatedOscillator` détecte le chevauchement des canaux de sortie même en
  l’absence de modulation et préserve son état pour le bloc suivant.
- `MultiBusGraph` et `GraphTransition` sélectionnent exactement le signal voulu
  aux extrémités du fondu, même si l’autre signal contient une valeur non finie.

`MusicalAnalyzer` prépare les poids non nuls des bandes Mel et les cosinus
utilisés pour calculer les MFCC. Les mesures publiées par CyDSP portent sur
cet analyseur. [Mesures de CyDSP à la révision intégrée](https://github.com/MrMybal/CyDSP/blob/4963fec91ffa4d4a8e60053edafa9070b3ecb6e5/docs/Measurements.md)

## Intégration HRTF depuis CyDSP 0.4.5

`HrtfPreparation::removeCommonDelay` retire, sur choix explicite, le délai
acoustique minimal de toute la banque. Le défaut conserve le timing mesuré.
`HrtfSet::removedCommonDelayFrames()` expose l’avance au taux cible : elle reste
distincte de la latence du processeur et conserve les écarts entre oreilles et
directions. Le délai de conversion de fréquence n’est pas retiré.

`HrirRenderConfig` choisit une convolution directe, FFT ou automatique à la
préparation. L’interpolation est disponible via l’API publique `HrtfSet`.
Le rendu FFT n’ajoute pas de latence de bloc. Le graphe reçoit toujours la
latence et la traîne annoncées par le processeur choisi. Les rapports HOA
ajoutent des énergies en champ diffus et un gain de compensation proposé ;
Core n’applique pas ce gain implicitement.

L’API expérimentale `NeuralHrtfModel`/`NeuralBinaural` demeure dans CyDSP.
Core ne charge pas de poids et n’active pas de rendu automatiquement. Le modèle
doit correspondre au taux du rendu. Les mises à jour de design, leur rejeu
borné d’historique et les traitements groupés restent des choix applicatifs.
Reconstruire les archives, applications et workers avec les mêmes en-têtes et la
même copie de CyDSP.

## Dépendances optionnelles

L’import SOFA et le cache d’assets HRTF sont des cibles séparées `CyDSP::Sofa`
et `CyDSP::HrtfAssets`. `CYDSP_BUILD_SOFA` et `CYDSP_BUILD_HRTF_ASSETS` restent
désactivés par défaut. L’application les lie explicitement. Le lecteur complet
exige les choix HDF5/ZLIB explicites.

La sélection SADIE II fournie par CyDSP reste séparée du code MIT et des archives
statiques. Son installation Apache-2.0 avec notices se choisit par
`CYDSP_INSTALL_HRTF_DATA=ON`, désactivé par défaut. `CyDSP_HRTF_DATA_DIR` indique
le répertoire installé lorsqu’il existe. Core n’installe ni mesures ni modèles
entraînés implicitement ; aucun téléchargement n’est ajouté à CMake.

Le manifeste numérique de CyDSP conserve ses sept composants, dont `libmysofa`
et `miniz`. Les notices et le manifeste des données HRTF restent dans CyDSP.
Les quatorze composants de services et leurs notices dans Core sont inchangés.

## Versions CMake et ABI

Le minimum compatible reste **CyDSP 0.3.0**. La recherche d’un paquet installé
essaie les branches 0.4, 0.3, 0.5, 0.6 puis 0.7. `CYAUDIOCORE_CYDSP_SERIES` change cet ordre et
`CyDSP_DIR` désigne un paquet précis. Le checkout explicite
`CYAUDIOCORE_CYDSP_SOURCE_DIR` reste utilisable.

À la génération, Core enregistre la version réelle du target CyDSP. Son paquet
installé expose `CyAudioCore_CYDSP_VERSION` et demande cette version **exacte**,
avec `Stretch` lorsque nécessaire. Un target préchargé d’une autre version est
refusé avec un message demandant de reconstruire les archives et headers
correspondants, y compris entre 0.4.5 et 0.4.6. Ce contrôle ne remplace pas la
cohérence des fichiers pour deux états de développement de même numéro.

CyDSP est consulté en lecture seule. La copie figée se trouve sous
`build/cydsp-update-0.4.6/source`. Ses entrées de compilation correspondent au
checkout propre du commit indiqué. Compilations et installations écrivent dans
le build de Core.

## Reconstruction

```sh
python scripts/build.py --preset windows-x64 --cydsp-source ../CyDSP --compile-checks
cmake --install build/windows-x64 --config Release --prefix build/install
```

Ces commandes utilisent le checkout indiqué. Pour reproduire les contrôles
ci-dessous, fournir la copie figée portant l’empreinte indiquée, puis reconstruire
les applications et workers liés statiquement. miniaudio demeure le fournisseur
par défaut ; PortAudio reste optionnel.

## Contrôles

Le test de composition relie `MemoryAudioSource`, `AudioTransport`, le graphe
public CyDSP, son rendu binaural et l’adaptateur de callback Core en float et double.
Il compare les chemins direct/FFT à un processeur direct avec délai conservé ou
retiré explicitement : blocs variables, fin de source, traîne, directions, reset,
gardes de sous-blocs et propagation de latence. Le chemin préparé est audité pour
les allocations et libérations.

Le test de bypass 0.4.6 relie une source stéréo en mémoire à un effet dont la
sortie contient des NaN et dont la latence déclarée est de deux échantillons.
En bypass complet, le callback restitue exactement les deux canaux de la source
avec ce décalage. Le test vérifie chaque échantillon sur deux blocs, y compris
le silence après la fin de la source, en `float` et en `double`.

Le consommateur installé puis déplacé vérifie les symboles de timing,
d’interpolation et de rendu HRTF, ainsi que le lien des nouveaux types neuronaux.
Il contrôle les deux ordres d’import des paquets. L’option
`--incompatible-dsp-prefix` vérifie le rejet d’une autre version déjà chargée.

Les commandes de validation restent explicites :

```sh
python scripts/run_native.py --services-only --portaudio --cydsp-source ../CyDSP
python scripts/run_native.py --services-only --portaudio --sanitize --cydsp-source ../CyDSP
python scripts/run_native.py --services-only --cydsp-source ../CyDSP
python scripts/validate_dsp_package.py --build-dir build/native-x64-portaudio --cydsp-source ../CyDSP --require-prepared-optimizations
```

### Résultats avec CyAudioCore 0.2.0 et CyDSP 0.4.6

La campagne du 18 novembre 2026 utilise Windows x64, MSVC 19.40, des
périphériques virtuels et l’API simulée de PortAudio.

| Contrôle | Résultat |
| --- | --- |
| Régressions Core en Release avec PortAudio | 28 suites réussies sur 28 |
| Régressions Core avec AddressSanitizer, Core et CyDSP instrumentés, PortAudio activé | 28 suites réussies sur 28 |
| Régressions Core en Release sans PortAudio | 27 suites réussies sur 27 |
| Compilation indépendante des en-têtes publics de Core dans les trois configurations | Réussie |
| Compilation et exécution d’une application avec les paquets installés puis déplacés, avec et sans PortAudio | Réussies |
| Résolution CMake avec CyDSP préchargé | 0.4.6 accepté, 0.4.5 rejeté |
| Requête CMake pour Core 0.1 sur l’installation 0.2.0 | Rejetée |
| Configuration de Core avec le paquet CyDSP 0.4.6 installé | Réussie |
| Installation des archives statiques de production et du worker, tests et mesures désactivés | Réussie |
| Vérification des sources, de la provenance des 14 composants de Core et de la séparation avec les 7 composants de CyDSP | Réussie |
| Export CyDoc français et anglais | Manuels installés identiques à l’export |

Les rapports de la campagne et l’empreinte du checkout sont conservés sous
`build/cydsp-update-0.4.6`. Les suites exécutées sont celles de CyAudioCore.
Les tests autonomes de CyDSP et les benchmarks sont hors du périmètre de cette campagne.
