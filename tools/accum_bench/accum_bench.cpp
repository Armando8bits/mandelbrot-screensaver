// Banco de prueba del renderer real: secuencia de zoom controlada con
// cuadros reales, acumulación en la GPU (ventana oculta) y lectura del
// resultado.
//   accum_bench <prefijo> <rs> <zoom_por_cuadro> <cuadros> <scale_final>
//               <giro_grados> <mover_centro 0/1> [referencia.ppm]
// Escribe <prefijo>_acum.ppm (con acumulación), <prefijo>_base.ppm (el
// último cuadro estirado) y <prefijo>_ideal.ppm (todos los píxeles).
// Con referencia.ppm (de reference_image a escala 6e-16) los cuadros se
// muestrean de esa imagen en lugar de calcularse: colores fijos, para
// aislar la acumulación del fractal. Ejemplo de lo medido para la trama:
//   accum_bench g17 0.17 1.045 40 1e-15 30 0
// Variable de entorno B_STRIDE: paso fijo en la secuencia de Halton.
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include "fractal/mandelbrot.hpp"
#include "fractal/doubledouble.hpp"
#include "renderer/renderer.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static double halton(int i, int b) { double r = 0, f = 1.0 / b; while (i > 0) { r += f * (i % b); i /= b; f /= b; } return r - 0.5; }

static void savePpm(const std::string& path, int w, int h, const std::vector<unsigned char>& rgba)
{
    FILE* f = fopen(path.c_str(), "wb"); fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; --y) for (int x = 0; x < w; ++x) fwrite(&rgba[((size_t)y * w + x) * 4], 1, 3, f);
    fclose(f);
}

