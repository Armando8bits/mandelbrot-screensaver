#pragma once

#include <cstdint>
#include <string>
#include <vector>

// --------------------------------------------------------------
// Fuente mínima estilo "7 segmentos" (como un reloj digital o una
// calculadora) para el overlay de diagnóstico (ver
// Renderer::render): dígitos 0-9, un puñado de símbolos (. - + :)
// y las pocas letras que hacen falta para las etiquetas "Z:" (zoom)
// y el exponente científico "e" de la notación %e (ver el formato
// de las cadenas en main.cpp). No es una fuente de propósito
// general — alcanza y sobra para mostrar números, y evita traer
// una biblioteca de fuentes o un atlas de glifos para un HUD tan
// chico.
// --------------------------------------------------------------

namespace overlayfont
{
    // Tamaño de la celda de un dígito en unidades locales
    // arbitrarias (se reescalan en appendGlyph): más alto que
    // ancho, como un dígito de 7 segmentos real. Y crece hacia
    // arriba (0 = base del dígito), igual que en NDC — así
    // convertir a coordenadas de pantalla más adelante (ver
    // Renderer::drawOverlay) es un escalado lineal directo, sin
    // invertir ningún eje.
    constexpr float GLYPH_WIDTH = 1.2f;
    constexpr float GLYPH_HEIGHT = 2.0f;

    // Cuánto avanza el cursor horizontal por carácter, en las
    // mismas unidades locales: los separadores angostos (. : y el
    // espacio) ocupan menos que un dígito completo.
    constexpr float DIGIT_ADVANCE = GLYPH_WIDTH + 0.35f;
    constexpr float NARROW_ADVANCE = 0.55f;

    struct Rect
    {
        float x0;
        float y0;
        float x1;
        float y1;
    };

    // Segmentos a,b,c,d,e,f,g en el orden clásico de un display de
    // 7 segmentos:
    //    _a_
    //   f   b
    //    _g_
    //   e   c
    //    _d_
    constexpr Rect SEGMENT_A{ 0.15f, 1.78f, 1.05f, 2.00f };
    constexpr Rect SEGMENT_B{ 0.98f, 1.00f, 1.20f, 1.89f };
    constexpr Rect SEGMENT_C{ 0.98f, 0.11f, 1.20f, 1.00f };
    constexpr Rect SEGMENT_D{ 0.15f, 0.00f, 1.05f, 0.22f };
    constexpr Rect SEGMENT_E{ 0.00f, 0.11f, 0.22f, 1.00f };
    constexpr Rect SEGMENT_F{ 0.00f, 1.00f, 0.22f, 1.89f };
    constexpr Rect SEGMENT_G{ 0.15f, 0.89f, 1.05f, 1.11f };

    constexpr uint8_t SEG_A = 1u << 0;
    constexpr uint8_t SEG_B = 1u << 1;
    constexpr uint8_t SEG_C = 1u << 2;
    constexpr uint8_t SEG_D = 1u << 3;
    constexpr uint8_t SEG_E = 1u << 4;
    constexpr uint8_t SEG_F = 1u << 5;
    constexpr uint8_t SEG_G = 1u << 6;

    // Máscara de segmentos "encendidos" por carácter. 0 para
    // cualquier carácter sin mapeo acá: se resuelve aparte (. - +
    // : y espacio, ver appendGlyph) o simplemente no dibuja nada,
    // sin romper el resto de la línea.
    inline uint8_t digitSegmentMask(char c)
    {
        switch (c)
        {
            case '0': return SEG_A | SEG_B | SEG_C | SEG_D | SEG_E | SEG_F;
            case '1': return SEG_B | SEG_C;
            case '2': return SEG_A | SEG_B | SEG_G | SEG_E | SEG_D;
            case '3': return SEG_A | SEG_B | SEG_G | SEG_C | SEG_D;
            case '4': return SEG_F | SEG_G | SEG_B | SEG_C;
            case '5': return SEG_A | SEG_F | SEG_G | SEG_C | SEG_D;
            case '6': return SEG_A | SEG_F | SEG_G | SEG_E | SEG_C | SEG_D;
            case '7': return SEG_A | SEG_B | SEG_C;
            case '8': return SEG_A | SEG_B | SEG_C | SEG_D | SEG_E | SEG_F | SEG_G;
            case '9': return SEG_A | SEG_B | SEG_C | SEG_D | SEG_F | SEG_G;
            case 'C': return SEG_A | SEG_F | SEG_E | SEG_D;
            case 'e':
            case 'E': return SEG_A | SEG_F | SEG_G | SEG_E | SEG_D;
            case 'Z': return SEG_A | SEG_B | SEG_G | SEG_E | SEG_D;
            default: return 0;
        }
    }

