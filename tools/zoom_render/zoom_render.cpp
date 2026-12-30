// Renderiza a 1366x768 la vista EJS a varias profundidades y guarda PNG,
// con el tiempo de cada una:
//   zoom_render <prefijo> <tope_iteraciones> <exponente1> [exponente2 ...]
// (escala = 10^-exponente; el archivo es <prefijo>_1e-<exp>.png).
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "fractal/mandelbrot.hpp"
int main(int argc, char** argv) {
  if (argc < 4) { std::puts("uso: zoom_render <prefijo> <tope_iteraciones> <exponente> [exponente ...]"); return 1; }
  const std::string prefix = argv[1];
  const int cap = std::atoi(argv[2]);
  const DoubleDouble cx(-0.7445398603559061, 3.568047047010623e-17);
  const DoubleDouble cy(0.1217237738944253, -5.042155116552749e-18);
  for (int a = 3; a < argc; ++a) {
    const int e = std::atoi(argv[a]);
    const double scale = std::pow(10.0, -e);
    const int maxIt = std::min(cap, static_cast<int>(150.0 + 90.0 * std::log2(3.2 / scale)));
    MandelbrotConfig cfg{1366, 768, BigFloat::fromDoubleDouble(cx), BigFloat::fromDoubleDouble(cy), scale, maxIt, true};
    auto t0 = std::chrono::steady_clock::now();
    MandelbrotResult r = generateMandelbrot(cfg);
    double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const std::string name = prefix + "_1e-" + std::to_string(e) + ".png";
    stbi_write_png(name.c_str(), 1366, 768, 3, r.pixels.data(), 1366 * 3);
    std::printf("exp=%d maxIt=%d time=%.3fs interesting=%.4f\n", e, maxIt, sec, r.interestingFraction);
  }
  return 0;
}
