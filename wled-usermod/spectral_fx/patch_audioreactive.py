#!/usr/bin/env python3
"""
Applica a usermods/audioreactive_v1/audio_reactive.cpp la patch che esporta lo
spettro FFT completo (257 bin) per l'usermod spectral_fx.

Uso (dalla cartella principale del repository WLED):
    python3 usermods/spectral_fx/patch_audioreactive.py

È idempotente: se la patch è già presente non fa nulla. Crea un backup .orig.
"""
import pathlib, re, shutil, sys

root = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(".")
target = root / "usermods" / "audioreactive_v1" / "audio_reactive.cpp"
if not target.exists():
    sys.exit(f"Non trovo {target}. Lancia lo script dalla cartella principale di WLED.")

src = target.read_text(encoding="utf-8")
MARK = "spectral_fx full-spectrum export"
if MARK in src:
    print("Patch già applicata, niente da fare.")
    sys.exit(0)

def must(cond, what):
    if not cond:
        sys.exit(f"Ancora non trovata: {what}. La versione di audio_reactive.cpp è cambiata: "
                 f"applica la patch a mano seguendo PATCH_audioreactive.md")

# 1) include + istanza, subito dopo '#include "audio_source.h"'
anchor1 = '#include "audio_source.h"'
must(anchor1 in src, anchor1)
src = src.replace(anchor1, anchor1 + '\n\n// --- ' + MARK + ' ---\n'
                  '#include "../spectral_fx/ar_full_spectrum.h"\n'
                  'static ARFullSpectrum arFullSpectrum;\n', 1)

# 2) pubblicazione nel task FFT, prima della mappatura bin -> canali GEQ
anchor2 = "    // mapping of FFT result bins to frequency channels"
must(src.count(anchor2) == 1, anchor2)
src = src.replace(anchor2,
    "    // --- " + MARK + " ---\n"
    "    arFullSpectrumPublish(arFullSpectrum, valFFT, samplesFFT_2, float(SAMPLE_RATE) / float(samplesFFT));\n\n"
    + anchor2, 1)

# 3) slot 8 di um_data
m = re.search(r"um_data->u_size\s*=\s*8\s*;", src)
must(m, "um_data->u_size = 8;")
src = src[:m.start()] + "um_data->u_size = 9;" + src[m.end():]
anchor3 = "um_data->u_type[7] = UMT_BYTE;"
must(src.count(anchor3) == 1, anchor3)
src = src.replace(anchor3, anchor3 +
    "\n        um_data->u_data[8] = &arFullSpectrum;  // " + MARK +
    "\n        um_data->u_type[8] = UMT_BYTE_ARR;", 1)

shutil.copy2(target, target.with_suffix(".cpp.orig"))
target.write_text(src, encoding="utf-8")
print(f"Patch applicata a {target} (backup: {target.with_suffix('.cpp.orig').name})")
