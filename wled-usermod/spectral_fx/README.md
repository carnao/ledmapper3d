# spectral_fx — Spectrogram e Multi-band Onset per WLED

Usermod per WLED (ESP32) che aggiunge otto effetti audio basati sullo spettro FFT completo
dell'usermod **audioreactive_v1** invece dei soli 16 canali GEQ.

| Effetto | Tipo | Cosa fa |
|---|---|---|
| **Spectrogram 2D** | matrice | Waterfall frequenza-tempo: X = tempo (nuovo a destra), Y = frequenza (bassi in basso). Ogni riga prende il massimo dei bin FFT che copre; le righe più strette di un bin vengono interpolate. |
| **Spectrogram** | striscia 1D | Ogni LED è un istante che scorre lungo la striscia. Colore = baricentro spettrale (dalla palette), luminosità = energia. Con *RGB bands*: R = bassi (<250 Hz), G = medi, B = alti (>2 kHz). |
| **Spectral Aurora** | striscia 1D | L'effetto "di punta". Tre strati: lo spettro (attacco/rilascio separati) colorato dalla palette per frequenza; un *inchiostro* che lo spettro versa e che scorre lungo la striscia, accelerato dai bassi, si diffonde e lascia scie dei colori passati; e i beat: onda d'urto sul kick, salto di palette e lampo sullo snare, scintille sull'hi-hat. Di default è a specchio dal centro. |
| **Spectral Tunnel** | matrice | Spettrogramma polare: ogni frame diventa un anello che nasce al centro ed esce (o entra). L'angolo è la frequenza, ripiegata a specchio con simmetria a 1–8 petali e rotazione. Il kick fa pulsare lo zoom, dà uno scatto di rotazione e accende l'anello; lo snare sposta la palette; l'hi-hat fa scintillare. |
| **Spectrogram Strip** | striscia 1D | Versione 1D dello *Spectrogram 2D*: una colonna dello spettrogramma distesa lungo la striscia (ogni LED = una banda, calcolata da tutti i bin), con la stessa mappa di calore. Il tempo diventa persistenza: ogni banda lascia una traccia che si spegne lentamente; *Peak hold* lascia un segno tenue del picco recente. Di default a specchio. |
| **Spectral Tunnel 1D** | striscia 1D | Versione 1D dello *Spectral Tunnel*: da ogni sorgente partono anelli verso l'esterno (o verso l'interno), uno per frame. Non potendo usare l'angolo, la frequenza diventa il colore dell'anello (media della palette pesata su tutto lo spettro), l'energia la luminosità. *Sources* = da 1 a 8 sorgenti lungo la striscia; *Spin* fa girare la palette nel tempo. Stessi beat FX del 2D. |
| **Spectral Bars** | striscia 1D | La striscia è divisa in N segmenti uguali (1–64), uno per banda di frequenza, con spaziatura logaritmica o lineare. In ogni segmento il volume della banda è una barra che si allarga dal centro del segmento verso i bordi. Colore dalla palette per frequenza (ogni banda il suo colore) o per volume (stile VU: più la barra è larga, più raggiunge i colori alti). Segno del picco opzionale, AGC per banda per far vedere anche gli acuti. |
| **Multi-band Onset** | 1D | Rilevamento indipendente degli attacchi di kick (40–150 Hz), snare (180–400 Hz + 1,5–5 kHz) e hi-hat (6–11 kHz) con spectral flux per banda e soglia adattiva. Kick = flash su tutta la striscia, snare = onda che parte dal centro, hi-hat = scintille. Con *Zones*: tre zone kick, snare, hi-hat, ognuna con una barra che si allarga dal centro della zona; nella zona hi-hat anche le scintille. |

## Build automatica (consigliata)

`build_wled.sh` fa tutto: scarica WLED, copia l'usermod, applica la patch, scrive
`platformio_override.ini`, installa le dipendenze, compila e mette il firmware in `./firmware/`.

