*[Leer esto en español](README.es.md)*

# Fractal Screensaver

An infinite-zoom Windows screensaver on the Mandelbrot set, written in C++ with OpenGL/GLFW.

## What it does

- **Endless zoom:** the camera zooms toward points of interest taken from public sources (see [Fractal coordinates](#fractal-coordinates)). When it reaches a mini copy of the set, it swaps it for the whole set with a crossfade and keeps zooming, so the zoom never has to restart.
- **Deep precision:** past a scale of `2e-8` a `double` is no longer enough. From there on each pixel is computed by perturbation around a reference orbit in extended precision (`src/fractal/bigfloat.hpp`).
- **Adaptive resolution:** each frame gets 1/12 s to compute. Resolution goes up or down to meet that budget, and between frames a digital zoom keeps the motion smooth. The work is spread across every CPU core at low priority, so the animation doesn't stutter.
- **Diagnostics:** any error or exit reason is written to `fractal_screensaver_error.log`, in the folder it was run from.

## Requirements

- Windows 10 or 11 with a graphics card that supports OpenGL 3.3.
- Visual Studio 2022 or later with the **"Desktop development with C++"** workload. It includes the MSVC compiler, CMake and Ninja.
- Git and an internet connection the first time, to download GLFW and GLEW.

## Building

The MSVC compiler has to be loaded into the environment; otherwise `cl.exe` can't even find the standard headers. From a regular `cmd`, in `c/`, the full command is:

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" && cmake --build build
```

The path to `vcvars64.bat` depends on your Visual Studio install: the edition may be `Community` or `Professional` instead of `Enterprise`, and the version may be `2022` instead of `18`. Alternatively, open **"x64 Native Tools Command Prompt"** from the Windows Start menu, which already has the environment loaded, and run just `cmake --build build`.

The first time, or if `build/` was deleted, configure first. This step downloads GLFW and GLEW:

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" && cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
```

Without `-DCMAKE_BUILD_TYPE=Release` the program is built without optimizations and deep zoom shows much lower resolution.

For diagnostics, a build with `-DCMAKE_BUILD_TYPE=Debug` (in a separate folder, e.g. `-B build-debug`) shows the magnification and the center coordinates in the bottom-left corner. The Release build doesn't show them.

### Tests and tools

The generator tests and the measuring tools (per-view timing, accumulation bench, monitor capture; see [`tools/README.md`](tools/README.md), in Spanish) are built separately, with two CMake options:

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" && cmake -B build-tools -G Ninja -DCMAKE_BUILD_TYPE=Release -DFRACTAL_BUILD_TESTS=ON -DFRACTAL_BUILD_TOOLS=ON && cmake --build build-tools && ctest --test-dir build-tools --output-on-failure
```

## Running

From `cmd`, in `c/`:

```bat
build\FractalScreensaver.exe /s
```

It opens full screen on the primary monitor and closes on any key press, mouse click or mouse movement.

`/s` is the argument Windows uses to launch screensavers; the program also starts without it. Windows also uses `/p <window>` to draw the preview inside the selector's sample box: there the mouse doesn't close it and it uses only 2 compute threads. It exits on its own when the dialog closes or another screensaver is picked. `/c` opens the settings (see below).

The settings can also be changed for a single run, on top of what's saved, on both systems:

```bat
build\FractalScreensaver.exe --paleta psicodelica --velocidad rapida --procesador mitad
```

`--paleta` (palette) takes the Spanish name of any of the 13 (case and accents don't matter: `deep-ocean`, `aurora`, `sunset`, `ember`, `bosque`, `neon`, `oro`, `plata`, `rosa`, `boreal`, `vino`, `clasico`, `psicodelica`), its number from 1 to 13, or `aleatoria` (random); `--velocidad` (speed) takes `lenta`, `normal` or `rapida`; `--procesador` (cores) takes `todos` (all) or `mitad` (half). `--ayuda` (or `--help`) shows the list. An option it doesn't understand is reported and the program doesn't start.

### Installing it as a screensaver

Windows recognizes a screensaver by its `.scr` extension. From a `cmd` opened **as administrator**, in `c/`:

```bat
copy build\FractalScreensaver.exe %SystemRoot%\System32\FractalScreensaver.scr
```

Then pick it under *Settings → Personalization → Lock screen → Screen saver*, where the sample box already shows it running.

The **Settings** button in that same dialog opens the screensaver's options: the color palette (13 to choose from: Deep Ocean, Aurora, Sunset, Ember, Forest, Neon, Gold, Silver, Rose, Boreal, Wine, Classic and Psychedelic, with a sample of each; or **Random**, which picks a different one from last time on every start), the zoom speed (slow, normal or fast) and how many cores it uses (all of them, or half so the computer runs cooler). They're saved in the user's registry (`HKEY_CURRENT_USER\Software\FractalScreensaver`) and apply the next time it starts, without rebuilding. It also opens with `build\FractalScreensaver.exe /c`.

The `.scr` file is self-contained: the C++ runtime, GLFW, GLEW and the shaders are built into the executable. It can be copied as-is to another 64-bit Windows PC, without Visual Studio or the "Visual C++ Redistributable". All it needs is a graphics card with OpenGL 3.3 and its driver installed. If that's missing, it shows a message box at startup that says what to install.

### Linux

It also builds and runs on Linux (tested on Ubuntu 24.04 with GCC, on X11), but as a full-screen program: it doesn't plug into the desktop's screensaver. Dependencies on Ubuntu/Debian:

```sh
sudo apt install build-essential cmake ninja-build git pkg-config libgl-dev libegl-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxkbcommon-dev libwayland-dev wayland-protocols
```

To build and run, in `c/`:

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
build/FractalScreensaver
```

It closes the same way as on Windows: any key, click or mouse movement. Without OpenGL 3.3, the warning is printed to the console.

There's no settings window on Linux: the same options go in the file `~/.config/fractal-screensaver.conf` (or under `$XDG_CONFIG_HOME`), one per line, with the same values as on the command line:

```ini
paleta = psicodelica
velocidad = normal
procesador = todos
```

`build/FractalScreensaver /c` creates it with the defaults and a note on each option if it doesn't exist yet; if it does, it says where it is. With `paleta = aleatoria`, the last palette used is written to `~/.local/state/fractal-screensaver-ultima-paleta` so it isn't repeated.

## Contributing

This is a personal hobby project, but the repository is public and any help is welcome — you don't need to be a fractal or C++ expert to contribute something useful. Some concrete ways to help:

- **Report bugs**: something that crashes, looks wrong, or behaves differently than expected. An issue with steps to reproduce it (and, if possible, your OS/GPU) is already very helpful.
- **Propose new coordinates**: additional points of interest for `TARGETS` in `src/main.cpp`, as long as they come from a verifiable public source (see the section below) — not coordinates written from memory or guessed.
- **Performance or precision improvements**: the code and its comments document a fair amount of the reasoning behind each decision; if something isn't clear or you think there's a better way to solve it, open an issue to discuss it before a large PR.
- **Any other suggestion**: if something feels confusing, slow, or you just have a better idea, an issue is enough — you don't need to show up with the solution already worked out.

A pull request or an issue on GitHub is the best place for any of these.

## Fractal coordinates

The points of interest in `src/main.cpp` (the `TARGETS` array) weren't written from memory: they were taken from verifiable public sources, to avoid an imprecise coordinate steering the camera into a featureless area during deep zoom. Each target is actually a **chain of waypoints** (`chain`): as the zoom approaches a coordinate's verified precision limit, it moves on to the next one, already confirmed by the same source for that same location (not calculated or guessed). The threshold (`threshold`) of each target's last link also acts as that target's safe zoom limit. On that last link the renderer looks for a mini copy in view: if it finds one, the camera zooms into it and swaps it for the whole set; if none shows up before the limit, or the area turns featureless, it moves on to the next point in `TARGETS`.

**Rule:** `minScale`/`threshold` never goes deeper than the magnification the source explicitly documents. If the source gives no magnification at all, the point is treated as "panoramic" (`minScale = 0.1`): it adds general shape variety, but isn't pushed into deep zoom, because there's nothing backing up that the coordinate stays accurate beyond that.

> Note: an earlier version of this list included several "nucleus of..." points from the Misiurewicz points page, mistaken for genuine Misiurewicz points. A *nucleus* is the exact center of a mini-Mandelbrot's **interior** (the least interesting point possible to zoom into), not a boundary point — which is why those zooms landed in completely empty areas. They were removed from the list.

- **Seahorse Valley** (`-0.743643887037151, 0.131825904205330`) — the most-cited coordinate of the Mandelbrot set, matching the zoom sequence in the Wikipedia article and countless independent zoom videos. A single link, valid down to `1e-13`.
  Source: [Mandelbrot set — Wikipedia](https://en.wikipedia.org/wiki/Mandelbrot_set)

- **Sequence toward an embedded Julia set ("EJS")**, inside Seahorse Valley — a chain of 12 links, each the coordinate the source documents as valid starting from its own magnification (from `1e-4` down to `1.172e-17`). The last 4 links (from `6.0e-15` onward) already exceed what a normal `double` can represent (17 digits): they're written in double-double (`src/fractal/doubledouble.hpp`), with the hi/lo pair computed using exact decimal arithmetic (Python, not by hand).
  Source: [Seahorse Valley, Mu-Ency at MROB](http://www.mrob.com/pub/muency/seahorsevalley.html) (Robert Munafo)

- **Elephant Valley** (`0.29833, 0.00111`) — the R2.C(0) cusp, documented down to exactly `0.1` magnification. Panoramic.
  Source: [Elephant Valley, Mu-Ency at MROB](http://www.mrob.com/pub/muency/elephantvalley.html) (Robert Munafo)

- **Lightning** (`-1.25066, 0.02012`) — dendrites on the western edge. No documented magnification. Panoramic.
  Source: [Mandelbrot Set Explorer — miniwebtool.com](https://miniwebtool.com/mandelbrot-set-explorer/)

> Note 2: the "western antenna tip" (`-1.790327491999346, 0.0`) was also tried, a Misiurewicz point R2F(1/2B1)S with documented magnification (`8.4e-13`) — the coordinate itself was correct. It was removed because, by the Tan Lei theorem, the local structure around a Misiurewicz point resembles the Julia set of that same point, and Julia sets near antenna tips on the real axis tend to be thin (nearly one-dimensional) dendrites, not 2D spirals — under deep, sustained zoom that looks like a bare line with nothing around it, not explorable structure.

- **Triple Spiral Valley** (`0.088, 0.654`), **Quad Spiral Valley** (`0.274, 0.482`), **Double Scepter Valley** (`0.100, 0.838`), and **Scepter Valley** (`-1.36, 0.005`) — "cusp" in this naming refers to an external region near a tangency point, not an exact boundary coordinate; no documented magnification. Panoramic.
  Source: [Valley, Mu-Ency at MROB](http://www.mrob.com/pub/muency/valley.html) (Robert Munafo)

## License

MIT — see [LICENSE](LICENSE).
