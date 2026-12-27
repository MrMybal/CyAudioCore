# Livraison pour CYNAPHOR : besoins 1 à 5

27 décembre 2026. Premier livrable de la fiche « Préparer CyAudioCore pour CYNAPHOR ». Le code part du commit `fb2b7c3`. Les modes Beats et Texture du besoin 8 s’y ajoutent.

## État des treize besoins

| N° | Besoin | État | Preuve |
| --- | --- | --- | --- |
| 1 | Modules à plusieurs ports audio | Fait | Suites `modulePorts`, `liveModules` |
| 2 | Équipe de threads audio | Fait | Suite `renderCrew`. L’usage dans `MultiBusGraph` demande CyDSP 0.6 |
| 3 | Nombreux fichiers, peu de threads | Fait | Suite `streamService` |
| 4 | Carte de temps modifiable pendant la lecture | Fait | Suite `liveTimeMap` |
| 5 | Appareils reliés à des canaux virtuels | Fait | Suites `virtualIo`, `virtualIoDrift`, `virtualIoHour` |
| 6 | Sortie MIDI 1 à la date demandée | Absent | |
| 7 | Synchronisation | Absent | |
| 8 | Modes Beats et Texture, formats nommés | Beats et Texture faits, formats nommés absents | Suite `clipModes`, avec CyDSP 0.7. Pour les formats nommés, CyDSP fournit le calcul depuis la 0.6 |
| 9 | Source à vitesse libre | Absent | CyDSP 0.7 fournit le calcul : `VariableSpeedPlayer` |
| 10 | Fin d’une note avant le relâchement | Absent | |
| 11 | Échantillons lus depuis le disque | Absent | Peut s’appuyer sur `StreamService` |
| 12 | Cache de spectrogramme | Absent | |
| 13 | Client JACK à ports nommés | Absent | |

