# Threads partagés, fichiers et appareils

Ce guide présente quatre services ajoutés pour les applications qui jouent beaucoup de sons à la fois.

| Service | Cible | Rôle |
| --- | --- | --- |
| `RenderCrew` | Core | Partage le calcul d’un bloc entre quelques threads |
| `StreamService` | Sources | Lit et écrit de nombreux fichiers avec quelques threads |
| `ReadAheadSource::setTimeMap` | Sources | Change la carte de temps pendant la lecture |
| `VirtualAudioIo` | Devices | Relie plusieurs appareils à des canaux virtuels |

Aucun de ces services n’alloue, ne libère, n’attend ou ne lit un fichier sur un thread audio.

## Équipe de threads audio

`RenderCrew` exécute N tâches et revient quand elles sont toutes finies. Le thread qui appelle prend sa part : si les autres se réveillent tard, il avance sans eux et n’attend que les tâches déjà commencées.

```cpp
cyaudio::RenderCrew live, offline;
live.start(cyaudio::RenderCrew::recommendedHelpers());
offline.start(2, cyaudio::CrewPriority::background);

// Thread audio : une tâche par piste.
live.run([](void* context, std::size_t track) noexcept {
    static_cast<Mixer*>(context)->renderTrack(track);
}, &mixer, mixer.tracks());
```

- `start` et `stop` se font hors du thread audio, quand rien ne tourne.
- `recommendedHelpers()` donne le nombre d’aides conseillé pour la machine : un thread par cœur avec l’appelant, huit au plus.
- Les échantillons ne dépendent pas du thread qui les calcule. Les aides reprennent le mode de calcul flottant de l’appelant.
- `interrupt` arrête un rendu en arrière-plan entre deux tâches. `run` renvoie alors `false`.

**Partager un graphe CyDSP** — Un `MultiBusGraph` peut confier ses nœuds à l’équipe. Les échantillons sont les mêmes que sans threads. Ce graphe ne tient pas compte d’`interrupt` au milieu d’un bloc : regardez `interrupted()` entre deux blocs.

```cpp
cydsp::GraphOptions options;
options.executor = {&live, &cyaudio::RenderCrew::execute, live.helpers() + 1};
graph.prepare(spec, inputs, outputs, nodes, connections, options);
```

## Lire de nombreux fichiers

Sans service, chaque `ReadAheadSource` et chaque `BackgroundRecorder` a son thread, comme avant. Avec un service, ils partagent quelques threads. La source qui manquera de données la première est servie la première.

```cpp
cyaudio::StreamService service;
service.start({.threads = 0, .memoryLimit = 512u << 20});

cyaudio::ReadAheadOptions options;
options.outputRate = 48000;
options.service = &service;
source.prepare(path, options);
source.cue(0, 24000);   // Garde le début en mémoire : le clip part tout de suite.
source.preload(0, 2.0); // Ouvre le fichier : lecture prévue dans deux secondes.
```

| Appel | Thread | Effet |
| --- | --- | --- |
| `cue(first, frames)` | Contrôle | Garde ce passage en mémoire, même au repos. Une lecture qui y commence part sans attendre |
| `cued()` | Contrôle | Le passage est prêt, avec la dernière carte de temps |
| `uncue()` | Contrôle | Rend cette mémoire |
| `preload(first, secondes)` | Contrôle, lecteur au repos | Ouvre le fichier et lit d’avance, selon l’urgence donnée |
| `rest()` | Lecteur, son arrêté | Rend les pages et demande la fermeture du fichier. Si le résultat est `update_queue_full`, réessayer lors d’un prochain passage du lecteur |

- **Fichiers** : ils ne sont ouverts qu’autour de la lecture. Sous Windows, le runtime C accepte 512 fichiers ouverts à la fois ; au-delà d’environ 500 sources lues ensemble, relevez cette limite avec `_setmaxstdio`. Sous Linux, `start` prépare la table des fichiers ouverts du processus pour `maximumStreams` sources, dans la limite de `ulimit -n` : l’agrandir pendant la lecture bloquerait les threads du service pendant 30 ms ou plus. Si vous relevez cette limite, faites-le avant `start`.
- **Fichiers compressés** : le décodeur est rouvert à chaque lancement. Gardez un début plus long avec `cue`.
- **Limite de mémoire** : elle couvre les pages, les débuts gardés, les tampons de conversion et les files d’enregistrement. La mémoire interne des codecs et du stretching n’est pas comptée. Près de la limite, les sources lisent moins d’avance ; `postponed` compte ces reports.
- **Durée de vie** : les sources partagent la propriété du service. S’il est détruit en premier, ses threads s’arrêtent avec la dernière source.
- **Fournisseur de stretching externe** : le début gardé n’est recalculé qu’après `rest`.

