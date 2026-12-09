/*
 * spectral_fx — usermod WLED con due effetti audio basati sullo spettro FFT completo
 *
 *  1) "Spectrogram" / "Spectrogram 2D"
 *     Visualizzazione frequenza-tempo a scorrimento che usa tutti i 257 bin FFT
 *     (invece dei 16 canali GEQ). Su matrice 2D: asse X = tempo, asse Y = frequenza
 *     (log o lineare). Su striscia 1D: ogni LED è un istante, colore = baricentro
 *     spettrale (o RGB = bassi/medi/alti), luminosità = energia.
 *
 *  2) "Multi-band Onset"
 *     Rilevamento indipendente degli attacchi per regione di frequenza (kick, snare,
 *     hi-hat) tramite spectral flux per banda con soglia adattiva. Kick = flash su
 *     tutta la striscia, snare = onda che si espande dal centro, hi-hat = scintille.
 *
 *  Richiede l'usermod audioreactive_v1 con la patch in PATCH_audioreactive.md.
 *  Senza patch funziona comunque in modalità ridotta, ricostruendo lo spettro dai 16 GEQ.
 *
 *  Target: WLED main (usermod come libreria, custom_usermods, funzioni effetto void).
 */
#include "wled.h"
#include "ar_full_spectrum.h"

#ifndef ARDUINO_ARCH_ESP32
  #error "spectral_fx richiede un ESP32 (audioreactive con FFT)"
#endif

#ifndef USERMOD_ID_SPECTRAL_FX
  #define USERMOD_ID_SPECTRAL_FX 229   // ID non ufficiale, non in conflitto con const.h
#endif

namespace sfx {

constexpr int   NB          = AR_FULL_SPECTRUM_BINS;
constexpr float FLUX_GAMMA  = 100.0f;   // compressione log1p(gamma * mag/ref)
constexpr float MIN_FLUX    = 0.015f;   // pavimento assoluto della soglia
constexpr float STATS_ALPHA = 0.04f;    // EMA di media/varianza del flux (~0.6 s a 43 fps)
constexpr int   WARMUP      = 20;       // frame da ignorare dopo silenzio/avvio

enum Band : uint8_t { KICK = 0, SNARE = 1, HAT = 2, NBANDS = 3 };

struct Range { float lo, hi, w; };
struct BandDef { Range r[2]; uint8_t n; };

// Regioni di frequenza di default (Hz). Lo snare combina "corpo" e "schiocco".
// Modificabili da Config -> Usermods (kickLoHz, hatLoHz, ...).
static const BandDef BANDS_DEFAULT[NBANDS] = {
  { { {  40.0f,   150.0f, 1.0f }, {    0.0f,     0.0f, 0.0f } }, 1 },  // kick
  { { { 180.0f,   400.0f, 0.4f }, { 1500.0f,  5000.0f, 0.6f } }, 2 },  // snare
  { { {5000.0f, 11000.0f, 1.0f }, {    0.0f,     0.0f, 0.0f } }, 1 },  // hi-hat
};

// Bordi (Hz) dei 16 canali GEQ di audioreactive a 22050 Hz — usati solo nel fallback
static const float GEQ_EDGES[17] = {
  43, 86, 129, 216, 301, 430, 560, 818, 1120, 1421, 1895, 2412, 3015, 3704, 4479, 7106, 9259
};

class SpectralFX;
static SpectralFX* g_sfx = nullptr;

static inline float sensToK(float s) { return 3.5f - 3.0f * s / 255.0f; } // 0 -> 3.5 sd, 255 -> 0.5 sd

// Parametri di tuning di "Spectral Aurora" e "Spectral Tunnel" (Config -> Usermods -> SpectralFX)
struct AuroraCfg {
  // spettro
  float attackMs      = 12.0f;   // salita del livello per banda
  float releaseMs     = 220.0f;  // discesa del livello per banda
  float tiltDbOct     = 3.0f;    // compensazione della pendenza spettrale (dB/ottava, + alza gli acuti)
  float freqWarp      = 1.0f;    // esponente sull'asse log: >1 dà più spazio ai bassi, <1 agli acuti
  float gamma         = 2.0f;    // curva di luminosità
  float floorGlow     = 0.0f;    // luminosità minima di fondo (0..0.3)
  // colore
  float paletteSpan   = 1.0f;    // quante volte la palette copre l'asse delle frequenze
  float hueDrift      = 6.0f;    // rotazione continua della palette (unità/s, 256 = giro)
  float whiteHot      = 0.25f;   // quanto i picchi tendono al bianco
  // inchiostro che scorre
  float levelMix      = 0.7f;    // peso dello spettro diretto
  float inkMix        = 0.7f;    // peso dell'inchiostro
  float inkAmount     = 0.5f;    // quanto spettro viene iniettato nell'inchiostro
  float inkHalfLifeMs = 450.0f;  // emivita dell'inchiostro
  float diffusion     = 0.2f;    // sfocatura dell'inchiostro (0..0.45)
  float bassDrive     = 2.0f;    // quanto i bassi accelerano il flusso
  // beat
  float shockStrength = 1.0f;    // onda d'urto sul kick
  float shockSpeed    = 1.2f;    // velocità dell'onda (lunghezze/s)
  float snareHueJump  = 32.0f;   // salto di palette sullo snare (0..128)
  float snareFlash    = 0.35f;   // lampo sullo snare
  float hatSparkle    = 0.6f;    // densità/intensità scintille hi-hat
  // tunnel 2D
  float tunLowHz      = 40.0f;   // banda mostrata nel tunnel
  float tunHighHz     = 12000.0f;
  float ringSpacing   = 1.0f;    // pixel tra un anello e l'altro
  float ageFade       = 0.6f;    // attenuazione verso il bordo (0..1)
  float kickZoom      = 0.25f;   // pulsazione di zoom sul kick
  float kickSpin      = 0.15f;   // scatto di rotazione sul kick (giri)
  float centerGlow    = 0.8f;    // bagliore centrale dei bassi
};

// Parametri di tuning di "Spectral Bars" (Config -> Usermods -> SpectralFX -> bars)
struct BarsCfg {
  float attackMs   = 10.0f;    // salita delle barre
  float gainDb     = 0.0f;     // guadagno aggiuntivo (oltre allo slider)
  float tiltDbOct  = 3.0f;     // compensazione degli acuti (dB/ottava)
  float bandAgc    = 0.5f;     // 0 = riferimento unico, 1 = ogni banda si normalizza da sola
  float agcDecayDbS = 4.0f;    // velocità di adattamento dell'AGC per banda
  float agcMaxDb   = 18.0f;    // massimo guadagno dell'AGC per banda (evita di gonfiare il rumore)
  float widthCurve = 1.0f;     // forma volume -> larghezza (<1 più reattivo, >1 più "duro")
  float edgeDim    = 0.45f;    // quanto si scurisce la barra verso i bordi (0..1)
  float gapPx      = 1.0f;     // pixel spenti tra un segmento e l'altro
  float bgGlow     = 0.0f;     // luminosità di fondo del segmento (0..0.3)
  float peakHoldMs = 350.0f;   // quanto resta fermo il segno del picco
  float peakFall   = 1.5f;     // velocità di caduta del picco (larghezze/s)
  float hueShift   = 0.0f;     // rotazione della palette (unità/s)
};

class SpectralFX : public Usermod {
 public:
  // ---------- stato condiviso con gli effetti ----------
  float    db[NB]   = {0};       // spettro in dB dell'ultimo frame
  float    peakDb   = 40.0f;     // inviluppo del picco (riferimento adattivo)
  float    binHz    = 22050.0f / 512.0f;
  uint32_t frames   = 0;         // frame elaborati
  bool     haveData = false;
  bool     fullRes  = false;     // true = 257 bin dal patch, false = fallback 16 GEQ

  uint32_t onsetCount[NBANDS]    = {0};
  float    onsetStrength[NBANDS] = {0};
  float    bandFlux[NBANDS]      = {0};
  float    bandThr[NBANDS]       = {0};
  float    bandLevel[NBANDS]     = {0};  // livello 0..1 di kick/snare/hat (48 dB sotto il picco)
  float    sensOverride[NBANDS]  = {0};  // sensibilità imposta da "Multi-band Onset" mentre è attivo
  uint32_t sensOverrideMs        = 0;
  uint8_t  sensCfg[NBANDS]       = {150, 140, 160};  // sensibilità di default (0..255)
  BandDef  bands[NBANDS];                // regioni di frequenza attive (da config)
  float    energyMix[NBANDS]     = {0.3f, 0.0f, 0.7f}; // 0 = flux per bin (tonale), 1 = flux d'energia (rumoroso)
  float    rearmRatio            = 0.8f; // si riarma quando il flux scende sotto soglia x questo
  uint32_t onsetRateCount[NBANDS] = {0}; // per la statistica in Info
  float    onsetRate[NBANDS]     = {0};  // onset al minuto (media mobile)
  AuroraCfg aur;
  BarsCfg   bars;

  // ---------- configurazione ----------
  bool     enabled      = true;
  float    floorDb      = 30.0f;  // minimo del riferimento di picco (evita di amplificare il rumore)
  float    noiseGateDb  = 6.0f;   // margine sopra il rumore di fondo stimato (0 = gate spento)
  float    noiseRiseDbS = 0.3f;   // velocità con cui la stima del rumore può risalire
  float    noiseHoldDb  = 12.0f;  // un bin più forte del rumore di così è "suono": la stima quasi non risale
  float    minSpanDb    = 24.0f;  // il picco di riferimento resta almeno così sopra il rumore
  float    peakDecayDbS = 3.0f;   // velocità con cui il riferimento di picco scende (dB/s)
  uint16_t refrMs[NBANDS] = {110, 110, 55};  // periodo refrattario per banda

 private:
  float    mag[NB]   = {0};
  float    noiseDb[NB] = {0};     // stima del rumore di fondo per bin (inseguitore del minimo)
  bool     noiseInit = false;
  float    comp[NB]  = {0};
  float    prevComp[NB] = {0};
  bool     prevValid = false;
  int      warmup    = WARMUP;

  float    eRef[NBANDS]  = {0};          // riferimento di picco dell'energia di banda
  float    prevE[NBANDS][2] = {{0}};
  uint32_t rateMs = 0;
  float    fMean[NBANDS] = {0};
  float    fVar[NBANDS]  = {0};
  bool     armed[NBANDS] = {true, true, true};
  uint32_t lastOnsetMs[NBANDS] = {0};

  uint32_t lastArFrame    = 0;
  uint32_t lastArFrameMs  = 0;
  uint32_t lastFrameMs    = 0;
  uint32_t lastFallbackMs = 0;

  um_data_t* myUm = nullptr;

  static inline int hzToBin(float hz, float bw) { return (int)(hz / bw + 0.5f); }

  void synthFromGEQ(const uint8_t* geq) {
    binHz = 22050.0f / 512.0f;
    int ch = 0;
    for (int k = 0; k < NB; k++) {
      const float f = k * binHz;
      while (ch < 15 && f >= GEQ_EDGES[ch + 1]) ch++;
      const float v = (f < GEQ_EDGES[0] || f > GEQ_EDGES[16]) ? 0.0f : (float)geq[ch];
      mag[k] = v * v;  // ricostruzione grossolana: i GEQ sono già compressi
    }
  }