```bash
chmod +x build_wled.sh
./build_wled.sh -l                                  # elenca le schede (ambienti) disponibili
./build_wled.sh                                     # ESP32 classico, solo compilazione
./build_wled.sh -b esp32s3dev_16MB_opi -u -p /dev/ttyACM0   # S3, compila e flasha via USB
./build_wled.sh -m "user_fx" -f "-D WLED_DEBUG"     # altri usermod / flag
```

Opzioni: `-b` scheda, `-r` branch/tag/commit di WLED, `-d` cartella di lavoro, `-o` cartella
firmware, `-u` flash, `-p` porta seriale, `-m` altri usermod, `-f` build flag, `-c` build pulita,
`-n` senza patch, `-s` prepara soltanto, `-h` aiuto. Rilanciarlo aggiorna WLED e riapplica la
patch da zero. Serve git, python3 e Node.js 20+; PlatformIO viene installato se manca.
Linux, macOS o WSL su Windows. La prima build scarica il toolchain ESP32 (10–20 minuti).

## Installazione manuale

WLED **non carica plugin a runtime**: un usermod va compilato dentro il firmware, che poi si
flasha sull'ESP32. Serve [PlatformIO](https://platformio.org/) (va bene l'estensione di VS Code
oppure `pip install platformio`).

1. **Scarica i sorgenti di WLED** (ramo `main`, che usa il sistema di usermod a librerie):
   ```bash
   git clone https://github.com/wled/WLED.git
   cd WLED
   npm ci            # serve per generare l'interfaccia web
   ```
2. **Copia questa cartella** in `usermods/spectral_fx/` (devono esserci `library.json`,
   `spectral_fx.cpp`, `ar_full_spectrum.h`, `patch_audioreactive.py`).
3. **Applica la patch ad audioreactive** (aggiunge ~10 righe che esportano i 257 bin):
   ```bash
   python3 usermods/spectral_fx/patch_audioreactive.py
   ```
   Se lo script dice che non trova un punto di ancoraggio, segui `PATCH_audioreactive.md` a mano.
   Senza patch gli effetti funzionano lo stesso, ma ricostruiscono lo spettro dai 16 GEQ
   (risoluzione molto più bassa).
4. **Crea `platformio_override.ini`** nella cartella principale di WLED (c'è un esempio in
   questa cartella). Cambia `esp32dev` con l'ambiente della tua scheda (es. `esp32s3dev_16MB_opi`):
   ```ini
   [platformio]
   default_envs = esp32dev_sfx

   [env:esp32dev_sfx]
   extends = env:esp32dev
   custom_usermods = audioreactive_v1 spectral_fx
   ```
5. **Compila e flasha** con la scheda collegata via USB:
   ```bash
   pio run -e esp32dev_sfx -t upload
   ```
   Oppure solo `pio run -e esp32dev_sfx` e poi carica
   `.pio/build/esp32dev_sfx/firmware.bin` da **Config → Security & Updates → Manual OTA update**
   nell'interfaccia di WLED (comodo se il dispositivo è già installato).
6. In WLED: **Config → Usermods** verifica che AudioReactive sia attivo e configurato col
   microfono. Nella lista effetti compaiono *Spectrogram*, *Spectrogram 2D* e
   *Multi-band Onset*. In **Info** la riga *Spectral FX* dice se stai ricevendo i **257 bin**
   (patch ok) o il **fallback 16 GEQ**.

## Controlli

**Spectrogram / Spectrogram 2D**
- *Scroll speed*: velocità di scorrimento (10–260 ms per colonna). Tra una colonna e l'altra
  viene tenuto il massimo di ogni frame FFT, quindi i transienti brevi non si perdono.
