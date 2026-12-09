// Map3D: effetti WLED che usano le coordinate 3D reali dei LED (da LED Mapper 3D).
//
// Legge /map3d.bin, creato e caricato dall'app LED Mapper 3D (sezione "Esporta per WLED"):
//   'M3D1' | u16 nPhys | u16 W | u16 H | nPhys × (x, y, z, flag) | W×H × u16 (indice fisico, 0xFFFF = vuota)
//   opzionale: 'BRN1' | nPhys × ramo (0 = nessuno, 255 = collegamento) | nPhys × posizione nel ramo (0 = base, 255 = punta)
// Coordinate 0..255 in un cubo che conserva le proporzioni; y = verso l'alto.
// flag: bit0 = LED valido, bit1 = interpolato, bit2 = collegamento tra rami (sempre spento negli effetti 3D).
//
// Funziona su segmenti 1D (indice fisico = inizio segmento + i) e 2D (casella della ledmap.json).
// Compatibile con WLED 0.15 (effetti uint16_t) e con il ramo main (effetti void, REGISTER_USERMOD).

#include "wled.h"

// ---------------------------------------------------------------- mappa
namespace {

struct Map3D {
  uint16_t n = 0, w = 0, h = 0;
  uint8_t *xyz = nullptr;     // n × 4
  uint16_t *cells = nullptr;  // w × h
  uint8_t *branch = nullptr;  // n: 0 nessuno, 1..254 ramo, 255 collegamento
  uint8_t *tpos = nullptr;    // n: 0 base del ramo .. 255 punta
  uint8_t nBranches = 0;
  bool loaded = false;

  void clear() {
    free(xyz); free(cells); free(branch); free(tpos); xyz = nullptr; cells = nullptr; branch = nullptr; tpos = nullptr; nBranches = 0;
    n = w = h = 0; loaded = false;
  }

  bool load() {
    clear();
    File f = WLED_FS.open("/map3d.bin", "r");
    if (!f) return false;
    uint8_t hd[10];
    if (f.read(hd, 10) != 10 || hd[0] != 'M' || hd[1] != '3' || hd[2] != 'D' || hd[3] != '1') { f.close(); return false; }
    n = hd[4] | (hd[5] << 8); w = hd[6] | (hd[7] << 8); h = hd[8] | (hd[9] << 8);
    if (!n || n > 4096 || (uint32_t)w * h > 16384) { f.close(); n = w = h = 0; return false; }
    xyz = (uint8_t *)malloc((size_t)n * 4);
    if (!xyz || f.read(xyz, (size_t)n * 4) != (size_t)n * 4) { f.close(); clear(); return false; }
    if (w && h) {
      cells = (uint16_t *)malloc((size_t)w * h * 2);
      if (!cells || f.read((uint8_t *)cells, (size_t)w * h * 2) != (size_t)w * h * 2) { free(cells); cells = nullptr; w = h = 0; }
      // il file è little-endian come l'ESP32: nessuna conversione necessaria
    }
    uint8_t tag[4];
    if (f.read(tag, 4) == 4 && tag[0] == 'B' && tag[1] == 'R' && tag[2] == 'N' && tag[3] == '1') {
      branch = (uint8_t *)malloc(n); tpos = (uint8_t *)malloc(n);
      if (!branch || !tpos || f.read(branch, n) != n || f.read(tpos, n) != n) { free(branch); free(tpos); branch = tpos = nullptr; }
      else for (unsigned i = 0; i < n; i++) if (branch[i] != 255 && branch[i] > nBranches) nBranches = branch[i];
    }
    f.close();
    loaded = true;
    return true;
  }