  void processFrame(uint32_t now) {
    const float dtS = lastFrameMs ? constrain((now - lastFrameMs) * 0.001f, 0.0f, 0.5f) : 0.023f;
    lastFrameMs = now;

    // 1) spettro in dB + inviluppo del picco
    float fmax = 0.0f, sum = 0.0f;
    db[0] = 0.0f;
    for (int k = 1; k < NB; k++) {
      const float m = mag[k] > 0.0f ? mag[k] : 0.0f;
      sum += m;
      const float d = 20.0f * log10f(m + 1.0f);
      db[k] = d;
      if (d > fmax) fmax = d;
    }
    peakDb = max(fmax, peakDb - peakDecayDbS * dtS);
    if (peakDb < floorDb) peakDb = floorDb;
    frames++;

    // 1b) rumore di fondo per bin e gate. Senza, nel silenzio il riferimento di picco scende
    //     fino al rumore e tutto si accende. Il rumore insegue il minimo: scende subito, risale
    //     piano; se il bin è nettamente sopra (un suono vero) risale 10 volte più piano, così un
    //     suono tenuto non viene scambiato per rumore.
    if (noiseGateDb > 0.0f && sum > 0.0f) {
      if (!noiseInit) { memcpy(noiseDb, db, sizeof(noiseDb)); noiseInit = true; }
      const float rise = noiseRiseDbS * dtS;
      float nSum = 0.0f;
      for (int k = 1; k < NB; k++) {
        float nf = noiseDb[k];
        if (db[k] < nf) nf = db[k];
        else nf += (db[k] - nf < noiseHoldDb) ? rise : 0.1f * rise;
        noiseDb[k] = nf;
        nSum += nf;
        const float g = nf + noiseGateDb - db[k];
        if (g > 0.0f) db[k] -= 12.0f * g;         // sotto la soglia crolla verso il buio (ginocchio di ~2 dB)
      }
      const float nMean = nSum / (NB - 1);
      if (peakDb < nMean + noiseGateDb + minSpanDb) peakDb = nMean + noiseGateDb + minSpanDb;
    }
    for (int b = 0; b < NBANDS; b++) {
      const Range& R = bands[b].r[bands[b].n - 1];   // per lo snare: lo "schiocco"
      const int k0 = max(1, hzToBin(R.lo, binHz)), k1 = max(k0, min(NB - 2, hzToBin(R.hi, binHz)));
      float acc = 0.0f;
      for (int k = k0; k <= k1; k++) acc += constrain((db[k] - (peakDb - 48.0f)) / 48.0f, 0.0f, 1.0f);
      const float v = acc / (k1 - k0 + 1);
      bandLevel[b] += (v > bandLevel[b] ? 0.6f : 0.15f) * (v - bandLevel[b]);
    }

    // 2) spettro compresso per lo spectral flux (indipendente dalla scala assoluta)
    const bool silent = (sum <= 0.0f) || (fmax < floorDb - 24.0f);
    const float refLin = powf(10.0f, peakDb / 20.0f);
    const float g = FLUX_GAMMA / refLin;
    for (int k = 1; k < NB; k++) comp[k] = log1pf(g * mag[k]);

    if (silent || !prevValid) {
      // dopo il silenzio il primo frame produrrebbe un flux enorme su tutte le bande
      memcpy(prevComp, comp, sizeof(comp));
      prevValid = !silent;
      warmup = WARMUP;
      for (int b = 0; b < NBANDS; b++) { bandFlux[b] = 0.0f; armed[b] = true; prevE[b][0] = prevE[b][1] = 0.0f; }
      return;
    }

    // 3) flux per banda + rilevamento con soglia adattiva
    //    Due misure combinate:
    //    - flux per bin (SuperFlux): ottimo per suoni tonali e per ignorare le note che scivolano;
    //    - flux d'energia di banda: somma prima l'energia di tutta la banda e ne misura la
    //      crescita in dB rispetto al proprio picco. Il rumore dei singoli bin si media, quindi
    //      i colpi a banda larga e deboli (hi-hat, piatti, rullante) emergono molto meglio.
    const int kMax = NB - 2;
    const float eDecay = powf(10.0f, -peakDecayDbS * dtS / 20.0f);
    for (int b = 0; b < NBANDS; b++) {
      float flux = 0.0f, eSum = 0.0f, wSum = 0.0f;
      for (int r = 0; r < bands[b].n; r++) {
        const Range& R = bands[b].r[r];
        int k0 = max(1, hzToBin(R.lo, binHz));
        int k1 = min(kMax, hzToBin(R.hi, binHz));
        if (k1 < k0) k1 = k0;
        float s = 0.0f;
        for (int k = k0; k <= k1; k++) {
          // SuperFlux: confronto col massimo dei bin vicini del frame precedente, così note che
          // scivolano di un bin (glissati, vibrato) non producono falsi attacchi
          const float pm = max(prevComp[k], max(prevComp[k - 1], prevComp[k + 1]));
          const float d = comp[k] - pm;
          if (d > 0.0f) s += d;     // half-wave rectification: solo aumenti di energia
        }
        flux += R.w * s / (float)(k1 - k0 + 1);
        float e = 0.0f;
        for (int k = k0; k <= k1; k++) e += mag[k];
        eSum += R.w * e / (float)(k1 - k0 + 1);
        wSum += R.w;
      }
      if (wSum > 0.0f) eSum /= wSum;
      eRef[b] = max(eSum, max(eRef[b] * eDecay, refLin * 1e-4f));
      const float E  = log1pf(10.0f * eSum / eRef[b]);
      const float eFlux = max(0.0f, E - max(prevE[b][0], prevE[b][1]));
      prevE[b][1] = prevE[b][0]; prevE[b][0] = E;
      flux = (1.0f - energyMix[b]) * flux + energyMix[b] * eFlux;

      const float m   = fMean[b];
      const float sd  = sqrtf(max(fVar[b], 0.0f));
      const float kS  = (now - sensOverrideMs < 1000) ? sensOverride[b] : sensToK(sensCfg[b]);
      // soglia = media + k·deviazione + parte relativa alla media (robusta su bande con pochi bin)
      const float thr = m * (1.0f + 0.35f * kS) + kS * sd + MIN_FLUX;
      bandFlux[b] = flux;
      bandThr[b]  = thr;

      if (warmup <= 0) {
        if (flux > thr && armed[b] && (now - lastOnsetMs[b]) >= refrMs[b]) {
          onsetCount[b]++;
          onsetRateCount[b]++;
          lastOnsetMs[b] = now;
          const float over = (flux - thr) / (thr + 1e-4f);
          onsetStrength[b] = 0.35f + 0.65f * min(1.0f, over);
          armed[b] = false;
        }
        if (flux < thr * rearmRatio) armed[b] = true;  // si riarma appena il flux ridiscende
      }

      // aggiornamento statistiche (flux limitato: i picchi non gonfiano media e varianza,
      // ma la variabilità del rumore resta stimata correttamente)
      const float x = min(flux, m + 3.0f * sd + MIN_FLUX);
      const float d = x - m;
      fMean[b] = m + STATS_ALPHA * d;
      fVar[b]  = (1.0f - STATS_ALPHA) * (fVar[b] + STATS_ALPHA * d * d);
    }
    if (warmup > 0) warmup--;
    memcpy(prevComp, comp, sizeof(comp));
    if (now - rateMs >= 10000) {           // onset al minuto, finestra di 10 s
      for (int b = 0; b < NBANDS; b++) { onsetRate[b] = onsetRateCount[b] * 6.0f; onsetRateCount[b] = 0; }
      rateMs = now;
    }
  }

 public:
  SpectralFX() { memcpy(bands, BANDS_DEFAULT, sizeof(bands)); }

  void setup() override {
    g_sfx = this;
    registerEffects();
    if (!myUm) {
      // dati esportati per altri effetti/usermod
      myUm = new um_data_t;
      myUm->u_size = 4;
      myUm->u_type = new um_types_t[myUm->u_size];
      myUm->u_data = new void*[myUm->u_size];
      myUm->u_data[0] = onsetCount;    myUm->u_type[0] = UMT_UINT32_ARR;  // [3] contatori onset kick/snare/hat
      myUm->u_data[1] = onsetStrength; myUm->u_type[1] = UMT_FLOAT_ARR;   // [3] intensità ultimo onset 0..1
      myUm->u_data[2] = db;            myUm->u_type[2] = UMT_FLOAT_ARR;   // [257] spettro in dB
      myUm->u_data[3] = &peakDb;       myUm->u_type[3] = UMT_FLOAT;       // riferimento di picco dB
    }
  }

  void registerEffects();  // definita dopo gli effetti

  void loop() override {
    if (!enabled) { haveData = false; return; }
    um_data_t* ar = nullptr;
    if (!UsermodManager::getUMData(&ar, USERMOD_ID_AUDIOREACTIVE) || !ar) { haveData = false; return; }

    const uint32_t now = millis();
    bool got = false, fullFresh = false;

    if (ar->u_size > AR_FULL_SPECTRUM_SLOT && ar->u_data[AR_FULL_SPECTRUM_SLOT]) {
      ARFullSpectrum* sp = (ARFullSpectrum*)ar->u_data[AR_FULL_SPECTRUM_SLOT];
      if (sp->magic == AR_FULL_SPECTRUM_MAGIC) {
        const uint32_t f = sp->frame;
        if (f != lastArFrame) {
          const uint8_t fr = sp->front;
          memcpy(mag, (const void*)sp->mag[fr], sizeof(mag));
          binHz = sp->binHz;
          lastArFrame = f;
          lastArFrameMs = now;
          got = true;
        }
        // se il task FFT non pubblica da >250 ms (es. modalità "receive" audio sync) -> fallback
        fullFresh = (now - lastArFrameMs) < 250;
      }
    }

    if (got) {
      fullRes = true;
    } else {
      if (fullFresh) return;                     // in attesa del prossimo frame FFT
      if (now - lastFallbackMs < 23) return;     // ~43 fps come la FFT
      lastFallbackMs = now;
      const uint8_t* geq = (const uint8_t*)ar->u_data[2];
      if (!geq) { haveData = false; return; }
      synthFromGEQ(geq);
      fullRes = false;
    }
    haveData = true;
    processFrame(now);
  }

  bool getUMData(um_data_t** data) override {
    if (!data || !enabled || !myUm) return false;
    *data = myUm;
    return true;
  }

  void addToJsonInfo(JsonObject& root) override {
    JsonObject user = root["u"];
    if (user.isNull()) user = root.createNestedObject("u");
    JsonArray arr = user.createNestedArray(F("Spectral FX"));
    if (!enabled)       arr.add(F("disattivato"));
    else if (!haveData) arr.add(F("nessun audio"));
    else if (fullRes)   arr.add(F("257 bin FFT"));
    else                arr.add(F("fallback 16 GEQ (patch AR assente?)"));
    if (enabled && haveData) {
      JsonArray o = user.createNestedArray(F("Beat/min kick·snare·hat"));
      char buf[40];
      snprintf(buf, sizeof(buf), "%d · %d · %d", (int)onsetRate[KICK], (int)onsetRate[SNARE], (int)onsetRate[HAT]);
      o.add(buf);
    }
  }

  void addToConfig(JsonObject& root) override {
    JsonObject top = root.createNestedObject(F("SpectralFX"));
    top[F("enabled")]       = enabled;
    top[F("floorDb")]       = floorDb;
    top[F("peakDecayDbS")]  = peakDecayDbS;
    top[F("noiseGateDb")]   = noiseGateDb;
    top[F("noiseRiseDbS")]  = noiseRiseDbS;
    top[F("noiseHoldDb")]   = noiseHoldDb;
    top[F("minSpanDb")]     = minSpanDb;
    top[F("kickRefrMs")]    = refrMs[KICK];
    top[F("snareRefrMs")]   = refrMs[SNARE];
    top[F("hatRefrMs")]     = refrMs[HAT];
    top[F("kickSens")]      = sensCfg[KICK];
    top[F("snareSens")]     = sensCfg[SNARE];
    top[F("hatSens")]       = sensCfg[HAT];
    top[F("kickEnergyMix")]  = energyMix[KICK];
    top[F("snareEnergyMix")] = energyMix[SNARE];
    top[F("hatEnergyMix")]   = energyMix[HAT];
    top[F("rearmRatio")]     = rearmRatio;
    top[F("kickLoHz")]       = bands[KICK].r[0].lo;   top[F("kickHiHz")]       = bands[KICK].r[0].hi;
    top[F("snareBodyLoHz")]  = bands[SNARE].r[0].lo;  top[F("snareBodyHiHz")]  = bands[SNARE].r[0].hi;
    top[F("snareCrackLoHz")] = bands[SNARE].r[1].lo;  top[F("snareCrackHiHz")] = bands[SNARE].r[1].hi;
    top[F("hatLoHz")]        = bands[HAT].r[0].lo;    top[F("hatHiHz")]        = bands[HAT].r[0].hi;
    JsonObject a = top.createNestedObject(F("aurora"));
    #define SFX_W(n) a[F(#n)] = aur.n;
    SFX_W(attackMs) SFX_W(releaseMs) SFX_W(tiltDbOct) SFX_W(freqWarp) SFX_W(gamma) SFX_W(floorGlow)
    SFX_W(paletteSpan) SFX_W(hueDrift) SFX_W(whiteHot)
    SFX_W(levelMix) SFX_W(inkMix) SFX_W(inkAmount) SFX_W(inkHalfLifeMs) SFX_W(diffusion) SFX_W(bassDrive)
    SFX_W(shockStrength) SFX_W(shockSpeed) SFX_W(snareHueJump) SFX_W(snareFlash) SFX_W(hatSparkle)
    SFX_W(tunLowHz) SFX_W(tunHighHz) SFX_W(ringSpacing) SFX_W(ageFade) SFX_W(kickZoom) SFX_W(kickSpin) SFX_W(centerGlow)
    #undef SFX_W
    JsonObject bj = top.createNestedObject(F("bars"));
    #define SFX_WB(n) bj[F(#n)] = bars.n;
    SFX_WB(attackMs) SFX_WB(gainDb) SFX_WB(tiltDbOct) SFX_WB(bandAgc) SFX_WB(agcDecayDbS) SFX_WB(agcMaxDb) SFX_WB(widthCurve)
    SFX_WB(edgeDim) SFX_WB(gapPx) SFX_WB(bgGlow) SFX_WB(peakHoldMs) SFX_WB(peakFall) SFX_WB(hueShift)
    #undef SFX_WB
  }

