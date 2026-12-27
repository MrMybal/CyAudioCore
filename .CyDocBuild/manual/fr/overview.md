---
id: overview
title: CyAudioCore
description: Choisir les services de votre application audio.
section: Guides
order: 0
sourceRevision: 5
previous:
next: setup
kind: guide
---

## Construire une application audio {#purpose}

CyAudioCore 0.2.1 est une bibliothèque C++20 pour les moteurs audio, stations de travail et applications musicales. Elle fournit les périphériques audio et MIDI, fichiers, transport, instruments et hôtes de plugins. CyDSP fournit le calcul numérique. Votre application possède son interface graphique, sa boucle d’événements et son ordonnanceur audio.

```diagram
{"type":"flow","title":"Responsabilités des bibliothèques","nodes":[{"id":"app","label":"Application","x":0,"y":0},{"id":"core","label":"Services CyAudioCore","x":260,"y":0},{"id":"dsp","label":"Traitements CyDSP","x":520,"y":0}],"edges":[{"from":"app","to":"core"},{"from":"core","to":"dsp"}],"description":"L’application possède l’interface et l’ordonnanceur. CyAudioCore organise les services audio et appelle les API publiques de CyDSP pour le calcul."}
```

Cette version est **en développement** et distribuée sous forme de sources. Vérifiez les [prérequis de CyDSP](doc:setup#requirements) avant la compilation. Utilisez des archives statiques correspondant à l’ABI de votre application et évaluez vos périphériques et plugins sur le système cible.

## Choisir un point de départ {#start}

| Votre objectif | Parcours conseillé |
| --- | --- |
| Premier projet C++ | [Compiler et lier](doc:setup) → [Premier bloc audio](doc:quickstart) → [Connecter l’audio](doc:audio) |
| Lecteur ou enregistreur | [Fichiers et sources](doc:sources) → [Propriété des ressources](doc:lifecycle#owners) |
| MIDI et instruments | [Connecter le MIDI](doc:midi) → [Relâcher les voix à la reconnexion](doc:midi#reconnect) |
| Jeu en direct | [Essayer le clavier](doc:live#keyboard) → [Remplacer un effet à plusieurs ports](doc:live#ports) |
| Plusieurs appareils ou de nombreux clips | [Relier des canaux virtuels](doc:audio#virtual) → [Partager les threads de lecture](doc:sources#shared) → [Modifier une carte de temps](doc:sources#live-map) |
| Hôte de plugins | [Charger un plugin](doc:plugins#load) → [Contrats CLAP](doc:clap) → [Ordonnancer les workers](doc:workers) |
| Référence de l’API publique | [Modules et buffers](doc:api) → [Durées de vie et erreurs](doc:lifecycle) |
| Erreur ou absence de son | [Dépannage par symptôme](doc:troubleshooting) |

## Utiliser ce manuel {#navigation}

Ouvrez `Documentation.html` avec le dossier `DocData` complet à côté. La lecture ne demande ni serveur ni Node.js. Utilisez l’arbre des pages, le sommaire, le choix de langue et la recherche ; Ctrl+K ouvre la recherche. Les pages et sections anglaises et françaises partagent leurs identifiants : un lien contextuel peut changer de langue en gardant sa destination.

La recherche peut filtrer le type de contenu et le langage de code ; effacez ces filtres si un résultat manque. Les boutons **Précédent/Suivant** suivent le parcours proposé, tandis que le fil d’Ariane et l’arbre indiquent la hiérarchie des rubriques. **Mon espace** regroupe vos favoris et notes locales. Les schémas s’agrandissent dans la fenêtre ; Échap revient à la page.
