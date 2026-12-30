// Imagen de referencia (todos los píxeles calculados, sin acumulación)
// de la vista EJS, para accum_bench y accum_sim.py:
//   reference_image <archivo.ppm> <ancho> <alto> <scale> <iteraciones>
// Lo usado hasta ahora: reference_image gt.ppm 2732 1536 6e-16 12000
#include "fractal/mandelbrot.hpp"
#include "fractal/doubledouble.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
int main(int argc, char** argv)
{
    if (argc < 6) { puts("uso: reference_image <archivo.ppm> <ancho> <alto> <scale> <iteraciones>"); return 1; }
    const int W = atoi(argv[2]), H = atoi(argv[3]);
    const double scale = atof(argv[4]);
    const int it = atoi(argv[5]);
    // Eslabón EJS de umbral 7.5e-16 (main.cpp, TARGETS).
    const DoubleDouble cx(-0.7445398603559084, -2.447348027958069e-17);
    const DoubleDouble cy(0.12172377389442482, 4.8804181569532374e-18);
    MandelbrotConfig cfg{W, H, BigFloat::fromDoubleDouble(cx), BigFloat::fromDoubleDouble(cy), scale, it, true};
    auto t0 = std::chrono::steady_clock::now();
    MandelbrotResult r = generateMandelbrot(cfg);
    double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    FILE* f = fopen(argv[1], "wb");
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    // fila 0 del buffer = abajo (y mínimo): se escribe de arriba hacia abajo
    for (int y = H - 1; y >= 0; --y) fwrite(&r.pixels[(size_t)y * W * 3], 1, (size_t)W * 3, f);
    fclose(f);
    printf("%.1f s, interesante %.3f\n", s, r.interestingFraction);
}
