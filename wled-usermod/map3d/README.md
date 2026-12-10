# Usermod Map3D

Effetti WLED che usano le coordinate 3D reali dei LED, misurate con l'app **LED Mapper 3D**.

L'app (sezione 5, "Carica su WLED e riavvia") carica su WLED `/map3d.bin` insieme a `ledmap.json`.
L'usermod legge il file all'avvio; in **Info** compare "Mappa 3D: N LED".

## Effetti

| Effetto | Cosa fa | Controlli |
|---|---|---|
| 3D Piano | un piano attraversa l'oggetto | velocità, spessore, direzione, inclinazione, rimbalzo, sfondo |
| 3D Onde sferiche | onde concentriche da un punto | velocità, frequenza, centro X/Y/Z, centro mobile |
| 3D Rumore | rumore di Perlin 3D (nuvole di colore) | velocità, zoom, contrasto |
| 3D Rotazione | bracci a spirale attorno all'asse verticale | velocità, n. bracci, torsione, solo bracci |
| 3D Livello audio | il volume riempie dal basso o dal centro; opzione spettro attorno all'asse | caduta picco, guadagno, dal centro, spettro (colore 2 = picco) |
| 3D Stagioni | estate verde e mossa dal vento → autunno (ingiallisce, le foglie cadono) → inverno (neve che scende e si accumula) → primavera (si scioglie, spuntano le gemme e sbocciano fiori colorati che sfioriscono in estate) | durata ciclo (20 s–5 min), neve, foglie e fiori, vento, altezza tronco, stagione fissa (0 = ciclo), foglie che cadono, neve che si accumula, fiori |
| 3D Rami | la linfa sale lungo ogni ramo dalla base alla punta, un colore per ramo | velocità, n. onde, sfasamento tra i rami, crescita (si riempie e si spegne), colore unico |

I LED segnati nell'app come **collegamenti** tra i rami restano sempre spenti negli effetti 3D.
"3D Rami" usa i rami riconosciuti nell'app (sezione "Rami e collegamenti"); senza rami usa l'altezza.

I colori vengono dalla palette del segmento. Funzionano su segmenti 1D (indice LED = inizio segmento + posizione)
e 2D (caselle della `ledmap.json`). "3D Livello audio" usa l'usermod AudioReactive se presente, altrimenti la simulazione di WLED.

## Installazione

**WLED main / 0.16 (usermod come libreria):** copia la cartella `map3d` in `usermods/` e aggiungila all'ambiente in `platformio_override.ini`:

```ini
[env:esp32dev_map3d]
extends = env:esp32dev
custom_usermods = ${env:esp32dev.custom_usermods} map3d
```

**WLED 0.15:** copia `map3d.cpp` in `usermods/map3d/map3d.h` e in `wled00/usermods_list.cpp` aggiungi:

```cpp
#include "../usermods/map3d/map3d.h"
// dentro registerUsermods():
UsermodManager::add(new Map3DUsermod());
```

L'usermod sceglie da solo la firma giusta degli effetti (`void` nel ramo main, `uint16_t` in 0.15).

## Note

- Per ricaricare la mappa senza riavviare: `POST /json/state` con `{"map3d":{"reload":true}}`.
- Formato di `/map3d.bin` (little-endian): `M3D1`, u16 numero LED fisici, u16 larghezza, u16 altezza,
  per ogni LED 4 byte (x, y, z, flag: bit0 valido, bit1 interpolato), poi larghezza×altezza u16 con l'indice fisico di ogni casella (0xFFFF = vuota).
  Coordinate 0–255 in un cubo che mantiene le proporzioni, y verso l'alto. Flag bit2 = collegamento.
  Sezione opzionale finale: `BRN1`, poi per ogni LED il ramo (0 nessuno, 255 collegamento) e poi la posizione nel ramo (0 base – 255 punta).