  void appendConfigData(Print& ui) override {
    ui.print(F("ux='SpectralFX';ua=ux+':aurora:';"));
    ui.print(F("addInfo(ux+':noiseGateDb',1,'dB sopra il rumore (0=off)');addInfo(ux+':noiseRiseDbS',1,'dB/s');addInfo(ux+':noiseHoldDb',1,'dB');addInfo(ux+':minSpanDb',1,'dB');"));
    ui.print(F("addInfo(ux+':floorDb',1,'dB');addInfo(ux+':peakDecayDbS',1,'dB/s');"));
    ui.print(F("addInfo(ux+':kickRefrMs',1,'ms');addInfo(ux+':snareRefrMs',1,'ms');addInfo(ux+':hatRefrMs',1,'ms');"));
    ui.print(F("addInfo(ux+':kickSens',1,'0..255');addInfo(ux+':snareSens',1,'0..255');addInfo(ux+':hatSens',1,'0..255');"));
    ui.print(F("addInfo(ux+':kickEnergyMix',1,'0 tonale..1 rumoroso');addInfo(ux+':snareEnergyMix',1,'0..1');addInfo(ux+':hatEnergyMix',1,'0..1');"));
    ui.print(F("addInfo(ux+':rearmRatio',1,'0.3..1');addInfo(ux+':kickLoHz',1,'Hz');addInfo(ux+':hatLoHz',1,'Hz');"));
    ui.print(F("addInfo(ua+'attackMs',1,'ms');addInfo(ua+'releaseMs',1,'ms');addInfo(ua+'tiltDbOct',1,'dB/ott');"));
    ui.print(F("addInfo(ua+'freqWarp',1,'&gt;1 bassi larghi');addInfo(ua+'gamma',1,'1..4');addInfo(ua+'floorGlow',1,'0..0.3');"));
    ui.print(F("addInfo(ua+'paletteSpan',1,'giri palette');addInfo(ua+'hueDrift',1,'/s');addInfo(ua+'whiteHot',1,'0..1');"));
    ui.print(F("addInfo(ua+'inkHalfLifeMs',1,'ms');addInfo(ua+'diffusion',1,'0..0.45');addInfo(ua+'bassDrive',1,'x');"));
    ui.print(F("addInfo(ua+'shockSpeed',1,'lungh./s');addInfo(ua+'snareHueJump',1,'0..128');"));
    ui.print(F("ub=ux+':bars:';addInfo(ub+'attackMs',1,'ms');addInfo(ub+'gainDb',1,'dB');addInfo(ub+'tiltDbOct',1,'dB/ott');"));
    ui.print(F("addInfo(ub+'bandAgc',1,'0 globale..1 per banda');addInfo(ub+'agcDecayDbS',1,'dB/s');addInfo(ub+'agcMaxDb',1,'dB');addInfo(ub+'widthCurve',1,'0.3..3');"));
    ui.print(F("addInfo(ub+'edgeDim',1,'0..1');addInfo(ub+'gapPx',1,'px');addInfo(ub+'peakHoldMs',1,'ms');addInfo(ub+'peakFall',1,'/s');"));
    ui.print(F("addInfo(ua+'tunLowHz',1,'Hz');addInfo(ua+'tunHighHz',1,'Hz');addInfo(ua+'ringSpacing',1,'px');addInfo(ua+'kickSpin',1,'giri');"));
  }

  bool readFromConfig(JsonObject& root) override {
    JsonObject top = root[F("SpectralFX")];
    bool ok = !top.isNull();
    ok &= getJsonValue(top[F("enabled")],      enabled,      true);
    ok &= getJsonValue(top[F("floorDb")],      floorDb,      30.0f);
    ok &= getJsonValue(top[F("peakDecayDbS")], peakDecayDbS, 3.0f);
    ok &= getJsonValue(top[F("kickRefrMs")],   refrMs[KICK],  (uint16_t)110);
    ok &= getJsonValue(top[F("snareRefrMs")],  refrMs[SNARE], (uint16_t)110);
    ok &= getJsonValue(top[F("hatRefrMs")],    refrMs[HAT],   (uint16_t)55);
    ok &= getJsonValue(top[F("kickSens")],     sensCfg[KICK],  (uint8_t)150);
    ok &= getJsonValue(top[F("snareSens")],    sensCfg[SNARE], (uint8_t)140);
    ok &= getJsonValue(top[F("hatSens")],      sensCfg[HAT],   (uint8_t)160);
    ok &= getJsonValue(top[F("kickEnergyMix")],  energyMix[KICK],  0.3f);
    ok &= getJsonValue(top[F("snareEnergyMix")], energyMix[SNARE], 0.0f);
    ok &= getJsonValue(top[F("hatEnergyMix")],   energyMix[HAT],   0.7f);
    ok &= getJsonValue(top[F("rearmRatio")],     rearmRatio,       0.8f);
    for (int b = 0; b < NBANDS; b++) energyMix[b] = constrain(energyMix[b], 0.0f, 1.0f);
    rearmRatio = constrain(rearmRatio, 0.3f, 1.0f);
    {
      #define SFX_BAND(key, ref, def) ok &= getJsonValue(top[F(key)], ref, def); ref = constrain(ref, 20.0f, 11000.0f);
      SFX_BAND("kickLoHz",       bands[KICK].r[0].lo,  BANDS_DEFAULT[KICK].r[0].lo)
      SFX_BAND("kickHiHz",       bands[KICK].r[0].hi,  BANDS_DEFAULT[KICK].r[0].hi)
      SFX_BAND("snareBodyLoHz",  bands[SNARE].r[0].lo, BANDS_DEFAULT[SNARE].r[0].lo)
      SFX_BAND("snareBodyHiHz",  bands[SNARE].r[0].hi, BANDS_DEFAULT[SNARE].r[0].hi)
      SFX_BAND("snareCrackLoHz", bands[SNARE].r[1].lo, BANDS_DEFAULT[SNARE].r[1].lo)
      SFX_BAND("snareCrackHiHz", bands[SNARE].r[1].hi, BANDS_DEFAULT[SNARE].r[1].hi)
      SFX_BAND("hatLoHz",        bands[HAT].r[0].lo,   BANDS_DEFAULT[HAT].r[0].lo)
      SFX_BAND("hatHiHz",        bands[HAT].r[0].hi,   BANDS_DEFAULT[HAT].r[0].hi)
      #undef SFX_BAND
      for (int b = 0; b < NBANDS; b++) for (int r = 0; r < bands[b].n; r++)
        if (bands[b].r[r].hi < bands[b].r[r].lo + 20.0f) bands[b].r[r].hi = bands[b].r[r].lo + 20.0f;
    }
    {
      JsonObject a = top[F("aurora")];
      const AuroraCfg d;
      #define SFX_R(n, lo, hi) ok &= getJsonValue(a[F(#n)], aur.n, d.n); aur.n = constrain(aur.n, (float)(lo), (float)(hi));
      SFX_R(attackMs, 1, 2000)      SFX_R(releaseMs, 1, 5000)    SFX_R(tiltDbOct, -6, 9)
      SFX_R(freqWarp, 0.3, 3)       SFX_R(gamma, 0.5, 4)         SFX_R(floorGlow, 0, 0.3)
      SFX_R(paletteSpan, 0.1, 4)    SFX_R(hueDrift, -128, 128)   SFX_R(whiteHot, 0, 1)
      SFX_R(levelMix, 0, 2)         SFX_R(inkMix, 0, 2)          SFX_R(inkAmount, 0, 3)
      SFX_R(inkHalfLifeMs, 20, 5000) SFX_R(diffusion, 0, 0.45)   SFX_R(bassDrive, 0, 10)
      SFX_R(shockStrength, 0, 3)    SFX_R(shockSpeed, 0.1, 5)    SFX_R(snareHueJump, 0, 128)
      SFX_R(snareFlash, 0, 2)       SFX_R(hatSparkle, 0, 3)
      SFX_R(tunLowHz, 20, 2000)     SFX_R(tunHighHz, 500, 20000) SFX_R(ringSpacing, 0.3, 6)
      SFX_R(ageFade, 0, 1)          SFX_R(kickZoom, 0, 1)        SFX_R(kickSpin, 0, 1)
      SFX_R(centerGlow, 0, 3)
      #undef SFX_R
    }
    {
      JsonObject bj = top[F("bars")];
      const BarsCfg d;
      #define SFX_RB(n, lo, hi) ok &= getJsonValue(bj[F(#n)], bars.n, d.n); bars.n = constrain(bars.n, (float)(lo), (float)(hi));
      SFX_RB(attackMs, 1, 1000)   SFX_RB(gainDb, -30, 30)     SFX_RB(tiltDbOct, -6, 9)
      SFX_RB(bandAgc, 0, 1)       SFX_RB(agcDecayDbS, 0.2, 30) SFX_RB(agcMaxDb, 0, 48) SFX_RB(widthCurve, 0.3, 3)
      SFX_RB(edgeDim, 0, 1)       SFX_RB(gapPx, 0, 10)        SFX_RB(bgGlow, 0, 0.3)
      SFX_RB(peakHoldMs, 0, 3000) SFX_RB(peakFall, 0.1, 10)   SFX_RB(hueShift, -128, 128)
      #undef SFX_RB
    }
    ok &= getJsonValue(top[F("noiseGateDb")],  noiseGateDb,  6.0f);
    ok &= getJsonValue(top[F("noiseRiseDbS")], noiseRiseDbS, 0.3f);
    ok &= getJsonValue(top[F("noiseHoldDb")],  noiseHoldDb,  12.0f);
    ok &= getJsonValue(top[F("minSpanDb")],    minSpanDb,    24.0f);
    noiseGateDb  = constrain(noiseGateDb, 0.0f, 30.0f);
    noiseRiseDbS = constrain(noiseRiseDbS, 0.01f, 10.0f);
    noiseHoldDb  = constrain(noiseHoldDb, 3.0f, 60.0f);
    minSpanDb    = constrain(minSpanDb, 6.0f, 60.0f);
    floorDb      = constrain(floorDb, 0.0f, 120.0f);
    peakDecayDbS = constrain(peakDecayDbS, 0.1f, 40.0f);
    return ok;
  }

