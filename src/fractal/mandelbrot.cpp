#include "mandelbrot.hpp"

#include <algorithm>
#include <cmath>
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
    };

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

    EscapeResult computeEscape(double x, double y, int maxIterations)
    {
        if (isInsideMainBulbs(x, y))
        {
            return EscapeResult{maxIterations, 0.0, 0.0};
        }

        double zx = 0.0;
        double zy = 0.0;

        int iteration = 0;

        while (
            zx * zx + zy * zy <= 4.0 &&
            iteration < maxIterations
        )
        {
            const double newZx = zx * zx - zy * zy + x;
            const double newZy = 2.0 * zx * zy + y;

            zx = newZx;
            zy = newZy;

            ++iteration;
        }

        return EscapeResult{iteration, zx, zy};
    }

    // "Escape suavizado" clásico: en vez del conteo entero de
    // iteraciones, usa cuánto se pasó del radio de escape para
    // eliminar el bandeado y revelar el detalle fino del borde.
    // t = 1.0 para puntos interiores (nunca escapan): los
    // factores (1 - t) de la paleta los dejan en negro.
    double escapeToT(const EscapeResult& escape, int maxIterations)
    {
        if (escape.iteration >= maxIterations)
        {
            return 1.0;
        }

        const double logZn =
            std::log(escape.zx * escape.zx + escape.zy * escape.zy) / 2.0;

        const double nu =
            std::log(logZn / std::log(2.0)) / std::log(2.0);

        const double smoothIteration = escape.iteration + 1.0 - nu;

        return std::clamp(
            smoothIteration / maxIterations,
            0.0,
            1.0
        );
    }

    void generateRows(
        const MandelbrotConfig& config,
        int rowStart,
        int rowEnd,
        std::vector<uint8_t>& pixels,
        PartialStats& stats
    )
    {
        const int width = config.width;
        const int height = config.height;

        const double aspectRatio =
            static_cast<double>(width) /
            static_cast<double>(height);

        const double xMin =
            config.centerX - config.scale * aspectRatio;

        const double xMax =
            config.centerX + config.scale * aspectRatio;

        const double yMin =
            config.centerY - config.scale;

        const double yMax =
            config.centerY + config.scale;

        const double dx = (xMax - xMin) / width;
        const double dy = (yMax - yMin) / height;

        size_t localInterestingCount = 0;

        for (int py = rowStart; py < rowEnd; ++py)
        {
            const double y = yMin + (static_cast<double>(py) / height) * (yMax - yMin);

            for (int px = 0; px < width; ++px)
            {
                const double x = xMin + (static_cast<double>(px) / width) * (xMax - xMin);

                const EscapeResult centerEscape = computeEscape(x, y, config.maxIterations);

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
                    centerEscape.iteration >= 4 &&
                    centerEscape.iteration < config.maxIterations;

                double t = escapeToT(centerEscape, config.maxIterations);

                if (isNearBoundary)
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

                        t += escapeToT(sample, config.maxIterations);
                    }

                    t *= 0.25;

                    ++localInterestingCount;
                }

                const uint8_t r = static_cast<uint8_t>(
                    9.0 * (1.0 - t) * t * t * t * 255
                );

                const uint8_t g = static_cast<uint8_t>(
                    15.0 * (1.0 - t) *
                    (1.0 - t) * t * t * 255
                );

                const uint8_t b = static_cast<uint8_t>(
                    8.5 * (1.0 - t) *
                    (1.0 - t) *
                    (1.0 - t) *
                    t * 255
                );

                const int index = (py * width + px) * 3;

                pixels[index + 0] = r;
                pixels[index + 1] = g;
                pixels[index + 2] = b;
            }
        }

        stats.interestingCount = localInterestingCount;
    }
}


MandelbrotResult generateMandelbrot(
    const MandelbrotConfig& config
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

    if (threadCount <= 1)
    {
        generateRows(config, 0, config.height, pixels, partials[0]);
    }
    else
    {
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

            workers.emplace_back(
                generateRows,
                std::cref(config),
                rowStart,
                rowEnd,
                std::ref(pixels),
                std::ref(partials[i])
            );

            rowStart = rowEnd;
        }

        for (auto& worker : workers)
        {
            worker.join();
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
