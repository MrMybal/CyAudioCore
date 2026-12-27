---
id: sources
title: Fichiers, lecture et enregistrement
description: Garder les accès fichier dans les workers et lire les sources préparées.
section: Guides
order: 3
sourceRevision: 9
parent: overview
previous: audio
next: midi
kind: guide
---

## Choisir la bonne frontière {#files}

`AudioFileReader` et `AudioFileWriter` effectuent des accès fichier et peuvent allouer. Utilisez-les sur les threads de contrôle ou de travail. Interrogez `audioFileFormats()` pour les capacités réelles de lecture/écriture, limites de canaux et encodages acceptés. Les codecs de plateforme dépendent des encodeurs installés dans l’OS ; une valeur d’énumération ne garantit pas un encodeur disponible.

Le PCM entier WAV/AIFF/AIFC/CAF suit les conventions d’échantillons normalisés. L’export entier arrondit et borne dans la plage de destination. Des métadonnées absentes restent absentes ; l’écriture par chemin remplace la destination par un temporaire terminé à la fermeture. Vérifiez les échecs de `write`, `flush` et `close`, y compris le remplacement final.

Pour un fichier FLAC, `AudioFileReader::read(first, block, count)` commence à la trame demandée, même dans le dernier bloc compressé. Si la demande dépasse la fin du fichier, le lecteur renvoie `Status::end_of_stream`, indique dans `count` le nombre de trames lues et complète le bloc par du silence. Si un fichier tronqué ne contient pas toutes les trames annoncées, la lecture des données manquantes renvoie `Status::io_error`. Vous pouvez encore lire une partie intacte en amont.

La lecture d’une trame FLAC qui contient moins de canaux que l’en-tête ne l’annonce renvoie aussi `Status::io_error`. Si l’encodeur FLAC refuse le nombre de canaux ou la fréquence d’échantillonnage, l’ouverture en écriture renvoie `Status::unsupported_format` et laisse le fichier de destination intact.

Pour un fichier Ogg Vorbis composé de plusieurs flux enchaînés, dimensionnez le bloc de sortie selon le premier flux. Après un premier flux stéréo, un flux mono se joue sur les deux canaux. Si le premier flux est mono, le lecteur conserve le canal gauche des flux stéréo suivants.

Sous Windows, le lecteur Media Foundation reprend le décodage au début du fichier déjà ouvert lors d’un retour en arrière en AAC, M4A ou WMA. Pour des déplacements fréquents en cours de montage, utilisez un proxy PCM afin d’éviter les décodages répétés.

Un échec d’écriture en FLAC ou Ogg Vorbis renvoie `Status::io_error`. Vérifiez le résultat de `close` même si tous les blocs ont été écrits. Le flux peut encore échouer lors de la finalisation du fichier.

## Préparer la lecture d’un fichier {#playback}

`ReadAheadSource` confie le décodage/rééchantillonnage à son worker. Préparez et préremplissez pendant que le consommateur audio est au repos. Cette fonction prépare une source stéréo et son transport ; elle ne démarre ni la lecture ni un périphérique audio.

```cpp
#include <cyaudio/sources/ReadAheadSource.h>
#include <cyaudio/sources/AudioTransport.h>

cyaudio::Status preparePlayback(const std::filesystem::path& path,
                               cyaudio::ReadAheadSource<float>& source,
                               cyaudio::AudioTransport<float>& transport) {
    cyaudio::ReadAheadOptions options;
    options.outputRate = 48000;
    options.outputChannels = 2;
    auto status = source.prepare(path, options);
    if (status != cyaudio::Status::ok) return status;
    status = source.prefill(0, 512);
    if (status != cyaudio::Status::ok) return status;
    return transport.prepare({48000, 512, 2}, source);
}
```

Envoyez `TransportAction::play` depuis l’unique producteur de contrôle ; `AudioTransport::process` applique les commandes sur son propriétaire audio. Arrêtez le consommateur avant de fermer la source. Celle-ci vit plus longtemps que le transport. Les lectures courtes indiquent leur nombre exact de frames et complètent la fin par du silence.

`ReadAheadOptions` règle aussi la capacité des pages, les canaux/fréquence de sortie, les cartes temporelles et la politique de stretching. `SourceStretchMode` distingue choix automatique, rééchantillonnage et stretching ; consultez `stretchInfo()` plutôt que supposer le mode ou la latence. Le préremplissage peut attendre et reste hors callback. Suivez les sous-alimentations et choisissez explicitement `UnderrunPolicy` dans le transport.

## Choisir un mode de stretching {#stretch}

