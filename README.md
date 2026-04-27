# Hackiie 2026

Ce projet a été réalisé pour l'Hackiie 2026, un hackaton organisé à l'ensIIE, dont le
thème était "Comment repenser le numérique face au changement climatique ?", et a remporté
le prix du *Coup de coeur du Jury*.

## GreenBench

GreenBench mesure une estimation CO2eq à partir de la charge machine.

Le projet contient:
- un daemon échantillonne CPU/processus et écrit des fichiers JSON (C++)
- un CLI pour estimer et agréger les données (C++)
- un outil benchmark (pas trop terminé) (C++)
- une API FastAPI (Python)
- une GUI GTK (Python)
- une mini interface web (pas trop utile) à la racine de l'API

## Compatibilité et dépendances

Le projet fonctionne uniquement sur Linux. Il faut aussi :

- Environnelent de développement C++:
	- `cmake` (>= 3.20)
	- un compilateur C++20 (`g++`,`clang++`)
	- `make` (ou autre backend de CMake)

- Environnement de développement Python:
	- `python3` (avec module `venv`)
	- `pip`

En termes de dépendances (les noms peuvent peut être varier selon la distribution) :

- Pour l'API Python (installées par `./setup.sh`):
	- `fastapi==0.115.0`
	- `uvicorn[standard]==0.30.6`

- Dépendances GUI Python (pour `./run.sh gui`):
	- `python3-gi`
	- `gir1.2-gtk-4.0` 

Il faut aussi :
- accès à `/proc` (utilisé par daemon/benchmark pour CPU/processus)
- idéalement, interface Intel RAPL (`/sys/class/powercap/intel-rapl:0/energy_uj`) pour mesurer l'énergie matérielle. Si absente, fallback sur modèle de puissance CPU.


## Installation (?)

Il n'y a pas de script d'installation à proprement parler pour ne pas polluer votre `$PATH`, vous pouvez
lancer les scripts associés avec leur chemin absolu. Typiquement sur ma machine, je fais `/home/nicolas/dev/hackiie/greenbench/run.sh`.
Vous n'avez besoin que de `run.sh` pour l'utilisation, et éventuellement de `co2_status.sh` pour utiliser la sortie
du programme autre part, voir l'exemple ci-dessous.

## Lancement

Depuis `greenbench/`:

```bash
./setup.sh
./run.sh
```

Binaires produits dans `greenbench/build/`:
- `greenbench-daemon`
- `greenbench-cli`
- `greenbench-benchmark`

API:
- `http://127.0.0.1:8080/`

## Utilisation

À lancer depuis `greenbench/`

### Daemon et API

Lancer `./run.sh all` pour lancer le daemon et l'API.

### GUI

Vous pouvez lancer `./run.sh gui` pour afficher une fenêtre avec un graphique de l'utilisation et
une liste  des processus.

![gui](./gui.png)

### Statut CO2

Le script `./co2_status.sh` ressort une chaîne de caractère avec la consommation depuis le lancement
du daemon.

### Exemple d'utilisation

Sur ma machine, j'utilise QuickShell comme barre de statut (avec les workspaces, la batterie, l'horloge, etc). En lançant le daemon et l'API au lancement de ma session, et 
avec l'extrait de code ci dessous, je peux afficher en temps réel la valeur du compteur CO2, et obtenir ce résultat (regarder en haut à droite). On peut utiliser cette
sortie avec waybar, dwm, ... On peut imaginer développer quelque chose de plus concret pour les environnements de bureau plus complets.


![exemple](./exemple.png)


```qml
Process {
    id: co2Proc
    command: [
        "/home/nicolas/dev/hackiie/greenbench/co2_status.sh"
    ]
    stdout: SplitParser {
        onRead: data => root.co2Status = data.trim()
    }
}

 Timer {
    interval: 1000
    running: true
    repeat: true
    triggeredOnStart: true
    onTriggered: {
        co2Proc.running = true;
    }
}

Rectangle {
    Layout.minimumWidth: co2Label.implicitWidth + Theme.padding * 2
    height: Theme.barHeight - Theme.padding * 2
    width:  co2Label.implicitWidth + Theme.padding * 2
    radius: Theme.radius
    color: Theme.bg1

    Text {
        id: co2Label
        anchors.centerIn: parent
        width: parent.width - Theme.padding * 2
        text: root.co2Status
        color: Theme.yellow
        font.pixelSize: Theme.fontSize
        font.family: "monospace"
        horizontalAlignment: Text.AlignHCenter
        elide: Text.ElideRight
        wrapMode: Text.NoWrap
        clip: true
    }
}
```
