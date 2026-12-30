// Tiempo de generateMandelbrot en vistas fijas de zoom profundo (cadena
// EJS y acercamiento a la minicopia de período 1312), y comparación de
// imágenes entre dos versiones del generador:
//
//   perf [--size AxH] [--threads N] [--repeat N] [--save carpeta]
//   perf --compare carpetaA carpetaB
//
// Por defecto 204x115, 1 hilo, mejor de 3: lo que se usó para medir la
// serie de orden 32 y el interior de la minicopia. Con --save escribe
// cada vista como <carpeta>/<vista>.ppm; --compare cuenta los píxeles
// distintos entre dos corridas guardadas (una optimización que no debe
// cambiar el resultado tiene que dar 0).
#include "fractal/doubledouble.hpp"
#include "fractal/mandelbrot.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
    struct View
    {
        std::string name;
        MandelbrotConfig config;
    };

    std::vector<View> buildViews(int width, int height, unsigned int threads)
    {
        auto at = [&](const BigFloat& cx, const BigFloat& cy, double scale, int iterations)
        {
            MandelbrotConfig c{width, height, cx, cy, scale, iterations, false, 0.0, true, cx, cy};
            c.maxThreads = threads;
            return c;
        };

        // Eslabones de la cadena EJS (TARGETS en main.cpp).
        const DoubleDouble x15(-0.7445398603559084, -2.387348027958069e-17), y15(0.12172377389442482, 4.680418156953238e-18);
        const DoubleDouble x16(-0.7445398603559084, -2.447348027958069e-17), y16(0.12172377389442482, 4.8804181569532374e-18);
        const DoubleDouble x17(-0.7445398603559084, -2.399348027958069e-17), y17(0.12172377389442482, 3.0904181569532373e-18);

        std::vector<View> views;
        views.push_back({"ejs_3e-14", at(BigFloat::fromDoubleDouble(x15), BigFloat::fromDoubleDouble(y15), 3e-14, 8175)});
        views.push_back({"ejs_6e-16", at(BigFloat::fromDoubleDouble(x16), BigFloat::fromDoubleDouble(y16), 6e-16, 12000)});

        // Acercamiento a la minicopia, con su interior conocido (como lo
        // hace main.cpp durante el zoom continuo entre minicopias).
        const MinibrotSearchResult m = findMinibrotInView(
            BigFloat::fromDoubleDouble(x17), BigFloat::fromDoubleDouble(y17), 1.172e-17, 100000);
        if (!m.found)
        {
            std::printf("aviso: no se encontró la minicopia; solo vistas EJS\n");
            return views;
        }

        const BigFloat fx = m.x + BigFloat::fromDouble(m.sizeReal * -0.75);
        const BigFloat fy = m.y + BigFloat::fromDouble(m.sizeImag * -0.75);
        for (double scale : {1e-16, 2e-17, 7e-18, 5.6e-18})
        {
            MandelbrotConfig c = at(fx, fy, scale, 16 * m.period);
            c.hasMinibrot = true;
            c.minibrotX = m.x;
            c.minibrotY = m.y;
            c.minibrotPeriod = m.period;
            c.minibrotSizeReal = m.sizeReal;
            c.minibrotSizeImag = m.sizeImag;
            char name[48];
            std::snprintf(name, sizeof(name), "minicopia%d_%.1e", m.period, scale);
            views.push_back({name, c});
        }
        return views;
    }

    // PPM con la fila 0 arriba (el buffer tiene la fila 0 abajo).
    bool savePpm(const std::string& path, int w, int h, const std::vector<uint8_t>& px)
    {
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) return false;
        std::fprintf(f, "P6\n%d %d\n255\n", w, h);
        for (int y = h - 1; y >= 0; --y) std::fwrite(&px[static_cast<size_t>(y) * w * 3], 1, static_cast<size_t>(w) * 3, f);
        std::fclose(f);
        return true;
    }

    bool loadPpm(const std::string& path, int& w, int& h, std::vector<uint8_t>& px)
    {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        const bool ok = std::fscanf(f, "P6 %d %d 255", &w, &h) == 2 && std::fgetc(f) != EOF;
        if (ok)
        {
            px.resize(static_cast<size_t>(w) * h * 3);
            const bool full = std::fread(px.data(), 1, px.size(), f) == px.size();
            std::fclose(f);
            return full;
        }
        std::fclose(f);
        return false;
    }

    int compare(const std::string& dirA, const std::string& dirB)
    {
        // Mismo orden y nombres que buildViews (el tamaño sale del archivo).
        int different = 0;
        for (const View& v : buildViews(1, 1, 1))
        {
            int wa, ha, wb, hb;
            std::vector<uint8_t> a, b;
            if (!loadPpm(dirA + "/" + v.name + ".ppm", wa, ha, a) || !loadPpm(dirB + "/" + v.name + ".ppm", wb, hb, b))
            {
                std::printf("%-22s falta en alguna carpeta\n", v.name.c_str());
                continue;
            }
            if (wa != wb || ha != hb)
            {
                std::printf("%-22s tamaños distintos (%dx%d y %dx%d)\n", v.name.c_str(), wa, ha, wb, hb);
                ++different;
                continue;
            }
            size_t differ = 0, strong = 0;
            int maxDiff = 0;
            double sum = 0.0;
            for (size_t i = 0; i < a.size(); i += 3)
            {
                int d = 0;
                for (int c = 0; c < 3; ++c) d = std::max(d, std::abs(int(a[i + c]) - int(b[i + c])));
                differ += d > 0;
                strong += d > 8;
                maxDiff = std::max(maxDiff, d);
                sum += d;
            }
            const double pixels = static_cast<double>(wa) * ha;
            std::printf("%-22s distintos %6.2f%%  >8 niveles %6.2f%%  dif. media %.3f  máxima %d\n",
                v.name.c_str(), 100.0 * differ / pixels, 100.0 * strong / pixels, sum / pixels, maxDiff);
            different += differ > 0;
        }
        return different == 0 ? 0 : 1;
    }
}

