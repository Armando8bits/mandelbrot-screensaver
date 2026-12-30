#pragma once

#include <array>
#include <cmath>
#include <cstdint>

// --------------------------------------------------------------
// Paleta de color del fractal.
//
// La paleta se elige sin recompilar, en la ventana de
// configuración del protector (botón "Configuración" del selector
// de Windows). Para agregar o cambiar paletas, este es el único
// archivo que hace falta tocar (y recompilar). El resto del
// código (mandelbrot.cpp) solo pide "el color que corresponde a
// esta posición en el ciclo" — de dónde sale ese color es
// responsabilidad exclusiva de este archivo.
//
// El formato es una lista de "stops" en hex (0xRRGGBB, como un
// gradiente CSS) en vez de fórmulas trigonométricas: para probar
// un color distinto alcanza con cambiar un hex y recompilar, sin
// tener que entender cómo se genera el ciclo.
// --------------------------------------------------------------

struct PaletteColor
{
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

namespace palette
{
    constexpr PaletteColor fromHex(uint32_t hex)
    {
        return PaletteColor
        {
            static_cast<uint8_t>((hex >> 16) & 0xFF),
            static_cast<uint8_t>((hex >> 8) & 0xFF),
            static_cast<uint8_t>(hex & 0xFF)
        };
    }
}

// ----------------------------------------------------------------------
// Paletas sugeridas
//
// Los stops se recorren en orden y el ciclo se cierra solo (el
// último stop enlaza de nuevo con el primero), así que conviene
// que ambos combinen bien entre sí. Todas evitan a propósito el
// arcoíris de matices equiespaciados (rojo-verde-azul a 120°):
// una familia de colores más acotada (análogos o un duotono) se
// ve más "diseñada" que un arcoíris completo, y de paso amortigua
// los saltos de matiz entre píxeles vecinos que motivaron este
// cambio (ver HUE_CYCLES_PER_DECADE más abajo).
// ----------------------------------------------------------------------

// AURORA — activa por defecto. Fría y saturada (índigo → petróleo
// → turquesa → lavanda) con un único acento cálido (coral) que
// aparece una vez por ciclo a modo de highlight. Es la familia de
// colores de gradientes de producto tech actuales (Stripe, Linear,
// Vercel): combina bien lo oscuro/frío de fondo con un toque cálido
// puntual sin volverse un arcoíris.
constexpr std::array<PaletteColor, 5> PALETTE_AURORA =
{{
    palette::fromHex(0x0B1021), // índigo casi negro — "vacío" del fondo
    palette::fromHex(0x1B4B66), // petróleo
    palette::fromHex(0x2EC4B6), // turquesa
    palette::fromHex(0x9B8CF2), // lavanda
    palette::fromHex(0xFF6F91), // coral — el único acento cálido
}};

// SUNSET — cálida y terrosa (púrpura → magenta → naranja quemado →
// dorado → dorado pálido). Ánimo más "analógico"/hogareño que
// Aurora, sin salir nunca de la familia rojo-naranja-dorado.
constexpr std::array<PaletteColor, 5> PALETTE_SUNSET =
{{
    palette::fromHex(0x120E1F),
    palette::fromHex(0x4A1942),
    palette::fromHex(0xC44536),
    palette::fromHex(0xF2A65A),
    palette::fromHex(0xFFE3A3),
}};

// DEEP_OCEAN — monocromática (una sola familia de azules, de
// marino casi negro a espuma casi blanca). La opción más
// conservadora de las cuatro: al no salir nunca del azul, es la
// que menos salto de matiz puede producir entre píxeles vecinos.
// Preferirla si con Aurora todavía se nota parpadeo de color
// molesto a zoom profundo.
constexpr std::array<PaletteColor, 4> PALETTE_DEEP_OCEAN =
{{
    palette::fromHex(0x020617),
    palette::fromHex(0x0B3D5C),
    palette::fromHex(0x1697A6),
    palette::fromHex(0xB8FFF9),
}};

// EMBER — el clásico "fuego" (negro → rojo → naranja → ámbar →
// crema) que se ve en muchos renders de Mandelbrot de toda la
// vida. Muy reconocible; es la más parecida a un arcoíris de las
// cuatro (recorre más distancia de matiz), así que para minimizar
// parpadeo conviene Aurora o Deep Ocean antes que esta.
constexpr std::array<PaletteColor, 5> PALETTE_EMBER =
{{
    palette::fromHex(0x0D0400),
    palette::fromHex(0x6B0F1A),
    palette::fromHex(0xC1440E),
    palette::fromHex(0xF6A21E),
    palette::fromHex(0xFFF4D6),
}};

// Verdes de bosque (casi negro → verde hoja → amarillo pálido).
// Natural y tranquila, sin ningún tono frío.
constexpr std::array<PaletteColor, 5> PALETTE_BOSQUE =
{{
    palette::fromHex(0x06110B), // verde casi negro
    palette::fromHex(0x1E4D2B), // verde musgo
    palette::fromHex(0x5C9E44), // verde hoja
    palette::fromHex(0xC8E07A), // lima pálido
    palette::fromHex(0xF4F1C9), // amarillo crema
}};

// Synthwave (violeta → magenta → cian): la de más contraste de
// todas, con dos acentos saturados opuestos.
constexpr std::array<PaletteColor, 5> PALETTE_NEON =
{{
    palette::fromHex(0x0D0221), // violeta casi negro
    palette::fromHex(0x3B0F70), // violeta
    palette::fromHex(0xD62AD0), // magenta
    palette::fromHex(0x00E5FF), // cian
    palette::fromHex(0xF6F7D7), // blanco cálido
}};

// Oro sobre tinta (negro → bronce → dorado → crema).
constexpr std::array<PaletteColor, 5> PALETTE_ORO =
{{
    palette::fromHex(0x0A0806), // tinta
    palette::fromHex(0x3A2A0B), // bronce oscuro
    palette::fromHex(0x9C6B1E), // bronce
    palette::fromHex(0xE8C268), // dorado
    palette::fromHex(0xFFF6D8), // crema
}};

// Monocromo frío (negro → pizarra → blanco azulado): sin color,
// el relieve del sombreado es lo que más se luce.
constexpr std::array<PaletteColor, 4> PALETTE_PLATA =
{{
    palette::fromHex(0x000000), // negro
    palette::fromHex(0x2E3440), // pizarra
    palette::fromHex(0x8C96A3), // gris acero
    palette::fromHex(0xECEFF4), // blanco frío
}};

// Tonos empolvados (ciruela → rosa viejo → durazno).
constexpr std::array<PaletteColor, 5> PALETTE_ROSA =
{{
    palette::fromHex(0x1A1423), // ciruela casi negro
    palette::fromHex(0x6D597A), // malva
    palette::fromHex(0xB56576), // rosa viejo
    palette::fromHex(0xE56B6F), // coral
    palette::fromHex(0xEAAC8B), // durazno
}};

// Aurora boreal (petróleo → verde agua → menta).
constexpr std::array<PaletteColor, 5> PALETTE_BOREAL =
{{
    palette::fromHex(0x020B14), // azul noche
    palette::fromHex(0x0B3B3C), // petróleo
    palette::fromHex(0x1FAB89), // verde agua
    palette::fromHex(0x9DF3C4), // menta
    palette::fromHex(0xE0FFF4), // blanco verdoso
}};

// Vino (bordó → granate → rosa pálido).
constexpr std::array<PaletteColor, 5> PALETTE_VINO =
{{
    palette::fromHex(0x12030A), // bordó casi negro
    palette::fromHex(0x4A0E2E), // bordó
    palette::fromHex(0x8E1B3A), // granate
    palette::fromHex(0xD9576B), // rosa
    palette::fromHex(0xF7C6C7), // rosa pálido
}};

// La paleta "clásica" de los renders de Mandelbrot (azul →
// blanco → naranja). Muy viva, pero salta entre colores muy
// distintos: es de las que más "hierven" en el zoom profundo.
constexpr std::array<PaletteColor, 5> PALETTE_CLASICO =
{{
    palette::fromHex(0x000764), // azul marino
    palette::fromHex(0x206BCB), // azul
    palette::fromHex(0xEDFFFF), // blanco
    palette::fromHex(0xFFAA00), // naranja
    palette::fromHex(0x000200), // negro
}};

// Psicodélica: todo el círculo de color, muy saturado (magenta →
// naranja → amarillo → verde → turquesa → azul → violeta). Elegida
// a propósito para el efecto contrario al resto: la que más cambia
// de color entre píxeles vecinos y la que más "hierve" en el zoom
// profundo.
constexpr std::array<PaletteColor, 7> PALETTE_PSICODELICA =
{{
    palette::fromHex(0xFF006E), // magenta
    palette::fromHex(0xFB5607), // naranja
    palette::fromHex(0xFFBE0B), // amarillo
    palette::fromHex(0x8AC926), // verde
    palette::fromHex(0x00F5D4), // turquesa
    palette::fromHex(0x3A86FF), // azul
    palette::fromHex(0x8338EC), // violeta
}};

// Paletas elegibles desde la ventana de configuración del
// protector (ver src/settings.cpp), por índice: es el número que se
// guarda en el registro, así que una paleta nueva va al final para
// no cambiar el significado de los índices ya guardados. La 0 es la
// de siempre (Deep Ocean).
constexpr int PALETTE_COUNT = 13;

struct PaletteStops
{
    const PaletteColor* colors;
    size_t count;
};

inline PaletteStops paletteStops(int index)
{
    switch (index)
    {
    case 1:
        return PaletteStops{PALETTE_AURORA.data(), PALETTE_AURORA.size()};
    case 2:
        return PaletteStops{PALETTE_SUNSET.data(), PALETTE_SUNSET.size()};
    case 3:
        return PaletteStops{PALETTE_EMBER.data(), PALETTE_EMBER.size()};
    case 4:
        return PaletteStops{PALETTE_BOSQUE.data(), PALETTE_BOSQUE.size()};
    case 5:
        return PaletteStops{PALETTE_NEON.data(), PALETTE_NEON.size()};
    case 6:
        return PaletteStops{PALETTE_ORO.data(), PALETTE_ORO.size()};
    case 7:
        return PaletteStops{PALETTE_PLATA.data(), PALETTE_PLATA.size()};
    case 8:
        return PaletteStops{PALETTE_ROSA.data(), PALETTE_ROSA.size()};
    case 9:
        return PaletteStops{PALETTE_BOREAL.data(), PALETTE_BOREAL.size()};
    case 10:
        return PaletteStops{PALETTE_VINO.data(), PALETTE_VINO.size()};
    case 11:
        return PaletteStops{PALETTE_CLASICO.data(), PALETTE_CLASICO.size()};
    case 12:
        return PaletteStops{PALETTE_PSICODELICA.data(), PALETTE_PSICODELICA.size()};
    default:
        return PaletteStops{PALETTE_DEEP_OCEAN.data(), PALETTE_DEEP_OCEAN.size()};
    }
}

// ----------------------------------------------------------------------
// Cómo se recorre la paleta
// ----------------------------------------------------------------------

// A partir de cuántas iteraciones reales (no normalizadas por
// maxIterations) un píxel ya se ve a brillo prácticamente
// completo. Al no depender de maxIterations, un píxel de borde se
// ve igual de brillante en la vista panorámica (maxIterations
// chico) que en el fondo de un zoom profundo (maxIterations
// enorme).
constexpr double BRIGHTNESS_RAMP_ITERATIONS = 6.0;

// Vueltas completas de la paleta a lo largo del rango de
// iteraciones que de verdad aparece entre los píxeles "de borde"
// de CADA fotograma (ver resolveHuePhase): no es una escala
// absoluta. Antes el matiz salía de log10(iteraciones) directo —
// una escala absoluta fija — y eso hacía que, a medida que
// maxIterations crecía con la profundidad, la misma variación
// relativa de detalle ocupara cada vez menos "ancho de banda" de
// color: el zoom se sentía cada vez más monocromático aunque el
// borde siguiera mostrando la misma cantidad de estructura.
// Normalizar al rango real de cada fotograma evita eso: siempre se
// usa la paleta completa, sin importar qué tan profundo esté el
// zoom.
constexpr double HUE_CYCLES_PER_FRAME = 3.0;

// Interpola linealmente entre los dos stops de la paleta más
// cercanos a cyclePhase, donde cyclePhase = 0 es el primer stop,
// cyclePhase = 1 es una vuelta completa (vuelve al primer stop) y
// así en más: no hace falta acotar el valor antes de llamarla.
inline PaletteColor samplePalette(double cyclePhase, int paletteIndex)
{
    const PaletteStops palette = paletteStops(paletteIndex);
    const PaletteColor* stops = palette.colors;
    const size_t stopCount = palette.count;

    double wrapped = std::fmod(cyclePhase, 1.0);

    if (wrapped < 0.0)
    {
        wrapped += 1.0;
    }

    const double position = wrapped * static_cast<double>(stopCount);

    const size_t index = static_cast<size_t>(position) % stopCount;
    const size_t nextIndex = (index + 1) % stopCount;
    const double localT = position - std::floor(position);

    const auto lerpChannel = [localT](uint8_t a, uint8_t b)
    {
        return static_cast<uint8_t>(
            a + (static_cast<double>(b) - static_cast<double>(a)) * localT
        );
    };

    return PaletteColor
    {
        lerpChannel(stops[index].r, stops[nextIndex].r),
        lerpChannel(stops[index].g, stops[nextIndex].g),
        lerpChannel(stops[index].b, stops[nextIndex].b)
    };
}

// Satura rápido con el recuento crudo de iteraciones, sin depender
// de maxIterations (ver BRIGHTNESS_RAMP_ITERATIONS).
inline double resolveBrightness(double smoothIterations)
{
    return 1.0 - std::exp(-smoothIterations / BRIGHTNESS_RAMP_ITERATIONS);
}

// Fase cíclica para smoothIterations, normalizada al rango
// [minInteresting, maxInteresting] de los píxeles de borde de ESTE
// fotograma (ver PartialStats en mandelbrot.cpp) en vez de a una
// fórmula logarítmica absoluta — así el contraste de color no se
// aplana en zoom profundo. Si el rango es degenerado (sin píxeles
// de borde en el fotograma, o un solo valor), devuelve fase 0: no
// hay nada que contrastar.
inline double resolveHuePhase(
    double smoothIterations,
    double minInteresting,
    double maxInteresting
)
{
    const double range = maxInteresting - minInteresting;

    if (!(range > 0.0))
    {
        return 0.0;
    }

    return HUE_CYCLES_PER_FRAME * (smoothIterations - minInteresting) / range;
}

// Color final a partir de una fase de ciclo y un brillo ya
// resueltos (ver resolveHuePhase/resolveBrightness). Nunca llamar
// con un punto interior: ver isInterior en mandelbrot.cpp, que
// siempre se pinta negro sólido aparte.
inline PaletteColor resolveColorFromPhase(double phase, double brightness, int paletteIndex)
{
    const PaletteColor stop = samplePalette(phase, paletteIndex);

    return PaletteColor
    {
        static_cast<uint8_t>(brightness * stop.r),
        static_cast<uint8_t>(brightness * stop.g),
        static_cast<uint8_t>(brightness * stop.b)
    };
}