| `SourceStretchMode` | Pour |
| --- | --- |
| `repitch` | Changer la vitesse et la hauteur ensemble, comme sur une bande |
| `complex`, `tonal` | Les mixages, les voix et les sons qui ont une hauteur |
| `beats` | Les percussions : chaque tranche joue telle quelle, là où la carte de temps place son attaque |
| `texture` | Les nappes et les bruits, jusqu’à de très longs étirements. Ce mode change le son, même à vitesse normale |

`beats` et `texture` demandent CyDSP 0.7 ou plus. Regardez d’abord `sourceStretchCapabilities(mode).available` : avec CyDSP 0.6, `prepare` renvoie `unsupported_format`. Les deux suivent les courbes de vitesse et de hauteur. Ils n’ont pas de réglage de formants et refusent une hauteur par canal. Un `SourceStretchProvider` remplace le calcul intégré de n’importe quel mode par le vôtre.

## Lire un fichier en boucle {#loops}

Sur le thread de contrôle, appelez `transport.enqueue({cyaudio::TransportAction::setLoop, first, end, true})` avant d’envoyer la commande de lecture. Exprimez les bornes en trames de la source avec `first < end` et `end <= source.info().frames`. La boucle inclut `first` et exclut `end`. Vérifiez le statut de chaque commande. Pour désactiver la boucle, envoyez `{cyaudio::TransportAction::setLoop, 0, 0, false}`.

Au début du bloc suivant, le transport appelle `AudioSource::setLoop(first, end)`. Deux bornes égales signalent la fin du mode boucle. Si vous développez une source, utilisez cette notification pour anticiper les prochaines lectures. Conservez la position demandée par `readAt` et évitez toute allocation, entrée-sortie ou attente pendant la notification.

