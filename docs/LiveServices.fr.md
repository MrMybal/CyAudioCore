# Jeu en direct : événements, commandes et modules remplaçables

Ces services conduisent les notes et les commandes des ports d’entrée jusqu’au son,
et permettent de changer une règle, un effet ou un programme de voix pendant qu’il
joue. Ils préparent l’arrivée de CyAPL, mais ne contiennent ni langage, ni
compilateur, ni chargeur de bibliothèques : un module est une table de fonctions C++
déjà prête.

`CyAudioCore::Core` suffit. Seul l’adaptateur de plug-ins demande `CyAudioCore::Plugins`.

L’exemple [LiveKeyboard](../examples/LiveKeyboard.h) réunit tout le parcours sans
périphérique, fichier ni réseau. Il traduit en C++ le script « ClavierStudio » : notes
graves transposées vers une basse, bouton rotatif et tablette qui commandent le volume,
bouton de lecture.

```powershell
cmake -S . -B build/live -G "Visual Studio 17 2022" -A x64 -DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP -DCYAUDIOCORE_BUILD_LIVE_EXAMPLE=ON
```

```powershell
cmake --build build/live --config Release --target cyaudio_live_keyboard
```

```powershell
build/live/Release/cyaudio_live_keyboard.exe
```

## Parcours d’un bloc

```text
ports MIDI, UMP, OSC décodé
        |  MidiInputBank::collect          événements typés, un seul ordre
        v
EventChain  -> règle remplaçable -> routage habituel      une seule voie prend l’événement
        |                    \
        v                     v
EventRouter                ControlOutbox -> hôte -> ControlFeedback -> surfaces
        |  une file par destination
        v
Synthesizer + VoiceModuleHost -> ProcessModuleHost        voix, puis effet
```

Dans la fonction audio, l’ordre des appels est toujours le même :

1. `events.reset()`, puis `bank.collect(ancre, trames, events)` ;
2. `router.begin(trames)` ;
3. `chain.process(events.events(), contexte)`, qui vide aussi les commandes du bloc ;
4. pour chaque destination, `voices.beginBlock(trames)` puis
   `synth.processEvents(sortie, router.output(d).events())`.

## Ce qui est réutilisé, ce qui est ajouté

| Besoin | Déjà présent, conservé | Ajouté |
| --- | --- | --- |
| Entrées | `MidiInputBank`, `MidiEventCollector`, `MidiInputGroup`, `MidiConnection` | Une forme de `collect` qui rend des événements typés, et `ingestControl` pour les valeurs décodées par l’hôte |
| Événements | `ShortMidiMessage`, `UmpPacket` | `ProcessEvent`, `ProcessEventBuffer`, lecture et transposition d’une note quel que soit le protocole |
| Temps | `AudioClockAnchor`, `TempoMap`, `PluginTransport` | `ProcessTimeline`, `ProcessSegment`, `transportAt` |
| Relâchements | | `EventRouter` |
| Priorité entre règles | | `EventChain` |
| Commandes et retours | `cydsp::SpscQueue` | `ControlOutbox`, `ControlFeedback` |
| Remplacement | `Synthesizer::setRenderer`, dont le contrat ne change pas | `ModuleExchange`, `EventModuleHost`, `ProcessModuleHost`, `VoiceModuleHost` |
| Voix | `Synthesizer`, `SynthVoiceRenderer` | Rendu stéréo, `processEvents`, identité de note |
| Plug-ins | `PluginEventBuffer` | `toPluginEvents`, `fromPluginEvents` |

Les formes précédentes de `collect` et de `process` restent en place. Un même
collecteur s’utilise avec l’une ou l’autre forme, jamais les deux.

## Temps

Quatre horloges restent séparées :

| Horloge | Où | Recule ? |
| --- | --- | --- |
| Arrivée, en nanosecondes de `steady_clock` | Seulement dans les collecteurs | Non |
| `renderFrame`, position absolue de la sortie | `EventContext`, `ControlChange` | Non |
| `frame`, décalage dans le bloc, dans `[0, trames[` | Chaque `ProcessEvent` | Remis à zéro à chaque bloc |
| Position musicale | `ProcessSegment::transport` | Oui, à une boucle ou un déplacement |