## Changer la carte de temps pendant la lecture

```cpp
source.setTimeMap(points);         // Dès que possible.
source.setTimeMap(points, 480000); // Quand la lecture atteint cette trame.
```

L’ancienne carte joue jusqu’à ce que la nouvelle soit prête, puis un court fondu les relie. Là où les deux cartes jouent la même chose, il n’y a pas de fondu. Une carte refusée ne change rien.

- Seule la dernière carte attend : de nombreux déplacements d’ancrage à la suite ne s’accumulent pas.
- Après un saut, la source joue toujours la dernière carte.
- `info().frames` donne la nouvelle longueur dès que la carte est acceptée.
- Le mode de la source doit suivre une carte. Sinon, `setTimeMap` renvoie `unsupported_format`.
- En modes `beats` et `texture`, une carte qui demande une vitesse ou une hauteur bien plus grande change de processeur de calcul, avec un fondu. Une carte trop exigeante est refusée tout de suite, pas pendant la lecture.
- `channelPitch` ajoute une courbe de hauteur par canal. Les canaux sont alors étirés séparément : un son commun aux deux côtés peut se déplacer ou perdre du niveau en mono.

## Relier des appareils à des canaux virtuels

L’application ne voit que des canaux virtuels. Deux tables de liaisons les joignent aux canaux des appareils.

```cpp
cyaudio::VirtualAudioIo io;
io.prepare({.sampleRate = 48000, .maximumFrames = 512, .inputs = 4, .outputs = 2}, &render, &engine);
io.attach(0, {48000, 2, 2, 512}); // Numéros choisis par l’application.
io.attach(1, {44100, 1, 0, 512});

const cyaudio::IoLink inputs[]{{0, 0, 0}, {0, 1, 1}, {1, 0, 2, 0.5f}}; // Appareil, canal, canal virtuel, gain.
const cyaudio::IoLink outputs[]{{0, 0, 0}, {0, 1, 1}};
io.setLinks(inputs, outputs);
io.setClock(0);

device.openWithContext(context, config, cyaudio::VirtualAudioIo::deviceCallback, io.port(0));
```

- **Liaisons** : un canal peut alimenter plusieurs canaux virtuels, et plusieurs canaux virtuels s’additionnent sur un canal. `setLinks` remplace les deux tables pendant la lecture, avec une rampe, sans rouvrir l’appareil.
- **Horloge** : un appareil donne l’horloge et appelle la fonction de rendu. Si sa fréquence est celle des canaux virtuels, son son passe directement, sans délai ajouté. Les autres sont rééchantillonnés en continu selon leur dérive mesurée.
- **Délai des autres appareils** : un bloc de chaque côté, plus `marginSeconds`, plus la moitié du filtre. `status()` donne le délai et la dérive mesurés.
- **Appareil perdu** : ses canaux deviennent silencieux, puis il revient seul. Les autres ne changent pas. Une liaison reste valable tant que l’appareil est absent.
- **Fermeture** : appelez `detach` après `AudioDevice::stop` ou `close`.

### Quand l’appareil qui donne l’horloge est perdu

Un autre prend sa place après `lossSeconds`, 50 ms par défaut. Il la garde jusqu’au prochain `setClock`, pour ne pas couper le son une seconde fois.

| Réserve des autres appareils | Effet mesuré par le test |
| --- | --- |
| `marginSeconds` = 3 ms, par défaut | Une coupure de 57 ms au plus |
| `marginSeconds` = 80 ms, plus que `lossSeconds` | Aucune coupure ; le remplaçant passe de sa réserve au son direct par un court fondu |

Si aucun appareil ne tourne, la fonction de rendu n’est plus appelée. Pour continuer sans matériel, attachez un appareil simulé et appelez `process` à son rythme.

`setClock` pendant la lecture rend muet, le temps de sa nouvelle réserve, l’appareil qui perd l’horloge.

## Mesures