int main(int argc, char** argv)
{
    int width = 204, height = 115, repeat = 3;
    unsigned int threads = 1;
    std::string saveDir;

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == "--compare" && i + 2 < argc) return compare(argv[i + 1], argv[i + 2]);
        else if (arg == "--size" && hasValue && std::sscanf(argv[i + 1], "%dx%d", &width, &height) == 2) ++i;
        else if (arg == "--threads" && hasValue) threads = static_cast<unsigned int>(std::atoi(argv[++i]));
        else if (arg == "--repeat" && hasValue) repeat = std::max(1, std::atoi(argv[++i]));
        else if (arg == "--save" && hasValue) saveDir = argv[++i];
        else
        {
            std::puts("uso: perf [--size AxH] [--threads N] [--repeat N] [--save carpeta]\n"
                      "     perf --compare carpetaA carpetaB");
            return 1;
        }
    }

    std::printf("%dx%d, %u hilo(s), mejor de %d\n", width, height, threads, repeat);
    double total = 0.0;
    for (const View& v : buildViews(width, height, threads))
    {
        // La primera llamada calcula la órbita de referencia (queda en
        // caché): se informa aparte, las siguientes miden solo los píxeles.
        const MandelbrotResult warm = generateMandelbrot(v.config);
        double best = 1e300;
        MandelbrotResult r;
        for (int k = 0; k < repeat; ++k)
        {
            const auto t0 = std::chrono::steady_clock::now();
            r = generateMandelbrot(v.config);
            best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
        }
        total += best;
        std::printf("%-22s it=%-6d %8.1f ms   (órbita nueva %.1f ms, interesante %.3f)\n",
            v.name.c_str(), v.config.maxIterations, best * 1e3, warm.referenceSeconds * 1e3, r.interestingFraction);
        if (!saveDir.empty() && !savePpm(saveDir + "/" + v.name + ".ppm", width, height, r.pixels))
        {
            std::printf("no pude escribir en %s\n", saveDir.c_str());
        }
    }
    std::printf("total %.1f ms\n", total * 1e3);
    return 0;
}