    // Agrega los dos triángulos (6 vértices, x,y intercalados) de
    // un rectángulo local a outVertices, ya en espacio de píxeles.
    inline void appendRectPixels(
        const Rect& local,
        float originX,
        float originY,
        float pixelsPerUnit,
        std::vector<float>& outVertices
    )
    {
        const float x0 = originX + local.x0 * pixelsPerUnit;
        const float x1 = originX + local.x1 * pixelsPerUnit;
        const float y0 = originY + local.y0 * pixelsPerUnit;
        const float y1 = originY + local.y1 * pixelsPerUnit;

        const float quad[12] =
        {
            x0, y0,  x1, y0,  x1, y1,
            x0, y0,  x1, y1,  x0, y1
        };

        outVertices.insert(outVertices.end(), quad, quad + 12);
    }

    // Dibuja un carácter con esquina inferior izquierda en
    // (originX, originY) [espacio de píxeles] y la altura dada, y
    // devuelve cuánto avanzar el cursor horizontal para el próximo
    // carácter. Un carácter sin glifo soportado no dibuja nada y
    // avanza como un espacio angosto — preferible a romper el
    // layout del overlay por algún carácter inesperado en el
    // string ya formateado por snprintf (ver main.cpp).
    inline float appendGlyph(
        char c,
        float originX,
        float originY,
        float pixelHeight,
        std::vector<float>& outVertices
    )
    {
        const float pixelsPerUnit = pixelHeight / GLYPH_HEIGHT;

        if (c == ' ')
        {
            return NARROW_ADVANCE * pixelsPerUnit;
        }

        if (c == '.')
        {
            appendRectPixels(
                Rect{0.10f, 0.00f, 0.32f, 0.22f}, originX, originY, pixelsPerUnit, outVertices
            );
            return NARROW_ADVANCE * pixelsPerUnit;
        }

        if (c == ':')
        {
            appendRectPixels(
                Rect{0.10f, 1.30f, 0.32f, 1.52f}, originX, originY, pixelsPerUnit, outVertices
            );
            appendRectPixels(
                Rect{0.10f, 0.55f, 0.32f, 0.77f}, originX, originY, pixelsPerUnit, outVertices
            );
            return NARROW_ADVANCE * pixelsPerUnit;
        }

        if (c == '-')
        {
            appendRectPixels(SEGMENT_G, originX, originY, pixelsPerUnit, outVertices);
            return DIGIT_ADVANCE * pixelsPerUnit;
        }

        if (c == '+')
        {
            // "+" no existe en un display de 7 segmentos real: se
            // arma a propósito combinando la barra media (g) con
            // una barra vertical central de altura completa.
            appendRectPixels(SEGMENT_G, originX, originY, pixelsPerUnit, outVertices);
            appendRectPixels(
                Rect{0.49f, 0.00f, 0.71f, 2.00f}, originX, originY, pixelsPerUnit, outVertices
            );
            return DIGIT_ADVANCE * pixelsPerUnit;
        }

        const uint8_t mask = digitSegmentMask(c);

        if (mask == 0)
        {
            return NARROW_ADVANCE * pixelsPerUnit;
        }

        if (mask & SEG_A) appendRectPixels(SEGMENT_A, originX, originY, pixelsPerUnit, outVertices);
        if (mask & SEG_B) appendRectPixels(SEGMENT_B, originX, originY, pixelsPerUnit, outVertices);
        if (mask & SEG_C) appendRectPixels(SEGMENT_C, originX, originY, pixelsPerUnit, outVertices);
        if (mask & SEG_D) appendRectPixels(SEGMENT_D, originX, originY, pixelsPerUnit, outVertices);
        if (mask & SEG_E) appendRectPixels(SEGMENT_E, originX, originY, pixelsPerUnit, outVertices);
        if (mask & SEG_F) appendRectPixels(SEGMENT_F, originX, originY, pixelsPerUnit, outVertices);
        if (mask & SEG_G) appendRectPixels(SEGMENT_G, originX, originY, pixelsPerUnit, outVertices);

        return DIGIT_ADVANCE * pixelsPerUnit;
    }

    // Agrega una línea completa de texto, devolviendo el ancho
    // total avanzado en píxeles (para que quien llama pueda dibujar
    // un fondo del tamaño justo).
    inline float appendLine(
        const std::string& text,
        float originX,
        float originY,
        float pixelHeight,
        std::vector<float>& outVertices
    )
    {
        float cursor = originX;

        for (char c : text)
        {
            cursor += appendGlyph(c, cursor, originY, pixelHeight, outVertices);
        }

        return cursor - originX;
    }
}
