#pragma once

#include <vector>
#include <cstdint>

#include "doubledouble.hpp"

struct MandelbrotConfig
{
    int width;
    int height;

    // centerX/centerY en double-double: por debajo de ~1e-13 de
    // escala, un double normal ya no distingue puntos vecinos.
    // scale sigue siendo un double normal porque no sufre
    // cancelación (es solo una magnitud, no una posición).
    DoubleDouble centerX;
    DoubleDouble centerY;

    double scale;

    int maxIterations;
};

struct MandelbrotResult
{
    std::vector<uint8_t> pixels;

    // Fracción de píxeles que muestran estructura real del
    // borde del fractal (ni interior plano ni exterior que
    // escapa casi de inmediato). Sirve para detectar cuándo la
    // cámara cayó en una zona visualmente aburrida.
    double interestingFraction;
};

MandelbrotResult generateMandelbrot(
    const MandelbrotConfig& config
);
