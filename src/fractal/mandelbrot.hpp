#pragma once

#include <vector>
#include <cstdint>

struct MandelbrotConfig
{
    int width;
    int height;

    double centerX;
    double centerY;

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
