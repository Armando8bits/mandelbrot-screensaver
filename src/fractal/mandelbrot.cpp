#include "mandelbrot.hpp"
#include "palette.hpp"
#include "../errorlog.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>


namespace
{
    struct EscapeResult
    {
        int iteration;
        double zx;
        double zy;
    };

    struct PartialStats
    {
        size_t interestingCount = 0;

        // Una excepción lanzada dentro de un hilo (ver runGeneration)
        // no puede cruzar de vuelta al hilo que lo creó: si escapa
        // sin capturarse ahí mismo, std::terminate mata TODO el
        // proceso al instante, sin que ningún try/catch externo
        // pueda evitarlo. Se captura localmente y se guarda acá para
        // que generateMandelbrot la vuelva a lanzar ya en un
        // contexto síncrono, donde sí se puede atrapar normalmente.
        bool failed = false;
        std::string errorMessage;
    };

    // Por debajo de esta escala, un double normal ya no distingue
    // puntos vecinos entre sí (ver doubledouble.hpp) y hace falta
    // pasar a double-double. Por encima, usar double-double sería
    // ~5-10x más lento por píxel sin ninguna ganancia de
    // precisión real, así que el camino rápido (double) se usa
    // mientras alcance.
    constexpr double EXTENDED_PRECISION_THRESHOLD = 1e-11;

    // Chequeo clásico de pertenencia a la cardioide principal y
    // al bulbo de período 2: son las dos regiones interiores
    // más grandes del conjunto, y sus puntos son justo los más
    // caros de calcular (agotan siempre maxIterations). Al
    // reconocerlos con una fórmula cerrada nos ahorramos el
    // bucle de escape por completo para una fracción enorme de
    // los píxeles "aburridos" (interior negro).
    bool isInsideMainBulbs(double x, double y)
    {
        const double y2 = y * y;

        const double q = (x - 0.25) * (x - 0.25) + y2;

        if (q * (q + (x - 0.25)) <= 0.25 * y2)
        {
            return true;
        }

        const double x1 = x + 1.0;

        return (x1 * x1 + y2) <= 0.0625;
    }

    // Plantilla sobre el tipo de coordenada: instanciada con
    // double da exactamente el mismo código (y velocidad) que la
    // implementación original de un solo double; instanciada con
    // DoubleDouble gana precisión a costa de más CPU por píxel.
    // approx()/toDouble() (doubledouble.hpp) son la identidad
    // para double, así que la instanciación con double no paga
    // ninguna indirección extra.
    template <typename Coord>
    EscapeResult computeEscape(
        const Coord& x,
        const Coord& y,
        int maxIterations
    )
    {
        if (isInsideMainBulbs(approx(x), approx(y)))
        {
            return EscapeResult{maxIterations, 0.0, 0.0};
        }

        Coord zx(0.0);
        Coord zy(0.0);

        // Detección de periodicidad ("Plotting algorithms for the
        // Mandelbrot set"): si la órbita repite exactamente un
        // punto ya visto, quedó atrapada en un ciclo y es
        // matemáticamente imposible que escape después — no hace
        // falta seguir iterando hasta maxIterations para saberlo.
        // El intervalo entre checkpoints se duplica cada vez
        // (estilo Brent) para detectar ciclos de cualquier
        // longitud con overhead logarítmico. Sin esto, todo punto
        // interior que no cae en isInsideMainBulbs (la mayoría de
        // las minicopias del conjunto) pagaría el costo completo
        // de maxIterations en cada fotograma; con maxIterations
        // creciendo con la profundidad del zoom, ese costo deja
        // de ser despreciable.
        double checkX = 0.0;
        double checkY = 0.0;
        int checkPeriod = 1;
        int checkCounter = 0;

        int iteration = 0;

        while (
            approx(zx) * approx(zx) + approx(zy) * approx(zy) <= 4.0 &&
            iteration < maxIterations
        )
        {
            const Coord newZx = zx * zx - zy * zy + x;
            const Coord newZy = (zx * zy) * 2.0 + y;

            zx = newZx;
            zy = newZy;

            ++iteration;

            const double ax = approx(zx);
            const double ay = approx(zy);

            if (ax == checkX && ay == checkY)
            {
                iteration = maxIterations;
                break;
            }

            if (++checkCounter >= checkPeriod)
            {
                checkCounter = 0;
                checkPeriod *= 2;
                checkX = ax;
                checkY = ay;
            }
        }

        return EscapeResult{iteration, toDouble(zx), toDouble(zy)};
    }