Un bloc traversé par un changement de tempo ou une boucle contient plusieurs segments.
`transportAt` donne la position musicale d’une trame. Chaque groupe de champs du
transport possède son indicateur `has…` : sans lui, la valeur ne compte pas.

`ProcessTimeline` construit ces segments pour un hôte qui n’a pas de transport, pour
les tests et pour le rendu hors temps réel. CyDAW remplira les siens lui-même.

- **Événement futur** : il reste en file et sort dans le bloc qui le contient.
- **Événement en retard** : il sort à la trame 0 et il est compté. Avec
  `LateMidiPolicy::drop`, il est jeté, sauf s’il s’agit d’un relâchement.

## Événements

Un `ProcessEvent` porte son port, la génération de sa connexion, son groupe UMP, son
canal, sa touche et l’éventuelle identité de la note.

- **Canaux** : de 1 à 16, 0 pour « non précisé ». Un plug-in compte de 0 à 15 ;
  l’adaptateur soustrait 1 et 0 devient le joker −1.
- **Précision** : les paquets UMP gardent leurs 16 ou 32 bits. Rien n’est ramené à 7 bits,
  même en transposant.
- **Note On de vélocité nulle** : un relâchement en MIDI 1, une attaque très douce en MIDI 2.
- **Ordre** : par trame, puis par numéro de port, puis par ordre d’arrivée dans le port.
- **SysEx** : un message reçu en morceaux sort entier. Un message UMP dont un paquet est
  perdu est refusé jusqu’à sa fin.

`ProcessEventBuffer` copie les SysEx. La vue rendue par `events()` reste valable jusqu’à
la modification suivante du tampon.

## Relâchements garantis

`EventRouter` retient ce que chaque touche a réellement joué. Le relâchement retrouve ces
notes même si la règle, la zone, la transposition ou le programme a changé. Il vit en
dehors des règles : remplacer une règle ne lui fait rien oublier.

| Situation | Résultat |
| --- | --- |
| Deux touches arrivent sur la même note d’une destination | La note est rejouée à chaque attaque et s’arrête avec la dernière touche |
| Une touche se répète sans identité | L’attaque la plus ancienne est relâchée d’abord |
| Des notes portent des identités différentes | Elles restent séparées |
| Deux claviers tiennent la même pédale | La destination la voit levée quand le dernier la lève |
| All Notes Off d’un clavier | Ses notes s’arrêtent, celles des autres sources continuent |
| Une règle retarde une attaque dans le bloc | Son relâchement ou sa répétition attend cette date, jamais avant |
| Débranchement, reconnexion, file pleine, remise à zéro | `sourceReleased` libère les notes et les pédales de ce port seulement, tous groupes UMP compris |

La pédale agit toujours dans l’instrument : lever une touche n’arrête que la touche.

Une règle appelle `send` pour une attaque ou un message ordinaire, `release` pour un
relâchement, `follow` pour une expression qui vise une note. Un relâchement brut passé à
`send` est refusé.

## Commandes et retours

L’hôte ouvre les sockets, décode OSC et transforme les adresses en numéros. Il remet la
valeur avec `ingestControl`, qui la date et la range avec les notes du même port.

`ControlOutbox` conduit les commandes du thread audio vers le thread de contrôle :

- seule la dernière valeur continue de chaque cible quitte le bloc ;
- un appui ou un relâchement n’est jamais fusionné, et une partie de la file lui est réservée ;
- si la file est pleine, la dernière valeur attend le bloc suivant.

`ControlFeedback` retient ce que montre chaque surface. Il ne renvoie jamais une valeur à
son émetteur. Il ignore aussi une surface qui répète ce qu’on vient de lui dire, ce qui
arrête les boucles. Quand l’hôte corrige une valeur, il la publie avec `hostOrigin` et
l’émetteur la reçoit.

`EventChain` propose chaque événement aux voies dans l’ordre choisi par l’hôte. La première
qui le prend est la seule à agir : une association classique et un script ne peuvent pas
envoyer deux fois la même commande. La voie qui a pris un appui reçoit aussi sa fin, même si
l’ordre change entre-temps.

## Remplacement à chaud

Un module est préparé en entier hors du thread audio, puis publié avec un numéro de
révision croissant. Le thread audio adopte la version la plus récente au début d’un bloc.

