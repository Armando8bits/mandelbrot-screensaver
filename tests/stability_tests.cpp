// Pruebas de estabilidad del generador: misma entrada, misma salida
// (determinismo, interior estable, sin deriva de color), en el camino
// double y en el de perturbación. Objetivo stability_tests de CMake
// (opción FRACTAL_BUILD_TESTS); devuelve 1 si alguna falla.
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "fractal/mandelbrot.hpp"

namespace
{
    int failures = 0;

    void check(bool ok, const std::string& name, const std::string& detail)
    {
        std::printf("[%s] %s — %s\n", ok ? "PASS" : "FAIL", name.c_str(), detail.c_str());
        if (!ok) failures++;
    }

    MandelbrotConfig configAt(const DoubleDouble& cx, const DoubleDouble& cy, double scale, int width, int height)
    {
        const int maxIt = static_cast<int>(std::min(6000.0, 150.0 + 90.0 * std::log2(3.2 / scale)));
        return MandelbrotConfig{width, height, BigFloat::fromDoubleDouble(cx), BigFloat::fromDoubleDouble(cy), scale, maxIt, true};
    }

    // Pixel-level: cuántos píxeles difieren y cuántos cambian mucho.
    void compare(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, size_t& differ, size_t& strong)
    {
        differ = 0;
        strong = 0;
        for (size_t i = 0; i < a.size(); i += 3)
        {
            int d = 0;
            for (int c = 0; c < 3; ++c)
            {
                d = std::max(d, std::abs(int(a[i + c]) - int(b[i + c])));
            }
            if (d > 0) differ++;
            if (d > 8) strong++;
        }
    }
}

int main()
{
    const int W = 683;
    const int H = 384;

    // Encuadre general (camino double) y profundo (camino perturbación).
    struct Case { const char* name; DoubleDouble cx; DoubleDouble cy; double scale; };
    const Case cases[] = {
        { "seahorse_0.01", DoubleDouble(-0.743643887037151, 7.923796441900777e-18),
                           DoubleDouble(0.13182590420533, 3.245485645493318e-18), 0.01 },
        { "ejs_1e-12", DoubleDouble(-0.7445398603559061, 3.568047047010623e-17),
                       DoubleDouble(0.1217237738944253, -5.042155116552749e-18), 1e-12 },
    };

    for (const Case& c : cases)
    {
        const MandelbrotConfig cfg = configAt(c.cx, c.cy, c.scale, W, H);

        // Varias llamadas con la misma configuración, como ocurre entre fotogramas
        // de una pantalla quieta.
        const MandelbrotResult r1 = generateMandelbrot(cfg);
        const MandelbrotResult r2 = generateMandelbrot(cfg);
        const MandelbrotResult r3 = generateMandelbrot(cfg);

        size_t differ12 = 0, strong12 = 0, differ23 = 0, strong23 = 0;
        compare(r1.pixels, r2.pixels, differ12, strong12);
        compare(r2.pixels, r3.pixels, differ23, strong23);

        const double pct12 = 100.0 * differ12 / (W * H);
        const double pct23 = 100.0 * differ23 / (W * H);

        // 1) Determinismo: misma entrada, misma salida.
        check(differ12 == 0 && differ23 == 0,
              std::string("determinismo ") + c.name,
              "píxeles distintos entre llamadas idénticas: " + std::to_string(pct12) + "% y " + std::to_string(pct23) + "%");

        // 2) Clasificación del interior (negro) estable entre llamadas.
        size_t interiorChanged = 0;
        for (size_t i = 0; i < r1.pixels.size(); i += 3)
        {
            const bool b1 = r1.pixels[i] == 0 && r1.pixels[i + 1] == 0 && r1.pixels[i + 2] == 0;
            const bool b2 = r2.pixels[i] == 0 && r2.pixels[i + 1] == 0 && r2.pixels[i + 2] == 0;
            if (b1 != b2) interiorChanged++;
        }
        check(interiorChanged == 0,
              std::string("interior estable ") + c.name,
              "píxeles que cambian de negro a color entre llamadas: " + std::to_string(interiorChanged));

        // 3) Deriva de color: fuertes cambios entre llamadas idénticas (>8 niveles).
        check(strong12 == 0 && strong23 == 0,
              std::string("sin deriva de color ") + c.name,
              "píxeles con cambio >8 niveles: " + std::to_string(strong12) + " y " + std::to_string(strong23));
    }

    std::printf("\n%d fallo(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