- *Dynamic range*: 18–78 dB sotto il picco. Più basso = più contrasto.
- *Low cut* / *High cut*: banda visualizzata (20 Hz–1,3 kHz / 1 kHz–Nyquist).
- *Gain*: sposta la soglia di ±24 dB.
- *Linear freq* (solo 2D): asse frequenze lineare invece che logaritmico.
- *RGB bands* (solo 1D): colori per banda invece che da palette.

**Spectral Aurora**
- *Flow speed*: velocità con cui l'inchiostro scorre (poi accelerata da bassi e kick).
- *Dynamic range*, *Low cut*, *High cut*, *Gain*: come per lo Spectrogram.
- *Mirror*: simmetrico dal centro (bassi al centro, acuti ai bordi).
- *Flow inward*: l'inchiostro scorre verso il centro / i bassi.
- *Beat FX*: onda d'urto, salti di palette e scintille.

**Spectral Tunnel**
- *Ring speed*: velocità di nascita degli anelli (15–215 ms); il movimento è continuo tra un anello e l'altro.
- *Dynamic range*, *Gain*: come sopra.
- *Spin*: rotazione (128 = ferma, sotto = antioraria).
- *Symmetry*: da 1 a 8 petali.
- *Inward*: anelli che entrano invece di uscire. *Kick zoom*: pulsazione sul kick. *Beat FX*: come sopra.

**Spectrogram Strip**
- *Persistence*: quanto resta la traccia di ogni banda (30 ms–1 s).
- *Dynamic range*, *Low cut*, *High cut*, *Gain*: come per lo Spectrogram.
- *Linear freq*: asse lineare invece che logaritmico. *Mirror*: bassi al centro. *Peak hold*: segno del picco.

**Spectral Tunnel 1D**
- *Ring speed*, *Dynamic range*, *Spin*, *Gain*, *Inward*, *Kick zoom*, *Beat FX*: come nel Tunnel 2D.
- *Sources*: numero di sorgenti (1–8), ognuna con i suoi anelli a specchio.
- Usa gli stessi parametri `aurora` del Tunnel 2D (`tunLowHz`, `ringSpacing`, `ageFade`, `kickZoom`, `centerGlow`…).

**Spectral Bars**
- *Release*: velocità con cui le barre si richiudono (40 ms–1 s).
- *Dynamic range*: dinamica in dB (18–78). Più basso = barre più reattive e contrastate.
- *Bands*: numero di segmenti/bande (1–64; non più dei LED).
  In modalità logaritmica ogni banda è larga almeno un bin FFT (43 Hz): la FFT di WLED non
  distingue frequenze più vicine, quindi sotto i ~300 Hz le bande diventano lineari e il resto
  è logaritmico. Con uno sweep dai bassi agli alti i segmenti si accendono uno dopo l'altro.
- *High cut* / *Low cut*: banda visualizzata (1 kHz–Nyquist / 20 Hz–1,3 kHz).
- *Linear freq*: bande lineari invece che logaritmiche (con poche bande il log è quasi sempre meglio).
- *Color by volume*: colore dalla palette in base a quanto si allarga la barra, invece che per frequenza.
- *Peak hold*: segno del picco ai due lati della barra.

**Multi-band Onset**
- *Decay*: durata dei flash (60–950 ms).
- *Sensitivity*: sensibilità generale; *Kick / Snare / Hat sens*: per banda.
- *Zones*: tre zone kick | snare | hi-hat invece degli strati sovrapposti.
- *Palette colors*: colori dalla palette invece dei tre slot colore (Kick, Snare, Hi-hat).
- *Bars*: nelle zone, barra che si allarga dal centro (spento = la zona si accende tutta).

Il rilevamento gira una volta sola nell'usermod: se più segmenti usano *Multi-band Onset*
contemporaneamente, contano le sensibilità dell'ultimo segmento disegnato.

## Impostazioni (Config → Usermods → SpectralFX)

