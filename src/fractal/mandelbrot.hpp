#pragma once

#include <atomic>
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

    // El supersampleo 4x de los píxeles de borde (ver
    // generateRows en mandelbrot.cpp) es justo el gasto más caro
    // en el momento más caro: zoom profundo, maxIterations alto,
    // aritmética double-double. Cuando el presupuesto de
    // rendimiento ya está exigido al máximo (ver renderScale en
    // main.cpp), desactivar esto es lo primero que se sacrifica
    // — antes que dejar un solo fotograma tardar varios segundos
    // en calcularse, lo que se siente como que toda la máquina
    // dejó de responder (ni el mouse para cerrar el screensaver
    // reacciona a tiempo).
    bool allowSupersampling;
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

// cancelFlag es opcional: si no es null y se pone en true a mitad
// de camino (por ejemplo, porque el screensaver se está cerrando),
// el cálculo corta en cuanto lo nota — en el peor caso, lo que
// tarda en procesar el resto de una sola fila — en vez de terminar
// las maxIterations restantes del fotograma. El resultado queda
// incompleto en ese caso; es responsabilidad de quien llama
// descartarlo.
MandelbrotResult generateMandelbrot(
    const MandelbrotConfig& config,
    const std::atomic<bool>* cancelFlag = nullptr
);
