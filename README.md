*[Leer esto en español](README.es.md)*

# Fractal Screensaver

An infinite-zoom screensaver on the Mandelbrot set, written in C++ with OpenGL/GLFW.

## Building and running

After any change under `src/`, rebuilding requires the MSVC compiler loaded into the environment (otherwise `cl.exe` can't even find the standard headers). The simplest way is to open **"x64 Native Tools Command Prompt for VS 18"** from the Windows Start menu and, from `c/`, run:

```
cmake --build build
```

From a regular terminal (without that environment loaded), load `vcvars64.bat` first in the same command:

```
"C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" && cmake --build build
```

(The path to `vcvars64.bat` depends on which Visual Studio edition is installed — it may be `Community`, `Professional`, or `Enterprise` instead of `Enterprise`, and the version number may not be `18`.)

If `build/` doesn't exist yet (first time, or it was deleted), configure it first with `cmake -B build` — that downloads GLFW/GLEW via `FetchContent`, so it needs an internet connection the first time.

To run it:

```
build\FractalScreensaver.exe
```

## Contributing

This is a personal hobby project, but the repository is public and any help is welcome — you don't need to be a fractal or C++ expert to contribute something useful. Some concrete ways to help:

- **Report bugs**: something that crashes, looks wrong, or behaves differently than expected. An issue with steps to reproduce it (and, if possible, your OS/GPU) is already very helpful.
- **Propose new coordinates**: additional points of interest for `TARGETS` in `src/main.cpp`, as long as they come from a verifiable public source (see the section below) — not coordinates written from memory or guessed.
- **Performance or precision improvements**: the code and its comments document a fair amount of the reasoning behind each decision; if something isn't clear or you think there's a better way to solve it, open an issue to discuss it before a large PR.
- **Any other suggestion**: if something feels confusing, slow, or you just have a better idea, an issue is enough — you don't need to show up with the solution already worked out.

A pull request or an issue on GitHub is the best place for any of these.

## Fractal coordinates

The points of interest in `src/main.cpp` (the `TARGETS` array) weren't written from memory: they were taken from verifiable public sources, to avoid an imprecise coordinate steering the camera into a featureless area during deep zoom. Each target is actually a **chain of waypoints** (`chain`): as the zoom approaches a coordinate's verified precision limit, it moves on to the next one, already confirmed by the same source for that same location (not calculated or guessed). The threshold (`threshold`) of each target's last link also acts as that target's safe zoom limit: once the zoom falls below it, it moves on to the next point in `TARGETS`.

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