- `floorDb` (30): minimo del riferimento di picco; alzalo se nel silenzio si vede rumore.
- `noiseGateDb` (6): gate sul rumore di fondo. Per ogni bin viene stimato il rumore (segue il
  minimo, risale piano) e tutto ciò che è sotto rumore + questo margine si spegne. Nel silenzio
  la striscia resta buia. Alzalo se in una stanza rumorosa vedi ancora sfarfallii; 0 lo disattiva.
- `noiseRiseDbS` (0.3): velocità con cui la stima del rumore si adatta a un rumore di fondo più alto.
- `noiseHoldDb` (12): un bin più forte del rumore di questo margine è considerato suono, e la
  stima del rumore lì quasi non risale (così una nota tenuta non si spegne).
- `minSpanDb` (24): il riferimento di volume resta almeno così sopra il rumore.
- `peakDecayDbS` (3): velocità con cui il riferimento si adatta a musica più bassa.
- `kickRefrMs` / `snareRefrMs` / `hatRefrMs` (110/110/55): tempo minimo tra due onset
  della stessa banda.
- `kickSens` / `snareSens` / `hatSens` (150/140/160): sensibilità di default degli onset (0–255)
  usata da Aurora e Tunnel. Mentre gira *Multi-band Onset* valgono i suoi slider.
- `kickEnergyMix` / `snareEnergyMix` / `hatEnergyMix` (0.3/0/0.7): come si misura l'attacco.
  0 = variazione bin per bin (ignora le note che scivolano, adatto a suoni tonali), 1 = variazione
  dell'energia di tutta la banda (fa emergere colpi deboli a banda larga come hi-hat e piatti).
  Se lo snare perde colpi in un mix pieno, prova `snareEnergyMix` 0.3; se scatta sulle note del
  canto o della chitarra, riportalo a 0.
- `rearmRatio` (0.8): dopo un colpo, il rilevatore si riarma quando il flux scende sotto
  soglia × questo valore. Più alto = prende colpi più ravvicinati, ma rischia doppi colpi.
- `kickLoHz`/`kickHiHz` (40/150), `snareBodyLoHz`/`snareBodyHiHz` (180/400),
  `snareCrackLoHz`/`snareCrackHiHz` (1500/5000), `hatLoHz`/`hatHiHz` (5000/11000): bande di frequenza.
- Nella pagina **Info** la riga *Beat/min kick·snare·hat* mostra quanti colpi al minuto vengono
  rilevati per banda (finestra di 10 s): con un brano a 120 bpm ti aspetti circa 60·60·240
  in un 4/4 con kick su 1-3, snare su 2-4 e hi-hat sugli ottavi. Usala per tarare le sensibilità.

### Tuning di Spectral Bars (sezione `bars`)

| Parametro | Default | Effetto |
|---|---|---|
| `attackMs` | 10 | velocità di apertura delle barre |
| `gainDb` | 0 | guadagno aggiuntivo |
| `tiltDbOct` | 3 | compensazione degli acuti (dB/ottava) |
| `bandAgc` | 0.5 | 0 = tutte le bande con lo stesso riferimento; 1 = ogni banda si normalizza da sola (gli acuti si vedono quanto i bassi) |
| `agcMaxDb` | 18 | guadagno massimo dell'AGC per banda: evita che bande con solo rumore si riempiano |
| `agcDecayDbS` | 4 | velocità di adattamento dell'AGC |
| `widthCurve` | 1 | <1 barre più "nervose", >1 si aprono solo coi suoni forti |
| `edgeDim` | 0.45 | quanto la barra si scurisce verso i bordi |
| `gapPx` | 1 | pixel spenti tra i segmenti |
| `bgGlow` | 0 | luce di fondo del segmento quando la banda tace |
| `peakHoldMs` / `peakFall` | 350 / 1.5 | durata e caduta del segno di picco |
| `hueShift` | 0 | rotazione continua della palette |

### Tuning di Aurora e dei Tunnel 1D/2D (sezione `aurora`)

