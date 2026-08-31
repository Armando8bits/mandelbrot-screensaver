#pragma once

#include <array>
#include <cmath>
#include <cstdint>

// --------------------------------------------------------------
// Paleta de color del fractal.
//
// Para cambiar el aspecto visual del screensaver, este es el
// único archivo que hace falta tocar (y recompilar, ver el
// comando de build en el historial del proyecto). El resto del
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

// Paleta activa: para probar otra, apuntar esta referencia a una
// de las de arriba (o agregar una nueva con el mismo formato y
// apuntarla acá).
constexpr auto& ACTIVE_PALETTE_STOPS = PALETTE_DEEP_OCEAN;

// ----------------------------------------------------------------------
// Cómo se recorre la paleta
// ----------------------------------------------------------------------

// A partir de cuántas iteraciones reales (no normalizadas por
// maxIterations) un píxel ya se ve a brillo prácticamente
// completo. Al no depender de maxIterations, un píxel de borde se
// ve igual de brillante en la vista panorámica (maxIterations
// chico) que en el fondo de un zoom profundo (maxIterations
// enorme).
constexpr double BRIGHTNESS_RAMP_ITERATIONS = 12.0;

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
constexpr double HUE_CYCLES_PER_FRAME = 2.5;

// Interpola linealmente entre los dos stops de ACTIVE_PALETTE_STOPS
// más cercanos a cyclePhase, donde cyclePhase = 0 es el primer
// stop, cyclePhase = 1 es una vuelta completa (vuelve al primer
// stop) y así en más: no hace falta acotar el valor antes de
// llamarla.
inline PaletteColor samplePalette(double cyclePhase)
{
    const auto& stops = ACTIVE_PALETTE_STOPS;
    const size_t stopCount = stops.size();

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
inline PaletteColor resolveColorFromPhase(double phase, double brightness)
{
    const PaletteColor stop = samplePalette(phase);

    return PaletteColor
    {
        static_cast<uint8_t>(brightness * stop.r),
        static_cast<uint8_t>(brightness * stop.g),
        static_cast<uint8_t>(brightness * stop.b)
    };
}
