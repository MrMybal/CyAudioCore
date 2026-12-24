---
id: troubleshooting
title: Dépannage
description: Diagnostiquer les erreurs de paquets, le silence, les underruns, les workers et les déconnexions MIDI.
section: Aide
order: 10
sourceRevision: 2
previous: lifecycle
next:
kind: guide
---

## Partir de l’opération en échec {#diagnose}

Relevez son `Status` exact, les limites de fréquence/canaux/trames préparées et la génération de connexion concernée. Consultez les diagnostics sur le propriétaire de contrôle. N’ajoutez jamais de journalisation, d’accès fichier ou d’attente au callback audio pour diagnostiquer un échec. La [référence des statuts](doc:lifecycle#errors) explique les réponses courantes.

## CMake ne trouve pas ou refuse un paquet {#cmake}

**Vérification :** le préfixe d’installation contient `lib/cmake/CyAudioCore` et le paquet CyDSP. `CMAKE_PREFIX_PATH` désigne ce préfixe, pas les sources ni une archive individuelle. Un Core installé demande la version exacte de CyDSP utilisée à sa compilation ; la version minimale compatible des sources ne remplace pas cette correspondance.

**Correction :** installez le paquet CyDSP correspondant ou recompilez Core contre la dépendance souhaitée. Utilisez un nouveau dossier de compilation applicatif après un changement d’architecture, de compilateur/runtime ou de préfixes. Si `Sources` ou un autre composant manque, compilez et installez ce module et ses dépendances. Voir [compiler et lier](doc:setup#requirements).

**Réussite :** CMake configure l’application et le [tutoriel du premier bloc](doc:quickstart#run) se termine avec `0`.

## Le flux s’ouvre mais aucun son n’est audible {#silent-audio}

**Vérification :** l’[exemple de périphérique](doc:audio#callback) laisse volontairement la sortie préparée silencieuse. L’[exemple mémoire](doc:setup#first-block) n’ouvre aucun périphérique. Aucun des deux ne raccorde automatiquement le transport au callback d’un périphérique.

**Correction :** vérifiez d’abord l’exemple mémoire, puis raccordez votre moteur préparé à la vue de sortie du callback. Contrôlez l’état de lecture, la fréquence, l’organisation des canaux, la sélection des sorties actives et les statuts retournés. Confirmez le fournisseur/backend et le périphérique souhaités sur le propriétaire de contrôle. Un backend explicitement demandé mais indisponible échoue ; examinez cet échec avant de changer de fournisseur.

**Réussite :** le callback reçoit des blocs valides et votre moteur remplit les canaux de sortie prévus. Vérifiez toute installation d’écoute à faible niveau ; les échantillons de test constants ne constituent pas un signal d’écoute.

## La lecture manque de données ou l’enregistrement perd des blocs {#underruns}

**Vérification :** préparez et préremplissez `ReadAheadSource` pendant que le consommateur est inactif. Consultez les underruns du transport et `BackgroundRecorder::droppedBlocks()` hors du callback. Confirmez les limites préparées de bloc, de canaux et de files.

**Correction :** dimensionnez les pages de lecture anticipée et les files d’enregistrement pour la charge prévue, gardez les accès disque dans les workers et choisissez délibérément `UnderrunPolicy`. `hold` et `silenceAndAdvance` n’avancent pas le temps de la même façon. Arrêtez l’accès audio avant de préparer à nouveau les capacités. N’attendez pas le disque et n’appelez ni `prefill` ni `finish` dans le callback.

**Réussite :** les compteurs cessent d’augmenter sous la charge prévue, la lecture suit la politique temporelle choisie et `finish()` réussit après l’arrêt du producteur. Voir [fichiers et sources](doc:sources).

## Un worker de plugin ne charge pas ou manque une sortie {#plugin-worker}

**Vérification :** `PluginIsolationOptions::workerExecutable` est un chemin absolu vers l’exécutable worker correspondant. Les fournisseurs intégrés l’exigent. Faites correspondre architecture, runtime C++, ABI et protocole version 5. Les chemins de modules doivent désigner un module réel du format explicitement sélectionné.

**Correction :** compilez et installez le worker avec `CYAUDIOCORE_BUILD_PLUGIN_WORKER=ON` ; examinez le statut du scan/de l’activation, les bus et les capacités de boîte aux lettres sur le propriétaire de contrôle. En mode pipelined, le premier bloc est silencieux et `process()` utilise la taille fixe d’activation. En mode même cycle, utilisez `submit`/`collect`/`discard`, pas `process()` ; `would_block` n’autorise ni attente ni boucle active. Continuez à traiter les demandes du thread principal et la surveillance hors audio. Un plugin qui bloque son propre thread principal, par exemple avec un menu modal, continue de jouer ; les appels explicites (état, paramètres, éditeur) l’attendent et arrêtent le worker après `controlTimeoutMs`.

**Réussite :** le scan retourne des descripteurs, l’activation réussit et la sortie suit le contrat d’ordonnancement choisi. Un plantage exige toujours une politique de rétablissement explicite de l’application. Voir [charger un plugin](doc:plugins#load) et [ordonnancer les workers](doc:workers).

## Le MIDI se reconnecte mais des notes restent tenues {#midi}

**Vérification :** appelez régulièrement `poll(nowMs)` sur le propriétaire de contrôle/worker sérialisé et comparez la génération de connexion et l’état connecté. Les anciens indices de ports et événements d’époque précédente ne sont pas des identités valides pour la nouvelle connexion.

**Correction :** relâchez les voix tenues lorsque l’état ou la génération change. Résolvez une identité prise en charge dans le catalogue courant, traitez les ambiguïtés et collectez les nouveaux événements avec l’ancrage d’horloge audio actuel. N’attendez pas les messages de fin de note perdus.

**Réussite :** les voix tenues sont relâchées et les nouveaux événements utilisent la génération courante. Voir la [reconnexion MIDI](doc:midi#reconnect).

## Un lien du manuel, une recherche ou un graphe semble incomplet {#manual}

**Vérification :** ouvrez `Documentation.html` depuis le dossier exporté complet, avec `DocData` à côté. Conservez la route après `#`, avec la page et l’ancre, lors de la copie d’un lien d’aide. Effacez au besoin les filtres de langage de code/type de contenu de la recherche.

**Correction :** restaurez tout l’export correspondant plutôt que son seul HTML. Dans un graphe, ouvrez la **Vue textuelle : nœuds et connexions** pour trouver un nœud, ou activez **Explorer le graphe** pour déplacer et zoomer. Échap quitte l’exploration ou ferme l’agrandissement. Changez de langue depuis le lecteur pour garder la destination courante.

**Réussite :** les deux langues affichent le même sujet, la recherche rejoint la section souhaitée et le [graphe de lecture](doc:sources#signal-flow) propose ses nœuds et liens.