  inline const uint8_t *at(uint16_t phys) const {
    if (!loaded || phys >= n) return nullptr;
    const uint8_t *p = xyz + (size_t)phys * 4;
    return (p[3] & 1) ? p : nullptr;
  }
  inline bool connector(uint16_t phys) const { return loaded && phys < n && (xyz[(size_t)phys * 4 + 3] & 4); }
};

Map3D m3d;

// ---------------------------------------------------------------- utilità
inline uint32_t dim(uint32_t c, uint8_t b) {
  return RGBW32((R(c) * b) >> 8, (G(c) * b) >> 8, (B(c) * b) >> 8, (W(c) * b) >> 8);
}
// funzioni proprie: nel ramo main di WLED le funzioni matematiche di FastLED non ci sono più
inline uint8_t s8(uint8_t x) { return (uint8_t)(127.5f + 127.5f * sinf(x * (TWO_PI / 256.0f))); }
inline uint8_t qadd(uint8_t a, uint8_t b) { const int v = a + b; return v > 255 ? 255 : v; }
inline uint8_t sc8(uint8_t a, uint8_t b) { return (uint16_t(a) * b) >> 8; }
inline uint32_t pal(uint8_t i, uint8_t b = 255) {
  return dim(SEGMENT.color_from_palette(i, false, true, 0), b);
}

// Chiama fn(fisico, p) per ogni LED mappato del segmento (p = x, y, z, flag) e scrive il colore restituito.
// I LED segnati come collegamento restano spenti.
template <typename F>
void renderPhys(F &&fn) {
  if (!m3d.loaded) { SEGMENT.fill(SEGCOLOR(0)); return; }
  if (SEGMENT.is2D() && m3d.cells) {
    const int Wd = SEGMENT.virtualWidth(), Hd = SEGMENT.virtualHeight();
    const int sx = SEGMENT.start, sy = SEGMENT.startY;
    for (int y = 0; y < Hd; y++) for (int x = 0; x < Wd; x++) {
      uint32_t c = BLACK;
      const int cx = sx + x, cy = sy + y;
      if (cx < m3d.w && cy < m3d.h) {
        const uint16_t ph = m3d.cells[cy * m3d.w + cx];
        const uint8_t *p = m3d.at(ph);
        if (p && !(p[3] & 4)) c = fn(ph, p);
      }
      SEGMENT.setPixelColorXY(x, y, c);
    }
  } else {
    const int L = SEGMENT.virtualLength();
    for (int i = 0; i < L; i++) {
      const uint16_t ph = SEGMENT.start + i;
      const uint8_t *p = m3d.at(ph);
      SEGMENT.setPixelColor(i, p && !(p[3] & 4) ? fn(ph, p) : BLACK);
    }
  }
}

// versione per gli effetti che usano solo le coordinate
template <typename F>
void render3D(F &&fn) { renderPhys([&](uint16_t, const uint8_t *p) { return fn(p[0], p[1], p[2]); }); }

um_data_t *audioData() {
  um_data_t *um = nullptr;
  if (!UsermodManager::getUMData(&um, USERMOD_ID_AUDIOREACTIVE)) um = simulateSound(SEGMENT.soundSim);
  return um;
}

// ---------------------------------------------------------------- effetti
// Piano che attraversa l'oggetto. Direzione: c1 = rotazione orizzontale, c2 = inclinazione.
uint16_t fx_plane() {
  const float yaw = SEGMENT.custom1 * (TWO_PI / 256.0f), pitch = (SEGMENT.custom2 - 128) * (PI / 256.0f);
  const float nx = cosf(pitch) * cosf(yaw), ny = sinf(pitch), nz = cosf(pitch) * sinf(yaw);
  const float span = 230.0f, thick = 6.0f + SEGMENT.intensity / 4.0f;
  const uint32_t period = 600 + (255 - SEGMENT.speed) * 24;  // ms per passaggio
  float t = (float)(strip.now % period) / period;             // 0..1
  if (SEGMENT.check1) t = t < 0.5f ? t * 2 : 2 - t * 2;         // rimbalzo
  const float pos = -span + 2 * span * t;
  const uint8_t hue = (strip.now / 40) & 0xFF;
  render3D([&](uint8_t x, uint8_t y, uint8_t z) -> uint32_t {
    const float d = (x - 127.5f) * nx + (y - 127.5f) * ny + (z - 127.5f) * nz;
    const float e = fabsf(d - pos);
    if (e >= thick) return SEGMENT.check2 ? pal(hue + (int)d, 24) : BLACK;
    return pal(hue + (int)d / 2, 255 - (uint8_t)(255.0f * e / thick));
  });
  return FRAMETIME;
}
const char _data_FX_3D_PLANE[] PROGMEM = "3D Piano@!,Spessore,Direzione,Inclinazione,,Rimbalzo,Sfondo;;!;12;sx=128,ix=64,c1=64,c2=255,pal=11";

// Onde sferiche che partono da un punto: c1/c2/c3 = posizione del centro, o1 = centro che vaga.
uint16_t fx_spheres() {
  float cx = SEGMENT.custom1, cy = SEGMENT.custom2, cz = SEGMENT.custom3 * 8.2f;
  if (SEGMENT.check1) {
    const uint16_t t = strip.now / 8;
    cx = inoise8(t, 0, 0); cy = inoise8(0, t, 1000); cz = inoise8(2000, 0, t);
  }
  const float freq = 0.6f + SEGMENT.intensity / 64.0f;               // onde per "metro" di cubo
  const uint8_t ph = (strip.now * (SEGMENT.speed + 8) / 128) & 0xFF;  // fase (si avvolge, niente overflow)
  render3D([&](uint8_t x, uint8_t y, uint8_t z) -> uint32_t {
    const float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy) + (z - cz) * (z - cz));
    const uint8_t w = (uint8_t)((int)(d * freq) - ph);
    return pal(w + (uint8_t)(int)(d / 2), s8(w));
  });
  return FRAMETIME;
}
const char _data_FX_3D_SPHERES[] PROGMEM = "3D Onde sferiche@!,Frequenza,Centro X,Centro Y,Centro Z,Centro mobile;;!;12;sx=96,ix=64,c1=128,c2=128,c3=16,o1=1,pal=6";