  uint16_t getId() override { return USERMOD_ID_SPECTRAL_FX; }
};

// ============================================================================
//  Helper comuni agli effetti
// ============================================================================

static void fallbackStatic() { SEGMENT.fill(SEGCOLOR(0)); }

static inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

// valore normalizzato 0..1 di un dB rispetto al riferimento adattivo
static inline float normDb(float d, float top, float range, float gainDb) {
  return clamp01((d - (top - range) + gainDb) / range);
}

// dB interpolato linearmente a bin frazionario
static inline float dbAt(const SpectralFX& s, float fk) {
  if (fk < 1.0f) fk = 1.0f;
  if (fk > NB - 2) fk = NB - 2;
  const int k = (int)fk;
  const float t = fk - k;
  return s.db[k] * (1.0f - t) + s.db[k + 1] * t;
}

struct SpecParams { float fLo, fHi, range, gainDb; uint32_t intervalMs; bool linear; };

static SpecParams readSpecParams(float binHz) {
  SpecParams p;
  const float nyq = binHz * (NB - 2);
  p.intervalMs = 10 + ((255 - SEGMENT.speed) * 250) / 255;                 // 10..260 ms per colonna
  p.range      = 18.0f + SEGMENT.intensity * (60.0f / 255.0f);             // 18..78 dB di dinamica
  p.fLo        = 20.0f * powf(2.0f, SEGMENT.custom1 * (6.0f / 255.0f));    // 20..1280 Hz
  p.fHi        = 1000.0f * powf(nyq / 1000.0f, SEGMENT.custom2 / 255.0f);  // 1 kHz..Nyquist
  if (p.fHi < p.fLo * 2.0f) p.fHi = p.fLo * 2.0f;
  if (p.fHi > nyq) p.fHi = nyq;
  p.gainDb     = (SEGMENT.custom3 - 16) * 1.5f;                            // -24..+22.5 dB
  p.linear     = SEGMENT.check1;
  return p;
}

// Calcola "rows" righe di frequenza usando tutti i bin; scrive il massimo in out[]
static void computeRowsMax(const SpectralFX& s, const SpecParams& p, uint8_t* out, int rows) {
  const float bw = s.binHz;
  const float ratio = powf(p.fHi / p.fLo, 1.0f / rows);
  float f0 = p.fLo;
  for (int r = 0; r < rows; r++) {
    const float f1 = p.linear ? p.fLo + (p.fHi - p.fLo) * (r + 1) / rows : f0 * ratio;
    const float k0 = f0 / bw, k1 = f1 / bw;
    float d;
    if (k1 - k0 < 1.0f) {
      d = dbAt(s, 0.5f * (k0 + k1));             // riga più stretta di un bin: interpolazione
    } else {
      int a = max(1, (int)k0), b = min(NB - 2, (int)ceilf(k1) - 1);
      if (b < a) b = a;
      d = s.db[a];
      for (int k = a + 1; k <= b; k++) if (s.db[k] > d) d = s.db[k];  // massimo: preserva i picchi
    }
    const uint8_t v = (uint8_t)(normDb(d, s.peakDb, p.range, p.gainDb) * 255.0f);
    if (v > out[r]) out[r] = v;
    f0 = f1;
  }
}

static inline uint32_t paletteColor(uint8_t idx, uint8_t bri) {
  if (bri == 0) return BLACK;
  return SEGMENT.color_from_palette(idx, false, false, 0, bri);
}

// ============================================================================
//  Effetto 1: Spectrogram 2D (X = tempo, Y = frequenza)
// ============================================================================
struct Spec2DHdr { uint16_t w, h, col, pad; uint32_t lastFrame; };

static void mode_spectrogram2D(void) {
  if (!strip.isMatrix || !SEGMENT.is2D()) { fallbackStatic(); return; }
  const int W = SEG_W, H = SEG_H;
  const size_t hdr = sizeof(Spec2DHdr);
  const size_t need = hdr + H + (size_t)W * H;
  if (!SEGENV.allocateData(need)) { fallbackStatic(); return; }

  Spec2DHdr* h  = reinterpret_cast<Spec2DHdr*>(SEGENV.data);
  uint8_t* acc  = SEGENV.data + hdr;   // massimo accumulato dall'ultima colonna
  uint8_t* hist = acc + H;             // storico W colonne x H righe
  if (SEGENV.call == 0 || h->w != W || h->h != H) {
    memset(SEGENV.data, 0, need);
    h->w = W; h->h = H;
    SEGENV.step = strip.now;
  }

  SpectralFX* s = g_sfx;
  const SpecParams p = readSpecParams(s ? s->binHz : 22050.0f / 512.0f);

  if (s && s->haveData && s->frames != h->lastFrame) {
    computeRowsMax(*s, p, acc, H);     // ogni frame FFT contribuisce, anche se lo scroll è lento
    h->lastFrame = s->frames;
  }

  if (strip.now - SEGENV.step >= p.intervalMs) {
    SEGENV.step = strip.now;
    h->col = (h->col + 1) % W;
    memcpy(hist + (size_t)h->col * H, acc, H);
    memset(acc, 0, H);
  }

  // render: colonna più vecchia a sinistra, più recente a destra; basse frequenze in basso
  for (int x = 0; x < W; x++) {
    const int hc = (h->col + 1 + x) % W;
    const uint8_t* colp = hist + (size_t)hc * H;
    for (int r = 0; r < H; r++) {
      const uint8_t v = colp[r];
      SEGMENT.setPixelColorXY(x, H - 1 - r, paletteColor(v, v));
    }
  }
}
static const char _data_FX_MODE_SPECTROGRAM2D[] PROGMEM =
  "Spectrogram 2D@Scroll speed,Dynamic range,Low cut,High cut,Gain,Linear freq;;!;2f;sx=200,ix=128,c1=40,c2=255,c3=16,pal=11";

// ============================================================================
//  Effetto 1b: Spectrogram 1D (ogni LED = un istante)
// ============================================================================
struct Spec1DHdr { uint16_t len, col; uint8_t mode, pad[3]; uint32_t lastFrame; };

static void mode_spectrogram1D(void) {
  const int L = SEGLEN;
  if (L < 2) { fallbackStatic(); return; }
  const size_t hdr = sizeof(Spec1DHdr);
  const size_t need = hdr + 3 + (size_t)L * 3;
  if (!SEGENV.allocateData(need)) { fallbackStatic(); return; }

  Spec1DHdr* h  = reinterpret_cast<Spec1DHdr*>(SEGENV.data);
  uint8_t* acc  = SEGENV.data + hdr;   // 3 byte: (E, baricentro, -) oppure (R, G, B)
  uint8_t* hist = acc + 3;
  const uint8_t mode = SEGMENT.check2 ? 1 : 0;   // 0 = palette/baricentro, 1 = RGB bande
  if (SEGENV.call == 0 || h->len != L || h->mode != mode) {
    memset(SEGENV.data, 0, need);
    h->len = L; h->mode = mode;
    SEGENV.step = strip.now;
  }

  SpectralFX* s = g_sfx;
  const SpecParams p = readSpecParams(s ? s->binHz : 22050.0f / 512.0f);

  if (s && s->haveData && s->frames != h->lastFrame) {
    h->lastFrame = s->frames;
    const float bw = s->binHz;
    const int k0 = max(1, (int)(p.fLo / bw)), k1 = min(NB - 2, (int)(p.fHi / bw));
    const float lnSpan = logf(p.fHi / p.fLo);
    float sumN = 0, maxN = 0, wSum = 0, cSum = 0;
    float bS[3] = {0, 0, 0}, bM[3] = {0, 0, 0}; int bC[3] = {0, 0, 0};
    for (int k = k0; k <= k1; k++) {
      const float n = normDb(s->db[k], s->peakDb, p.range, p.gainDb);
      sumN += n; if (n > maxN) maxN = n;
      const float f = k * bw;
      const float pos = clamp01(logf(max(f, p.fLo) / p.fLo) / lnSpan);
      wSum += n * n; cSum += n * n * pos;
      const int b = f < 250.0f ? 0 : (f < 2000.0f ? 1 : 2);   // bassi / medi / alti
      bS[b] += n; bC[b]++; if (n > bM[b]) bM[b] = n;
    }
    const int cnt = max(1, k1 - k0 + 1);
    if (mode == 0) {
      const uint8_t E = (uint8_t)(clamp01(0.5f * sumN / cnt + 0.5f * maxN) * 255.0f);
      const uint8_t C = wSum > 1e-6f ? (uint8_t)(cSum / wSum * 255.0f) : 0;
      if (E >= acc[0]) { acc[0] = E; acc[1] = C; }   // baricentro del frame più forte
    } else {
      for (int b = 0; b < 3; b++) {
        const float v = bC[b] ? 0.5f * bS[b] / bC[b] + 0.5f * bM[b] : 0.0f;
        const uint8_t u = (uint8_t)(clamp01(v) * 255.0f);
        if (u > acc[b]) acc[b] = u;
      }
    }
  }

  if (strip.now - SEGENV.step >= p.intervalMs) {
    SEGENV.step = strip.now;
    h->col = (h->col + 1) % L;
    memcpy(hist + (size_t)h->col * 3, acc, 3);
    memset(acc, 0, 3);
  }

  // render: LED 0 = istante più recente
  for (int i = 0; i < L; i++) {
    const uint8_t* e = hist + (size_t)((h->col - i + L) % L) * 3;
    const uint32_t c = (mode == 0) ? paletteColor(e[1], e[0]) : RGBW32(e[0], e[1], e[2], 0);
    SEGMENT.setPixelColor(i, c);
  }
}
static const char _data_FX_MODE_SPECTROGRAM1D[] PROGMEM =
  "Spectrogram@Scroll speed,Dynamic range,Low cut,High cut,Gain,,RGB bands;;!;1f;sx=200,ix=128,c1=40,c2=255,c3=16,pal=11";

// ============================================================================
//  Effetto 2: Multi-band Onset (kick / snare / hi-hat)
// ============================================================================
struct Ring { float pos, amp; };
struct OnsetHdr {
  uint32_t seen[NBANDS];
  uint32_t lastMs;
  float    env[NBANDS];      // inviluppo di ogni banda (salita all'onset, discesa con "Decay")
  Ring     rings[4];
  uint16_t len, pad;
};

static inline uint32_t bandColor(int b) {
  static const uint32_t defaults[NBANDS] = { 0xFF3000, 0x00A0FF, 0xFFFFFF };
  if (SEGMENT.check2) return SEGMENT.color_from_palette(b * 100, false, false, 0);
  const uint32_t c = SEGCOLOR(b);
  return c ? c : defaults[b];
}

// Spinge un colore scalato in r,g,b (additivo)
static inline void addCol(float& r, float& g, float& b, uint32_t c, float k) {
  r += R(c) * k; g += G(c) * k; b += B(c) * k;
}

static void mode_multiband_onset(void) {
  const int L = SEGLEN;
  if (L < 1) { fallbackStatic(); return; }
  const size_t hdr = sizeof(OnsetHdr);
  const size_t need = hdr + L;
  if (!SEGENV.allocateData(need)) { fallbackStatic(); return; }
  OnsetHdr* h = reinterpret_cast<OnsetHdr*>(SEGENV.data);
  uint8_t* spark = SEGENV.data + hdr;

  SpectralFX* s = g_sfx;
  if (SEGENV.call == 0 || h->len != L) {
    memset(SEGENV.data, 0, need);
    h->len = L;
    h->lastMs = strip.now;
    if (s) for (int b = 0; b < NBANDS; b++) h->seen[b] = s->onsetCount[b];
  }

  // sensibilità: master (Intensity) x banda (custom1..3). Vale finché l'effetto gira, poi tornano
  // quelle di Config -> Usermods. Se più segmenti usano l'effetto, vince l'ultimo.
  if (s) {
    const float master = powf(2.0f, (128.0f - SEGMENT.intensity) / 96.0f);
    s->sensOverride[KICK]  = sensToK(SEGMENT.custom1) * master;
    s->sensOverride[SNARE] = sensToK(SEGMENT.custom2) * master;
    s->sensOverride[HAT]   = sensToK(min(255, SEGMENT.custom3 * 255 / 31)) * master;
    s->sensOverrideMs      = millis();
  }

  const uint32_t dt = min<uint32_t>(strip.now - h->lastMs, 200);
  h->lastMs = strip.now;
  const float tau = 60.0f + (255 - SEGMENT.speed) * 3.5f;   // 60..~950 ms
  const float fk = expf(-(float)dt / tau);
  const float fh = expf(-(float)dt / (tau * 0.6f));          // l'hi-hat è più breve, ma non troppo

  // nuovi onset?
  float trig[NBANDS] = {0, 0, 0};
  if (s) {
    for (int b = 0; b < NBANDS; b++) {
      if (s->onsetCount[b] != h->seen[b]) { trig[b] = s->onsetStrength[b]; h->seen[b] = s->onsetCount[b]; }
    }
  }

  // inviluppi
  h->env[KICK]  = max(h->env[KICK]  * fk, trig[KICK]);
  h->env[SNARE] = max(h->env[SNARE] * fk, trig[SNARE]);
  h->env[HAT]   = max(h->env[HAT]   * fh, trig[HAT]);

  // onde dello snare (modalità a strati)
  const float ringSpeed = (L * 0.5f) / 350.0f;  // raggiunge i bordi in ~350 ms
  for (auto& r : h->rings) { r.pos += dt * ringSpeed; r.amp *= fk; }
  if (trig[SNARE] > 0) {
    int slot = 0;
    for (int i = 1; i < 4; i++) if (h->rings[i].amp < h->rings[slot].amp) slot = i;
    h->rings[slot] = { 0.0f, trig[SNARE] };
  }

  const bool zones = SEGMENT.check1;
  const bool bars  = SEGMENT.check3;    // zone: barra che si allarga dal centro invece del riempimento

  // scintille dell'hi-hat: a zone restano dentro la zona degli alti, così si vedono sempre
  const uint8_t hk = (uint8_t)(fh * 255.0f);
  for (int i = 0; i < L; i++) spark[i] = scale8(spark[i], hk);
  if (trig[HAT] > 0) {
    const int z0 = zones ? (2 * L) / 3 : 0, zl = max(1, L - z0);
    const int n = 2 + (int)(trig[HAT] * max(1, zl / 5));
    const uint8_t v = (uint8_t)(min(1.0f, 0.3f + trig[HAT]) * 255.0f);
    for (int j = 0; j < n; j++) { const int i = z0 + hw_random16(zl); if (v > spark[i]) spark[i] = v; }
  }

  const uint32_t col[NBANDS] = { bandColor(KICK), bandColor(SNARE), bandColor(HAT) };
  const float center = (L - 1) * 0.5f;
  const float ringW = max(1.0f, L / 16.0f);

  for (int i = 0; i < L; i++) {
    float r = 0, g = 0, b = 0;
    if (zones) {
      // tre zone: kick | snare | hi-hat. Ogni zona è una barra del suo colore che si allarga
      // dal centro della zona in proporzione all'inviluppo (o si riempie, senza "Bars").
      const int z = min(2, (i * 3) / L);
      const float zs = (float)(z * L) / 3.0f, ze = (float)((z + 1) * L) / 3.0f;
      const float e = h->env[z];
      float k = 0.0f;
      if (bars) {
        const float zc = (zs + ze - 1.0f) * 0.5f, half = (ze - zs) * 0.5f;
        const float w = sqrtf(e) * half;                    // sqrt: anche i colpi deboli si vedono
        const float d = fabsf(i - zc);
        const float cov = constrain(min(w, d + 0.5f) - max(-w, d - 0.5f), 0.0f, 1.0f);
        k = cov * (0.35f + 0.65f * e) * (1.0f - 0.4f * d / max(half, 1.0f));
      } else {
        k = e;
      }
      addCol(r, g, b, col[z], k);
      if (z == HAT) addCol(r, g, b, WHITE, spark[i] / 255.0f);
    } else {
      // a strati: kick = tutta la striscia, snare = onde dal centro, hi-hat = scintille + velo
      addCol(r, g, b, col[KICK], h->env[KICK] * 0.7f);
      const float d = fabsf(i - center);
      float sn = 0.0f;
      for (const auto& rg : h->rings) {
        if (rg.amp < 0.01f) continue;
        sn += rg.amp * max(0.0f, 1.0f - fabsf(d - rg.pos) / ringW);
      }
      addCol(r, g, b, col[SNARE], sn);
      addCol(r, g, b, col[HAT], spark[i] / 255.0f + 0.12f * h->env[HAT]);
    }
    SEGMENT.setPixelColor(i, RGBW32((uint8_t)min(r, 255.0f), (uint8_t)min(g, 255.0f), (uint8_t)min(b, 255.0f), 0));
  }
}
static const char _data_FX_MODE_MULTIBAND_ONSET[] PROGMEM =
  "Multi-band Onset@Decay,Sensitivity,Kick sens,Snare sens,Hat sens,Zones,Palette colors,Bars;Kick,Snare,Hi-hat;!;1f;sx=128,ix=128,c1=150,c2=140,c3=20,o3=1";

// ============================================================================
//  Effetto 3: Spectral Aurora (1D)
//
//  Tre strati sovrapposti sull'asse delle frequenze (log, opzionalmente a specchio dal centro):
//   - livello: lo spettro con attacco/rilascio separati, colorato dalla palette per frequenza;
//   - inchiostro: lo spettro "versa" colore che scorre lungo la striscia, accelerato dai bassi,
//     si diffonde e sfuma, lasciando scie dei colori passati;
//   - beat: onda d'urto sul kick, salto di palette + lampo sullo snare, scintille sull'hi-hat.
// ============================================================================
static const AuroraCfg& auroraCfg() {
  static const AuroraCfg def;
  return g_sfx ? g_sfx->aur : def;
}

static inline float fastPow(float x, float g) {
  if (x <= 0.0f) return 0.0f;
  if (g == 2.0f) return x * x;
  if (g == 1.0f) return x;
  return expf(g * logf(x));
}

// valore 0..1 della banda tra le frequenze (log2) l0..l1, con compensazione di pendenza
static inline float bandValue(const SpectralFX& s, float l0, float l1, float tilt, float top, float range, float gain) {
  const float f0 = exp2f(l0), f1 = exp2f(l1);
  const float k0 = f0 / s.binHz, k1 = f1 / s.binHz;
  float d;
  if (k1 - k0 < 1.0f) d = dbAt(s, 0.5f * (k0 + k1));
  else {
    int a = max(1, (int)k0), b = min(NB - 2, (int)ceilf(k1) - 1);
    if (b < a) b = a;
    d = s.db[a];
    for (int k = a + 1; k <= b; k++) if (s.db[k] > d) d = s.db[k];
  }
  d += tilt * (0.5f * (l0 + l1) - 9.9658f);   // 0 dB a 1 kHz (log2(1000) = 9.9658)
  return normDb(d, top, range, gain);
}

struct AurBand { uint16_t lvl, ir, ig, ib; uint8_t spark, pad; };
struct AuroraHdr {
  uint32_t seen[NBANDS];
  uint32_t lastMs;
  float    hue, kickEnv, snareEnv;
  Ring     shocks[4];
  uint16_t len, n;
  uint8_t  mirror, pad[3];
};

static void mode_spectral_aurora(void) {
  const int L = SEGLEN;
  if (L < 2) { fallbackStatic(); return; }
  const bool mirror = SEGMENT.check1;
  const int n = mirror ? (L + 1) / 2 : L;
  const size_t hdr = sizeof(AuroraHdr);
  const size_t need = hdr + (size_t)n * sizeof(AurBand);
  if (!SEGENV.allocateData(need)) { fallbackStatic(); return; }
  AuroraHdr* h = reinterpret_cast<AuroraHdr*>(SEGENV.data);
  AurBand*  bd = reinterpret_cast<AurBand*>(SEGENV.data + hdr);

  SpectralFX* s = g_sfx;
  const AuroraCfg& c = auroraCfg();
  if (SEGENV.call == 0 || h->len != L || h->mirror != mirror) {
    memset(SEGENV.data, 0, need);
    h->len = L; h->n = n; h->mirror = mirror;
    h->lastMs = strip.now;
    if (s) for (int b = 0; b < NBANDS; b++) h->seen[b] = s->onsetCount[b];
  }

  const float dt  = (float)min<uint32_t>(max<uint32_t>(strip.now - h->lastMs, 1), 100);
  const float dts = dt * 0.001f;
  h->lastMs = strip.now;
  const bool beatFx = SEGMENT.check3;

  // ---- onset ----
  float trig[NBANDS] = {0, 0, 0};
  if (s && beatFx) for (int b = 0; b < NBANDS; b++)
    if (s->onsetCount[b] != h->seen[b]) { trig[b] = s->onsetStrength[b]; h->seen[b] = s->onsetCount[b]; }
  h->kickEnv  = max(h->kickEnv  * expf(-dt / 150.0f), trig[KICK]);
  h->snareEnv = max(h->snareEnv * expf(-dt / 200.0f), trig[SNARE]);
  h->hue += c.hueDrift * dts + c.snareHueJump * trig[SNARE];
  h->hue = fmodf(h->hue, 256.0f); if (h->hue < 0) h->hue += 256.0f;

  const float shockDecay = expf(-dt / 450.0f);
  for (auto& r : h->shocks) { r.pos += c.shockSpeed * n * dts; r.amp *= shockDecay; }
  if (trig[KICK] > 0 && c.shockStrength > 0) {
    int slot = 0;
    for (int i = 1; i < 4; i++) if (h->shocks[i].amp < h->shocks[slot].amp) slot = i;
    h->shocks[slot] = { 0.0f, trig[KICK] * c.shockStrength };
  }

  // ---- parametri spettro ----
  const float nyq    = (s ? s->binHz : 43.07f) * (NB - 2);
  const float range  = 18.0f + SEGMENT.intensity * (60.0f / 255.0f);
  const float fLo    = 20.0f * powf(2.0f, SEGMENT.custom1 * (6.0f / 255.0f));
  float       fHi    = 1000.0f * powf(nyq / 1000.0f, SEGMENT.custom2 / 255.0f);
  if (fHi < fLo * 2.0f) fHi = fLo * 2.0f;
  const float gain   = (SEGMENT.custom3 - 16) * 1.5f;
  const float lLo    = log2f(fLo), lSpan = log2f(fHi) - lLo;
  const float aAtt   = 1.0f - expf(-dt / c.attackMs);
  const float aRel   = 1.0f - expf(-dt / c.releaseMs);
  const bool  haveSp = s && s->haveData;

  // ---- livello per banda ----
  float prevPos = 0.0f;
  for (int j = 0; j < n; j++) {
    float cur = bd[j].lvl / 65535.0f;
    float target = 0.0f;
    const float pos1 = (c.freqWarp == 1.0f) ? (float)(j + 1) / n : powf((float)(j + 1) / n, c.freqWarp);
    if (haveSp) target = bandValue(*s, lLo + prevPos * lSpan, lLo + pos1 * lSpan, c.tiltDbOct, s->peakDb, range, gain);
    prevPos = pos1;
    cur += (target > cur ? aAtt : aRel) * (target - cur);
    bd[j].lvl = (uint16_t)(clamp01(cur) * 65535.0f);
  }

  // ---- inchiostro: avvezione ----
  const float bass  = s ? s->bandLevel[KICK] : 0.0f;
  float flow = (SEGMENT.speed / 255.0f) * 0.6f * n * (1.0f + c.bassDrive * bass + 1.5f * h->kickEnv * c.shockStrength);
  float shift = constrain(flow * dts, 0.0f, 4.0f);
  if (shift > 0.0f) {
    if (!SEGMENT.check2) {             // verso l'esterno / verso gli acuti
      for (int j = n - 1; j >= 0; j--) {
        const float src = j - shift;
        const int i0 = (int)floorf(src); const float t = src - i0;
        float r = 0, g = 0, b = 0;
        if (i0 >= 0)           { r += bd[i0].ir * (1 - t); g += bd[i0].ig * (1 - t); b += bd[i0].ib * (1 - t); }
        if (i0 + 1 >= 0 && i0 + 1 < n) { r += bd[i0 + 1].ir * t; g += bd[i0 + 1].ig * t; b += bd[i0 + 1].ib * t; }
        bd[j].ir = (uint16_t)r; bd[j].ig = (uint16_t)g; bd[j].ib = (uint16_t)b;
      }
    } else {                           // verso il centro / verso i bassi
      for (int j = 0; j < n; j++) {
        const float src = j + shift;
        const int i0 = (int)floorf(src); const float t = src - i0;
        float r = 0, g = 0, b = 0;
        if (i0 < n)     { r += bd[i0].ir * (1 - t); g += bd[i0].ig * (1 - t); b += bd[i0].ib * (1 - t); }
        if (i0 + 1 < n) { r += bd[i0 + 1].ir * t; g += bd[i0 + 1].ig * t; b += bd[i0 + 1].ib * t; }
        bd[j].ir = (uint16_t)r; bd[j].ig = (uint16_t)g; bd[j].ib = (uint16_t)b;
      }
    }
  }

  // ---- inchiostro: diffusione, decadimento, iniezione ----
  const float D     = c.diffusion * min(1.0f, dt / 16.0f);
  const float decay = expf(-dt * 0.6931f / c.inkHalfLifeMs);
  const float inj   = c.inkAmount * 0.15f * (dt / 16.0f);   // a regime ~ inkAmount * emivita/100ms
  const float span  = c.paletteSpan * 255.0f / n;
  uint16_t pr = bd[0].ir, pg = bd[0].ig, pb = bd[0].ib;
  for (int j = 0; j < n; j++) {
    const int jn = min(j + 1, n - 1);
    const uint16_t cr = bd[j].ir, cg = bd[j].ig, cb = bd[j].ib;
    float r = cr * (1 - 2 * D) + D * (pr + bd[jn].ir);
    float g = cg * (1 - 2 * D) + D * (pg + bd[jn].ig);
    float b = cb * (1 - 2 * D) + D * (pb + bd[jn].ib);
    pr = cr; pg = cg; pb = cb;
    const float lv = fastPow(bd[j].lvl / 65535.0f, c.gamma);
    if (lv > 0.001f) {
      const uint32_t col = SEGMENT.color_from_palette((uint8_t)(h->hue + j * span), false, false, 0);
      const float k = inj * lv * (65535.0f / 255.0f);
      r += R(col) * k; g += G(col) * k; b += B(col) * k;
    }
    bd[j].ir = (uint16_t)min(65535.0f, r * decay);
    bd[j].ig = (uint16_t)min(65535.0f, g * decay);
    bd[j].ib = (uint16_t)min(65535.0f, b * decay);
  }

  // ---- scintille hi-hat (nella metà alta dello spettro) ----
  const uint8_t sk = (uint8_t)(expf(-dt / 90.0f) * 255.0f);
  for (int j = 0; j < n; j++) bd[j].spark = scale8(bd[j].spark, sk);
  if (trig[HAT] > 0 && c.hatSparkle > 0) {
    const int lo = (n * 2) / 5, w = max(1, n - lo);
    const int cnt = 1 + (int)(trig[HAT] * c.hatSparkle * max(1, n / 10));
    const uint8_t v = (uint8_t)(min(1.0f, trig[HAT] * c.hatSparkle) * 255.0f);
    for (int i = 0; i < cnt; i++) { const int j = lo + hw_random16(w); if (v > bd[j].spark) bd[j].spark = v; }
  }

  // ---- composizione ----
  const uint32_t shockCol = color_blend(SEGMENT.color_from_palette((uint8_t)(h->hue + 128), false, false, 0), WHITE, 128);
  const float shockW = max(1.5f, n / 14.0f);
  const float flash  = 1.0f + c.snareFlash * h->snareEnv;
  for (int j = 0; j < n; j++) {
    const float lvRaw = bd[j].lvl / 65535.0f;
    const float lv = c.floorGlow + (1.0f - c.floorGlow) * fastPow(lvRaw, c.gamma);
    const uint32_t pc = SEGMENT.color_from_palette((uint8_t)(h->hue + j * span), false, false, 0);
    float r = R(pc) * lv * c.levelMix + bd[j].ir * (c.inkMix / 257.0f);
    float g = G(pc) * lv * c.levelMix + bd[j].ig * (c.inkMix / 257.0f);
    float b = B(pc) * lv * c.levelMix + bd[j].ib * (c.inkMix / 257.0f);
    float sh = 0.0f;
    for (const auto& w : h->shocks) {
      if (w.amp < 0.01f) continue;
      sh += w.amp * max(0.0f, 1.0f - fabsf(j - w.pos) / shockW);
    }
    r += R(shockCol) * sh; g += G(shockCol) * sh; b += B(shockCol) * sh;
    r *= flash; g *= flash; b *= flash;
    const float wh = c.whiteHot * lvRaw * lvRaw * lvRaw * lvRaw + bd[j].spark * (1.0f / 255.0f);
    if (wh > 0.0f) {
      const float k = min(1.0f, wh);
      r += (255.0f - min(r, 255.0f)) * k; g += (255.0f - min(g, 255.0f)) * k; b += (255.0f - min(b, 255.0f)) * k;
    }
    const uint32_t out = RGBW32((uint8_t)min(r, 255.0f), (uint8_t)min(g, 255.0f), (uint8_t)min(b, 255.0f), 0);
    if (mirror) {
      // banda j -> pixel simmetrici rispetto al centro (n = ceil(L/2))
      if (L & 1) { const int ctr = (L - 1) / 2; SEGMENT.setPixelColor(ctr - j, out); SEGMENT.setPixelColor(ctr + j, out); }
      else       { SEGMENT.setPixelColor(L / 2 - 1 - j, out); SEGMENT.setPixelColor(L / 2 + j, out); }
    } else {
      SEGMENT.setPixelColor(j, out);
    }
  }
}
static const char _data_FX_MODE_SPECTRAL_AURORA[] PROGMEM =
  "Spectral Aurora@Flow speed,Dynamic range,Low cut,High cut,Gain,Mirror,Flow inward,Beat FX;;!;1f;sx=90,ix=140,c1=40,c2=230,c3=18,o1=1,o2=0,o3=1,pal=50";

// ============================================================================
//  Effetto 4: Spectral Tunnel (2D)
//
//  Spettrogramma polare: ogni frame FFT diventa un anello che nasce al centro ed esce verso
//  il bordo (o entra, con "Inward"); l'angolo è la frequenza, ripiegata a specchio con
//  simmetria a N petali. Il kick fa pulsare lo zoom, dà uno scatto di rotazione e accende
//  l'anello; lo snare sposta la palette; l'hi-hat fa scintillare.
// ============================================================================
constexpr int TA = 48;   // campioni di frequenza per anello

struct TunnelHdr {
  uint16_t w, h, rn, head;
  uint32_t lastPush, lastMs, lastFrame;
  uint32_t seen[NBANDS];
  float    rot, hue, kickEnv, snareEnv, hatEnv, spacing;
  uint32_t hatSeed;
};

static inline float fastAtan2(float y, float x) {   // errore < 0.005 rad
  const float ax = fabsf(x), ay = fabsf(y);
  const float mx = max(ax, ay), mn = min(ax, ay);
  if (mx < 1e-9f) return 0.0f;
  const float a = mn / mx, s2 = a * a;
  float r = ((-0.0464964749f * s2 + 0.15931422f) * s2 - 0.327622764f) * s2 * a + a;
  if (ay > ax) r = 1.57079637f - r;
  if (x < 0) r = 3.14159274f - r;
  if (y < 0) r = -r;
  return r;
}

static void mode_spectral_tunnel(void) {
  if (!strip.isMatrix || !SEGMENT.is2D()) { fallbackStatic(); return; }
  const int W = SEG_W, H = SEG_H;
  const AuroraCfg& c = auroraCfg();
  const float cx = (W - 1) * 0.5f, cy = (H - 1) * 0.5f;
  const float rMax = sqrtf(cx * cx + cy * cy) + 1.0f;
  const int rn = (int)ceilf(rMax / c.ringSpacing) + 3;
  const size_t hdr = sizeof(TunnelHdr);
  const size_t ringSz = TA + 2;                       // valori + hue + flash
  const size_t need = hdr + TA + (size_t)rn * ringSz;
  if (!SEGENV.allocateData(need)) { fallbackStatic(); return; }
  TunnelHdr* h = reinterpret_cast<TunnelHdr*>(SEGENV.data);
  uint8_t* acc   = SEGENV.data + hdr;
  uint8_t* rings = acc + TA;

  SpectralFX* s = g_sfx;
  if (SEGENV.call == 0 || h->w != W || h->h != H || h->rn != rn) {
    memset(SEGENV.data, 0, need);
    h->w = W; h->h = H; h->rn = rn;
    h->lastPush = h->lastMs = strip.now;
    if (s) for (int b = 0; b < NBANDS; b++) h->seen[b] = s->onsetCount[b];
  }
  const float dt = (float)min<uint32_t>(max<uint32_t>(strip.now - h->lastMs, 1), 100), dts = dt * 0.001f;
  h->lastMs = strip.now;
  const bool beatFx = SEGMENT.check3;

  // ---- onset ----
  float trig[NBANDS] = {0, 0, 0};
  if (s && beatFx) for (int b = 0; b < NBANDS; b++)
    if (s->onsetCount[b] != h->seen[b]) { trig[b] = s->onsetStrength[b]; h->seen[b] = s->onsetCount[b]; }
  h->kickEnv  = max(h->kickEnv  * expf(-dt / 160.0f), trig[KICK]);
  h->snareEnv = max(h->snareEnv * expf(-dt / 200.0f), trig[SNARE]);
  h->hatEnv   = max(h->hatEnv   * expf(-dt / 90.0f),  trig[HAT]);
  if (trig[HAT] > 0) h->hatSeed = hw_random16() << 16 | hw_random16();
  h->hue += c.hueDrift * dts + c.snareHueJump * trig[SNARE];
  h->hue = fmodf(h->hue, 256.0f); if (h->hue < 0) h->hue += 256.0f;
  const float spin = (SEGMENT.custom1 - 128) / 128.0f * 0.5f;          // giri/s, 128 = fermo
  h->rot += spin * dts + c.kickSpin * trig[KICK] * (spin < 0 ? -1.0f : 1.0f);
  h->rot -= floorf(h->rot);

  // ---- campionamento spettro nel buffer accumulato ----
  const float range = 18.0f + SEGMENT.intensity * (60.0f / 255.0f);
  const float gain  = (SEGMENT.custom3 - 16) * 1.5f;
  if (s && s->haveData && s->frames != h->lastFrame) {
    h->lastFrame = s->frames;
    const float nyq = s->binHz * (NB - 2);
    const float fLo = min(c.tunLowHz, nyq * 0.5f), fHi = constrain(c.tunHighHz, fLo * 2.0f, nyq);
    const float lLo = log2f(fLo), lSp = log2f(fHi) - lLo;
    for (int i = 0; i < TA; i++) {
      const float p0 = (float)i / TA, p1 = (float)(i + 1) / TA;
      const float w0 = c.freqWarp == 1.0f ? p0 : powf(p0, c.freqWarp), w1 = c.freqWarp == 1.0f ? p1 : powf(p1, c.freqWarp);
      const uint8_t v = (uint8_t)(bandValue(*s, lLo + w0 * lSp, lLo + w1 * lSp, c.tiltDbOct, s->peakDb, range, gain) * 255.0f);
      if (v > acc[i]) acc[i] = v;
    }
  }

  // ---- nuovo anello ----
  const uint32_t interval = 15 + ((255 - SEGMENT.speed) * 200) / 255;
  if (strip.now - h->lastPush >= interval) {
    h->lastPush = strip.now;
    h->head = (h->head + 1) % rn;
    uint8_t* r = rings + (size_t)h->head * ringSz;
    memcpy(r, acc, TA);
    r[TA]     = (uint8_t)h->hue;
    r[TA + 1] = (uint8_t)(min(1.0f, h->kickEnv) * 255.0f);
    memset(acc, 0, TA);
  }
  const float phase = constrain((float)(strip.now - h->lastPush) / interval, 0.0f, 1.0f);

  // ---- render ----
  const int   folds   = 1 + (SEGMENT.custom2 * 7) / 255;
  const bool  inward  = SEGMENT.check1;
  const float zoom    = 1.0f + (SEGMENT.check2 ? c.kickZoom * h->kickEnv : 0.0f);
  const float spanP   = c.paletteSpan * 255.0f;
  const float flash   = 1.0f + c.snareFlash * h->snareEnv;
  const float bassGlow = (s ? s->bandLevel[KICK] : 0.0f) * c.centerGlow;
  const float maxAge  = rn - 2;
  const uint32_t hatThr = (uint32_t)(min(1.0f, h->hatEnv * c.hatSparkle) * 0.06f * 65535.0f);

  for (int y = 0; y < H; y++) {
    const float dy = y - cy;
    for (int x = 0; x < W; x++) {
      const float dx = x - cx;
      const float rr = sqrtf(dx * dx + dy * dy) / zoom;
      float age = (inward ? (rMax - rr) : rr) / c.ringSpacing - phase;
      if (age < 0.0f) age = 0.0f;
      float r = 0, g = 0, b = 0;
      if (age < maxAge) {
        const int ai = (int)age; const float t = age - ai;
        const uint8_t* r0 = rings + (size_t)((h->head - ai + rn) % rn) * ringSz;
        const uint8_t* r1 = rings + (size_t)((h->head - ai - 1 + 2 * rn) % rn) * ringSz;
        float th = fastAtan2(dy, dx) * 0.159154943f + h->rot;          // giri
        float u = th * folds; u -= floorf(u);
        const float v = u < 0.5f ? 2.0f * u : 2.0f - 2.0f * u;        // ripiegato a specchio
        const float fi = v * (TA - 1);
        const int i0 = (int)fi; const int i1 = min(i0 + 1, TA - 1); const float ft = fi - i0;
        const float a0 = r0[i0] * (1 - ft) + r0[i1] * ft;
        const float a1 = r1[i0] * (1 - ft) + r1[i1] * ft;
        const float val = (a0 * (1 - t) + a1 * t) * (1.0f / 255.0f);
        const float fade = 1.0f - c.ageFade * (age / maxAge);
        const float lv = (c.floorGlow + (1.0f - c.floorGlow) * fastPow(val, c.gamma)) * fade * flash;
        const uint32_t pc = SEGMENT.color_from_palette((uint8_t)(r0[TA] + v * spanP), false, false, 0);
        r = R(pc) * lv; g = G(pc) * lv; b = B(pc) * lv;
        const float wh = c.whiteHot * val * val * val * val + (r0[TA + 1] / 255.0f) * c.shockStrength * 0.5f * val;
        if (wh > 0) { const float k = min(1.0f, wh); r += (255 - min(r, 255.0f)) * k; g += (255 - min(g, 255.0f)) * k; b += (255 - min(b, 255.0f)) * k; }
      }
      if (bassGlow > 0.0f) {
        const float gl = bassGlow * max(0.0f, 1.0f - rr / (rMax * 0.25f));
        if (gl > 0) { const uint32_t gc = SEGMENT.color_from_palette((uint8_t)h->hue, false, false, 0); r += R(gc) * gl; g += G(gc) * gl; b += B(gc) * gl; }
      }
      if (hatThr) {
        uint32_t hsh = (uint32_t)(x * 73856093u) ^ (uint32_t)(y * 19349663u) ^ h->hatSeed;
        hsh ^= hsh >> 13; hsh *= 0x5bd1e995u; hsh ^= hsh >> 15;
        if ((hsh & 0xFFFF) < hatThr) { r = 255; g = 255; b = 255; }
      }
      SEGMENT.setPixelColorXY(x, y, RGBW32((uint8_t)min(r, 255.0f), (uint8_t)min(g, 255.0f), (uint8_t)min(b, 255.0f), 0));
    }
  }
}
static const char _data_FX_MODE_SPECTRAL_TUNNEL[] PROGMEM =
  "Spectral Tunnel@Ring speed,Dynamic range,Spin,Symmetry,Gain,Inward,Kick zoom,Beat FX;;!;2f;sx=170,ix=140,c1=150,c2=110,c3=18,o1=0,o2=1,o3=1,pal=45";

// ============================================================================
//  Effetto 5: Spectrogram Strip (adattamento 1D di "Spectrogram 2D")
//
//  Una colonna dello spettrogramma 2D distesa lungo la striscia: ogni LED è una banda di
//  frequenza (calcolata da tutti i bin FFT), colorata con la stessa mappa di calore.
//  Il tempo, che in 2D era l'asse X, qui diventa persistenza: "Scroll speed" decide quanto a
//  lungo resta la traccia di ogni banda. Con "Peak hold" resta un segno del picco recente.
// ============================================================================
struct StripHdr { uint16_t len, n; uint8_t mirror, pad[3]; uint32_t lastFrame, lastMs; };

static void mode_spectrogram_strip(void) {
  const int L = SEGLEN;
  if (L < 2) { fallbackStatic(); return; }
  const bool mirror = SEGMENT.check2;
  const int n = mirror ? (L + 1) / 2 : L;
  const size_t hdr = sizeof(StripHdr);
  const size_t need = hdr + (size_t)n * 3;
  if (!SEGENV.allocateData(need)) { fallbackStatic(); return; }
  StripHdr* h  = reinterpret_cast<StripHdr*>(SEGENV.data);
  uint8_t* lvl  = SEGENV.data + hdr;    // livello attuale (salita istantanea, discesa con persistenza)
  uint8_t* peak = lvl + n;              // picco recente (discesa 4 volte più lenta)
  uint8_t* tmp  = peak + n;             // valori del frame corrente
  if (SEGENV.call == 0 || h->len != L || h->mirror != mirror) {
    memset(SEGENV.data, 0, need);
    h->len = L; h->n = n; h->mirror = mirror;
    h->lastMs = strip.now;
  }
  const uint32_t dt = min<uint32_t>(strip.now - h->lastMs, 200);
  h->lastMs = strip.now;

  SpectralFX* s = g_sfx;
  const SpecParams p = readSpecParams(s ? s->binHz : 22050.0f / 512.0f);
  const float tau = 30.0f + (255 - SEGMENT.speed) * 4.0f;          // 30..1050 ms di persistenza
  const uint8_t kL = (uint8_t)(expf(-(float)dt / tau) * 255.0f);
  const uint8_t kP = (uint8_t)(expf(-(float)dt / (tau * 4.0f)) * 255.0f);
  for (int j = 0; j < n; j++) { lvl[j] = scale8(lvl[j], kL); peak[j] = scale8(peak[j], kP); }

  if (s && s->haveData && s->frames != h->lastFrame) {
    h->lastFrame = s->frames;
    memset(tmp, 0, n);
    computeRowsMax(*s, p, tmp, n);
    for (int j = 0; j < n; j++) {
      if (tmp[j] > lvl[j])  lvl[j]  = tmp[j];
      if (tmp[j] > peak[j]) peak[j] = tmp[j];
    }
  }

  const bool hold = SEGMENT.check3;
  for (int j = 0; j < n; j++) {
    uint32_t c = paletteColor(lvl[j], lvl[j]);
    if (hold && peak[j] > lvl[j] + 24) {        // segno tenue del picco, sopra la traccia
      const uint8_t w = (uint8_t)((peak[j] - lvl[j]) * 0.35f);
      c = RGBW32(max<int>(R(c), w), max<int>(G(c), w), max<int>(B(c), w), 0);
    }
    if (mirror) {
      if (L & 1) { const int ctr = (L - 1) / 2; SEGMENT.setPixelColor(ctr - j, c); SEGMENT.setPixelColor(ctr + j, c); }
      else       { SEGMENT.setPixelColor(L / 2 - 1 - j, c); SEGMENT.setPixelColor(L / 2 + j, c); }
    } else {
      SEGMENT.setPixelColor(j, c);
    }
  }
}
static const char _data_FX_MODE_SPECTROGRAM_STRIP[] PROGMEM =
  "Spectrogram Strip@Persistence,Dynamic range,Low cut,High cut,Gain,Linear freq,Mirror,Peak hold;;!;1f;sx=150,ix=128,c1=40,c2=255,c3=16,o2=1,o3=1,pal=11";

// ============================================================================
//  Effetto 6: Spectral Tunnel 1D (adattamento 1D di "Spectral Tunnel")
//
//  In 2D il raggio era il tempo e l'angolo la frequenza. Su una striscia resta il raggio:
//  da ogni "sorgente" partono anelli verso l'esterno (o verso l'interno), uno per frame.
//  La frequenza, che non ha più un asse, diventa il colore dell'anello: la media della
//  palette pesata sull'intero spettro, quindi un anello di bassi e uno di acuti hanno
//  colori diversi; la luminosità è l'energia. "Symmetry" diventa il numero di sorgenti
//  lungo la striscia (1..8), "Spin" fa ruotare la palette nel tempo.
// ============================================================================
struct Ring1D { uint8_t r, g, b, e, flash; };
struct Tunnel1DHdr {
  uint16_t len, rn, head, emitters;
  uint32_t lastPush, lastMs, lastFrame;
  uint32_t seen[NBANDS];
  float    rot, hue, kickEnv, snareEnv, hatEnv;
  uint32_t hatSeed;
};

static void mode_spectral_tunnel1D(void) {
  const int L = SEGLEN;
  if (L < 2) { fallbackStatic(); return; }
  const AuroraCfg& c = auroraCfg();
  const int emitters = 1 + (SEGMENT.custom2 * 7) / 255;
  const float regionLen = (float)L / emitters;
  const float rMax = regionLen * 0.5f + 0.5f;
  const int rn = (int)ceilf(rMax / c.ringSpacing) + 3;
  const size_t hdr = sizeof(Tunnel1DHdr);
  const size_t need = hdr + TA + (size_t)rn * sizeof(Ring1D);
  if (!SEGENV.allocateData(need)) { fallbackStatic(); return; }
  Tunnel1DHdr* h = reinterpret_cast<Tunnel1DHdr*>(SEGENV.data);
  uint8_t* acc  = SEGENV.data + hdr;
  Ring1D* rings = reinterpret_cast<Ring1D*>(acc + TA);

  SpectralFX* s = g_sfx;
  if (SEGENV.call == 0 || h->len != L || h->rn != rn || h->emitters != emitters) {
    memset(SEGENV.data, 0, need);
    h->len = L; h->rn = rn; h->emitters = emitters;
    h->lastPush = h->lastMs = strip.now;
    if (s) for (int b = 0; b < NBANDS; b++) h->seen[b] = s->onsetCount[b];
  }
  const float dt = (float)min<uint32_t>(max<uint32_t>(strip.now - h->lastMs, 1), 100), dts = dt * 0.001f;
  h->lastMs = strip.now;
  const bool beatFx = SEGMENT.check3;

  // ---- onset ----
  float trig[NBANDS] = {0, 0, 0};
  if (s && beatFx) for (int b = 0; b < NBANDS; b++)
    if (s->onsetCount[b] != h->seen[b]) { trig[b] = s->onsetStrength[b]; h->seen[b] = s->onsetCount[b]; }
  h->kickEnv  = max(h->kickEnv  * expf(-dt / 160.0f), trig[KICK]);
  h->snareEnv = max(h->snareEnv * expf(-dt / 200.0f), trig[SNARE]);
  h->hatEnv   = max(h->hatEnv   * expf(-dt / 90.0f),  trig[HAT]);
  if (trig[HAT] > 0) h->hatSeed = ((uint32_t)hw_random16() << 16) | hw_random16();
  h->hue += c.hueDrift * dts + c.snareHueJump * trig[SNARE];
  const float spin = (SEGMENT.custom1 - 128) / 128.0f * 0.5f;           // giri di palette/s
  h->rot += spin * dts + c.kickSpin * trig[KICK] * (spin < 0 ? -1.0f : 1.0f);
  h->rot -= floorf(h->rot);
  h->hue = fmodf(h->hue, 256.0f); if (h->hue < 0) h->hue += 256.0f;

  // ---- spettro accumulato (stesse bande del Tunnel 2D) ----
  const float range = 18.0f + SEGMENT.intensity * (60.0f / 255.0f);
  const float gain  = (SEGMENT.custom3 - 16) * 1.5f;
  if (s && s->haveData && s->frames != h->lastFrame) {
    h->lastFrame = s->frames;
    const float nyq = s->binHz * (NB - 2);
    const float fLo = min(c.tunLowHz, nyq * 0.5f), fHi = constrain(c.tunHighHz, fLo * 2.0f, nyq);
    const float lLo = log2f(fLo), lSp = log2f(fHi) - lLo;
    for (int i = 0; i < TA; i++) {
      const float p0 = (float)i / TA, p1 = (float)(i + 1) / TA;
      const float w0 = c.freqWarp == 1.0f ? p0 : powf(p0, c.freqWarp), w1 = c.freqWarp == 1.0f ? p1 : powf(p1, c.freqWarp);
      const uint8_t v = (uint8_t)(bandValue(*s, lLo + w0 * lSp, lLo + w1 * lSp, c.tiltDbOct, s->peakDb, range, gain) * 255.0f);
      if (v > acc[i]) acc[i] = v;
    }
  }

  // ---- nuovo anello: colore = palette pesata sullo spettro, luminosità = energia ----
  const uint32_t interval = 15 + ((255 - SEGMENT.speed) * 200) / 255;
  if (strip.now - h->lastPush >= interval) {
    h->lastPush = strip.now;
    h->head = (h->head + 1) % rn;
    float wr = 0, wg = 0, wb = 0, ws = 0, sq = 0, mx = 0;
    const float base = h->hue + h->rot * 256.0f, step = c.paletteSpan * 255.0f / TA;
    for (int i = 0; i < TA; i++) {
      const float v = acc[i] / 255.0f;
      const float w = fastPow(v, c.gamma);
      sq += v * v; if (v > mx) mx = v;
      if (w < 0.002f) continue;
      const uint32_t pc = SEGMENT.color_from_palette((uint8_t)(base + i * step), false, false, 0);
      wr += R(pc) * w; wg += G(pc) * w; wb += B(pc) * w; ws += w;
    }
    Ring1D& r = rings[h->head];
    if (ws > 0.0f) {
      // normalizza la tinta al canale più alto: la luminosità la decide solo l'energia
      float rr = wr / ws, gg = wg / ws, bb = wb / ws;
      const float m = max(rr, max(gg, bb));
      if (m > 1.0f) { rr *= 255.0f / m; gg *= 255.0f / m; bb *= 255.0f / m; }
      r.r = (uint8_t)rr; r.g = (uint8_t)gg; r.b = (uint8_t)bb;
    } else { r.r = r.g = r.b = 0; }
    const float e = 0.5f * sqrtf(sq / TA) * 1.6f + 0.5f * mx;
    r.e = (uint8_t)(clamp01(fastPow(clamp01(e), c.gamma * 0.75f)) * 255.0f);
    r.flash = (uint8_t)(min(1.0f, h->kickEnv) * 255.0f);
    memset(acc, 0, TA);
  }
  const float phase = constrain((float)(strip.now - h->lastPush) / interval, 0.0f, 1.0f);

  // ---- render ----
  const bool  inward   = SEGMENT.check1;
  const float zoom     = 1.0f + (SEGMENT.check2 ? c.kickZoom * h->kickEnv : 0.0f);
  const float flash    = 1.0f + c.snareFlash * h->snareEnv;
  const float bassGlow = (s ? s->bandLevel[KICK] : 0.0f) * c.centerGlow;
  const float maxAge   = rn - 2;
  const uint32_t glowC = SEGMENT.color_from_palette((uint8_t)(h->hue + h->rot * 256.0f), false, false, 0);
  const uint32_t hatThr = (uint32_t)(min(1.0f, h->hatEnv * c.hatSparkle) * 0.08f * 65535.0f);

  for (int i = 0; i < L; i++) {
    const int e = min(emitters - 1, (int)(i / regionLen));
    const float ctr = e * regionLen + regionLen * 0.5f - 0.5f;
    const float rr = fabsf(i - ctr) / zoom;
    float age = (inward ? (rMax - rr) : rr) / c.ringSpacing - phase;
    if (age < 0.0f) age = 0.0f;
    float r = 0, g = 0, b = 0;
    if (age < maxAge) {
      const int ai = (int)age; const float t = age - ai;
      const Ring1D& a0 = rings[(h->head - ai + rn) % rn];
      const Ring1D& a1 = rings[(h->head - ai - 1 + 2 * rn) % rn];
      const float fade = 1.0f - c.ageFade * (age / maxAge);
      const float e0 = a0.e / 255.0f, e1 = a1.e / 255.0f;
      const float lv0 = (c.floorGlow + (1.0f - c.floorGlow) * e0) * fade * flash;
      const float lv1 = (c.floorGlow + (1.0f - c.floorGlow) * e1) * fade * flash;
      r = a0.r * lv0 * (1 - t) + a1.r * lv1 * t;
      g = a0.g * lv0 * (1 - t) + a1.g * lv1 * t;
      b = a0.b * lv0 * (1 - t) + a1.b * lv1 * t;
      const float ev = e0 * (1 - t) + e1 * t;
      const float fl = (a0.flash * (1 - t) + a1.flash * t) / 255.0f;
      const float wh = c.whiteHot * ev * ev * ev * ev + fl * c.shockStrength * 0.5f * ev;
      if (wh > 0) { const float k = min(1.0f, wh); r += (255 - min(r, 255.0f)) * k; g += (255 - min(g, 255.0f)) * k; b += (255 - min(b, 255.0f)) * k; }
    }
    if (bassGlow > 0.0f) {
      const float gl = bassGlow * max(0.0f, 1.0f - rr / (rMax * 0.25f));
      if (gl > 0) { r += R(glowC) * gl; g += G(glowC) * gl; b += B(glowC) * gl; }
    }
    if (hatThr) {
      uint32_t hsh = (uint32_t)(i * 73856093u) ^ h->hatSeed;
      hsh ^= hsh >> 13; hsh *= 0x5bd1e995u; hsh ^= hsh >> 15;
      if ((hsh & 0xFFFF) < hatThr) { r = 255; g = 255; b = 255; }
    }
    SEGMENT.setPixelColor(i, RGBW32((uint8_t)min(r, 255.0f), (uint8_t)min(g, 255.0f), (uint8_t)min(b, 255.0f), 0));
  }
}
static const char _data_FX_MODE_SPECTRAL_TUNNEL1D[] PROGMEM =
  "Spectral Tunnel 1D@Ring speed,Dynamic range,Spin,Sources,Gain,Inward,Kick zoom,Beat FX;;!;1f;sx=170,ix=140,c1=150,c2=0,c3=18,o1=0,o2=1,o3=1,pal=45";

// ============================================================================
//  Effetto 7: Spectral Bars (1D)
//
//  La striscia è divisa in N segmenti uguali, uno per banda di frequenza (spaziatura
//  logaritmica o lineare, calcolata da tutti i bin FFT). In ogni segmento il volume della
//  banda è una barra che si allarga dal centro del segmento verso i bordi, colorata dalla
//  palette: per frequenza (ogni banda il suo colore) oppure per volume (stile VU: più la barra
//  è larga, più arriva ai colori alti della palette). Con "Peak hold" resta il segno del picco.
//  Un AGC per banda opzionale fa vedere anche gli acuti, che hanno molta meno energia.
// ============================================================================
constexpr int BARS_MAX = 64;
struct BarState { float lvl, peak, agcDb; uint16_t holdMs; uint16_t pad; };
struct BarsHdr { uint16_t len, nb; uint32_t lastMs, lastFrame; float hue; };

// energia della banda f0..f1 in dB (potenza media dei bin, con compensazione di pendenza).
// La potenza media rappresenta il "volume" della banda meglio del massimo, che sulle bande
// larghe degli acuti verrebbe gonfiato dal rumore.
static inline float bandDbHz(const SpectralFX& s, float f0, float f1, float tilt) {
  const float k0 = f0 / s.binHz, k1 = f1 / s.binHz;
  float d;
  if (k1 - k0 < 1.0f) d = dbAt(s, 0.5f * (k0 + k1));
  else {
    int a = max(1, (int)k0), b = min(NB - 2, (int)ceilf(k1) - 1);
    if (b < a) b = a;
    float p = 0.0f;
    for (int k = a; k <= b; k++) p += exp2f(s.db[k] * 0.33219281f);   // 10^(dB/10)
    d = 10.0f * log10f(p / (b - a + 1));
  }
  return d + tilt * (log2f(sqrtf(f0 * f1)) - 9.9658f);   // 0 dB a 1 kHz
}

static void mode_spectral_bars(void) {
  const int L = SEGLEN;
  if (L < 1) { fallbackStatic(); return; }
  const int nb = constrain(1 + (SEGMENT.custom1 * (BARS_MAX - 1)) / 255, 1, min(BARS_MAX, L));
  const size_t hdr = sizeof(BarsHdr);
  const size_t need = hdr + sizeof(BarState) * BARS_MAX;
  if (!SEGENV.allocateData(need)) { fallbackStatic(); return; }
  BarsHdr*  h  = reinterpret_cast<BarsHdr*>(SEGENV.data);
  BarState* st = reinterpret_cast<BarState*>(SEGENV.data + hdr);

  SpectralFX* s = g_sfx;
  static const BarsCfg defCfg;
  const BarsCfg& c = s ? s->bars : defCfg;
  if (SEGENV.call == 0 || h->len != L || h->nb != nb) {
    memset(SEGENV.data, 0, need);
    h->len = L; h->nb = nb;
    h->lastMs = strip.now;
  }
  const float dt = (float)min<uint32_t>(max<uint32_t>(strip.now - h->lastMs, 1), 200);
  h->lastMs = strip.now;
  h->hue = fmodf(h->hue + c.hueShift * dt * 0.001f + 256.0f, 256.0f);

  // ---- parametri ----
  const float nyq     = (s ? s->binHz : 43.07f) * (NB - 2);
  const float range   = 18.0f + SEGMENT.intensity * (60.0f / 255.0f);          // dinamica 18..78 dB
  const float fLo     = 20.0f * powf(2.0f, SEGMENT.custom3 * (6.0f / 31.0f));  // 20..1280 Hz
  float       fHi     = 1000.0f * powf(nyq / 1000.0f, SEGMENT.custom2 / 255.0f);
  if (fHi > nyq) fHi = nyq;
  if (fHi < fLo * 2.0f) fHi = fLo * 2.0f;
  const bool  linear  = SEGMENT.check1;
  const bool  byLoud  = SEGMENT.check2;
  const bool  peaks   = SEGMENT.check3;
  const float relMs   = 40.0f + (255 - SEGMENT.speed) * 3.8f;                   // 40..1000 ms
  const float aAtt    = 1.0f - expf(-dt / c.attackMs);
  const float aRel    = 1.0f - expf(-dt / relMs);
  const float agcFall = c.agcDecayDbS * dt * 0.001f;

  // ---- livelli per banda ----
  const bool newFrame = s && s->haveData && s->frames != h->lastFrame;
  if (newFrame) h->lastFrame = s->frames;
  // spaziatura logaritmica con larghezza minima di un bin FFT: sotto i ~300 Hz le bande log
  // sarebbero più strette della risoluzione (43 Hz) e leggerebbero gli stessi dati. Ogni banda
  // è larga almeno un bin, le restanti si ridistribuiscono in log sul resto della gamma.
  const float bw = s ? s->binHz : 43.07f;
  float f0 = fLo;
  for (int k = 0; k < nb; k++) {
    float f1;
    if (linear) f1 = fLo + (fHi - fLo) * (k + 1) / nb;
    else {
      f1 = f0 * powf(fHi / f0, 1.0f / (nb - k));
      if (f1 - f0 < bw && k < nb - 1) f1 = min(fHi, f0 + bw);
    }
    BarState& b = st[k];
    float target = 0.0f;
    if (s && s->haveData) {
      const float d = bandDbHz(*s, f0, f1, c.tiltDbOct) + c.gainDb;
      // AGC per banda: ogni banda insegue il proprio picco, ma il guadagno è limitato a agcMaxDb
      // sotto il picco globale, così le bande con solo rumore non si riempiono
      if (newFrame) b.agcDb = max(d, max(b.agcDb - agcFall, s->peakDb - c.agcMaxDb));
      const float top = s->peakDb + c.bandAgc * (min(b.agcDb, s->peakDb) - s->peakDb);
      target = normDb(d, top, range, 0.0f);
    }
    b.lvl += (target > b.lvl ? aAtt : aRel) * (target - b.lvl);
    if (b.lvl >= b.peak) { b.peak = b.lvl; b.holdMs = (uint16_t)c.peakHoldMs; }
    else if (b.holdMs > dt) b.holdMs -= (uint16_t)dt;
    else { b.holdMs = 0; b.peak = max(b.lvl, b.peak - c.peakFall * dt * 0.001f); }
    f0 = f1;
  }

  // ---- disegno ----
  for (int k = 0; k < nb; k++) {
    const int ps = (k * L) / nb, pe = ((k + 1) * L) / nb;          // [ps, pe)
    const float segLen = (float)(pe - ps);
    const float gap = min(c.gapPx, max(0.0f, segLen - 1.0f));
    const float half = (segLen - gap) * 0.5f;
    const float ctr = ps + (segLen - 1.0f) * 0.5f;
    const BarState& b = st[k];
    const float w  = fastPow(b.lvl, c.widthCurve) * half;
    const float pw = fastPow(b.peak, c.widthCurve) * half;
    const uint8_t freqIdx = (uint8_t)(h->hue + (nb > 1 ? (k * 255) / (nb - 1) : 0));
    const uint32_t bandCol = SEGMENT.color_from_palette(freqIdx, false, false, 0);
    for (int i = ps; i < pe; i++) {
      const float d = fabsf(i - ctr);                                 // distanza dal centro
      float r = 0, g = 0, bb = 0;
      if (d < half + 0.5f) {
        const float rel = half > 0.0f ? min(1.0f, d / half) : 0.0f;
        // copertura esatta del pixel [d-0.5, d+0.5] da parte della barra [-w, w] (antialiasing):
        // a volume zero anche il pixel centrale è spento
        const float cov = constrain(min(w, d + 0.5f) - max(-w, d - 0.5f), 0.0f, 1.0f);
        const float lum = max(c.bgGlow, cov * (1.0f - c.edgeDim * rel));
        if (lum > 0.0f) {
          const uint32_t pc = byLoud ? SEGMENT.color_from_palette((uint8_t)(h->hue + rel * 255.0f), false, false, 0) : bandCol;
          r = R(pc) * lum; g = G(pc) * lum; bb = B(pc) * lum;
        }
        if (peaks && pw > 0.75f && pw > w + 0.5f) {                   // segno del picco ai due lati
          const float pk = max(0.0f, 1.0f - fabsf(d - pw));
          if (pk > 0.0f) {
            const uint32_t pc = byLoud ? SEGMENT.color_from_palette((uint8_t)(h->hue + 255), false, false, 0)
                                       : color_blend(bandCol, WHITE, 140);
            r = max(r, R(pc) * pk); g = max(g, G(pc) * pk); bb = max(bb, B(pc) * pk);
          }
        }
      }
      SEGMENT.setPixelColor(i, RGBW32((uint8_t)min(r, 255.0f), (uint8_t)min(g, 255.0f), (uint8_t)min(bb, 255.0f), 0));
    }
  }
}
static const char _data_FX_MODE_SPECTRAL_BARS[] PROGMEM =
  "Spectral Bars@Release,Dynamic range,Bands,High cut,Low cut,Linear freq,Color by volume,Peak hold;;!;1f;sx=200,ix=100,c1=56,c2=245,c3=6,o3=1,pal=11";

void SpectralFX::registerEffects() {
  strip.addEffect(255, &mode_spectrogram1D,   _data_FX_MODE_SPECTROGRAM1D);
  strip.addEffect(255, &mode_spectrogram2D,   _data_FX_MODE_SPECTROGRAM2D);
  strip.addEffect(255, &mode_multiband_onset, _data_FX_MODE_MULTIBAND_ONSET);
  strip.addEffect(255, &mode_spectral_aurora, _data_FX_MODE_SPECTRAL_AURORA);
  strip.addEffect(255, &mode_spectral_tunnel, _data_FX_MODE_SPECTRAL_TUNNEL);
  strip.addEffect(255, &mode_spectrogram_strip, _data_FX_MODE_SPECTROGRAM_STRIP);
  strip.addEffect(255, &mode_spectral_tunnel1D, _data_FX_MODE_SPECTRAL_TUNNEL1D);
  strip.addEffect(255, &mode_spectral_bars,     _data_FX_MODE_SPECTRAL_BARS);
}

} // namespace sfx

static sfx::SpectralFX spectral_fx;
REGISTER_USERMOD(spectral_fx);