Ryzen 9 7900X (12 cœurs), Windows 10, Release, 48 kHz, 27 décembre 2026. Trois passages ; d’autres programmes occupaient la machine, d’où les plages. Le premier nombre est le passage le plus rapide, le second le plus lent.

**Équipe de threads** — 64 tâches par bloc de 256 trames, soit 5 333 µs disponibles. 1 125 blocs par passage. Le rendu en arrière-plan occupe tous les cœurs, à priorité basse.

| Aides | Rendu en arrière-plan | Médiane | 99 % des blocs sous | Bloc le plus long | Blocs en retard |
| --- | --- | ---: | ---: | ---: | ---: |
| 0 | Non | 2 776 à 2 813 µs | 3 168 à 3 182 µs | 3 411 à 3 505 µs | 0 |
| 7 | Non | 392 à 407 µs | 459 à 2 068 µs | 608 à 2 615 µs | 0 |
| 0 | Oui | 2 924 à 3 134 µs | 3 099 à 4 645 µs | 3 535 à 5 575 µs | 0, 0 et 5 |
| 7 | Oui | 383 à 426 µs | 1 877 à 2 241 µs | 2 383 à 3 948 µs | 0 |

**Lecture de fichiers** — 1 000 sources préparées, 200 lues ensemble, WAV stéréo. Aucune trame manquante. Les fichiers étaient probablement déjà en mémoire dans le cache de Windows : ces temps ne décrivent pas un disque froid.

| | Avec le service | Un thread par source |
| --- | ---: | ---: |
| Threads | 4 | 1 000 |
| Préparation des 1 000 sources | 77 à 91 ms | 341 à 634 ms |
| Un `readAt`, médiane | 0,8 à 0,9 µs | 1,0 à 1,1 µs |
| Les 200 lectures d’un bloc, 99 % sous | 482 à 528 µs | 1 177 à 1 573 µs |
| 200 sauts simultanés, médiane | 205 à 279 µs | 1 250 à 1 510 µs |
| 200 sauts simultanés, le plus long | 4,4 à 5,1 ms | 2,7 à 3,4 ms |
| Mémoire au repos, puis au plus haut | 31 puis 56 Mio | Non mesurée |

Quand 200 clips sautent dans la même trame, le dernier servi attend donc un peu plus longtemps avec le service.

```powershell
cmake -S . -B build/service-measures -G "Visual Studio 17 2022" -A x64 "-DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP" -DCYAUDIOCORE_BUILD_SERVICE_MEASUREMENTS=ON
```

```powershell
cmake --build build/service-measures --config Release --target cyaudio_service_measurements
```

```powershell
build/service-measures/Release/cyaudio_service_measurements.exe
```

## Tests

Les tests n’utilisent aucun appareil réel. Les chemins audio y sont surveillés : une allocation ou une libération les fait échouer.

| Critère | Suite |
| --- | --- |
| Mêmes échantillons de 0 à 8 aides, par pistes et dans un graphe partagé ; interruption ; deux équipes à la fois | `renderCrew` |
| 1 000 sources, 200 lues ensemble, nombre de threads constant, limite de mémoire, urgence, sauts et boucles courtes, disque lent simulé, enregistrement | `streamService` |
| Ancrage déplacé 100 fois pendant la lecture ; saut identique, bit pour bit, à une source préparée avec la dernière carte | `liveTimeMap` |
| Modes `beats` et `texture` : courbes de vitesse et de hauteur, boucles, fin du son, même résultat que CyDSP | `clipModes` |
| Liaisons, rampes, appareil perdu puis revenu, horloge perdue, threads réels | `virtualIo` |
| Horloges écartées de −200 à 200 ppm, à 44,1, 48 et 96 kHz | `virtualIoDrift` |
| Une heure simulée à 200 ppm, avec 1 ms d’irrégularité | `virtualIoHour` |

Sur l’heure simulée, aucune trame n’est perdue ni répétée. Le délai reste entre 20,8 et 21,9 ms en entrée, et entre 18,8 et 19,9 ms en sortie. Cet essai tourne à 8 kHz pour rester court ; l’écart entre les horloges ne dépend pas de la fréquence.

Le test des 100 déplacements imite la cadence d’un appareil. Si la machine arrête le programme plus de 20 ms, ce temps est perdu, comme avec un vrai appareil ; il n’est pas rattrapé d’un coup. Juste après un changement de carte, une source n’a que trois pages d’avance, soit 64 ms à 48 kHz avec les réglages par défaut.
