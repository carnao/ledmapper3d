# Patch manuale di audioreactive_v1

Da usare solo se `patch_audioreactive.py` non trova i punti di ancoraggio.
File: `usermods/audioreactive_v1/audio_reactive.cpp`. Sono 3 modifiche.

## 1. Include e istanza

Subito dopo `#include "audio_source.h"` aggiungi:

```cpp
// --- spectral_fx full-spectrum export ---
#include "../spectral_fx/ar_full_spectrum.h"
static ARFullSpectrum arFullSpectrum;
```

## 2. Pubblicazione nel task FFT

In `FFTcode()`, dopo il blocco `if (sampleAvg > 0.25f) { ...FFT... } else { memset(valFFT, 0, ...) }`
e subito **prima** del commento `// mapping of FFT result bins to frequency channels`:

```cpp
    // --- spectral_fx full-spectrum export ---
    arFullSpectrumPublish(arFullSpectrum, valFFT, samplesFFT_2, float(SAMPLE_RATE) / float(samplesFFT));
```

In quel punto `valFFT[1..255]` contiene i magnitudini (o zeri se il noise gate è chiuso),
qualunque sia il backend FFT (ArduinoFFT, esp-dsp float o integer).

## 3. Slot 8 di um_data

In `setup()`, dove viene creato `um_data`:

```cpp
um_data->u_size = 9;                       // era 8
...
um_data->u_type[7] = UMT_BYTE;
um_data->u_data[8] = &arFullSpectrum;      // spectral_fx full-spectrum export
um_data->u_type[8] = UMT_BYTE_ARR;
```

La patch non cambia il comportamento degli effetti esistenti: aggiunge solo una copia di
256 float per frame (~1 µs) e uno slot in più in `um_data`.