    bool isInterior(const EscapeResult& escape, int maxIterations)
    {
        return escape.iteration >= maxIterations;
    }

    // "Escape suavizado" clásico: en vez del conteo entero de
    // iteraciones, usa cuánto se pasó del radio de escape para
    // eliminar el bandeado y revelar el detalle fino del borde.
    // Solo tiene sentido para puntos que sí escapan (ver
    // isInterior); llamarla sobre un punto interior haría log(0).
    double computeSmoothIterations(const EscapeResult& escape)
    {
        const double logZn =
            std::log(escape.zx * escape.zx + escape.zy * escape.zy) / 2.0;

        const double nu =
            std::log(logZn / std::log(2.0)) / std::log(2.0);

        return escape.iteration + 1.0 - nu;
    }

    template <typename Coord>
    void generateRows(
        const MandelbrotConfig& config,
        const Coord& centerX,
        const Coord& centerY,
        int rowStart,
        int rowEnd,
        std::vector<uint8_t>& pixels,
        PartialStats& stats,
        const std::atomic<bool>* cancelFlag
    )
    {
        const int width = config.width;
        const int height = config.height;

        const double aspectRatio =
            static_cast<double>(width) /
            static_cast<double>(height);

        const Coord xMin = centerX - config.scale * aspectRatio;
        const Coord xMax = centerX + config.scale * aspectRatio;
        const Coord yMin = centerY - config.scale;
        const Coord yMax = centerY + config.scale;

        const Coord xRange = xMax - xMin;
        const Coord yRange = yMax - yMin;

        const Coord dx = xRange * (1.0 / width);
        const Coord dy = yRange * (1.0 / height);

        size_t localInterestingCount = 0;

        for (int py = rowStart; py < rowEnd; ++py)
        {
            // Chequeo de cancelación por fila: si se pidió
            // abortar (screensaver cerrándose), corta acá en vez
            // de terminar las filas restantes. El resultado queda
            // incompleto, pero quien llama ya sabe que debe
            // descartarlo en ese caso (ver generateMandelbrot).
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
            {
                break;
            }

            const Coord y =
                yMin + yRange * (static_cast<double>(py) / height);

            for (int px = 0; px < width; ++px)
            {
                const Coord x =
                    xMin + xRange * (static_cast<double>(px) / width);

                const EscapeResult centerEscape = computeEscape(x, y, config.maxIterations);
                const bool centerInterior = isInterior(centerEscape, config.maxIterations);

                // "Interesante" = escapó, pero no casi
                // instantáneamente: son los píxeles que
                // muestran el detalle del borde en vez de
                // interior u exterior plano. Son también los
                // únicos susceptibles al "hormigueo" (parpadeo
                // de un fotograma a otro cerca de estructuras
                // finas), así que solo ahí vale la pena pagar
                // el costo extra de promediar submuestras;
                // en el resto de la imagen (la inmensa mayoría
                // de los píxeles) una sola muestra ya es
                // estable y no hace falta más esfuerzo.
                const bool isNearBoundary =
                    centerEscape.iteration >= 4 && !centerInterior;

                uint8_t r = 0;
                uint8_t g = 0;
                uint8_t b = 0;

                // Si centerInterior, el píxel queda en negro
                // sólido (r,g,b ya inicializados en 0): es el
                // único caso sin ambigüedad de "esto es del
                // conjunto". Todo lo demás pasa por la paleta.
                if (!centerInterior)
                {
                    double smoothSum = computeSmoothIterations(centerEscape);

                    if (isNearBoundary)
                    {
                        // El supersampleo es el gasto que primero se
                        // sacrifica bajo presión de rendimiento (ver
                        // allowSupersampling en mandelbrot.hpp): estos
                        // píxeles ya son los más caros de calcular
                        // (maxIterations alto, posiblemente double-double),
                        // y pagar 4x ese costo justo cuando el
                        // presupuesto ya está exigido es lo que puede
                        // hacer que un solo fotograma tarde varios
                        // segundos.
                        if (config.allowSupersampling)
                        {
                            static constexpr double OFFSETS[3][2] =
                            {
                                {0.5, 0.0},
                                {0.0, 0.5},
                                {0.5, 0.5}
                            };

                            for (const auto& offset : OFFSETS)
                            {
                                const EscapeResult sample = computeEscape(
                                    x + dx * offset[0],
                                    y + dy * offset[1],
                                    config.maxIterations
                                );

                                smoothSum += isInterior(sample, config.maxIterations)
                                    ? static_cast<double>(config.maxIterations)
                                    : computeSmoothIterations(sample);
                            }

                            smoothSum *= 0.25;
                        }

                        ++localInterestingCount;
                    }

                    const PaletteColor color = resolveEscapeColor(smoothSum);
                    r = color.r;
                    g = color.g;
                    b = color.b;
                }

                const int index = (py * width + px) * 3;

                pixels[index + 0] = r;
                pixels[index + 1] = g;
                pixels[index + 2] = b;
            }
        }

        stats.interestingCount = localInterestingCount;
    }

