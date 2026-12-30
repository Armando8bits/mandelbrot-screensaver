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

    // Punto de referencia de la perturbación (zoom profundo): la
    // órbita en BigFloat se calcula en este punto y no en el centro.
    // No hace falta que sea el centro, solo que quede cerca de la
    // vista. Con el centro moviéndose (las transiciones entre
    // eslabones de main.cpp), una referencia fija en el destino
    // evita recalcular la órbita entera en cada cuadro: medido al
    // final de EJS, 40-170 ms por cuadro. Si queda lejos de la vista
    // (más de REFERENCE_MAX_OFFSET_SCALES escalas del centro), se usa
    // el centro.
    bool hasReference = false;
    BigFloat referenceX{};
    BigFloat referenceY{};

    // Máximo de hilos de cálculo; 0 usa todos los núcleos. La vista
    // previa del selector de protectores de Windows (main.cpp, /p)
    // usa pocos: el recuadro es diminuto y el diálogo puede quedar
    // abierto mucho rato.
    unsigned int maxThreads = 0;

    // Minicopia conocida cerca de la vista (la que encontró
    // findMinibrotInView, con los mismos campos): su cuerpo principal
    // es casi exactamente el cardioide del conjunto entero escalado y
    // girado por el tamaño complejo, así que los píxeles bien adentro
    // se pintan de negro sin iterar. Cerca de la minicopia son los
    // que corren maxIterations completas. Se verifica con Newton
    // antes de usarlo (ver generateMandelbrot); sin minicopia, o si
    // la verificación falla, todo se calcula como siempre.
    bool hasMinibrot = false;
    BigFloat minibrotX{};
    BigFloat minibrotY{};
    int minibrotPeriod = 0;
    double minibrotSizeReal = 0.0;
    double minibrotSizeImag = 0.0;

    // Paleta de color (índice de paletteStops en palette.hpp; la
    // elige el usuario en la ventana de configuración del protector).
    int palette = 0;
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

    // Parte del cómputo que se fue en extender la órbita de
    // referencia (BigFloat). Es un costo de una vez por punto de
    // referencia y no depende de la resolución: main.cpp lo descuenta
    // al ajustar renderScale.
    double referenceSeconds = 0.0;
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

// Minicopia ("isla": copia del conjunto entero con su propia
// cardioide) dentro del cuadro. El tamaño es complejo: la minicopia es
// aproximadamente núcleo + size·M, con M el conjunto entero (núcleo de
// la cardioide en 0, punta de la antena en -2), así que |size| es su
// escala y arg(size) su giro. Medido en las minicopias del final de
// Seahorse, EJS y Lightning: comparada con el conjunto entero girado
// arg(size) y calculado con las iteraciones equivalentes (n en el
// conjunto entero ~ n·período en la minicopia), la forma coincide;
// lo que difiere es el halo de filamentos de alrededor (ver "Zoom
// infinito" en main.cpp).
struct MinibrotSearchResult
{
    bool found;

    BigFloat x;
    BigFloat y;

    int period;

    double sizeReal;
    double sizeImag;
};

// Busca la minicopia dominante (la de menor período) dentro de la bola
// de radio `radius` alrededor de (centerX, centerY): período por bola,
// núcleo por Newton, tamaño por la estimación de mathr y descarte de
// satélites (bulbos con forma de disco, que no son copias del
// conjunto). Si el átomo dominante es un satélite, achica la bola
// alrededor del centro. found=false si no hay isla.
//
// Es cara (todo en BigFloat: ~0.1-0.4 s con los objetivos actuales y
// crece con el período), así que main.cpp la corre en un hilo aparte.
// Si cancelFlag pasa a true, corta en la siguiente iteración y
// devuelve found=false.
MinibrotSearchResult findMinibrotInView(
    const BigFloat& centerX,
    const BigFloat& centerY,
    double radius,
    int maxPeriod,
    const std::atomic<bool>* cancelFlag = nullptr
);
