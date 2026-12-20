#pragma once

#include <atomic>
#include <vector>
#include <cstdint>

#include "doubledouble.hpp"
#include "bigfloat.hpp"

struct MandelbrotConfig
{
    int width;
    int height;

    // centerX/centerY en BigFloat (~462 dígitos): un double-double
    // ya no alcanza para ubicar píxeles por debajo de ~1e-30 de
    // escala. scale sigue siendo un double normal porque no sufre
    // cancelación (es solo una magnitud, no una posición).
    BigFloat centerX;
    BigFloat centerY;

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

    // Rotación de la vista en radianes: el punto de pantalla con
    // offset (x, y) respecto del centro es c = centro +
    // e^{i·rotation}·(x + i·y). Sirve para pasar de una minicopia
    // (que es el conjunto entero girado arg(tamaño)) al conjunto
    // entero sin que la imagen gire (ver main.cpp).
    double rotation = 0.0;

};

struct MandelbrotResult
{
    std::vector<uint8_t> pixels;

    // Fracción de píxeles que muestran estructura real del
    // borde del fractal (ni interior plano ni exterior que
    // escapa casi de inmediato). Sirve para detectar cuándo la
    // cámara cayó en una zona visualmente aburrida.
    double interestingFraction;

    // Iteración de escape (suave) más baja entre los píxeles de borde
    // del cuadro; infinito si no escapó ninguno. En zoom profundo
    // hasta el píxel más fácil tarda miles de iteraciones, y cerca de
    // una minicopia la fórmula por profundidad de main.cpp se queda
    // corta: medido al final de la cadena EJS (3e-17), el más fácil
    // escapa en 5119 y maxIterations era 5225, con 96% de la imagen
    // en negro; con 3 veces ese mínimo, ~1%. main.cpp lo usa como
    // piso de maxIterations.
    double minEscapeIteration = 0.0;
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

struct NucleusSearchResult
{
    bool found;

    // Punto YA DESPLAZADO desde el núcleo exacto hacia el borde del
    // componente (ver el comentario junto a la implementación): el
    // núcleo en sí es el centro superatractor, liso y sin detalle,
    // de la minicopia — el borde rico en filamentos autosimilares
    // está a una distancia proporcional a sizeEstimate, no en el
    // propio núcleo. Este es el punto que conviene usar como
    // próximo destino de cámara, no el núcleo puro.
    BigFloat x;
    BigFloat y;

    int period;

    // Estimación estándar (1/|d/dc F^p(0,c)| en el núcleo) del radio,
    // en el plano c, del componente hiperbólico encontrado.
    double sizeEstimate;
};

// Busca el núcleo exacto (el punto donde la órbita CRÍTICA es
// periódica de forma exacta) de la minicopia embebida más cercana
// a (centerX, centerY): escanea la órbita crítica de ese punto en
// busca de su acercamiento más fuerte al origen (candidato de
// período), refina con el método de Newton hasta convergencia, y
// devuelve un punto desplazado hacia el borde del componente (ver
// NucleusSearchResult) en vez del núcleo puro. found=false si no
// hay ningún acercamiento suficientemente convincente, o si Newton
// no converge — quien llama debe usar un respaldo (por ejemplo,
// saltar a un punto de interés publicado) en ese caso.
//
// Es cara (todo en BigFloat: ~0.1-0.6 s con los períodos de los
// objetivos actuales, y crece con el período), así que main.cpp la
// corre en un hilo aparte. Si cancelFlag pasa a true, corta en la
// siguiente iteración y devuelve found=false.
NucleusSearchResult findNearbyNucleus(
    const BigFloat& centerX,
    const BigFloat& centerY,
    int maxScanIterations,
    const std::atomic<bool>* cancelFlag = nullptr
);