| Résultat de `publish` | Sens | Propriétaire du module |
| --- | --- | --- |
| `ok` | Sera adopté au prochain bloc | L’hôte de modules, qui appelle `destroy` une fois |
| `incompatible_version` | Une révision plus récente existe déjà | L’appelant |
| `update_queue_full` | Toutes les places servent encore | L’appelant |
| `invalid_argument`, `channel_mismatch` | Table incomplète, état trop grand, canaux impossibles | L’appelant |

Dans tous les cas de refus, la version en place continue. Une rafale ne garde que la
dernière version publiée ; les versions jamais adoptées sont détruites tout de suite.
`destroy` est toujours appelé sur le thread de contrôle, par `publish`, `collect` ou le
destructeur.

**État** — Deux versions qui annoncent le même `ModuleState::kind` et la même taille se
transmettent un petit état, copié en début de bloc. Changez `kind` dès que le sens des
octets change.

| Hôte | État compatible | État incompatible | Versions actives |
| --- | --- | --- | --- |
| `EventModuleHost` | Copié | La nouvelle règle démarre comme préparée | 1 |
| `ProcessModuleHost` | Copié, puis fondu linéaire | Fondu linéaire, 256 trames par défaut | 2 pendant le fondu |
| `VoiceModuleHost` | Chaque voix tenue continue sans rupture | Les notes tenues finissent sur leur version, les nouvelles attaques vont à la nouvelle | Jusqu’à `versions` |

Pendant un fondu, l’ancienne version ne reçoit ni événement, ni routeur, ni file de
commandes. Seul le son est mélangé : une note, une commande ou un retour ne peut pas
partir deux fois.

`VoiceModuleOptions::endingFrames` limite la vie d’une ancienne version de voix. Passé ce
délai, ses voix s’éteignent en `fadeFrames` trames et restent muettes jusqu’au relâchement.
La valeur 0, par défaut, attend la fin des notes.

`VoiceModuleHost::renderer()` s’installe une seule fois dans le synthétiseur. Appeler
`setRenderer` pendant que des voix sonnent renvoie toujours `transition_in_progress`.

## Effets à plusieurs ports audio

Un `ProcessModule` annonce ses ports d’entrée et de sortie. Chaque port a un `id`, un nombre
de canaux et un format : `mono`, `stereo`, `lcr`, `quad`, `5.0`, `5.1`, `7.0`, `7.1`, ou
`discrete` pour des canaux sans position. `channelFormatInfo` donne l’ordre des canaux.

```cpp
static constexpr AudioPort inputs[]{AudioPort::named(1, ChannelFormat::stereo),
                                    AudioPort::named(2, ChannelFormat::mono)}; // Entrée latérale.
static constexpr AudioPort outputs[]{AudioPort::named(1, ChannelFormat::stereo)};
ProcessModule<float> module;
module.inputs = inputs;
module.outputs = outputs;
module.timing.latencyFrames = 64;
```

- `ProcessView::inputs` et `outputs` ont une entrée par port, dans l’ordre annoncé.
- Une entrée non branchée est lue comme du silence. `connected` et `silent` le disent au module.
- Une sortie peut être la même mémoire que l’entrée de même rang.
- `ProcessModuleOptions` fixe les ports que toutes les versions doivent annoncer. D’autres
  ports donnent `channel_mismatch` : préparez un autre hôte.
- `ProcessModuleOptions::latencyFrames` est le délai de l’hôte, quelle que soit la version. Une
  version plus rapide est retardée de la différence : deux versions restent alignées pendant le
  fondu. Une latence plus longue est refusée avec `block_too_large`.
- `timing()` donne la latence de l’hôte et la fin de son de la version active. `endlessTail`
  désigne un son qui ne finit pas seul.
- `quality` transmet au module le profil choisi : `economy`, `realtimeHigh` ou `offline`.
- `ProcessEvent::ramp` donne la durée d’une rampe de paramètre, en trames. Zéro : tout de suite.

## Voix stéréo

Un moteur de voix rend le signal brut. Le synthétiseur applique seul l’enveloppe, la
vélocité, le gain, le volume, la pression et le fondu de vol, de la même façon sur les
deux canaux. Le panoramique vient en dernier et agit comme une balance à puissance
constante : les canaux ne sont jamais mélangés.