// Rumore di Perlin 3D: nuvole di colore che attraversano lo spazio.
uint16_t fx_noise() {
  const uint16_t scale = 2 + SEGMENT.intensity / 6;  // "zoom"
  const uint32_t t = strip.now * (SEGMENT.speed + 1) / 64;
  const uint16_t drift = t / 4;
  render3D([&](uint8_t x, uint8_t y, uint8_t z) -> uint32_t {
    const uint8_t v = inoise8(x * scale + drift, y * scale, z * scale + t);
    const uint8_t b = SEGMENT.check1 ? qadd(sc8(v, v), 16) : 255;
    return pal(v * 2, b);
  });
  return FRAMETIME;
}
const char _data_FX_3D_NOISE[] PROGMEM = "3D Rumore@!,Zoom,,,,Contrasto;;!;12;sx=64,ix=64,pal=35";

// Rotazione attorno all'asse verticale: bracci a spirale (c1 = torsione con l'altezza).
uint16_t fx_spin() {
  const uint8_t arms = 1 + SEGMENT.intensity / 43;  // 1..6
  const int twist = (int)SEGMENT.custom1 - 128;
  const uint8_t t = (strip.now * (SEGMENT.speed + 1) / 2048) & 0xFF;
  render3D([&](uint8_t x, uint8_t y, uint8_t z) -> uint32_t {
    const float a = atan2f(z - 127.5f, x - 127.5f);  // -PI..PI
    const uint8_t idx = (uint8_t)((int)(a * (256.0f / TWO_PI)) * arms + (y * twist) / 64 + t);
    return SEGMENT.check1 ? pal(idx, s8(idx)) : pal(idx);
  });
  return FRAMETIME;
}
const char _data_FX_3D_SPIN[] PROGMEM = "3D Rotazione@!,Bracci,Torsione,,,Solo bracci;;!;12;sx=64,ix=0,c1=160,pal=11";

// Livello audio: il volume riempie dal basso (o dal centro). o2 = spettro distribuito attorno all'asse.
uint16_t fx_audio() {
  um_data_t *um = audioData();
  const float vol = *(float *)um->u_data[0];
  const uint8_t *fft = (uint8_t *)um->u_data[2];
  if (SEGENV.call == 0) SEGENV.aux0 = 0;
  uint16_t lvl = (uint16_t)constrain(vol * (SEGMENT.intensity + 32) / 48.0f, 0.0f, 255.0f);
  const uint16_t fall = 1 + SEGMENT.speed / 32;
  SEGENV.aux0 = lvl > SEGENV.aux0 ? lvl : (SEGENV.aux0 > fall ? SEGENV.aux0 - fall : 0);  // picco con caduta
  const uint16_t peak = SEGENV.aux0;
  const bool center = SEGMENT.check1, spectrum = SEGMENT.check2;
  render3D([&](uint8_t x, uint8_t y, uint8_t z) -> uint32_t {
    uint16_t h;
    if (center) {
      const float d = sqrtf((x - 127.5f) * (x - 127.5f) + (y - 127.5f) * (y - 127.5f) + (z - 127.5f) * (z - 127.5f));
      h = (uint16_t)min(255.0f, d * 1.15f);
    } else h = y;
    uint16_t top = lvl;
    if (spectrum) {
      const float a = atan2f(z - 127.5f, x - 127.5f) + PI;  // 0..2PI
      top = fft[(int)(a * 16.0f / TWO_PI) & 15];
    }
    if (h <= top) return pal(h);
    if (!spectrum && h <= peak && h + 10 > peak) return SEGCOLOR(1) ? SEGCOLOR(1) : pal(h, 160);  // segno del picco
    return BLACK;
  });
  return FRAMETIME;
}
const char _data_FX_3D_AUDIO[] PROGMEM = "3D Livello audio@Caduta picco,Guadagno,,,,Dal centro,Spettro attorno;,Picco;!;12v;sx=64,ix=128,pal=11";

