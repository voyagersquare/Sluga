# SLUGA DAW (v0.1)

**Sluga** je nativni 64-bitni Digital Audio Workstation (DAW) za **Windows 11** napisan u **C++20 + JUCE 8**, osmišljen kao moderan hibrid radnog toka između **Ableton Live 12** i **Fender Studio Pro 8** (bivši PreSonus Studio One).

---

## Ključne značajke (v0.1 temelj)

### Hibridni radni tok (Ableton Live 12 × Fender Studio Pro 8)
- **Tri načina rada u jednom prozoru (`Tab`)**:
  - **Arrangement View** — Linearna vremenska linija s **Arrangement Overview** minimapom, **Markers** trakom, **Chord Track** trakom, audio valnim oblicima, MIDI prikazom, drag-and-drop uvozom audio datoteka (WAV/FLAC/OGG/AIFF/MP3) i **Automation** krivuljama.
  - **Session View** — Ableton-style Clip Launcher matrica (8 scena) s kvantiziranim okidanjem (`Immediate`, `1 Beat`, `1 Bar`), prikazom napretka loopa i opcijom **Print Scene → Arr**.
  - **Split Hybrid View** — Session Clip Launcher i Arrangement Timeline **istovremeno jedan pored drugoga**.
- **Track Inspector & Channel Overview** (lijevi panel, Fender Studio Pro 8 stil) — Brzi pregled kanala, **Trim Gain**, Sends A/B, popis aktivnih efekata i **Chord Assistant** s dijatonskim akordima i jednim klikom za ubacivanje akordnih progresija.
- **Smart Browser** (desni panel, Ableton Live 12 stil) — Pretraživanje po kategorijama (`Inst`, `Amp`, `FX`, `VST3`) s integriranim skenerom VST3 dodataka.
- **Bottom Workbench (4 kartice: `F1`–`F4`)**:
  1. **Device Chain (`F1`)** — Horizontalni signalni lanac s vizualizatorima i prilagođenim rotacijskim potenciometrima.
  2. **Scale-Locked Piano Roll (`F2`)** — Globalno zaključavanje na tonalitet i skalu, Velocity traka i Ableton Live 12 MIDI transformacije/generatori (`Quantize`, `Humanize`, `Arp`, `Strum`, `Invert`, `Euclidean`, `Melody Seed`).
  3. **Pattern Sequencer (`F3`)** — 8×16 ritamski sekvencer s izborom bubnjarskih setova, Swing kontrolom i generatorom groovea.
  4. **Console Mixer (`F4`)** — Vertikalni mikser s Trim potenciometrom, Send A/B sabirnicama, stereo Peak/RMS LED mjeračima, **Dim Solo** (-12 dB kontekstualni solo iz Fender Studio Pro 8.2) i **Master Brickwall Limiterom**.

### Real-time Audio Engine & Ugrađeni DSP
- **Windows 11 nativni audio**: WASAPI (Shared & Exclusive niska latencija), DirectSound, Direct2D grafika, Windows 11 tamna naslovna traka i Per-Monitor DPI V2 podrška.
- **VST3 Hosting**: Nativno skeniranje (`C:\Program Files\Common Files\VST3`) i učitavanje VST3 dodataka s njihovim originalnim grafičkim sučeljem.
- **Ugrađeni instrumenti**:
  - `Sluga PolySynth` — 16-glasni polifoni sintisajzer (PolyBLEP Saw/Square, Sine, Triangle, 5-glasni stereo SuperSaw, Sub oscilator, 2-polni TPT SVF filter, Amp/Filter ADSR, LFO, 6 tvorničkih preseta).
  - `Impact Drum Rack` — 8-padni bubnjarski sintisajzer (4 kita: Studio Acoustic, 808 Sub Trap, 909 Club House, Punchy Rock) + podrška za vlastite WAV uzorke.
- **Ugrađeni studijski efekti**:
  - `Twin & Tweed Amp` — Simulator gitarskih i bas pojačala inspiriran Fender Mustang/Rumble serijom (`Clean Twin '65`, `Tweed Crunch '59`, `British Drive`, `Modern High-Gain`, `Rumble Bass`) + 4 kabineta + Spring Reverb.
  - `Pro EQ 4-Band` — 4-pojasni parametarski EQ s real-time FFT analizatorom spektra i matematičkom krivuljom odziva.
  - `Studio Comp` — VCA kompresor s prikazom redukcije pojačanja (GR).
  - `Studio Verb` — Algoritamski stereo reverb (i kao globalni Return A).
  - `Sync Stereo Delay` — Tempo-sinkronizirani ping-pong delay (i kao globalni Return B).
  - `Master Limiter` — Brickwall limiter na `-0.3 dBFS`.
- **Metronom u 2 načina**: Klasični klik (`Beep`) ili **Drum Groove Metronome**.
- **Projekti i eksport**: Spremanje i učitavanje `.sluga` JSON projekata, Undo/Redo povijest, snimanje audija uživo te offline **24-bit Stereo WAV** master export.

---

## Tipkovnički prečaci