- `SynthVoiceRenderer::channels` vaut 1 par défaut ; 2 demande un synthétiseur stéréo.
- Un module mono dans un hôte stéréo est recopié à droite. Le résultat est identique,
  bit pour bit, à celui d’un moteur mono installé directement.
- `processEvents` lit les notes à identité, leur accord, leur brillance et leur pression.
  Le volume, le panoramique, le vibrato et l’expression par note sont ignorés.
- Les notes à identité suivent les contrôleurs MIDI 2 de leur canal, pas les contrôleurs MIDI 1.

## Capacités et saturation

Tout est réservé par `prepare`. Les valeurs par défaut se règlent dans les options.

| Service | Par défaut | Quand c’est plein | Diagnostic |
| --- | --- | --- | --- |
| Entrée, par port | 128 messages, 4096 octets par message | Message refusé ; un relâchement perdu libère tout le port après les messages déjà en file | `update_queue_full`, `overflows` |
| `ProcessEventBuffer` | 1024 événements, 64 Kio | Le reste attend le bloc suivant | `update_queue_full` |
| `EventRouter` | 256 notes, 64 pédales, 1024 événements par bloc et destination | Attaque refusée. La place d’un relâchement est réservée dès l’attaque | `counters()` |
| `EventChain` | 256 appuis tenus, 32 voies | L’appui n’est proposé à personne | `update_queue_full` |
| `ControlOutbox` | 256 commandes dont 64 réservées aux appuis, 64 cibles continues | Les valeurs attendent, un appui est refusé | `update_queue_full`, `lost` |
| `ControlFeedback` | 8 abonnés, 256 cibles, 64 appuis par abonné | Un appui est perdu pour cet abonné | `update_queue_full`, `lost` |
| `ProcessTimeline` | 64 segments par bloc | Les premiers sont gardés, la position reste juste | `block_too_large` |
| Hôtes de modules | 4 versions, 16 au plus | Publication refusée | `update_queue_full` |

Libérer un port parcourt les notes retenues pour chacune d’elles : le coût croît comme le
carré de `heldNotes`. Gardez cette valeur proche du nombre de notes réellement tenues.

## Threads et propriété

| Objet | Thread de contrôle | Producteur d’entrée | Thread audio |
| --- | --- | --- | --- |
| `MidiInputBank` | `prepare` | `ingest…`, `invalidate`, un seul par port | `collect` |
| `EventRouter`, `EventChain`, `ProcessTimeline` | `prepare` | | Tout le reste ; les compteurs se lisent partout |
| `ControlOutbox` | `prepare`, `next` | | `post`, `flush` |
| `ControlFeedback` | Tout | | |
| Hôtes de modules | `prepare`, `publish`, `collect`, `activeRevision` | | `beginBlock`, `process`, `path` |

Après `prepare`, les appels du thread audio n’allouent pas, ne libèrent pas, n’attendent pas
et ne font aucune entrée-sortie. Le code d’un module doit respecter les mêmes règles : ces
services ne peuvent pas le garantir à sa place.

`prepare` et la destruction demandent que l’audio soit arrêté.

## Tests

Quatre suites couvrent ces services, sans matériel ni port réseau :

| Critère | Suite |
| --- | --- |
| Note 48 transposée à 60, règle changée, relâchement : une attaque et un relâchement de 60, aucun de 55 | `liveScenario`, `liveModules` |
| Deux claviers sur la même touche, retrait du premier | `liveScenario`, `liveEvents` |
| CC 21, CC libre et bouton de lecture : une commande chacun | `liveScenario`, `liveControl` |
| Retours sans renvoi à l’émetteur ni boucle | `liveControl`, `liveScenario` |
| MIDI 1, SysEx fragmenté, UMP, MPE, expression par note, plug-ins | `liveEvents` |
| Mêmes dates absolues en blocs de 1, 17, 64 et 512 trames, tempo et boucle compris | `liveEvents`, `liveScenario` |
| Files pleines, remise à zéro, retards ; séquences aléatoires sans note bloquée | `liveEvents` |
| Remplacement compatible, incompatible, refusé, en rafale ; discontinuité mesurée | `liveModules` |
| Voix mono et stéréo, enveloppe, vol et fin de voix | `liveModules` |

Chaque suite vérifie aussi que les chemins audio n’allouent ni ne libèrent rien. Un essai
publie des versions depuis un second thread pendant le rendu.