Si cambiano dalla pagina Usermods e valgono subito, senza riavvio.

| Parametro | Default | Effetto |
|---|---|---|
| `attackMs` / `releaseMs` | 12 / 220 | quanto velocemente le bande salgono / scendono |
| `tiltDbOct` | 3 | compensazione della pendenza: + alza gli acuti (la musica ha molta più energia nei bassi) |
| `freqWarp` | 1 | >1 dà più spazio ai bassi sulla striscia, <1 agli acuti |
| `gamma` | 2 | curva di luminosità: più alto = più contrasto, meno "nebbia" |
| `floorGlow` | 0 | luminosità minima di fondo |
| `paletteSpan` | 1 | quante volte la palette copre l'asse delle frequenze |
| `hueDrift` | 6 | rotazione continua della palette (256 = un giro completo; negativo = all'indietro) |
| `whiteHot` | 0.25 | quanto i picchi tendono al bianco |
| `levelMix` / `inkMix` | 0.7 / 0.7 | peso dello spettro diretto e dell'inchiostro |
| `inkAmount` | 0.5 | quanto spettro viene versato nell'inchiostro |
| `inkHalfLifeMs` | 450 | lunghezza delle scie |
| `diffusion` | 0.2 | quanto l'inchiostro si sfuma (0–0.45) |
| `bassDrive` | 2 | quanto i bassi accelerano il flusso |
| `shockStrength` / `shockSpeed` | 1 / 1.2 | intensità e velocità dell'onda del kick (anche lampo dell'anello nel Tunnel) |
| `snareHueJump` / `snareFlash` | 32 / 0.35 | salto di palette e lampo sullo snare |
| `hatSparkle` | 0.6 | quantità e intensità delle scintille |
| `tunLowHz` / `tunHighHz` | 40 / 12000 | banda mostrata nel Tunnel |
| `ringSpacing` | 1 | distanza in pixel tra gli anelli del Tunnel |
| `ageFade` | 0.6 | attenuazione degli anelli verso il bordo |
| `kickZoom` / `kickSpin` | 0.25 / 0.15 | pulsazione di zoom e scatto di rotazione sul kick |
| `centerGlow` | 0.8 | bagliore centrale che segue i bassi |

Qualche ricetta:
- **più pulito e "dark"**: `gamma` 3, `inkMix` 0.4, `hatSparkle` 0.2, `whiteHot` 0.1;
- **più psichedelico**: `paletteSpan` 2.5, `hueDrift` 30, `inkHalfLifeMs` 1200, `diffusion` 0.35;
- **techno / kick in evidenza**: `bassDrive` 4, `shockStrength` 1.8, `kickZoom` 0.5, `kickSpin` 0.3;
- **musica acustica / voce**: `tiltDbOct` 4.5, `releaseMs` 400, *Beat FX* spento.

## Note tecniche

- FFT a 512 punti a 22050 Hz → bin da ~43 Hz, un frame ogni ~23 ms. Il bin di Nyquist non
  viene calcolato dai backend esp-dsp di WLED, quindi in pratica i bin utili sono 1–255.
- Il kick sta in soli 3 bin (40–150 Hz): con un microfono rumoroso alza `Kick sens` verso
  sinistra (meno sensibile) o alza `kickRefrMs`.
- Altri usermod/effetti possono leggere gli onset con
  `UsermodManager::getUMData(&d, 229)`: `u_data[0]` = contatori `uint32_t[3]`,
  `[1]` = intensità `float[3]`, `[2]` = spettro dB `float[257]`, `[3]` = picco dB.
- **WLED 0.15.x**: lì le funzioni effetto restituiscono `uint16_t` e gli usermod si registrano
  in `usermods_list.cpp`. Serve un adattamento (cambiare `void` in `uint16_t` +
  `return FRAMETIME;`, e il punto della patch è in `audio_reactive.h`).
