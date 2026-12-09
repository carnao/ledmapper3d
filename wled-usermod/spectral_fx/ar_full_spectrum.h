#pragma once
/*
 * ar_full_spectrum.h — condivisione dello spettro FFT completo tra
 * audioreactive_v1 (produttore) e spectral_fx (consumatore).
 *
 * L'usermod audioreactive calcola una FFT a 512 punti ma esporta solo i 16 canali GEQ.
 * Con la piccola patch descritta in PATCH_audioreactive.md, ad ogni frame FFT
 * (~23 ms a 22050 Hz) i magnitudini di tutti i bin vengono pubblicati in questa struttura
 * e resi disponibili tramite lo slot 8 di um_data.
 *
 * Double buffer: il task FFT (core 0) scrive nel buffer "back" e poi scambia "front";
 * il lettore (loop di WLED, core 1) copia sempre il buffer "front".
 */
#include <stdint.h>
#include <string.h>

#define AR_FULL_SPECTRUM_BINS   257          // 512-pt FFT -> bin 0..256 (DC .. Nyquist)
#define AR_FULL_SPECTRUM_SLOT   8            // indice in um_data->u_data[]
#define AR_FULL_SPECTRUM_MAGIC  0x53504543UL // 'SPEC' — protegge da fork che usano lo slot 8 per altro

struct ARFullSpectrum {
  uint32_t          magic = AR_FULL_SPECTRUM_MAGIC;
  volatile uint32_t frame = 0;      // incrementato ad ogni pubblicazione
  volatile uint8_t  front = 0;      // indice del buffer completo più recente
  float             binHz = 22050.0f / 512.0f;
  float             mag[2][AR_FULL_SPECTRUM_BINS] = {};
};

// Chiamata dal task FFT dopo il calcolo dei magnitudini.
// T = float (ArduinoFFT / esp-dsp float) oppure int16_t (esp-dsp integer su C3/S2).
// validBins = numero di bin con magnitudine valida (tipicamente samplesFFT/2 = 256);
// i bin oltre vengono azzerati (i backend esp-dsp non calcolano il bin di Nyquist).
template <typename T>
static inline void arFullSpectrumPublish(ARFullSpectrum& s, const T* v, int validBins, float binHz) {
  if (!v) return;
  const uint8_t back = s.front ^ 1;
  float* dst = s.mag[back];
  const int n = validBins < AR_FULL_SPECTRUM_BINS ? validBins : AR_FULL_SPECTRUM_BINS;
  for (int i = 0; i < n; i++) dst[i] = (float)v[i];
  for (int i = n; i < AR_FULL_SPECTRUM_BINS; i++) dst[i] = 0.0f;
  dst[0] = 0.0f;                    // DC non serve
  s.binHz = binHz;
  __sync_synchronize();             // il buffer è completo prima di renderlo visibile
  s.front = back;
  s.frame = s.frame + 1;
}