```powershell
cmake -S . -B build/live-tests -G "Visual Studio 17 2022" -A x64 -DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP -DCYAUDIOCORE_BUILD_TESTS=ON -DCYAUDIOCORE_COMPILE_CHECKS=ON
```

```powershell
cmake --build build/live-tests --config Release
```

```powershell
ctest --test-dir build/live-tests -C Release --output-on-failure --no-tests=error
```

Résultats du 26 décembre 2026 :

| Configuration | Résultat |
| --- | --- |
| Bibliothèque complète, Windows x64, MSVC 19.40 | 31 suites sur 31 : les 27 existantes et les 4 nouvelles |
| Core seul avec AddressSanitizer, Windows x64 | 13 suites sur 13 |
| Core seul, Linux x64 sous WSL 2, GCC 13.3 | 13 suites sur 13, et l’exemple |
| Neuf défauts introduits exprès dans une copie | Tous détectés |

Deux de ces défauts échappaient d’abord aux tests, au moins par moments : un appui renvoyé à
son émetteur et une sortie pleine sans place pour les relâchements. Un cas dédié a été ajouté
pour chacun.

## Mesures

Ryzen 9 7900X, Windows 10, Release, 48 kHz, 16 voix au plus : 8 notes tenues, puis à chaque
bloc une note, sa fin et un contrôleur. Les trois parcours utilisent le même programme de voix.
D’autres travaux occupaient la machine : chaque valeur est la meilleure de 14 passes.

**Ces chiffres décrivent le prototype C++, pas CyAPL.**

| Temps par bloc | 64 trames, médiane | 64 trames, p99 | 256 trames, médiane | 256 trames, p99 |
| --- | ---: | ---: | ---: | ---: |
| Référence : MIDI et moteur installés directement | 16,7 µs | 23,0 µs | 52,2 µs | 80,4 µs |
| Transparent : règle, routeur, voix et effet remplaçables qui ne changent rien | 18,0 µs | 23,5 µs | 53,6 µs | 78,5 µs |
| Scénario : l’exemple complet | 18,0 µs | 24,8 µs | 53,9 µs | 81,6 µs |

Les services ajoutent donc 1,3 à 1,7 µs par bloc, pour 1333 µs disponibles à 64 trames. Le
parcours transparent rend exactement les mêmes échantillons que la référence.

| Bloc qui adopte une nouvelle version | 64 trames, médiane | 64 trames, maximum | 256 trames, médiane | 256 trames, maximum |
| --- | ---: | ---: | ---: | ---: |
| Règle | 17,9 µs | 26,6 µs | 53,7 µs | 79,3 µs |
| Voix, état compatible | 18,2 µs | 25,8 µs | 53,9 µs | 75,6 µs |
| Voix, état incompatible | 17,9 µs | 27,2 µs | 53,9 µs | 78,7 µs |
| Effet, avec fondu | 18,0 µs | 26,9 µs | 54,2 µs | 82,2 µs |

- **Pointes** : un remplacement ne se distingue pas d’un bloc ordinaire, dont le maximum
  atteint 33 à 43 µs à 64 trames et 94 à 118 µs à 256. L’effet mesuré ne fait que copier :
  un vrai effet coûte deux fois son prix pendant le fondu.
- **Latence ajoutée** : 0 trame.
- **Préparation** : 3 à 4 ms pour l’ensemble, hors du thread audio. `publish` prend moins de 3 µs.
- **Synthétiseur existant** : échantillons identiques avant et après dans les 36
  configurations. L’écart médian de temps est de −0,6 %, sous le bruit de mesure.

```powershell
cmake -S . -B build/live-measures -G "Visual Studio 17 2022" -A x64 -DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP -DCYAUDIOCORE_BUILD_LIVE_MEASUREMENTS=ON
```

```powershell
cmake --build build/live-measures --config Release --target cyaudio_live_measurements
```

```powershell
build/live-measures/Release/cyaudio_live_measurements.exe
```

## Compatibilité avec CyDSP