Guides : [ports audio des modules](LiveServices.fr.md#effets-à-plusieurs-ports-audio), et [threads, fichiers et appareils](SharedServices.fr.md).

## API cassées

| Changement | Conséquence |
| --- | --- |
| `ProcessView::input` et `output` deviennent `inputs[i].audio` et `outputs[i].audio` | Modifier chaque module et chaque hôte |
| Un `ProcessModule` annonce ses ports dans `inputs` et `outputs` | Sans ports, il est refusé avec `channel_mismatch` par un hôte qui en attend |
| `ProcessModuleHost::prepare` reçoit `ProcessModuleOptions` | Donner les ports et la latence de l’hôte |
| `ProcessEvent` a un nouveau dernier membre, `ramp` | Recompiler ensemble Core et ses clients |
| `ReadAheadSource::info().frames` suit la dernière carte de temps | Le relire après `setTimeMap` |
| `CyAudioCore::Core` demande la bibliothèque de threads du système | CMake la cherche seul dans le paquet installé |

Sans casser le code existant :

- `BackgroundRecorder::prepare` a un paramètre facultatif de plus.
- Une source dont le mode suit une carte garde trois pages de plus en mémoire.
- `SourceStretchProcessor` a deux nouvelles méthodes virtuelles, `inputLookahead` et `reset`, avec une version par défaut : recompiler les clients.
- `makeClipStretch` et `ClipStretchLimits` sont nouveaux.
- Avec CyDSP 0.7, `beats` et `texture` sans `SourceStretchProvider` jouent au lieu de renvoyer `unsupported_format`. Un `SourceStretchProvider` donné reste prioritaire.

### À changer dans chaque projet

| Projet | Travail | Vérification |
| --- | --- | --- |
| CyDaw | Recompiler | Recherche dans ses sources : aucune des API modifiées n’y est utilisée. Non compilé |
| CyRTC | Recompiler | Même recherche. Non compilé |
| CyAL | Modifier `adapters/CyAudioCore.h` et `tests/cyaudiocore/AdapterTests.cpp` | Une copie modifiée de l’adaptateur ne donne plus d’erreur venant de CyAudioCore |

**Adaptateur de CyAL**, dans `makeProcessModule` :

```cpp
// Dans detail::Processor, pour que les ports vivent autant que le module :
cyaudio::AudioPort input, output;

// Avant module.process :
p->input = cyaudio::AudioPort::discrete(1, shown.inputChannels);
p->output = cyaudio::AudioPort::discrete(1, shown.outputChannels);
if (shown.inputChannels)
    module.inputs = {&p->input, 1};
if (shown.outputChannels)
    module.outputs = {&p->output, 1};

// Dans module.process : l’hôte vérifie déjà le nombre de canaux.
view.inputs[0].audio.channel(c)   // au lieu de view.input.channel(c)
view.outputs[0].audio.channel(c)  // au lieu de view.output.channel(c)
```

Dans ses tests, `host.prepare` doit recevoir les ports, et `ProcessView` se remplit avec des listes de `ProcessInput` et de `ProcessOutput`. Lors de l’essai, l’adaptateur d’origine avait aussi trois erreurs sans rapport avec CyAudioCore (`path`, `save`, `restore`) : CyAL était en cours de modification.

## Mesures

- **Besoin 2** : avec 7 aides, le bloc médian passe d’environ 2 800 µs à 400 µs. Pendant un rendu en arrière-plan, le plus long bloc est de 3 948 µs, pour 5 333 µs disponibles.
- **Besoin 3** : 1 000 sources préparées et 200 lues ensemble avec 4 threads, sans trame manquante.
- **Besoin 8** : préparer `beats` ou `texture` prend de 1 à 6 ms. Un cœur calcule environ 85 fois plus vite que la lecture. Un fichier stéréo à 48 kHz demande de 0,5 à 6 Mo jusqu’à la vitesse 4 et ±24 demi-tons, et 68 Mo pour `texture` à la vitesse 64 et ±48.
- **Besoin 6** : absent, donc non mesuré.

[Conditions et tableaux complets](SharedServices.fr.md#mesures)

## Vérifications

| Configuration | Résultat |
| --- | --- |
| Windows x64, MSVC 19.40, CyDSP 0.5.0 (`c82cb40`) | 38 suites sur 38 ; paquet installé, déplacé et utilisé par un projet séparé |
| Windows x64, CyDSP 0.6.0 (`dfc5c8d`) | 38 suites sur 38 |
| Windows x64, CyDSP 0.7.0 (`1506065`) | 38 suites sur 38, aussi avec AddressSanitizer ; paquet installé, déplacé et utilisé par un projet séparé |
| Windows x64, CyDSP 0.4.7 publié (`478a171`) | 38 suites sur 38 |
| Windows x64, CyDSP 0.3.2 (`5aad486`), Core seul | 15 suites sur 15 |
| Linux x64 sous WSL 2, GCC 13.3, CyDSP 0.7.0, sans Plugins | 30 suites sur 30 |
| Linux x64, ThreadSanitizer, CyDSP 0.5.0 | Aucun accès concurrent dans `renderCrew`, `streamService`, `liveTimeMap` et `virtualIo` |

**Besoin 8, Beats et Texture** : essais refaits ensuite, avec la suite `clipModes` en plus.

- Windows x64 : 39 suites sur 39 avec CyDSP 0.7.0, 0.6.0, 0.5.0 et 0.4.7 publié ; 15 sur 15 pour Core seul avec la 0.3.2.
- Sans Plugins, avec CyDSP 0.7.0 : 31 suites sous Linux x64, et 31 suites sous Windows avec AddressSanitizer.
- Avant la 0.7, `clipModes` vérifie seulement que les deux modes sont annoncés comme indisponibles et refusés sans perdre la source en place.

ThreadSanitizer a trouvé un vrai défaut, corrigé : `VirtualAudioIo::detach` pouvait libérer un appareil sans attendre correctement la fin du bloc en cours. Sur x86, l’effet était improbable ; il était possible sur ARM.

**Non vérifié** : matériel audio réel, macOS, ARM, Windows 32 bits et disque froid.

**Défauts trouvés pendant ces essais, corrigés depuis** : sous Linux, une écriture FLAC ratée, par exemple sur un disque plein, arrêtait le programme, et une écriture Ogg Vorbis ratée laissait la mémoire de l’encodeur occupée. `AudioFileWriter` renvoie maintenant `io_error` dans les deux cas. [Corrections locales](Licensing.md#local-corrections-to-chocs-flac-and-ogg-headers)

## Code repris de CyDaw

| Fichier de CyDaw, commit `6f34ca7` | Fichier de CyAudioCore |
| --- | --- |
| `include/cydaw/realtime/RenderCrew.h` | `include/cyaudio/core/RenderCrew.h` |
| `src/realtime/RenderCrew.cpp` | `src/core/RenderCrew.cpp` |
| `tests/RenderCrewTests.cpp` | `tests/RenderCrewRegression.cpp` |

Les trois ont été adaptés. Git ne leur connaît qu’un auteur, CyberAlien. `VirtualAudioBus.h` a seulement servi à comprendre le comportement attendu : aucune ligne n’en est reprise.