| Prečac | Radnja |
|---|---|
| `Alt + F` | Otvori **File** meni (navigacija tipkovnicom) |
| `Ctrl + N` | New Project... (dijalog + `Audio`, `MIDI`, `Backups`, `Exports`) |
| `Ctrl + O` | Open Project... |
| `Ctrl + W` | Close Project |
| `Ctrl + S` / `Ctrl + Shift + S` | Save (atomsko spremanje) / Save As... |
| `Ctrl + Alt + S` | Save New Version (`_v02`, `_v03`...) |
| `Ctrl + I` / `Ctrl + Shift + I` | Import Audio Files... / Import MIDI File... |
| `Ctrl + Shift + E` | Export Audio Mixdown... |
| `Ctrl + ,` | Preferences... (Auto-Save interval, broj kopija, zadani SR/bit depth) |
| `Alt + F4` | Exit (uz provjeru nespremljenih promjena) |
| `Space` | Play / Stop |
| `Tab` | Prebacivanje: Arrangement → Session → Split |
| `L` | Uključi / isključi Loop |
| `Home` | Povratak na Takt 1 |
| `F1` / `F2` / `F3` / `F4` | Device Chain / Piano Roll / Pattern Sequencer / Console Mixer |
| `Ctrl + Z` / `Ctrl + Y` | Undo / Redo |
| `A W S E D F T G Y H U J K` | Sviranje nota uživo (računalna tipkovnica) |
| `Z` / `X` | Oktava dolje / gore za sviranje tipkovnicom |

---

## Preuzimanje i izgradnja za Windows 11

### 1. Preuzimanje gotovog `Sluga.exe` (GitHub Actions)
Svaki push na `main` granu automatski kompajlira nativnu Windows 11 x64 verziju putem `.github/workflows/build.yml`. Preuzmite `Sluga-Windows-11-x64.zip` pod karticom **Actions** na GitHub repozitoriju.

### 2. Lokalna izgradnja na Windows 11
Preduvjeti: **Visual Studio 2022 ili 2026** (Desktop development with C++) i **CMake 3.22+**.

```powershell
.\scripts\build-windows.ps1
```

Izvršna datoteka nastaje u:
`build-win\Sluga_artefacts\Release\Sluga.exe`

Opcionalno registrirajte `.sluga` datoteke u Windows 11 Exploreru (za otvaranje dvoklikom, bez administratorskih prava):
```powershell
.\scripts\register-sluga-filetype.ps1 -ExePath ".\build-win\Sluga_artefacts\Release\Sluga.exe"
```

*(Za opcije `Import > Audio from Video...` i `Export > MP3`, instalirajte FFmpeg putem `winget install Gyan.FFmpeg` ili postavite putanju u `File > Preferences...`.)*

### 3. Izgradnja na Linuxu (razvoj i testiranje)
```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

---

## Arhitektura koda (spremno za daljnje dorade)

```text
src/
├── Main.cpp                        # JUCEApplication + Win11 Dark Titlebar + Explorer .sluga open + Crash Recovery
├── model/
│   ├── MusicTheory.h/.cpp          # Skale, Chord Assistant, Live 12 MIDI generatori
│   ├── DawModel.h/.cpp             # Projekt v2 (SR, bit depth, tempo mapa, routing, VST3 state), predlošci
│   └── ProjectSerializer.h/.cpp    # Verzija formata, relativne putanje, atomska JSON serijalizacija
├── services/                       # Logika potpuno odvojena od sučelja i real-time audio threada
│   ├── FileUtils.h/.cpp            # Atomsko pisanje (temp + replace), Unicode/duge Win putanje, Recycle Bin
│   ├── PreferencesManager.h/.cpp   # Postavke (Auto-Save interval, max kopija, zadani SR/bit depth, FFmpeg)
│   ├── RecentFilesManager.h/.cpp   # Zadnjih 10 projekata + Clear List
│   ├── ProjectManager.h/.cpp       # New/Template/Open/Missing Assets/Save/Version/Copy+Media/Revert/Cleanup
│   ├── AutoSaveService.h/.cpp      # Auto-Save u Backups/ (zadnjih 10) + Crash Recovery lockfile
│   ├── ImportService.h/.cpp        # Audio (+Lagrange resample), MIDI (+tempo/kanali), Tracks, Video->Audio
│   └── ExportService.h/.cpp        # Ne-blokirajući WAV/AIFF/FLAC/MP3, Stems, Loop, MIDI, Dither, Normalize, Tail
├── dsp/
│   ├── Instruments.h/.cpp          # SlugaPolySynth, ImpactDrumRack
│   └── Effects.h/.cpp              # FenderAmpSim, ParametricEQ, StudioComp, Verb, Delay, Limiter
├── engine/
│   ├── AudioEngine.h/.cpp          # Real-time mikser, dirty tracking, VST3 state capture/restore
│   └── PluginHost.h/.cpp           # Nativni VST3 skener, stanje i prozori za pluginove
└── ui/
    ├── SlugaLookAndFeel.h/.cpp     # Tamna studijska tema, potenciometri, faderi, LED mjerači
    ├── FileDialogs.h/.cpp          # Svi studijski dijalozi za File meni (New, Export, Cleanup, Missing Assets...)
    ├── FileMenuController.h/.cpp   # Potpuni File meni, prečaci, zasivljene stavke, Save/Don't Save/Cancel
    ├── TransportBar.h/.cpp         # Gornja transport i kontrolna traka
    ├── InspectorPanel.h/.cpp       # Channel Overview + Trim + Chord Assistant
    ├── BrowserPanel.h/.cpp         # Smart Browser + VST3 skener
    ├── ArrangementView.h/.cpp      # Overview, Markeri, Chord Track, Clipovi, Automatizacija
    ├── SessionView.h/.cpp          # Ableton Clip Launcher + Scene + Print -> Arr
    ├── DeviceChainView.h/.cpp      # Horizontalni lanac instrumenata i efekata + EQ FFT
    ├── PianoRollView.h/.cpp        # Scale-locked Piano Roll + MIDI generatori
    ├── StepSequencerView.h/.cpp    # 8x16 Pattern Sequencer
    ├── ConsoleMixerView.h/.cpp     # Studio Mixing Desk + Dim Solo + Master Bus
    └── MainComponent.h/.cpp        # Glavni radni prostor, Drag & Drop, dirty '*' naslov
tests/
└── SlugaTests.cpp                  # 57 automatskih C++ testova za DSP, Engine i svaku stavku File menija
```