    // Reparte las filas entre hilos y espera a que terminen.
    // Templada sobre Coord para no duplicar la lógica de hilos
    // entre el camino rápido (double) y el de precisión extendida
    // (DoubleDouble).
    template <typename Coord>
    void runGeneration(
        const MandelbrotConfig& config,
        const Coord& centerX,
        const Coord& centerY,
        unsigned int threadCount,
        std::vector<uint8_t>& pixels,
        std::vector<PartialStats>& partials,
        const std::atomic<bool>* cancelFlag
    )
    {
        if (threadCount <= 1)
        {
            generateRows<Coord>(
                config, centerX, centerY, 0, config.height, pixels, partials[0], cancelFlag
            );
            return;
        }

        std::vector<std::thread> workers;
        workers.reserve(threadCount);

        const int rowsPerThread = config.height / static_cast<int>(threadCount);

        int rowStart = 0;

        for (unsigned int i = 0; i < threadCount; ++i)
        {
            const bool isLast = (i == threadCount - 1);

            const int rowEnd = isLast
                ? config.height
                : rowStart + rowsPerThread;

            // Envuelta en try/catch: una excepción que escape de
            // generateRows acá adentro terminaría todo el proceso
            // vía std::terminate antes de que runGeneration pueda
            // hacer nada (las excepciones no cruzan el límite de un
            // std::thread). Se captura y se guarda en partials[i]
            // para relanzarla ya en el hilo que llamó a
            // generateMandelbrot, donde sí se puede atrapar.
            workers.emplace_back(
                [&config, &centerX, &centerY, rowStart, rowEnd, &pixels, &partials, i, cancelFlag]()
                {
                    try
                    {
                        generateRows<Coord>(
                            config, centerX, centerY, rowStart, rowEnd,
                            pixels, partials[i], cancelFlag
                        );
                    }
                    catch (const std::exception& e)
                    {
                        partials[i].failed = true;
                        partials[i].errorMessage = e.what();
                    }
                    catch (...)
                    {
                        partials[i].failed = true;
                        partials[i].errorMessage = "excepción desconocida";
                    }
                }
            );

            rowStart = rowEnd;
        }

        for (auto& worker : workers)
        {
            worker.join();
        }
    }
}


MandelbrotResult generateMandelbrot(
    const MandelbrotConfig& config,
    const std::atomic<bool>* cancelFlag
)
{
    std::vector<uint8_t> pixels(
        static_cast<size_t>(config.width) * config.height * 3
    );

    // --------------------------------------------------------
    // El cálculo por píxel es independiente, así que repartimos
    // las filas entre varios hilos. Esto es lo que hace viable
    // recalcular el fractal a ~30-60 fps por CPU.
    // --------------------------------------------------------

    const unsigned int hwThreads = std::thread::hardware_concurrency();
    const unsigned int threadCount = std::clamp(
        hwThreads == 0 ? 4u : hwThreads,
        1u,
        static_cast<unsigned int>(config.height)
    );

    std::vector<PartialStats> partials(threadCount);

    if (config.scale < EXTENDED_PRECISION_THRESHOLD)
    {
        runGeneration<DoubleDouble>(
            config, config.centerX, config.centerY,
            threadCount, pixels, partials, cancelFlag
        );
    }
    else
    {
        runGeneration<double>(
            config, approx(config.centerX), approx(config.centerY),
            threadCount, pixels, partials, cancelFlag
        );
    }

    // Ver el comentario de PartialStats::failed: recién acá, de
    // vuelta en un contexto síncrono (ya se hizo join de todos los
    // hilos), es seguro relanzar lo que haya fallado adentro.
    for (const auto& partial : partials)
    {
        if (partial.failed)
        {
            throw std::runtime_error(
                "generateRows falló en un hilo: " + partial.errorMessage
            );
        }
    }

    size_t totalInteresting = 0;

    for (const auto& partial : partials)
    {
        totalInteresting += partial.interestingCount;
    }

    const double totalPixels =
        static_cast<double>(config.width) * config.height;

    return MandelbrotResult
    {
        std::move(pixels),
        static_cast<double>(totalInteresting) / totalPixels
    };
}