// Rami: la "linfa" sale lungo ogni ramo, dalla base alla punta. Ogni ramo ha il suo colore e una partenza sfasata.
// sx = velocità, ix = lunghezza dell'onda, c1 = sfasamento tra i rami, o1 = crescita (riempie e poi si spegne), o2 = stesso colore per tutti.
uint16_t fx_branches() {
  if (!m3d.branch) {  // mappa senza rami: altezza al posto della posizione nel ramo
    const uint8_t ph = (strip.now * (SEGMENT.speed + 4) / 256) & 0xFF;
    render3D([&](uint8_t, uint8_t y, uint8_t) -> uint32_t { return pal(y, s8((uint8_t)(y - ph))); });
    return FRAMETIME;
  }
  const uint32_t ph = strip.now * (SEGMENT.speed + 4) / 64;  // fase in 1/256 di ciclo
  const uint8_t waves = 1 + SEGMENT.intensity / 64;           // onde contemporanee su un ramo (1..4)
  renderPhys([&](uint16_t i, const uint8_t *) -> uint32_t {
    const uint8_t br = m3d.branch[i], t = m3d.tpos[i];
    if (br == 0) return BLACK;
    const uint8_t off = (uint8_t)(br * SEGMENT.custom1 / 4), col = SEGMENT.check2 ? t / 2 : (uint8_t)(br * 47 + t / 4);
    const uint8_t phase = (uint8_t)((ph >> 2) + off);
    if (SEGMENT.check1) {  // crescita: il ramo si accende dalla base fino alla punta, poi si spegne
      const uint8_t lvl = phase < 160 ? (phase * 255) / 160 : 255, fade = phase < 200 ? 255 : (uint8_t)(255 - (phase - 200) * 255 / 55);
      return t <= lvl ? pal(col, fade) : BLACK;
    }
    return pal(col, s8((uint8_t)(t * waves - phase)));
  });
  return FRAMETIME;
}
const char _data_FX_3D_BRANCHES[] PROGMEM = "3D Rami@!,Onde,Sfasamento rami,,,Crescita,Colore unico;;!;12;sx=96,ix=0,c1=96,pal=11";

// ---------------------------------------------------------------- compatibilità 0.15 / main
// Nel ramo main gli effetti sono void(), in 0.15 uint16_t(): la conversione sceglie quella giusta.
typedef void (*fx_void_t)();
typedef uint16_t (*fx_u16_t)();
struct FxPick {
  fx_void_t v; fx_u16_t u;
  operator fx_void_t() const { return v; }
  operator fx_u16_t() const { return u; }
};
template <uint16_t (*FN)()> void fxV() { FN(); }
template <uint16_t (*FN)()> uint16_t fxU() { return FN(); }
template <uint16_t (*FN)()> FxPick fx() { return FxPick{&fxV<FN>, &fxU<FN>}; }

}  // namespace

// ---------------------------------------------------------------- usermod
class Map3DUsermod : public Usermod {
  unsigned long lastTry = 0;

 public:
  void setup() override {
    m3d.load();
    strip.addEffect(255, fx<fx_plane>(), _data_FX_3D_PLANE);
    strip.addEffect(255, fx<fx_spheres>(), _data_FX_3D_SPHERES);
    strip.addEffect(255, fx<fx_noise>(), _data_FX_3D_NOISE);
    strip.addEffect(255, fx<fx_spin>(), _data_FX_3D_SPIN);
    strip.addEffect(255, fx<fx_audio>(), _data_FX_3D_AUDIO);
    strip.addEffect(255, fx<fx_branches>(), _data_FX_3D_BRANCHES);
  }

  void loop() override {
    // se la mappa manca (o è appena stata caricata) riprova ogni 10 s
    if (!m3d.loaded && millis() - lastTry > 10000) { lastTry = millis(); m3d.load(); }
  }

  void addToJsonInfo(JsonObject &root) override {
    JsonObject user = root["u"];
    if (user.isNull()) user = root.createNestedObject("u");
    JsonArray a = user.createNestedArray(F("Mappa 3D"));
    if (m3d.loaded) { a.add(m3d.n); a.add(m3d.branch ? F(" LED, rami") : F(" LED")); }
    else a.add(F("map3d.bin non trovato"));
  }

  // {"map3d":{"reload":true}} ricarica il file senza riavviare
  void readFromJsonState(JsonObject &root) override {
    JsonObject o = root[F("map3d")];
    if (!o.isNull() && (o[F("reload")] | false)) m3d.load();
  }

  uint16_t getId() override { return USERMOD_ID_UNSPECIFIED; }
};

#ifdef REGISTER_USERMOD
static Map3DUsermod map3d_usermod;
REGISTER_USERMOD(map3d_usermod);
#endif