`ReadAheadSource` prépare le début de la boucle pendant la lecture de la fin. Si vous modifiez les bornes au dernier moment, le worker peut manquer le premier retour. Définissez-les suffisamment tôt et surveillez les [manques de données](doc:troubleshooting#underruns).

## Partager quelques threads entre de nombreux fichiers {#shared}

Par défaut, chaque `ReadAheadSource` et chaque `BackgroundRecorder` a son propre thread. Avec un `StreamService`, quelques threads les servent tous, en commençant par la source qui manquera de données la première. Liez `CyAudioCore::Sources`.

```cpp
#include <cyaudio/sources/ReadAheadSource.h>
#include <cyaudio/sources/StreamService.h>

cyaudio::Status prepareClip(const std::filesystem::path& path,
                            const cyaudio::StreamService& service,
                            cyaudio::ReadAheadSource<float>& source) {
    cyaudio::ReadAheadOptions options;
    options.outputRate = 48000;
    options.service = &service; // Déjà démarré par l’application.
    const auto status = source.prepare(path, options);
    if (status != cyaudio::Status::ok) return status;
    return source.cue(0, 24000); // Une demi-seconde reste en mémoire.
}
```

`cue` garde le début en mémoire : un clip part tout de suite, pendant que son fichier s’ouvre. `cued()` indique quand il est prêt. Appelez `preload` avant un départ prévu, et `rest` depuis le lecteur une fois le son arrêté : il rend les pages et ferme le fichier. `StreamServiceOptions::memoryLimit` borne les pages, les débuts gardés et les files, mais pas la mémoire que les codecs et le stretching réservent pour eux-mêmes. Donnez le service en dernier argument de `BackgroundRecorder::prepare` pour enregistrer avec les mêmes threads.

Appelez `preload` sur le thread de contrôle quand le lecteur est au repos. Si `rest()` renvoie `Status::update_queue_full`, réessayez lors d’un prochain passage du lecteur. Le thread de lecture n’a pas reçu la demande de fermeture du fichier. Évitez toute boucle d’attente dans le callback.

## Changer la carte de temps pendant la lecture {#live-map}

`setTimeMap(points)` remplace la carte de temps depuis le thread de contrôle, pendant que la source joue. L’ancienne carte joue jusqu’à ce que la nouvelle soit prête, puis un court fondu les relie. `setTimeMap(points, frame)` attend que la lecture atteigne cette trame. Seule la dernière carte attend, et un saut la joue toujours.

Préparez la source avec un [mode](doc:sources#stretch) qui suit une carte, sinon l’appel renvoie `unsupported_format`. Une carte refusée ne change rien. Après un appel réussi, relisez `info().frames`. Si le clip s’arrête désormais avant la fin de la boucle, définissez de [nouvelles bornes](doc:sources#loops) pour que la boucle continue de se répéter.

## Enregistrer sans accès fichier dans le callback {#recording}

Préparez `BackgroundRecorder` avec format, encodage, taille maximale de bloc et capacité de file. Le producteur audio appelle `push` ; le bloc est accepté ou refusé en entier. Surveillez `droppedBlocks()`. Après arrêt du producteur, appelez `finish()` sur le contrôle pour vider/rejoindre le worker et finaliser le fichier. La destruction n’est pas une opération du thread audio.

Les sources mémoire, proxies PCM, caches de formes d’onde et ressources d’instruments utilisent les mêmes [buffers et conventions de propriété](doc:api#buffers).

## Comprendre le trajet des échantillons {#signal-flow}

Le worker de `ReadAheadSource` lit et décode le fichier. Le transport consomme les trames préparées ; le callback du périphérique reçoit la sortie du moteur applicatif. Les liens représentent le transfert des données, pas des appels bloquants. Le graphe est explicatif : CyAudioCore ne câble pas ces objets automatiquement.

```graph
{"id":"playback-flow","title":"Lecture : du fichier au callback","controls":"minimal","nodes":[{"id":"file","title":"Fichier · worker","description":"Lecture et décodage hors du callback.","x":0,"y":0,"outputs":[{"id":"decoded","label":"PCM","type":"data"}],"link":"doc:sources#files"},{"id":"read-ahead","title":"ReadAheadSource","description":"Pages préparées ; préremplir avant la lecture.","x":290,"y":0,"inputs":[{"id":"decoded","label":"PCM","type":"data"}],"outputs":[{"id":"frames","label":"Trames","type":"float"}],"link":"doc:sources#playback"},{"id":"transport","title":"AudioTransport","description":"Consomme la source et applique les commandes de transport sur le propriétaire audio.","x":580,"y":0,"inputs":[{"id":"frames","label":"Trames","type":"float"}],"outputs":[{"id":"output","label":"Sortie","type":"float"}],"link":"doc:setup#first-block"},{"id":"callback","title":"Callback · audio","description":"Le moteur applicatif écrit la sortie du périphérique sans attendre le worker.","x":870,"y":0,"inputs":[{"id":"output","label":"Sortie","type":"float"}],"link":"doc:audio#callback"}],"links":[{"from":["file","decoded"],"to":["read-ahead","decoded"]},{"from":["read-ahead","frames"],"to":["transport","frames"]},{"from":["transport","output"],"to":["callback","output"]}]}
```

**Explorer le graphe** active le déplacement et le zoom ; Échap quitte ce mode. La **vue textuelle** donne les descriptions et les liens de chaque nœud, même sans manipuler le dessin. En cas de manque de données, consultez le [dépannage des underruns](doc:troubleshooting#underruns).

## Convertir les formats de canaux {#formats}

`ReadAheadSource` et `Synthesizer::setSample` convertissent un son quand le nombre de canaux change. Lors du passage de 5.1 à stéréo, le centre va des deux côtés à −3 dB et chaque canal surround rejoint son côté à −3 dB. Le mixage exclut le canal LFE.

Un fichier ne donne que son nombre de canaux. CyAudioCore en déduit le format avec `channelFormatFor` :

| Canaux | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 et plus |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Format | mono | stereo | lcr | quad | 5.0 | 5.1 | 7.0 | 7.1 | discrete |

Nommez les formats quand cette règle se trompe, par exemple pour des pistes séparées ou un enregistrement ambisonique. Avec `discrete`, les canaux gardent leur numéro et ceux en trop sont perdus.

```cpp
#include <cyaudio/sources/ReadAheadSource.h>

cyaudio::ReadAheadOptions stemOptions() {
    cyaudio::ReadAheadOptions options;
    options.outputChannels = 2;
    options.fileFormat = cyaudio::ChannelFormat::discrete; // Quatre pistes, pas du quad.
    return options;
}
```

`ImpulseResponse::load` ne déduit rien : quatre canaux sont souvent une matrice de stéréo vers stéréo. Pour convertir entre formats d’enceintes, nommez `fileFormat` et `outputFormat` dans `ImpulseLoadOptions`.

Un fichier FLAC ou Ogg Vorbis à sept canaux est un 6.1, qui n’a pas de format nommé : lisez-le en `discrete`, ou sans changer son nombre de canaux. Un fichier mono va seulement à gauche et à droite d’une sortie surround.

Les fichiers donnent et reçoivent toujours les canaux dans l’ordre d’un fichier WAV : gauche, droite, centre, LFE, arrières, côtés. La bibliothèque remet dans cet ordre les fichiers Ogg Vorbis, et les fichiers CAF, AIFF et AIFC qui portent une disposition de canaux d’Apple.

**Vous reprenez un projet existant ?** Refaites les exports Ogg Vorbis à 3 canaux ou à 5 canaux et plus produits par une ancienne version de CyAudioCore. Repartez des sources audio d’origine. Régénérez les proxys PCM et les caches de formes d’onde des fichiers Ogg Vorbis, CAF, AIFF et AIFC concernés pour qu’ils respectent le nouvel ordre des canaux.