int main(int argc, char** argv)
{
    const std::string out = argv[1];
    const double rs = atof(argv[2]), zpf = atof(argv[3]);
    const int frames = atoi(argv[4]);
    const double finalScale = atof(argv[5]);
    const double rotation = atof(argv[6]) * 3.14159265358979323846 / 180.0;
    const bool moveCenter = atoi(argv[7]) != 0;
    if (argc < 8) { puts("uso: accum_bench <prefijo> <rs> <zoom_por_cuadro> <cuadros> <scale_final> <giro_grados> <mover_centro> [referencia.ppm]"); return 1; }
    // con referencia: cuadros muestreados de esa imagen (colores fijos), como accum_sim.py
    const bool fromGt = argc > 8;
    int gw = 0, gh = 0; std::vector<unsigned char> gt;
    if (fromGt)
    {
        FILE* g = fopen(argv[8], "rb");
        if (!g || fscanf(g, "P6 %d %d 255", &gw, &gh) != 2) { printf("no pude leer %s\n", argv[8]); return 1; }
        fgetc(g);
        gt.resize((size_t)gw * gh * 3);
        const bool complete = fread(gt.data(), 1, gt.size(), g) == gt.size();
        fclose(g);
        if (!complete) { printf("%s está incompleto\n", argv[8]); return 1; }
    }
    const double gtScale = 6e-16;
    auto gtSample = [&](double wx, double wy, unsigned char* o)
    {
        // gt: fila 0 arriba; medio alto = gtScale; centro = referencia
        const double fx = (wx / gtScale + (double)gw / gh) * gh / 2.0 - 0.5;
        const double fy = (1.0 - wy / gtScale) * gh / 2.0 - 0.5;
        int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy); double ax = fx - x0, ay = fy - y0;
        for (int c = 0; c < 3; ++c)
        {
            auto at = [&](int x, int y) { x = x < 0 ? 0 : (x >= gw ? gw - 1 : x); y = y < 0 ? 0 : (y >= gh ? gh - 1 : y); return (double)gt[((size_t)y * gw + x) * 3 + c]; };
            o[c] = (unsigned char)std::lround(at(x0, y0) * (1 - ax) * (1 - ay) + at(x0 + 1, y0) * ax * (1 - ay) + at(x0, y0 + 1) * (1 - ax) * ay + at(x0 + 1, y0 + 1) * ax * ay);
        }
    };
    auto gtFrame = [&](int w, int h, double s, double jx, double jy, double offX, double offY)
    {
        std::vector<uint8_t> px((size_t)w * h * 3);
        const double af = (double)w / h, st = 2.0 * s / h;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x)
            gtSample(offX - s * af + (x + jx) * st, offY - s + (y + jy) * st, &px[((size_t)y * w + x) * 3]);
        return px;
    };
    const int SW = 1366, SH = 768;
    const int it = 12000;

    glfwInit();
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3); glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE); glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* win = glfwCreateWindow(SW, SH, "bench", nullptr, nullptr);
    glfwMakeContextCurrent(win);
    glewExperimental = GL_TRUE; glewInit();

    unsigned int tex, fbo;
    glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, SW, SH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, SW, SH);

    Renderer accum(SW, SH), plain(SW, SH);

    const DoubleDouble cx(-0.7445398603559084, -2.447348027958069e-17);
    const DoubleDouble cy(0.12172377389442482, 4.8804181569532374e-18);
    const BigFloat refX = BigFloat::fromDoubleDouble(cx), refY = BigFloat::fromDoubleDouble(cy);

    const int wf = (int)(SW * rs), hf = (int)(SH * rs);
    double prevScale = 0; BigFloat prevX, prevY;
    int idx = 1;
    std::vector<uint8_t> lastPlain;
    for (int f = 0; f < frames; ++f)
    {
        const double s = finalScale * std::pow(zpf, frames - 1 - f);
        // centro: fijo, o deslizándose hacia la referencia (como una transición de eslabón)
        const double drift = moveCenter ? (frames - 1 - f) * 0.02 * s : 0.0;
        const BigFloat centerX = refX + BigFloat::fromDouble(drift), centerY = refY + BigFloat::fromDouble(-0.5 * drift);
        const double jx = halton(idx, 2), jy = halton(idx, 3); idx += getenv("B_STRIDE") ? atoi(getenv("B_STRIDE")) : 3 + (f * 7) % 4;
        const double step = 2.0 * s / hf;
        const double ox = jx * step, oy = jy * step;
        const BigFloat jcx = centerX + BigFloat::fromDouble(ox * std::cos(rotation) - oy * std::sin(rotation));
        const BigFloat jcy = centerY + BigFloat::fromDouble(ox * std::sin(rotation) + oy * std::cos(rotation));
        MandelbrotConfig cfg{wf, hf, jcx, jcy, s, it, false, rotation, true, refX, refY};
        MandelbrotResult r;
        if (fromGt) r.pixels = gtFrame(wf, hf, s, jx, jy, drift, -0.5 * drift); else r = generateMandelbrot(cfg);

        float ratio = 1, ou = 0, ov = 0; bool reset = prevScale <= 0;
        if (!reset)
        {
            const double dx = (centerX - prevX).toDouble(), dy = (centerY - prevY).toDouble();
            const double lx = dx * std::cos(rotation) + dy * std::sin(rotation);
            const double ly = -dx * std::sin(rotation) + dy * std::cos(rotation);
            ratio = (float)(s / prevScale);
            ou = (float)(lx / (2.0 * prevScale * SW / SH)); ov = (float)(ly / (2.0 * prevScale));
        }
        glFinish(); double ta = glfwGetTime();
        accum.accumulateFrame(wf, hf, r.pixels, (float)jx, (float)jy, ratio, ou, ov, reset, 1.0f);
        glFinish(); if (f > 0) printf("acumular %.2f ms\n", (glfwGetTime() - ta) * 1000.0);
        prevScale = s; prevX = centerX; prevY = centerY;

        if (f == frames - 1)
        {
            MandelbrotConfig c0{wf, hf, centerX, centerY, s, it, false, rotation, true, refX, refY};
            plain.updateTexture(wf, hf, fromGt ? gtFrame(wf, hf, s, 0, 0, drift, -0.5 * drift) : generateMandelbrot(c0).pixels);
            std::vector<unsigned char> px((size_t)SW * SH * 4);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo); glViewport(0, 0, SW, SH);
            accum.render(1.0f, 1.0f, "", "", 1.0f);
            glReadPixels(0, 0, SW, SH, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            savePpm(out + "_acum.ppm", SW, SH, px);
            plain.render(1.0f, 1.0f, "", "", 1.0f);
            glReadPixels(0, 0, SW, SH, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            savePpm(out + "_base.ppm", SW, SH, px);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            // referencia: todos los píxeles calculados, en la vista final
            MandelbrotConfig gtc{SW, SH, centerX, centerY, s, it, false, rotation, true, refX, refY};
            MandelbrotResult g;
            if (fromGt) { g.pixels.resize((size_t)SW * SH * 3); for (int y = 0; y < SH; ++y) for (int x = 0; x < SW; ++x) gtSample(drift + ((x + 0.5) / SW - 0.5) * 2 * s * SW / SH, -0.5 * drift + ((y + 0.5) / SH - 0.5) * 2 * s, &g.pixels[((size_t)y * SW + x) * 3]); }
            else g = generateMandelbrot(gtc);
            FILE* fo = fopen((out + "_ideal.ppm").c_str(), "wb"); fprintf(fo, "P6\n%d %d\n255\n", SW, SH);
            for (int y = SH - 1; y >= 0; --y) fwrite(&g.pixels[(size_t)y * SW * 3], 1, (size_t)SW * 3, fo);
            fclose(fo);
        }
    }
    printf("ok %dx%d\n", wf, hf);
    glfwTerminate();
}
