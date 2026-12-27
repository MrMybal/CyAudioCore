# CyAudioCore 0.2.1

EN DÉVELOPPEMENT. Sources uniquement, aucune release binaire.

CyAudioCore fournit les services audio et s'appuie sur l'API publique de CyDSP pour le calcul numérique. Les formats persistants existants sont conservés. Voir [architecture](docs/Architecture.md) et [validation](docs/Validation.md).

## Non publié

- Jeu en direct : `CyAudioCore::Core` seul conduit maintenant les notes et les commandes des ports d’entrée jusqu’au son. Les événements typés gardent leur port, leur connexion, leur groupe, leur canal, leur précision et l’identité de la note ; un routeur relâche les notes réellement jouées, sur la destination qui les a jouées ; commandes et retours passent d’un thread à l’autre sans écho ni boucle. [Guide, limites et mesures](docs/LiveServices.fr.md)
- Remplacement à chaud : règles d’événements, effets et programmes de voix préparés hors du thread audio peuvent être échangés entre deux blocs pendant que des notes sonnent. Une version refusée laisse jouer la version en place. `Synthesizer::setRenderer` refuse toujours un changement tant que des voix sont actives.
- Synthétiseur : les moteurs de voix peuvent être stéréo et `processEvents` accepte les événements typés. Les moteurs mono existants donnent les mêmes échantillons.
- `SynthVoiceRenderer` et `SynthVoiceInfo` reçoivent un nouveau dernier membre : recompiler ensemble Core et ses consommateurs. Le code source existant compile sans changement. `PluginTransport` passe dans `cyaudio/core/Transport.h`, toujours inclus par `Plugin.h`.
- CMake trouve un CyDSP 0.5 installé quand ni 0.4 ni 0.3 n’est présent. `CYAUDIOCORE_CYDSP_SERIES` change cet ordre et `CyDSP_DIR` reste prioritaire. Un Core installé exige toujours la version exacte de CyDSP avec laquelle il a été construit. [Versions vérifiées](docs/LiveServices.fr.md#compatibilité-avec-cydsp)
- La compilation de référence utilise [CyDSP 0.4.7 à la révision `478a171`](https://github.com/MrMybal/CyDSP/tree/478a1715ad2cb8857eb67b3444c92640e577c6b8), qui contient les corrections de `0ff7a86`. Si vous utilisez la 0.4.7 initiale, recompilez ensemble CyDSP, Core et leurs consommateurs. Les signatures publiques utilisées par Core restent identiques, mais la disposition en mémoire de `Adsr` et de `Fir` a changé. [Validation des paquets](docs/CyDSPCurrent.fr.md)
- Fichiers FLAC : après un saut, la lecture rendait le bloc suivant à la place du bloc demandé, soit jusqu’à un bloc (environ 0,1 s) de retard. `AudioFileReader::read` rend maintenant les frames demandées depuis n’importe quelle position.
- Fichiers FLAC : un saut dans le dernier bloc, un fichier sans longueur enregistrée ou un fichier tronqué pouvaient faire boucler le lecteur sans fin. La fin du fichier est maintenant signalée ; les données manquantes donnent `io_error` et le reste du fichier reste lisible.
- Sécurité : la copie de libFLAC 1.3.1 embarquée par CHOC reçoit le contrôle de bornes de libFLAC 1.3.4 pour CVE-2020-0499 (lecture de 4 octets après un tampon du tas). [Corrections locales et provenance](docs/Licensing.md#local-corrections-to-chocs-flac-and-ogg-headers)
- Fichiers : trois plantages sont corrigés. Créer un fichier FLAC dans une configuration refusée par libFLAC (plus de huit canaux, certaines fréquences) renvoie `unsupported_format` et laisse la destination intacte ; un bloc FLAC qui contient moins de canaux que ne l’annonce l’en-tête donne `io_error` ; des flux Ogg Vorbis chaînés peuvent changer de nombre de canaux.
- Fichiers FLAC : une écriture qui échoue, par exemple sur un disque plein, n’arrête plus le programme pendant la fermeture du fichier. Cela arrivait sous Linux après toute écriture ratée, et sur tous les systèmes quand le flux refusait de revenir à l’en-tête. `AudioFileWriter` renvoie `io_error` et laisse la destination intacte. Ouvrir un fichier WAV, AIFF, AIFC, CAF ou FLAC sur un flux qui ne peut pas recevoir l’en-tête renvoie aussi `io_error`, et non plus `unsupported_format`.
- Fichiers Ogg Vorbis (Linux) : une écriture qui échoue ne laisse plus la mémoire de l’encodeur occupée.
- Fichiers (Windows) : un retour en arrière dans un fichier AAC ou WMA ne se bloque plus de temps en temps pour toujours, un défaut du saut sur place de Media Foundation. Le lecteur, qui sert aussi au M4A, repart maintenant avec un décodeur neuf sur le fichier qu’il garde ouvert ; les échantillons décodés sont inchangés et chaque retour en arrière prend environ 1 ms de plus.
- Sources : un fichier lu en boucle avec `ReadAheadSource` n’a plus de trou à chaque retour au début. La méthode virtuelle `AudioSource::setLoop(first, end)` est ajoutée, ce qui modifie l’ABI des sources : recompiler les implémentations de sources précompilées et tous les consommateurs. [Contrat](docs/DawIntegration.md#background-playback-and-assets)
- Plugins isolés : `pumpMainThread` n’attend plus le thread principal du worker. Un plugin qui l’occupe avec un menu modal ou un sélecteur de fichiers n’est plus arrêté, et un pump ne coûte plus environ 13 ms par instance. Les appels de contrôle explicites attendent toujours jusqu’à `controlTimeoutMs`. Le protocole du worker passe en version 5 : recompiler ensemble la bibliothèque et ses workers.
- Plugins isolés : les appels d’éditeur ne jettent plus le bloc audio en vol, `reset` sur un format sans reset temps réel renvoie tout de suite `unsupported_format` au lieu de rendre muets les blocs suivants, et les attentes de contrôle laissent `WM_QUIT` à l’application.
- Synthétiseur : la pédale et les messages de mode ne relancent plus le relâchement d’une voix MIDI 2 ; une touche rejouée alors qu’elle sonne encore reprend avec le fondu de vol de voix au lieu d’un clic ; la voix d’un échantillon sans boucle est libérée à la fin de l’échantillon.
- MIDI : Reset All Controllers suit la RP-015 et conserve volume, panoramique, banque, contrôleurs de son et niveaux d’effets. Un message de configuration MPE n’arrête les notes et ne réinitialise l’état que de sa propre zone. Les fichiers MIDI qui contiennent des blocs de type inconnu sont lus.

## Changements de la version 0.2.1

- La dépendance de référence devient CyDSP 0.4.7 et le runtime de traçage optionnel devient CyInsightLib 0.1.1 publié. Recompiler les modules instrumentés avec les mêmes en-têtes et archives du runtime. [Intégration et validation](docs/CyInsightIntegration.md)
- Validation du format de capture 1.1, des erreurs de portée et des tâches audio qui reprennent sur un autre thread. Le banc de packages contrôle les versions réellement chargées et sélectionne explicitement l’installation courante.
- Le manuel bilingue est servi depuis `main`, sous `docs/`, avec le même lecteur généré que le paquet hors ligne.

## Changements de la version 0.2.0

- Cette version mineure ajoute la méthode virtuelle `AudioSource::skipUnderrun(nextFrame)`, ce qui modifie l’ABI des sources. Lorsque le transport avance après un manque de données, il appelle cette méthode pour que `ReadAheadSource` puisse remplir le cache à la nouvelle position et reprendre la lecture. Les implémentations existantes peuvent garder la méthode vide fournie par défaut. Recompiler les implémentations de sources précompilées et tous les consommateurs avec les en-têtes et les archives 0.2.0. [Contrat de lecture anticipée et du transport](docs/DawIntegration.md#background-playback-and-assets)
- CyDSP 0.4.6 était la dépendance de référence de cette version. Il corrige la lecture inversée des grains dans `SourceBatch` et le mixage en bypass dans `MultiBusGraph`. [Historique de la dépendance](docs/CyDSPCurrent.fr.md)
- Quand un plugin isolé sature son tampon de sortie MIDI, l’hôte conserve le bloc audio et signale les événements perdus. Le rejet d’une configuration de périphérique invalide laisse le flux en cours actif. À la réouverture, les proxies PCM d’édition restituent la fréquence d’échantillonnage exacte de la source, y compris les fréquences fractionnaires.
- Le chargement d’une réponse impulsionnelle réutilise le tampon décodé si le nombre de canaux correspond déjà. Lors d’un `flush` sur un plugin inactif, le worker dimensionne le tampon d’entrée selon la requête et réutilise son tampon de sortie d’un appel à l’autre.

## Changements précédents

- Compatibilité CyDSP 0.4.5 : retrait explicite du délai HRTF commun et rendu direct/FFT avec le transport et le graphe ; archives, headers et workers installés de même version. La prise en charge des paquets 0.4 installés et le contrôle exact de la version de dépendance statique sont conservés. Voir l’[intégration courante](docs/CyDSPCurrent.fr.md).
- Compatibilité avec CyDSP 0.3.2 : reconstruction des archives et contrôle du paquet installé avec sa version exacte ; couverture de la convolution via le transport et le graphe, avec blocs variables et buffers partagés. Voir la [référence courante](docs/CyDSPCurrent.fr.md).

- Les fournisseurs publics de plugins isolent chaque instance et chaque scan ; contrôles CLAP et presets par IPC, mode même cycle sans attente et worker optionnel. Voir [configuration et utilisation](docs/PluginIsolation.fr.md).

- CLAP devient le format principal : contrôles des extensions stables 1.2.10, configurations de ports, modulation polyphonique, presets, métadonnées et services applicatifs ; voir le [contrat et ses limites](docs/Clap.fr.md).

- Exige CyDSP 0.3.0. Le synthétiseur rend les enveloppes et les voix d'échantillonneur par les formes par bloc `Adsr::process` et `SampleData::render` de CyDSP, à sortie inchangée ; voir les [mesures](docs/Measurements.md).
- Sources : `ReadAheadSource::readAt` n'efface que les frames qu'il n'écrit pas ; les workers de lecture anticipée et d'enregistrement sont réveillés par une notification non bloquante au lieu d'une interrogation toutes les millisecondes.
- Fichiers : les échecs d'écriture sont signalés, le PCM entier est restitué exactement et l'export arrondit au plus proche, un fichier sans métadonnées se réexporte, une écriture par chemin ne remplace la destination qu'une fois complète, et les écarts bénins RIFF/AIFF sont tolérés dans les mêmes bornes.
- MIDI : l'entrée MIDI 1 native ne se déconnecte plus sur une lecture vide, un événement trop grand pour le tampon de destination est écarté et compté au lieu de bloquer l'entrée, MIDI-CI évince le pair vu le moins récemment, Property Exchange termine les réponses rejetées, et Flex Data Set Chord Name suit l'empaquetage standard (changement de format filaire).
- Plugins : le processus worker exécute l'audio sur son propre thread avec réveil par événement (protocole version 4), garde ses bornes hors de portée de l'enfant, se rétablit après un chargement échoué et republie la latence ; JSFX conserve l'état @serialize à l'activation et n'exécute plus @init au démarrage du transport ; un événement de sortie rejeté ne rend plus le bloc muet.
- Plugins : veille automatique CLAP/VST3 à queue finie, politiques explicites sur silence/désactivée, réveils par génération et blocs silencieux locaux ; le protocole 4 exige des helpers reconstruits ensemble.
- Tests : une entrée CTest par suite ; `cyaudio_tests <suite>...`, `--keep-going` et `--list` permettent de sélectionner et de poursuivre.

macOS et Linux desktop restent à tester. Le MIDI/audio matériel et la compatibilité avec tous les plugins ne sont pas validés. SVE reste soumis à la présence du CPU/OS. Aucun nouveau résultat ne doit être déduit de l’ancienne matrice monolithique.
JSFX utilise le backend bytecode portable ; son canvas natif est limité à Windows. AU/AAX sont des frontières de providers, pas des hôtes intégrés. L’énumération des programmes/unités VST3 reste à compléter.