| CyDSP | Fourni par | Vérifié |
| --- | --- | --- |
| 0.3.2, `5aad486` | Sources | Core seul : 15 suites |
| 0.4.7, `478a171`, révision publiée | Sources | Bibliothèque complète : 38 suites |
| 0.4.7, `5e932d5` | Sources | Bibliothèque complète : 31 suites, paquet installé et déplacé |
| 0.4.7, `5e932d5` | Paquet installé | Core seul : 13 suites, puis installation et consommateur |
| 0.5.0, `c82cb40` | Sources | Bibliothèque complète : 38 suites, paquet installé et déplacé |
| 0.6.0, `dfc5c8d` | Sources | Bibliothèque complète : 38 suites |
| 0.7.0, `1506065` | Sources | Bibliothèque complète : 38 suites, aussi avec AddressSanitizer ; paquet installé et déplacé. Linux x64 sans Plugins : 30 suites |

Le 27 décembre 2026, `478a171` était la dernière révision publiée de CyDSP. Tous ces résultats
datent de ce jour, sauf les deux lignes `5e932d5`, plus anciennes et non refaites.

Les modes `beats` et `texture` de `ReadAheadSource` demandent CyDSP 0.7. Avec eux, la bibliothèque
complète a une suite de plus, `clipModes` : ses 39 suites passent avec les versions 0.4.7
(`478a171`), 0.5.0, 0.6.0 et 0.7.0.

**Recherche d’un paquet installé** — CMake essaie les séries 0.4, 0.3, 0.5, 0.6 puis 0.7. Installer
CyDSP 0.7 à côté d’une série plus ancienne ne change donc rien. Pour le choisir, donnez `CyDSP_DIR`
ou `-DCYAUDIOCORE_CYDSP_SERIES="0.7;0.6;0.5;0.4;0.3"`. Une série absente de la liste est refusée.

Un dossier de compilation déjà configuré garde l’ancienne liste dans son cache. S’il refuse un
paquet 0.7, donnez-lui cette option une fois.

Ce choix, et le refus d’une série 0.8, ont été vérifiés avec des paquets factices qui ne
contiennent qu’un numéro de version : ils prouvent la recherche, pas la compatibilité du code.

**Core installé** — Il exige toujours la version exacte de CyDSP avec laquelle il a été
construit, et le composant `Stretch` si nécessaire. Une autre correction de la même série est
refusée.

```powershell
python scripts/validate_live_package.py --build-dir build/live-tests
```

**Clients existants** — Le code source compile sans changement. Recompilez-le avec Core, car
`SynthVoiceRenderer` et `SynthVoiceInfo` ont chacun un membre de plus. Une
initialisation par accolades de `SynthVoiceRenderer` reste valable : le nouveau membre vaut 1.

**Non testé** : Windows x86 et ARM64, Android, macOS, et Plugins sous Linux.

## Intégrer CyAPL et CyDAW

**Pour CyAPL**, un programme compilé devient une ou plusieurs tables :

| Script | Table | Capacités à fournir |
| --- | --- | --- |
| Contrôleur, effet MIDI | `EventModule` | `EventContext` : événements, position musicale, `router`, `commands` |
| Effet audio | `ProcessModule<T>` | Ports audio en entrée et en sortie, événements, position musicale |
| Voix d’instrument | `VoiceModule<T>` | `SynthVoiceInfo`, 1 ou 2 canaux |

- Calculez `ModuleState::kind` à partir de la forme de l’état du programme.
- Numérotez les révisions au moment de l’édition, pas à la fin de la compilation : une
  compilation lente ne remplacera pas une plus récente.
- `rememberAndSend` devient `router->send`, `releaseOriginal` devient `router->release`,
  `host.post` devient `commands->post` et `consume()` renvoie `EventClaim::claimed`.
- Les noms et les adresses sont résolus en numéros avant l’audio.

**Pour CyDAW**, il reste à écrire :

- la correspondance entre les destinations du routeur et les pistes, et l’appel de
  `router.releaseAll` à l’arrêt ;
- le remplissage de `ProcessSegment` depuis son transport ;
- le décodage OSC, la conversion des dates OSC vers `steady_clock` et l’envoi des retours ;
- le choix de priorité entre associations classiques et scripts, avec `EventChain::setOrder` ;
- le chargement du code compilé, qui doit rester en mémoire tant que `destroy` n’a pas été appelé ;
- l’appel régulier de `collect` sur chaque hôte de modules.

**Rien n’a été modifié dans CyDAW.** `PluginTransport` garde son nom et sa disposition ;
seul son en-tête a changé, et `Plugin.h` l’inclut toujours.
