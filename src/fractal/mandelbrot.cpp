#include "mandelbrot.hpp"
#include "palette.hpp"
#include "bigfloat.hpp"
#include "../errorlog.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <vector>

// La perturbación itera de a 4 píxeles con AVX2 cuando el procesador
// lo tiene (ver iteratePerturbationAvx2): se compila siempre, sin
// /arch:AVX2, y se elige en tiempo de ejecución, así el ejecutable
// sigue andando en procesadores sin AVX2.
#if defined(_M_X64) || defined(__x86_64__)
#define FRACTAL_HAS_AVX2_PATH 1
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#define FRACTAL_TARGET_AVX2
#else
#define FRACTAL_TARGET_AVX2 __attribute__((target("avx2")))
#endif
#else
#define FRACTAL_HAS_AVX2_PATH 0
#endif


namespace
{
    struct EscapeResult
    {
        int iteration;
        double zx;
        double zy;

        // Vector 2D (normalizado) usado para el sombreado pseudo-3D
        // (ver computeLightingNormal): 0,0 por defecto para los
        // puntos interiores o de fallback donde no hace falta
        // calcularlo (nunca se colorean con la paleta).
        double normalReal = 0.0;
        double normalImag = 0.0;

        // Solo lo pone computeEscapeBigFloatFallback: la órbita cerró
        // un ciclo (interior seguro), aunque ese fallback haya corrido
        // con un tope de iteraciones menor que maxIterations.
        bool cycleDetected = false;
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

        // Rango de recuentos de iteraciones entre los píxeles
        // "interesantes" (de borde) que le tocaron a este hilo — se
        // combina entre todos los hilos para normalizar el color de
        // todo el fotograma a su propio rango real (ver
        // HUE_CYCLES_PER_FRAME en palette.hpp) en vez de a una
        // fórmula absoluta que se aplana en zoom profundo.
        double minInterestingSmooth = std::numeric_limits<double>::infinity();
        double maxInterestingSmooth = -std::numeric_limits<double>::infinity();
    };

    // Marca un píxel interior en el buffer intermedio de
    // smoothIterations (ver generateRows/generatePerturbationRows):
    // ninguna smoothIterations real es negativa, así que es un
    // valor seguro para distinguir "esto es del conjunto, negro
    // sólido" de "esto escapó, hay que colorearlo" en la segunda
    // pasada (ver colorizeBuffer).
    constexpr double INTERIOR_SENTINEL = -1.0;

    // Buffer intermedio por píxel entre la primera pasada (cálculo
    // del escape) y la segunda (colorizeBuffer): smoothIterations
    // (o INTERIOR_SENTINEL) para la paleta, más el vector normal
    // para el sombreado pseudo-3D (ver computeLightingNormal). Un
    // solo struct en vez de vectores paralelos por simplicidad y
    // localidad de caché.
    struct PixelData
    {
        double smoothIterations;
        double normalReal;
        double normalImag;
    };

    // Rotación de la vista (MandelbrotConfig::rotation): el offset de
    // pantalla (ox, oy) de un píxel corresponde a c = centro +
    // e^{i·rotation}·(ox + i·oy). La normal de iluminación sale en el
    // plano c y se vuelve a llevar a la pantalla (e^{-i·rotation})
    // para que la luz venga siempre del mismo lado de la imagen: así
    // una minicopia y el conjunto entero rotado se ven iguales (ver
    // el cambio al conjunto entero en main.cpp).
    struct ViewRotation
    {
        double cosA;
        double sinA;

        explicit ViewRotation(double angle)
            : cosA(std::cos(angle)), sinA(std::sin(angle))
        {
        }

        void apply(double ox, double oy, double& outReal, double& outImag) const
        {
            outReal = ox * cosA - oy * sinA;
            outImag = ox * sinA + oy * cosA;
        }

        PixelData screenPixel(double smooth, const EscapeResult& escape) const
        {
            return PixelData{
                smooth,
                escape.normalReal * cosA + escape.normalImag * sinA,
                -escape.normalReal * sinA + escape.normalImag * cosA
            };
        }
    };

    // Qué tan aferrado queda el rango de color [min,max] al de
    // fotogramas anteriores en vez de saltar al rango crudo de cada
    // fotograma. Sin esto, un encuadre levemente distinto entre un
    // fotograma y el siguiente podía mover el rango descubierto lo
    // suficiente como para que el mismo punto del fractal cambiara
    // de color sin que nada haya cambiado ahí — se veía como un
    // parpadeo de color en vez de una transición pareja que se
    // camufla como parte del propio zoom. Más cerca de 1.0 suaviza
    // más (pero tarda más en reaccionar a un objetivo nuevo).
    constexpr double COLOR_RANGE_SMOOTHING = 0.9;

    // Si la escala cambia más de este factor entre dos llamadas, el
    // rango suavizado se reinicia en vez de arrastrarse hacia el
    // nuevo: un salto así es otro encuadre, y mezclar con el rango
    // del anterior tardaba varios fotogramas en asentar los colores
    // (deriva que se veía como hervor). En el zoom normal la escala
    // cambia unas decenas de por ciento por fotograma, muy por
    // debajo de este umbral.
    constexpr double COLOR_RANGE_RESET_SCALE_RATIO = 1000.0;

    // Único llamador de generateMandelbrot en todo el proceso: el
    // hilo de fondo (ver FractalWorker en main.cpp), siempre de a
    // un fotograma por vez, nunca dos al mismo tiempo — la única
    // excepción es el primer fotograma síncrono antes de arrancar
    // ese hilo, y std::thread garantiza que esa escritura queda
    // visible para el hilo nuevo. Por eso este estado puede vivir
    // acá como variables de archivo en vez de tener que viajar por
    // MandelbrotConfig/MandelbrotResult de un lado a otro.
    double smoothedMinInteresting = std::numeric_limits<double>::quiet_NaN();
    double smoothedMaxInteresting = std::numeric_limits<double>::quiet_NaN();
    double lastColorRangeScale = -1.0;

    // Actualiza (y devuelve) el rango de color suavizado a partir
    // del rango crudo de este fotograma. Un scale mayor al del
    // último fotograma solo puede pasar al reiniciar hacia un
    // objetivo nuevo (scale siempre decrece dentro del mismo
    // objetivo): en ese caso no tiene sentido arrastrar el rango
    // del objetivo anterior, así que se reinicia en vez de
    // suavizar.
    void updateColorRange(double scale, double rawMin, double rawMax, double& outMin, double& outMax)
    {
        const bool scaleJumped =
            lastColorRangeScale > 0.0 &&
            std::abs(std::log(scale / lastColorRangeScale)) > std::log(COLOR_RANGE_RESET_SCALE_RATIO);
        const bool isNewTarget = scale > lastColorRangeScale || scaleJumped;
        const bool hasValidRawRange = rawMax > rawMin;

        if (hasValidRawRange)
        {
            if (isNewTarget || std::isnan(smoothedMinInteresting))
            {
                smoothedMinInteresting = rawMin;
                smoothedMaxInteresting = rawMax;
            }
            else
            {
                smoothedMinInteresting =
                    COLOR_RANGE_SMOOTHING * smoothedMinInteresting + (1.0 - COLOR_RANGE_SMOOTHING) * rawMin;
                smoothedMaxInteresting =
                    COLOR_RANGE_SMOOTHING * smoothedMaxInteresting + (1.0 - COLOR_RANGE_SMOOTHING) * rawMax;
            }
        }
        // Si este fotograma no tuvo píxeles "interesantes" válidos,
        // se mantiene el rango suavizado anterior tal cual (podría
        // seguir siendo NaN si nunca hubo ninguno todavía;
        // resolveHuePhase ya maneja ese caso devolviendo fase 0).

        lastColorRangeScale = scale;

        outMin = smoothedMinInteresting;
        outMax = smoothedMaxInteresting;
    }

    // Por debajo de esta escala se usa perturbación (órbita de
    // referencia en BigFloat + dz en double) en vez de iterar cada
    // píxel directo en double. Antes el cambio era en 1e-11, cuando
    // un double ya no distingue píxeles vecinos; pero mucho antes de
    // eso el redondeo, amplificado por miles de iteraciones cerca del
    // borde, ya daba escapes equivocados. Medido contra BigFloat
    // (EJS y Seahorse, 400 píxeles al azar), píxeles mal calculados:
    //   escala   directo     perturbación
    //   3e-8     0.75-3.5%   0.5%
    //   1e-8     2-2.5%      0.25-0.5%
    //   1e-9     4-4.75%     1-1.25%
    //   2e-11    6-13%       0-0.25%
    // y en velocidad (a 191x107) la perturbación empata en 1e-8 y es
    // hasta 2.5 veces más rápida más abajo (su SA saltea las primeras
    // miles de iteraciones); más arriba es 1.5-2 veces más lenta.
    constexpr double EXTENDED_PRECISION_THRESHOLD = 2e-8;

    // Distancia máxima (en escalas) entre el centro de la vista y la
    // referencia pedida (MandelbrotConfig::referenceX) para usarla: la
    // esquina de la vista está a ~2 escalas del centro, así que hasta 4
    // la referencia queda dentro o al lado del cuadro.
    constexpr double REFERENCE_MAX_OFFSET_SCALES = 4.0;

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

    // --------------------------------------------------------
    // Sombreado pseudo-3D a partir de la derivada analítica
    //
    // Colorear solo por smoothIterations (ver computeSmoothIterations)
    // da un degradado plano: dos píxeles vecinos con el mismo
    // recuento de escape quedan exactamente del mismo color, sin
    // importar la forma real de la estructura entre ellos. Los
    // renderizadores de zoom profundo "serios" (Kalles Fraktaler,
    // mandelbrot-numerics de Claude Heiland-Allen) resuelven esto
    // con un modo de sombreado que trata el borde del fractal como
    // una superficie con relieve, iluminada desde una dirección
    // fija — no es un efecto cosmético inventado, sale de la
    // dinámica real de la iteración:
    //
    // La derivada d(z_n)/d(c) se acumula con la regla de la cadena
    // sobre z_{n+1} = z_n² + c:
    //     D_{n+1} = 2·z_n·D_n + 1,   D_0 = 0
    // (siempre en double normal: solo se usa para la DIRECCIÓN del
    // sombreado, no para la posición, así que no necesita la
    // precisión de Coord). En el punto de escape, u = z/D da la
    // dirección en la que el potencial de escape cambia más rápido
    // — el "vector normal" de esa superficie imaginaria. u se
    // normaliza (importa la dirección, no la magnitud) y se
    // combina con una dirección de luz fija en colorizeBuffer.
    // --------------------------------------------------------

    struct LightingNormal
    {
        double re;
        double im;
    };

    LightingNormal computeLightingNormal(double zx, double zy, double dr, double di)
    {
        const double dMagSq = dr * dr + di * di;

        // D ≈ 0: la órbita pasó por (o muy cerca de) un punto
        // crítico y la derivada colapsó. Sin dirección confiable,
        // se devuelve el vector nulo — colorizeBuffer lo trata como
        // "sin relieve" (solo el término ambiente de la luz), un
        // resultado seguro para un caso raro.
        if (!(dMagSq > 0.0))
        {
            return LightingNormal{0.0, 0.0};
        }

        // u = z / D = z · conj(D) / |D|²
        const double uRe = (zx * dr + zy * di) / dMagSq;
        const double uIm = (zy * dr - zx * di) / dMagSq;

        const double uMagSq = uRe * uRe + uIm * uIm;

        if (!(uMagSq > 0.0))
        {
            return LightingNormal{0.0, 0.0};
        }

        const double uMag = std::sqrt(uMagSq);

        return LightingNormal{uRe / uMag, uIm / uMag};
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

        // Derivada d(z)/d(c) (ver "Sombreado pseudo-3D" más arriba).
        double dr = 0.0;
        double di = 0.0;

        int iteration = 0;

        while (
            approx(zx) * approx(zx) + approx(zy) * approx(zy) <= 4.0 &&
            iteration < maxIterations
        )
        {
            // z_n (antes de este paso) para la regla de la cadena
            // de la derivada — ver el comentario junto a
            // computeLightingNormal.
            const double zxOld = approx(zx);
            const double zyOld = approx(zy);

            const double newDr = 2.0 * (zxOld * dr - zyOld * di) + 1.0;
            const double newDi = 2.0 * (zxOld * di + zyOld * dr);

            const Coord newZx = zx * zx - zy * zy + x;
            const Coord newZy = (zx * zy) * 2.0 + y;

            zx = newZx;
            zy = newZy;
            dr = newDr;
            di = newDi;

            // Reescala periódica: sin techo natural, D puede
            // desbordar un double bastante antes que z (acotado a
            // magnitud <= 4 mientras no escapa). Solo importa la
            // DIRECCIÓN final de D (computeLightingNormal
            // normaliza), así que reescalar ambos componentes por
            // igual no cambia el resultado.
            const double dMagSq = dr * dr + di * di;

            if (dMagSq > 1e250)
            {
                dr *= 1e-150;
                di *= 1e-150;
            }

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

        const double finalZx = toDouble(zx);
        const double finalZy = toDouble(zy);
        const LightingNormal normal = computeLightingNormal(finalZx, finalZy, dr, di);

        return EscapeResult{iteration, finalZx, finalZy, normal.re, normal.im};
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

    // --------------------------------------------------------
    // Teoría de perturbación
    //
    // Iterar cada píxel en alta precisión (DoubleDouble) es lo que
    // hacía lento el zoom profundo, y además tiene un techo de
    // precisión (~30 dígitos) que marcaba dónde había que resetear
    // el zoom. La alternativa estándar en los renderizadores de
    // zoom profundo "de verdad" (Kalles Fraktaler, FractalZoomer):
    // calcular UNA sola órbita de referencia en el centro exacto de
    // la cámara, a precisión arbitraria (BigFloat), una vez por
    // fotograma — y resolver cada píxel como una perturbación
    // (delta) barata de esa referencia, en double normal. El delta
    // siempre es del orden de config.scale sin importar cuán
    // profundo esté el zoom, así que nunca necesita más precisión
    // que un double — por eso esto no tiene techo de profundidad
    // real ni se encarece con el zoom.
    //
    // La salvedad conocida de esta técnica ("glitches"): si la
    // órbita de un píxel pasa muy cerca de cero en una iteración
    // donde la referencia no lo hace, la aproximación lineal se
    // rompe y el resultado sale mal. Se detecta (heurística simple:
    // el valor "real" resulta mucho más chico que la propia
    // perturbación, señal de cancelación catastrófica) y ese píxel
    // puntual se recalcula aparte en BigFloat completo — más lento,
    // pero correcto, y son una minoría de píxeles.
    // --------------------------------------------------------

    // Orden de la serie de Taylor de dz_n en función de dc (ver
    // "Series approximation" más abajo): cuántos coeficientes
    // (dc¹ hasta dc^SA_ORDER) se llevan por iteración de la órbita
    // de referencia. Subido de 3 a 8, luego a 10 y a 32: con más
    // términos, la serie sigue siendo válida (el término de mayor
    // orden sigue siendo despreciable frente al lineal) durante más
    // iteraciones antes de cortar, así que se puede saltar bien más
    // pasos por píxel sin perder precisión — baja el costo REAL por
    // píxel en vez de solo la resolución mostrada. Calcular/evaluar
    // más coeficientes cuesta O(SA_ORDER²) por iteración de la
    // órbita de referencia (la convolución del cuadrado de la
    // serie, ver computeReferenceOrbit) — una sola vez por
    // fotograma, no por píxel — insignificante comparado con
    // ahorrarse miles de iteraciones en cada uno de los millones de
    // píxeles del fotograma.
    //
    // El salto de 8 a 10 se midió con el salto por tile (ver
    // buildSkipGrid) en el target más profundo del proyecto: el
    // salto de la esquina más lejana pasó de 2667 a 3930 sobre una
    // órbita de 5292 pasos. De 10 a 12 parecía no dar nada más
    // (3930 a 3936), pero esa medición era solo la de la peor
    // esquina; además, más allá de orden ~16 los coeficientes crudos
    // desbordaban el double a 1e-17 (de ahí ReferenceOrbit::saScale).
    // Ya escalados, medido en cinco vistas profundas reales (3e-14 a
    // 7e-18, contando las iteraciones que corre cada píxel después
    // del salto): orden 10 → 1279/1656/1930/2950/4889, orden 24 →
    // 224/1607/802/2142/4152, orden 32 → 133/1571/648/1983/3604, sin
    // diferencias de precisión contra un cálculo sin serie. Orden 48
    // daba ~10% más, pero sube la memoria de la órbita (2·SA_ORDER
    // doubles por paso: con orden 32 son 512 bytes, ~60 MB con
    // MAX_ITERATIONS_CAP de main.cpp) y el costo de una órbita nueva
    // en cada cambio de centro (orden 32: +10 ms sobre ~100 ms de
    // BigFloat; orden 48: +25 ms).
    constexpr int SA_ORDER = 32;

    struct ReferenceOrbit
    {
        std::vector<double> zReal;
        std::vector<double> zImag;

        // Los mismos valores intercalados (re0, im0, re1, im1, ...):
        // iteratePerturbationAvx2 lee cada Z_n de un carril con una
        // sola carga de 16 bytes.
        std::vector<double> zPairs;

        // Coeficientes de la serie de Taylor de dz_n en función de
        // dc — ver "Series approximation" más abajo. Misma
        // indexación que zReal/zImag: el índice n corresponde a la
        // iteración n+1, y saReal[n][k]/saImag[n][k] es el
        // coeficiente de u^(k+1) en dz_{n+1}, con u = dc/saScale.
        std::vector<std::array<double, SA_ORDER>> saReal;
        std::vector<std::array<double, SA_ORDER>> saImag;

        // Escala de la serie (una potencia de 2 cercana a la escala
        // del fotograma, ver ReferenceOrbitCache). El coeficiente
        // "crudo" de dc^(k+1) crece como 1/radio^(k+1): a 1e-18 el
        // de orden 16 ronda 1e288 y el de orden 20 desborda el
        // double — medido: con orden 20 sin escalar, la derivada de
        // la serie salía infinita y el sombreado desaparecía en dos
        // tercios de la imagen. Guardar b_k = a_k·saScale^(k+1) deja
        // todos los términos del orden de b_0 dentro de la zona
        // donde la serie vale, a cualquier profundidad. 1 = sin
        // escalar (computeReferenceOrbit).
        double saScale = 1.0;

        // Para cada paso n, el máximo hasta n (inclusive) de
        // log(|a_alto|/|a_lineal|), con a_k el coeficiente crudo de
        // dc^(k+1): la serie truncada vale en n para un |dc| dado
        // mientras log(|a_alto|·|dc|^SA_ORDER / (|a_lineal|·|dc|))
        // no pase log(SA_TOLERANCE), es decir mientras este valor no
        // pase log(SA_TOLERANCE) - (SA_ORDER-1)·log|dc|. Como es un
        // máximo acumulado no decrece, y el salto de un tile (ver
        // computeSeriesApproxSkip) es una búsqueda binaria en vez de
        // un recorrido de la órbita entera con logaritmos por paso:
        // con ~1000 tiles a resolución completa y miles de pasos,
        // ese recorrido costaba cientos de ms por fotograma con la
        // serie de orden alto.
        std::vector<double> saTruncationLog;
    };

    // Estado "en curso" de la iteración de la órbita de referencia:
    // lo que hace falta guardar para poder CONTINUAR la recurrencia
    // en una llamada futura en vez de recalcularla desde cero (ver
    // ReferenceOrbitCache más abajo). zx/zy es Z_n en BigFloat;
    // saReal/saImag son los coeficientes de la serie en el mismo
    // punto (ver ReferenceOrbit).
    struct ReferenceOrbitState
    {
        BigFloat zx;
        BigFloat zy;
        std::array<double, SA_ORDER> saReal{};
        std::array<double, SA_ORDER> saImag{};

        // Una vez que la órbita escapa (|Z_n|²>4), la secuencia
        // está completa para siempre: Z_n es determinística dado
        // el centro, así que ningún maxIterations futuro (más alto)
        // puede agregarle nada. Evita seguir "extendiendo" algo que
        // ya no tiene más pasos que dar.
        bool terminated = false;
    };

    // Los coeficientes de orden alto arrancan diminutos al escalar
    // con saScale^(k+1) (a 1e-18, el factor de orden 20 es 1e-360):
    // por debajo de esto ya son números desnormalizados, que la CPU
    // procesa decenas de veces más lento, y su aporte es nulo frente
    // a b_0 (que nunca baja de ~saScale). Cero exacto no cambia nada
    // del resultado y mantiene rápida la extensión de la órbita.
    constexpr double SA_COEFFICIENT_FLUSH = 1e-280;

    double flushTinyCoefficient(double value)
    {
        return std::abs(value) < SA_COEFFICIENT_FLUSH ? 0.0 : value;
    }

    // Agrega a `orbit` los pasos que falten entre su longitud
    // actual y `maxIterations`, continuando desde `state` (en vez
    // de arrancar zx=zy=0 cada vez) — ver el comentario extenso
    // junto a ReferenceOrbitCache sobre por qué esto es válido.
    void extendReferenceOrbit(
        ReferenceOrbit& orbit,
        ReferenceOrbitState& state,
        const BigFloat& centerX,
        const BigFloat& centerY,
        int maxIterations
    )
    {
        if (state.terminated)
        {
            return;
        }

        const int startI = static_cast<int>(orbit.zReal.size());

        if (startI == 0)
        {
            orbit.zReal.reserve(maxIterations);
            orbit.zImag.reserve(maxIterations);
            orbit.zPairs.reserve(2 * static_cast<size_t>(maxIterations));
            orbit.saReal.reserve(maxIterations);
            orbit.saImag.reserve(maxIterations);
            orbit.saTruncationLog.reserve(maxIterations);
        }

        for (int i = startI; i < maxIterations; ++i)
        {
            // Z_n (antes de este paso) para la recurrencia de los
            // coeficientes — misma idea que zFullRealOld en
            // computeEscapePerturbation.
            const double zxOld = state.zx.toDouble();
            const double zyOld = state.zy.toDouble();

            // X_k(n+1) = 2·Z_n·X_k(n) + [k=0] + Σ_{i=0}^{k-1} X_i(n)·X_{k-1-i}(n),
            // donde X_k es el coeficiente de dc^(k+1). La suma es
            // la convolución de dz_n consigo mismo (el término
            // dz_n² de la recurrencia z_{n+1}=z_n²+c aplicada a
            // z_n=Z_n+dz_n): el coeficiente de dc^(k+1) en dz_n² es
            // exactamente esa convolución, porque dz_n² multiplica
            // cada par de potencias dc^(i+1)·dc^(j+1) con i+j=k-1.
            std::array<double, SA_ORDER> newSaReal;
            std::array<double, SA_ORDER> newSaImag;

            for (int k = 0; k < SA_ORDER; ++k)
            {
                double convReal = 0.0;
                double convImag = 0.0;

                // La convolución es simétrica (el par i,j aporta lo
                // mismo que j,i): se suma cada par una vez y se duplica,
                // más el término del medio cuando i = j. Con SA_ORDER
                // alto es la mitad de multiplicaciones por paso.
                const int pairSum = k - 1;

                for (int i = 0; 2 * i < pairSum; ++i)
                {
                    const int j = pairSum - i;
                    convReal += state.saReal[i] * state.saReal[j] - state.saImag[i] * state.saImag[j];
                    convImag += state.saReal[i] * state.saImag[j] + state.saImag[i] * state.saReal[j];
                }

                convReal *= 2.0;
                convImag *= 2.0;

                if (pairSum >= 0 && pairSum % 2 == 0)
                {
                    const int i = pairSum / 2;
                    convReal += state.saReal[i] * state.saReal[i] - state.saImag[i] * state.saImag[i];
                    convImag += 2.0 * state.saReal[i] * state.saImag[i];
                }

                newSaReal[k] = flushTinyCoefficient(
                    2.0 * (zxOld * state.saReal[k] - zyOld * state.saImag[k]) + convReal
                );
                newSaImag[k] = flushTinyCoefficient(
                    2.0 * (zxOld * state.saImag[k] + zyOld * state.saReal[k]) + convImag
                );
            }

            // El "+dc" de z²+c: en la variable u = dc/saScale, dc es
            // saScale·u, así que aporta saScale al coeficiente lineal.
            // Con saScale = 1 es la recurrencia de siempre.
            newSaReal[0] += orbit.saScale;

            state.saReal = newSaReal;
            state.saImag = newSaImag;

            const BigFloat newZx = state.zx * state.zx - state.zy * state.zy + centerX;
            const BigFloat newZy = (state.zx * state.zy + state.zx * state.zy) + centerY;

            state.zx = newZx;
            state.zy = newZy;

            const double zxd = state.zx.toDouble();
            const double zyd = state.zy.toDouble();

            orbit.zReal.push_back(zxd);
            orbit.zImag.push_back(zyd);
            orbit.zPairs.push_back(zxd);
            orbit.zPairs.push_back(zyd);
            orbit.saReal.push_back(state.saReal);
            orbit.saImag.push_back(state.saImag);

            // Ver ReferenceOrbit::saTruncationLog. En unidades de dc
            // crudo (se descuenta saScale), así no depende de la escala
            // con la que se guardaron los coeficientes.
            const double linearMag = std::hypot(state.saReal[0], state.saImag[0]);
            const double highMag = std::hypot(state.saReal[SA_ORDER - 1], state.saImag[SA_ORDER - 1]);

            double truncationLog;

            if (!std::isfinite(linearMag) || !std::isfinite(highMag))
            {
                // Los coeficientes de orden alto crecen mucho más
                // rápido que los de orden bajo (cada uno se realimenta
                // de productos de los anteriores): aun escalados, más
                // allá del radio de la serie pueden desbordar el
                // double. Infinito = la serie no vale desde acá para
                // ningún dc.
                truncationLog = std::numeric_limits<double>::infinity();
            }
            else if (highMag == 0.0)
            {
                truncationLog = -std::numeric_limits<double>::infinity();
            }
            else
            {
                truncationLog =
                    std::log(highMag) - std::log(std::max(linearMag, 1e-300)) -
                    (SA_ORDER - 1) * std::log(orbit.saScale);
            }

            if (!orbit.saTruncationLog.empty())
            {
                truncationLog = std::max(truncationLog, orbit.saTruncationLog.back());
            }

            orbit.saTruncationLog.push_back(truncationLog);

            if (zxd * zxd + zyd * zyd > 4.0)
            {
                state.terminated = true;
                break;
            }
        }
    }

    // Calcula la órbita de referencia completa desde cero. Usada
    // por quien necesite una órbita aislada (los tests standalone
    // que incluyen este archivo) y como base de
    // ReferenceOrbitCache::getOrbit más abajo, que además la cachea
    // entre llamadas.
    ReferenceOrbit computeReferenceOrbit(
        const BigFloat& centerX,
        const BigFloat& centerY,
        int maxIterations
    )
    {
        ReferenceOrbit orbit;
        ReferenceOrbitState state;
        extendReferenceOrbit(orbit, state, centerX, centerY, maxIterations);
        return orbit;
    }

    // --------------------------------------------------------
    // Caché de la órbita de referencia entre fotogramas
    //
    // El centro de la cámara (config.centerX/Y) se mantiene EXACTO
    // durante todo el descenso de un mismo eslabón de la cadena de
    // waypoints — solo cambia en la transición de ~2s entre
    // eslabones (ver WAYPOINT_TRANSITION_DURATION_SECONDS en
    // main.cpp). Mientras no cambie, la órbita ya calculada sigue
    // siendo exactamente válida: Z_n es una secuencia determinística
    // que depende solo del centro, nunca de maxIterations. Sin este
    // caché, cada fotograma recalculaba en BigFloat TODA la órbita
    // desde cero aunque maxIterations solo hubiera crecido un
    // puñado de pasos desde el fotograma anterior — con el centro
    // fijo, extenderla reduce ese costo a esos pocos pasos nuevos
    // (y a cero, una vez que la órbita ya escapó: ver
    // ReferenceOrbitState::terminated).
    //
    // Acotado por diseño: MAX_ITERATIONS_CAP (main.cpp) es el techo
    // de maxIterations, así que la órbita cacheada nunca crece más
    // allá de esa longitud fija — no hay crecimiento sin límite. Y
    // en cuanto el centro pedido no coincide bit a bit con el
    // cacheado, se descarta todo el estado y se arranca de cero: la
    // órbita de un centro nunca se reusa para otro.
    //
    // Sin sincronización: generateMandelbrot se llama siempre
    // secuencialmente desde el único hilo de fondo de FractalWorker
    // (main.cpp), nunca en paralelo — un caché a nivel de módulo es
    // seguro.
    // --------------------------------------------------------

    // Cuánto puede alejarse (en potencias de 2) la escala del
    // fotograma de ReferenceOrbit::saScale antes de reescalar los
    // coeficientes guardados. 2^8 por lado deja los términos de
    // orden alto dentro de un factor 256^SA_ORDER de su tamaño ideal,
    // lejísimos del desborde, y el zoom (menos de 2x por fotograma)
    // reescala cada varios fotogramas en vez de en todos.
    constexpr int SA_SCALE_EXPONENT_SLACK = 8;

    class ReferenceOrbitCache
    {
    public:
        const ReferenceOrbit& getOrbit(
            const BigFloat& centerX,
            const BigFloat& centerY,
            int maxIterations,
            double frameScale
        )
        {
            const bool sameCenter =
                valid_ &&
                centerX == centerX_ &&
                centerY == centerY_;

            // Potencia de 2 exacta: así el reescalado de abajo
            // multiplica por potencias de 2 y no redondea nada.
            const int wantedExponent =
                frameScale > 0.0 && std::isfinite(frameScale) ? std::ilogb(frameScale) : 0;
            const int exponentGap = std::abs(wantedExponent - std::ilogb(orbit_.saScale));

            // Un salto de escala enorme con el mismo centro (en la
            // práctica no pasa: cada eslabón arranca con otro centro)
            // haría desbordar los factores (nueva/vieja)^(k+1) del
            // reescalado; ahí sale más seguro recalcular la órbita.
            const bool rescaleTooFar = exponentGap * SA_ORDER > 600;

            if (!sameCenter || rescaleTooFar)
            {
                centerX_ = centerX;
                centerY_ = centerY;
                valid_ = true;
                orbit_ = ReferenceOrbit{};
                state_ = ReferenceOrbitState{};
                orbit_.saScale = std::ldexp(1.0, wantedExponent);
            }
            else if (exponentGap > SA_SCALE_EXPONENT_SLACK)
            {
                rescaleSeries(std::ldexp(1.0, wantedExponent));
            }

            extendReferenceOrbit(orbit_, state_, centerX, centerY, maxIterations);

            return orbit_;
        }

    private:
        // b_k = a_k·saScale^(k+1), así que pasar a otra escala es
        // multiplicar cada b_k por (nueva/vieja)^(k+1): un recorrido
        // lineal de lo ya calculado, sin repetir la órbita en BigFloat.
        void rescaleSeries(double newScale)
        {
            const double ratio = newScale / orbit_.saScale;

            std::array<double, SA_ORDER> factors;
            double factor = ratio;

            for (int k = 0; k < SA_ORDER; ++k)
            {
                factors[k] = factor;
                factor *= ratio;
            }

            auto rescale = [&](std::array<double, SA_ORDER>& coefficients)
            {
                for (int k = 0; k < SA_ORDER; ++k)
                {
                    coefficients[k] = flushTinyCoefficient(coefficients[k] * factors[k]);
                }
            };

            for (auto& coefficients : orbit_.saReal)
            {
                rescale(coefficients);
            }

            for (auto& coefficients : orbit_.saImag)
            {
                rescale(coefficients);
            }

            rescale(state_.saReal);
            rescale(state_.saImag);

            orbit_.saScale = newScale;
        }

        BigFloat centerX_{};
        BigFloat centerY_{};
        bool valid_ = false;

        ReferenceOrbit orbit_;
        ReferenceOrbitState state_;
    };

    // --------------------------------------------------------
    // Series approximation (SA)
    //
    // Saltea de un salto los primeros S pasos de CADA píxel del
    // fotograma, comunes a todos ellos mientras dc (el offset del
    // píxel respecto al centro) siga siendo chico: en vez de
    // arrancar dz en 0 e iterar paso a paso desde n=0, se evalúa la
    // serie de Taylor de dz_n en dc a orden SA_ORDER (coeficientes
    // de ReferenceOrbit, calculados una sola vez por fotograma junto
    // con la órbita de referencia) y recién se arranca la iteración
    // normal por perturbación en n=S. Es la misma técnica que usan
    // los renderizadores de zoom profundo "serios" (Kalles
    // Fraktaler, FractalZoomer): sin esto, cada píxel repite miles
    // de pasos prácticamente IDÉNTICOS cerca del centro de la
    // cámara antes de empezar a diferenciarse, y ese costo crece
    // sin límite con maxIterations.
    //
    // La validez de la serie se limita a su radio de convergencia:
    // se busca, con el dc de la esquina más lejana del centro (el
    // peor caso de todo el fotograma — si la serie es válida ahí,
    // es válida en cualquier punto más cercano al centro), el mayor
    // S tal que el término de mayor orden (dc^SA_ORDER) siga siendo
    // despreciable frente al lineal. SA_TOLERANCE es deliberadamente
    // estricto: prioriza no saltear nada antes que arriesgar un
    // resultado incorrecto por una aproximación dudosa.
    // --------------------------------------------------------

    constexpr double SA_TOLERANCE = 1e-9;

    // Saltar menos que esto no vale la pena el riesgo/complejidad
    // extra: el ahorro de tiempo de un salto chico es despreciable
    // frente al costo fijo de evaluar la serie por píxel.
    constexpr int SA_MIN_USEFUL_SKIP = 64;

    int computeSeriesApproxSkip(
        const ReferenceOrbit& orbit,
        double cornerDcReal,
        double cornerDcImag,
        int maxIterations
    )
    {
        const int refLength = static_cast<int>(orbit.saTruncationLog.size());
        const int searchLimit = std::min(refLength, maxIterations);

        // Solo importan los módulos: el término lineal es
        // |a_lineal|·|dc| y el de mayor orden |a_alto|·|dc|^SA_ORDER,
        // comparados en logaritmos (|dc|^SA_ORDER se sale del rango
        // del double con órdenes altos aunque el término completo
        // no). Ver ReferenceOrbit::saTruncationLog.
        const double cornerMagnitude = std::hypot(cornerDcReal, cornerDcImag);

        if (!(cornerMagnitude > 0.0) || !std::isfinite(cornerMagnitude))
        {
            return 0;
        }

        const double threshold =
            std::log(SA_TOLERANCE) - (SA_ORDER - 1) * std::log(cornerMagnitude);

        // Primer paso donde la serie deja de valer: los pasos
        // anteriores a ése (su índice) se pueden saltar.
        const auto firstInvalid = std::upper_bound(
            orbit.saTruncationLog.begin(),
            orbit.saTruncationLog.begin() + searchLimit,
            threshold
        );

        const int safeSkip = static_cast<int>(firstInvalid - orbit.saTruncationLog.begin());

        return safeSkip >= SA_MIN_USEFUL_SKIP ? safeSkip : 0;
    }

    // --------------------------------------------------------
    // Salto de SA por tile en vez de por fotograma completo
    //
    // computeSeriesApproxSkip de arriba se llamaba UNA vez por
    // fotograma, con la esquina más lejana del centro como peor
    // caso — así que TODOS los píxeles saltaban lo mismo, acotados
    // por el píxel más exigente (el de esa esquina). La inmensa
    // mayoría de los píxeles de un fotograma están mucho más cerca
    // del centro que esa esquina, y su propia serie de Taylor sigue
    // siendo válida bastante más allá de ese salto compartido — sin
    // aprovecharlo.
    //
    // En vez de un solo salto, se divide el fotograma en tiles
    // (bloques SA_TILE_SIZE×SA_TILE_SIZE píxeles) y se calcula un
    // salto por tile, usando la esquina más lejana DEL TILE (no de
    // todo el fotograma) como peor caso — válida para cualquier
    // píxel dentro de ese tile, igual razonamiento que antes pero a
    // una escala más fina. El costo extra es un puñado de barridos
    // de la órbita de referencia por tile (un puñado de miles de
    // operaciones cada uno) calculados una sola vez por fotograma,
    // no por píxel — insignificante frente al bucle por píxel que
    // se busca acortar.
    // --------------------------------------------------------

    constexpr int SA_TILE_SIZE = 32;

    struct SkipGrid
    {
        int tileCountX = 0;
        int tileCountY = 0;
        std::vector<int> skips;

        int at(int tileX, int tileY) const
        {
            return skips[static_cast<size_t>(tileY) * tileCountX + tileX];
        }
    };

    SkipGrid buildSkipGrid(
        const ReferenceOrbit& orbit,
        int width,
        int height,
        double scale,
        int maxIterations,
        double refOffsetMagnitude = 0.0
    )
    {
        const double aspectRatio = static_cast<double>(width) / static_cast<double>(height);

        const double xMin = -scale * aspectRatio;
        const double xRange = scale * aspectRatio * 2.0;
        const double yMin = -scale;
        const double yRange = scale * 2.0;

        const int tileCountX = (width + SA_TILE_SIZE - 1) / SA_TILE_SIZE;
        const int tileCountY = (height + SA_TILE_SIZE - 1) / SA_TILE_SIZE;

        SkipGrid grid;
        grid.tileCountX = tileCountX;
        grid.tileCountY = tileCountY;
        grid.skips.resize(static_cast<size_t>(tileCountX) * tileCountY);

        for (int ty = 0; ty < tileCountY; ++ty)
        {
            const int pyStart = ty * SA_TILE_SIZE;
            const int pyEnd = std::min(pyStart + SA_TILE_SIZE, height);

            const double dcYStart = yMin + yRange * (static_cast<double>(pyStart) / height);
            const double dcYEnd = yMin + yRange * (static_cast<double>(pyEnd) / height);
            const double cornerDcImag = std::max(std::abs(dcYStart), std::abs(dcYEnd));

            for (int tx = 0; tx < tileCountX; ++tx)
            {
                const int pxStart = tx * SA_TILE_SIZE;
                const int pxEnd = std::min(pxStart + SA_TILE_SIZE, width);

                const double dcXStart = xMin + xRange * (static_cast<double>(pxStart) / width);
                const double dcXEnd = xMin + xRange * (static_cast<double>(pxEnd) / width);
                const double cornerDcReal = std::max(std::abs(dcXStart), std::abs(dcXEnd));

                // La serie solo depende de |dc| (cada término es un
                // coeficiente por una potencia de dc), así que alcanza
                // con una cota del módulo: la esquina más lejana del
                // tile más el offset del centro respecto de la
                // referencia. Sin offset es el mismo |dc| de antes, y la
                // cota no depende del giro de la vista.
                const double cornerMagnitude =
                    std::hypot(cornerDcReal, cornerDcImag) + refOffsetMagnitude;

                grid.skips[static_cast<size_t>(ty) * tileCountX + tx] = computeSeriesApproxSkip(
                    orbit, cornerMagnitude, 0.0, maxIterations
                );
            }
        }

        return grid;
    }

    // Umbral de la heurística de glitch: si el punto "real" (Z_n +
    // dz_n) sale más chico que la propia perturbación dz_n por este
    // factor, es que hubo cancelación entre ambos — señal de que la
    // referencia ya no describe bien la órbita de este píxel en
    // esta iteración, y toca rebasear (ver "Rebasing" junto a
    // computeEscapePerturbation).
    //
    // Subido de 1e-6 a 0.1 tras medir, con datos reales del objetivo
    // más profundo del proyecto (scale≈1e-17), que el valor viejo
    // dejaba sin resolver ~57% de los píxeles que escapan cerca del
    // borde (exhaustaban la órbita de referencia sin nunca disparar
    // un rebase, porque su cancelación real nunca llegaba a ser tan
    // severa) — muy por encima de lo que el presupuesto de fallback
    // de generatePerturbationRows puede cubrir (MAX_FALLBACK_FRACTION
    // = 5% de la franja, cada llamada acotada a
    // MAX_FALLBACK_ITERATIONS = 500). El resto terminaba mal: interior
    // falso (presupuesto agotado) o con una iteración truncada a 500
    // muy lejos de la real (~5200-5300 en ese objetivo) — exactamente
    // el tipo de corrupción silenciosa que se ve como manchas planas
    // sin detalle cerca del final de un ciclo de zoom profundo.
    //
    // Rebasear es exacto (no una aproximación) sin importar qué tan
    // seguido se dispare — no hay costo de precisión por bajar este
    // umbral, solo el de un reset O(1) de más. Un barrido de valores
    // (1e-6 a 1.0) contra el resultado exacto en BigFloat, sobre
    // ~1900 píxeles que escapan de ese mismo objetivo, muestra el
    // punto óptimo: a 0.1 el porcentaje que necesita fallback baja de
    // 57% a ~2%, con solo 2 píxeles de 1911 mostrando una diferencia
    // chica y acotada (1 y 23 iteraciones sobre ~5700-5800) en vez de
    // resolver exacto — y aun esos 2 ya caían al fallback ANTES de
    // este cambio, donde el presupuesto/tope actual los daba peor
    // (interior falso o iteración=500). Pasado cierto punto (probado
    // en 1.0) rebasear demasiado seguido empeora todo de nuevo (el
    // fallback sube a 52% y aparecen 19 nuevos mismatches) — 0.1 es
    // el mínimo de la muestra, no un extremo arbitrario.
    constexpr double GLITCH_MAGNITUDE_RATIO = 0.1;

    // Cuántas iteraciones VERDADERAS (no de índice de referencia)
    // deben pasar desde el último rebase antes de intentar otro
    // (ver "Rebasing" junto a computeEscapePerturbation): si la
    // cancelación reaparece casi de inmediato después de rebasear,
    // es señal de que rebasear no está ayudando en esta zona
    // puntual, y hay que caer al camino anterior (fallback en
    // BigFloat, o ignorar la señal sin presupuesto) en vez de
    // rebasear en bucle sin avanzar de verdad.
    constexpr int REBASE_MIN_ITERATIONS_BEFORE_RETRY = 8;

    // --------------------------------------------------------
    // Interior de la minicopia conocida
    //
    // La comparación exacta de computeEscapePerturbation (z repite
    // un valor bit a bit) casi nunca se cumple en zoom profundo: un
    // píxel interior cerca del borde de una minicopia converge a su
    // ciclo de a un factor |λ| por vuelta (λ = multiplicador del
    // ciclo), y en las ~16 vueltas que da antes de maxIterations no
    // llega a repetir 53 bits. Medido a 7e-18 junto a una minicopia
    // de período 1312: 7% de los píxeles corrían las 20992
    // iteraciones completas (31% de todo el cálculo del cuadro) y
    // ninguno cortaba por ciclo.
    //
    // Se probó detectarlo píxel por píxel (período por las pasadas
    // de la órbita cerca de 0, ciclo por Newton): acertaba sin falsos
    // positivos, pero los intentos en el exterior (ciclos repulsores
    // de período 2 y 86 en el valle del caballito de mar) costaban
    // más iteraciones que las que ahorraba.
    //
    // En cambio, la minicopia hacia la que va el zoom ya se conoce
    // (MandelbrotConfig::hasMinibrot): núcleo N, período p y tamaño
    // complejo S, con c ≈ N + S·c' donde c' recorre el conjunto
    // entero. Su cuerpo principal es casi exactamente el cardioide
    // c' = μ/2 - μ²/4 con |μ| < 1 (μ es, además, aproximadamente el
    // multiplicador del ciclo de período p). Medido en esa misma
    // minicopia a 2e-17, 7e-18 y 5.6e-18: los píxeles con |μ| < 1
    // eran interiores en el 100% de los casos, sin ningún falso
    // positivo. Se usa |μ| < MINIBROT_INTERIOR_RADIUS, con margen,
    // y antes se verifica el modelo con Newton (ver
    // verifyMinibrotModel): ningún píxel depende solo de la
    // estimación del tamaño.
    // --------------------------------------------------------

    // Radio en μ del cardioide que se da por interior (y, igual, en
    // el multiplicador del bulbo de período 2p).
    constexpr double MINIBROT_INTERIOR_RADIUS = 0.95;

    // Puntos del borde de ese cardioide (|μ| = MINIBROT_INTERIOR_RADIUS)
    // donde se verifica con Newton que de verdad hay un ciclo
    // atractor de período p.
    constexpr int MINIBROT_VERIFY_SAMPLES = 8;

    // En esos puntos, |λ| medido debe quedar por debajo de esto: si
    // el modelo fuera malo (tamaño mal estimado), λ no seguiría a μ.
    constexpr double MINIBROT_VERIFY_MAX_MULTIPLIER = 0.98;

    // Solo vale la pena (verificación incluida) si el cardioide cubre
    // al menos esta cantidad de píxeles del cuadro.
    constexpr double MINIBROT_MIN_INTERIOR_PIXELS = 50.0;

    // Vueltas de f^p por verificación de Newton.
    constexpr int INTERIOR_NEWTON_STEPS = 10;

    // Newton se da por convergido cuando el paso es menor que esto
    // relativo a |w|: λ depende de w a través del factor 2·w, así
    // que 1e-8 relativo deja λ con 8 cifras, de sobra para los
    // márgenes de arriba.
    constexpr double INTERIOR_NEWTON_TOLERANCE_SQ = 1e-16;

    struct LoopEvaluation
    {
        double re;
        double im;
        double derivativeRe;
        double derivativeIm;
        bool valid;
    };

    // f^q(w) y su derivada respecto de w para el c de este píxel,
    // por perturbación contra la referencia empezando desde Z_0 = 0
    // (así dz = w exacto, sin pérdida aunque w sea diminuto). Mismo
    // rebase exacto que computeEscapePerturbation ante cancelación o
    // fin de la referencia. valid = false si escapa: un punto que
    // escapa no puede estar en un ciclo.
    LoopEvaluation evaluateLoop(
        double wRe,
        double wIm,
        int period,
        double dcReal,
        double dcImag,
        const ReferenceOrbit& orbit
    )
    {
        const int refLength = static_cast<int>(orbit.zReal.size());

        double zr = 0.0;
        double zi = 0.0;
        double dzReal = wRe;
        double dzImag = wIm;
        int refIndex = 0;

        double derRe = 1.0;
        double derIm = 0.0;

        for (int k = 0; k < period; ++k)
        {
            if (refIndex >= refLength)
            {
                dzReal += zr;
                dzImag += zi;
                zr = 0.0;
                zi = 0.0;
                refIndex = 0;
            }

            const double fullRe = zr + dzReal;
            const double fullIm = zi + dzImag;

            const double newDerRe = 2.0 * (fullRe * derRe - fullIm * derIm);
            const double newDerIm = 2.0 * (fullRe * derIm + fullIm * derRe);
            derRe = newDerRe;
            derIm = newDerIm;

            const double newDzReal =
                2.0 * (zr * dzReal - zi * dzImag) + (dzReal * dzReal - dzImag * dzImag) + dcReal;
            const double newDzImag =
                2.0 * (zr * dzImag + zi * dzReal) + 2.0 * dzReal * dzImag + dcImag;
            dzReal = newDzReal;
            dzImag = newDzImag;

            zr = orbit.zReal[refIndex];
            zi = orbit.zImag[refIndex];
            ++refIndex;

            const double actualRe = zr + dzReal;
            const double actualIm = zi + dzImag;
            const double actualMagSq = actualRe * actualRe + actualIm * actualIm;

            if (actualMagSq > 4.0 || !std::isfinite(actualMagSq))
            {
                return LoopEvaluation{0.0, 0.0, 0.0, 0.0, false};
            }

            const double dzMagSq = dzReal * dzReal + dzImag * dzImag;

            if (dzMagSq > 0.0 && actualMagSq < dzMagSq * GLITCH_MAGNITUDE_RATIO)
            {
                dzReal = actualRe;
                dzImag = actualIm;
                zr = 0.0;
                zi = 0.0;
                refIndex = 0;
            }
        }

        return LoopEvaluation{zr + dzReal, zi + dzImag, derRe, derIm, true};
    }

    // Multiplicador |λ| del ciclo de período q (o divisor de q) que
    // Newton encuentra sobre f^q(w) - w = 0 empezando en w; infinito
    // si no converge a un punto fijo. |λ| < 1 es un ciclo atractor:
    // c está en el interior del conjunto, con certeza.
    double cycleMultiplierNear(
        double wRe,
        double wIm,
        int period,
        double dcReal,
        double dcImag,
        const ReferenceOrbit& orbit
    )
    {
        constexpr double NONE = std::numeric_limits<double>::infinity();

        for (int step = 0; step < INTERIOR_NEWTON_STEPS; ++step)
        {
            const LoopEvaluation loop = evaluateLoop(wRe, wIm, period, dcReal, dcImag, orbit);

            if (!loop.valid)
            {
                return NONE;
            }

            // Newton: w -= (f^q(w) - w) / ((f^q)'(w) - 1).
            const double fRe = loop.re - wRe;
            const double fIm = loop.im - wIm;
            const double gRe = loop.derivativeRe - 1.0;
            const double gIm = loop.derivativeIm;
            const double gMagSq = gRe * gRe + gIm * gIm;

            if (!(gMagSq > 0.0) || !std::isfinite(gMagSq))
            {
                return NONE;
            }

            const double stepRe = (fRe * gRe + fIm * gIm) / gMagSq;
            const double stepIm = (fIm * gRe - fRe * gIm) / gMagSq;

            wRe -= stepRe;
            wIm -= stepIm;

            const double wMagSq = wRe * wRe + wIm * wIm;

            if (!(wMagSq < 4.0))
            {
                return NONE;
            }

            if (stepRe * stepRe + stepIm * stepIm <= wMagSq * INTERIOR_NEWTON_TOLERANCE_SQ)
            {
                // λ en el punto final (no en el anterior al último
                // paso): una evaluación más, que también confirma que
                // de verdad es un punto fijo.
                const LoopEvaluation fixed = evaluateLoop(wRe, wIm, period, dcReal, dcImag, orbit);

                if (!fixed.valid)
                {
                    return NONE;
                }

                const double residualRe = fixed.re - wRe;
                const double residualIm = fixed.im - wIm;
                const double lambdaMagSq =
                    fixed.derivativeRe * fixed.derivativeRe + fixed.derivativeIm * fixed.derivativeIm;

                if (residualRe * residualRe + residualIm * residualIm > wMagSq * 1e-8)
                {
                    return NONE;
                }

                return std::sqrt(lambdaMagSq);
            }
        }

        return NONE;
    }

    // Ver "Interior de la minicopia conocida". Todo relativo a la
    // referencia de la perturbación, en el mismo plano que el dc de
    // cada píxel (ya girado por la vista).
    struct MinibrotInteriorModel
    {
        bool enabled = false;

        // El bulbo de período 2p (el disco pegado a la izquierda del
        // cardioide) se verifica aparte: puede fallar sin invalidar
        // el cardioide.
        bool bulbEnabled = false;

        double nucleusReal = 0.0;
        double nucleusImag = 0.0;

        // 1/S, para pasar de dc a c' = (dc - núcleo)/S.
        double inverseSizeReal = 0.0;
        double inverseSizeImag = 0.0;

        bool contains(double dcReal, double dcImag) const
        {
            const double offsetReal = dcReal - nucleusReal;
            const double offsetImag = dcImag - nucleusImag;

            const double cReal = offsetReal * inverseSizeReal - offsetImag * inverseSizeImag;
            const double cImag = offsetReal * inverseSizeImag + offsetImag * inverseSizeReal;

            // Cardioide y bulbo caben en |c'| < 1.25: descarte barato
            // antes de la raíz para casi todos los píxeles del cuadro.
            if (cReal * cReal + cImag * cImag > 1.5625)
            {
                return false;
            }

            // Bulbo: |c' + 1| < 1/4 es |λ| < 1 para el ciclo de período
            // 2 (λ = 4·(c' + 1)); con el mismo margen que el cardioide.
            if (bulbEnabled)
            {
                const double bulbReal = cReal + 1.0;
                const double bulbRadius = 0.25 * MINIBROT_INTERIOR_RADIUS;

                if (bulbReal * bulbReal + cImag * cImag < bulbRadius * bulbRadius)
                {
                    return true;
                }
            }

            // Inversa de c' = μ/2 - μ²/4: 1 - 4c' = (1 - μ)², y para
            // |μ| < 1 la raíz principal es 1 - μ (parte real
            // positiva). Afuera del cardioide sale |μ| >= 1.
            const std::complex<double> mu =
                1.0 - std::sqrt(std::complex<double>(1.0 - 4.0 * cReal, -4.0 * cImag));

            return std::norm(mu) < MINIBROT_INTERIOR_RADIUS * MINIBROT_INTERIOR_RADIUS;
        }
    };

    // Verifica el modelo de la minicopia en el borde del cardioide
    // que se va a dar por interior: en cada punto, Newton desde w = 0
    // (el punto crítico, que todo ciclo atractor atrae) tiene que
    // encontrar un ciclo de período p con |λ| chico. Es lo que
    // garantiza que ningún píxel dependa solo de la estimación del
    // tamaño: si el modelo estuviera corrido, los puntos de prueba
    // caerían afuera (sin ciclo atractor) o con λ lejos de μ.
    bool verifyMinibrotModel(
        const MinibrotInteriorModel& model,
        double sizeReal,
        double sizeImag,
        int period,
        bool bulb,
        const ReferenceOrbit& orbit
    )
    {
        constexpr double TWO_PI = 6.283185307179586;

        for (int i = 0; i < MINIBROT_VERIFY_SAMPLES; ++i)
        {
            const double angle = TWO_PI * (i + 0.5) / MINIBROT_VERIFY_SAMPLES;
            const std::complex<double> mu = std::polar(MINIBROT_INTERIOR_RADIUS, angle);

            // Cardioide: c' = μ/2 - μ²/4. Bulbo: c' = -1 + μ/4, con
            // ciclo de período 2p.
            const std::complex<double> unitC = bulb ? -1.0 + 0.25 * mu : 0.5 * mu - 0.25 * mu * mu;
            const std::complex<double> dc =
                std::complex<double>(model.nucleusReal, model.nucleusImag) +
                std::complex<double>(sizeReal, sizeImag) * unitC;

            const double multiplier = cycleMultiplierNear(
                0.0, 0.0, bulb ? 2 * period : period, dc.real(), dc.imag(), orbit
            );

            if (!(multiplier < MINIBROT_VERIFY_MAX_MULTIPLIER))
            {
                return false;
            }
        }

        return true;
    }

    // Arma el modelo si hay minicopia, si ocupa suficiente del cuadro
    // y si pasa la verificación. La verificación depende solo de la
    // minicopia (son propiedades de los puntos c, no del cuadro), así
    // que se recuerda la última: se paga una vez por minicopia.
    MinibrotInteriorModel buildMinibrotInteriorModel(
        const MandelbrotConfig& config,
        const BigFloat& referenceX,
        const BigFloat& referenceY,
        const ReferenceOrbit& orbit
    )
    {
        MinibrotInteriorModel model;

        if (!config.hasMinibrot || config.minibrotPeriod <= 0)
        {
            return model;
        }

        const double sizeMagSq =
            config.minibrotSizeReal * config.minibrotSizeReal +
            config.minibrotSizeImag * config.minibrotSizeImag;

        if (!(sizeMagSq > 0.0) || !std::isfinite(sizeMagSq))
        {
            return model;
        }

        // Área del cardioide de radio r en μ: (3π/8)·r² para el
        // conjunto entero, por |S|² en el plano de la vista.
        const double pixelSize = 2.0 * config.scale / config.height;
        const double cardioidArea =
            1.1780972450961724 * MINIBROT_INTERIOR_RADIUS * MINIBROT_INTERIOR_RADIUS * sizeMagSq;

        if (cardioidArea < MINIBROT_MIN_INTERIOR_PIXELS * pixelSize * pixelSize)
        {
            return model;
        }

        model.nucleusReal = (config.minibrotX - referenceX).toDouble();
        model.nucleusImag = (config.minibrotY - referenceY).toDouble();

        // Lejos de la vista no hay píxeles que ahorrar (y el núcleo
        // en double tampoco sería preciso respecto de la referencia).
        const double aspectRatio = static_cast<double>(config.width) / config.height;
        const double viewRadius = config.scale * std::hypot(aspectRatio, 1.0);
        const double viewOffset = std::hypot(
            model.nucleusReal - (config.centerX - referenceX).toDouble(),
            model.nucleusImag - (config.centerY - referenceY).toDouble()
        );

        if (viewOffset > viewRadius + 2.0 * std::sqrt(sizeMagSq))
        {
            return model;
        }

        model.inverseSizeReal = config.minibrotSizeReal / sizeMagSq;
        model.inverseSizeImag = -config.minibrotSizeImag / sizeMagSq;

        struct VerifiedMinibrot
        {
            bool valid = false;
            BigFloat x{};
            BigFloat y{};
            int period = 0;
            bool passed = false;
            bool bulbPassed = false;
        };

        // Único llamador: el hilo de fondo de main.cpp, de a un
        // cuadro por vez (como el resto del estado de este archivo
        // que vive entre llamadas).
        static VerifiedMinibrot verified;

        const bool sameMinibrot =
            verified.valid &&
            verified.period == config.minibrotPeriod &&
            verified.x == config.minibrotX &&
            verified.y == config.minibrotY;

        if (!sameMinibrot)
        {
            const auto verifyStart = std::chrono::steady_clock::now();

            verified.valid = true;
            verified.x = config.minibrotX;
            verified.y = config.minibrotY;
            verified.period = config.minibrotPeriod;
            verified.passed = verifyMinibrotModel(
                model, config.minibrotSizeReal, config.minibrotSizeImag, config.minibrotPeriod, false, orbit
            );
            verified.bulbPassed = verified.passed && verifyMinibrotModel(
                model, config.minibrotSizeReal, config.minibrotSizeImag, config.minibrotPeriod, true, orbit
            );

            const double verifyMs = 1000.0 * std::chrono::duration<double>(
                std::chrono::steady_clock::now() - verifyStart
            ).count();

            logError(
                "[minicopia] interior periodo=" + std::to_string(config.minibrotPeriod)
                + " cardioide=" + (verified.passed ? "si" : "no")
                + " bulbo=" + (verified.bulbPassed ? "si" : "no")
                + " verificacion=" + std::to_string(static_cast<int>(verifyMs)) + "ms"
            );
        }

        model.enabled = verified.passed;
        model.bulbEnabled = verified.bulbPassed;
        return model;
    }

    // Deliberadamente SIN techo a cuántas veces puede rebasear un
    // mismo píxel, ni presupuesto compartido entre píxeles: se
    // probaron ambos (un tope por píxel y un presupuesto agregado
    // por franja de filas) y los dos empeoraban el rendimiento en
    // vez de mejorarlo. La razón: una vez agotado cualquiera de los
    // dos, el píxel cae al camino anterior a rebasing —"ignorar la
    // señal y seguir con dz corrupto" (si no hay presupuesto de
    // fallback) o BigFloat acotado (si lo hay)— y un dz corrupto
    // rara vez escapa limpio, así que termina corriendo el
    // maxIterations COMPLETO de todas formas: más caro que dejarlo
    // rebasear. Como cada rebase es un reinicio O(1) (no una
    // iteración BigFloat) y n —la iteración verdadera— ya está
    // acotada por maxIterations sin importar cuántas veces se
    // rebasee, no hace falta ningún techo adicional por seguridad.
    struct PerturbationResult
    {
        EscapeResult escape;
        bool needsFallback;
    };

    // allowFallback indica si quien llama todavía tiene presupuesto
    // para corregir un glitch con computeEscapeBigFloatFallback. Si
    // es false, esta función NUNCA devuelve un resultado a mitad de
    // resolver (ver más abajo): un glitch sin corrección después
    // tiene magnitud casi cero, y alimentar eso a
    // computeSmoothIterations() calcula log() de un valor inválido
    // — el resultado (NaN) se ve como una mancha negra al castear a
    // color. Sin presupuesto, se ignora la señal de glitch y se
    // sigue iterando (perdiendo algo de precisión puntual, nunca
    // corrompiendo el color), y si se acaba la órbita de referencia
    // sin resolver el píxel, se lo da por interior en vez de
    // devolver un punto "escapado" con datos basura. Antes de
    // llegar a necesitar ese presupuesto, ver "Rebasing" más abajo:
    // resuelve la MAYORÍA de las cancelaciones sin BigFloat.
    // Estado de un píxel al empezar a iterar la perturbación: en n=0
    // con dz=0, o en n=skipIterations evaluando la serie (ver más
    // abajo). Compartido por computeEscapePerturbation y por la
    // versión de a 4 píxeles (iteratePerturbationAvx2).
    struct PerturbationStart
    {
        double zr = 0.0;
        double zi = 0.0;
        double dzReal = 0.0;
        double dzImag = 0.0;
        double dr = 0.0;
        double di = 0.0;
        int startN = 0;
    };

    PerturbationStart startPerturbation(
        double dcReal,
        double dcImag,
        const ReferenceOrbit& orbit,
        int skipIterations
    )
    {
        double zr = 0.0;
        double zi = 0.0;

        double dzReal = 0.0;
        double dzImag = 0.0;

        // Derivada d(z)/d(c) del PÍXEL (no de la referencia): la
        // misma regla D_{n+1}=2·z_n·D_n+1 de computeEscape, pero
        // usando el z completo (Z_n+dz_n) porque Z_n no depende de
        // dc y no aporta a esta derivada. Se calcula con el z_n
        // ANTERIOR a este paso (zFullRealOld/zFullImagOld), antes
        // de actualizar dzReal/dzImag — ver "Sombreado pseudo-3D"
        // junto a computeLightingNormal.
        double dr = 0.0;
        double di = 0.0;

        int startN = 0;

        if (skipIterations > 0)
        {
            // Arranca en n=S evaluando la serie de Taylor de
            // ReferenceOrbit en el dc de ESTE píxel (ver "Series
            // approximation"), en vez de en n=0 con dz=0: los
            // primeros S pasos ya se sabe que son, hasta
            // SA_TOLERANCE, los mismos para cualquier píxel de este
            // fotograma.
            const int s = skipIterations;

            const std::array<double, SA_ORDER>& sa = orbit.saReal[s - 1];
            const std::array<double, SA_ORDER>& saIm = orbit.saImag[s - 1];

            // Evalúa dz_S = Σ_k sa[k]·u^(k+1) por Horner (mismo
            // resultado que expandir cada potencia de dc por
            // separado, con O(SA_ORDER) multiplicaciones complejas
            // en vez de precalcular dc², dc³, ... una por una) y, en
            // paralelo, su derivada d(dz_S)/d(dc) = Σ_k (k+1)·sa[k]·dc^k
            // — ver "Sombreado pseudo-3D" junto a
            // computeLightingNormal: da la derivada correcta en el
            // punto de salto sin necesitar una serie aparte solo
            // para la iluminación.
            //
            // Los coeficientes son de u = dc/saScale (ver
            // ReferenceOrbit::saScale); saScale es potencia de 2, así
            // que pasar de dc a u no redondea.
            const double uReal = dcReal / orbit.saScale;
            const double uImag = dcImag / orbit.saScale;

            double accReal = sa[SA_ORDER - 1];
            double accImag = saIm[SA_ORDER - 1];

            double accDReal = static_cast<double>(SA_ORDER) * sa[SA_ORDER - 1];
            double accDImag = static_cast<double>(SA_ORDER) * saIm[SA_ORDER - 1];

            for (int k = SA_ORDER - 2; k >= 0; --k)
            {
                const double newAccReal = accReal * uReal - accImag * uImag + sa[k];
                const double newAccImag = accReal * uImag + accImag * uReal + saIm[k];
                accReal = newAccReal;
                accImag = newAccImag;

                const double coeff = static_cast<double>(k + 1);
                const double newAccDReal = accDReal * uReal - accDImag * uImag + coeff * sa[k];
                const double newAccDImag = accDReal * uImag + accDImag * uReal + coeff * saIm[k];
                accDReal = newAccDReal;
                accDImag = newAccDImag;
            }

            dzReal = accReal * uReal - accImag * uImag;
            dzImag = accReal * uImag + accImag * uReal;

            // d(dz)/d(dc) = d(dz)/du · du/dc = (Horner en u) / saScale.
            dr = accDReal / orbit.saScale;
            di = accDImag / orbit.saScale;

            zr = orbit.zReal[s - 1];
            zi = orbit.zImag[s - 1];

            startN = s;
        }

        return PerturbationStart{zr, zi, dzReal, dzImag, dr, di, startN};
    }

    PerturbationResult computeEscapePerturbation(
        double dcReal,
        double dcImag,
        const ReferenceOrbit& orbit,
        int maxIterations,
        bool allowFallback,
        int skipIterations
    )
    {
        const PerturbationStart start = startPerturbation(dcReal, dcImag, orbit, skipIterations);

        double zr = start.zr;
        double zi = start.zi;
        double dzReal = start.dzReal;
        double dzImag = start.dzImag;
        double dr = start.dr;
        double di = start.di;
        const int startN = start.startN;

        const int refLength = static_cast<int>(orbit.zReal.size());

        // Detección de periodicidad sobre el punto REAL del píxel
        // (Z_n + dz_n), igual que en computeEscape: si la órbita
        // repite exactamente un punto ya visto, quedó atrapada en
        // un ciclo y es imposible que escape después. Sin esto,
        // cada píxel interior corre las maxIterations completas —
        // exactamente el costo que esta misma optimización ya
        // había eliminado en el camino sin perturbación, y que acá
        // se había quedado afuera por descuido. Arranca de cero
        // aunque la iteración empiece en n=S: no necesita historia
        // previa, solo detectar un ciclo desde donde sea que
        // empecemos.
        double checkReal = 0.0;
        double checkImag = 0.0;
        int checkPeriod = 1;
        int checkCounter = 0;

        // --------------------------------------------------------
        // Rebasing
        //
        // dz_n = z_n - Z_{refIndex} vale para CUALQUIER elección de
        // refIndex, no solo refIndex=n: la identidad de la
        // perturbación (dz_{k+1}=2·Z_k·dz_k+dz_k²+dc, derivada al
        // principio de este archivo) sale de restar z_{k+1}=z_k²+c
        // menos Z_{k+1}=Z_k²+C_ref y factorizar — eso vale para
        // cualquier k mientras Z_k,Z_{k+1} sean entradas
        // CONSECUTIVAS de la misma órbita de referencia, sin
        // importar qué "iteración verdadera" n les asignemos por
        // fuera. refIndex es ese índice de referencia, DESACOPLADO
        // de n (la iteración verdadera, que sigue contando para el
        // color y el límite de maxIterations sin verse afectada).
        //
        // Cuando actualReal/actualImag (z_n, el valor real) resulta
        // mucho más chico que dzReal/dzImag (cancelación — la misma
        // señal que antes solo servía para pedir el fallback en
        // BigFloat), en vez de resignarse a perder precisión: como
        // Z_0=0 exactamente, dz = z_n - Z_0 = z_n SIN NINGUNA
        // aproximación — alcanza con tratar el z_n recién detectado
        // como el dz de un reinicio contra el PRINCIPIO de la misma
        // órbita de referencia (refIndex=0) y seguir iterando desde
        // ahí. Es exacto, no una aproximación, por eso no hace
        // falta presupuesto de fallback para intentarlo. refIndex
        // puede reiniciarse así varias veces por píxel; cada
        // reinicio es, en la práctica, la causa real detrás de la
        // mayoría de las manchas negras que antes solo se
        // disimulaban con el fallback en BigFloat o se pintaban
        // como interior.
        //
        // Solo si la cancelación reaparece casi de inmediato después
        // de un rebase (ver REBASE_MIN_ITERATIONS_BEFORE_RETRY) se
        // sospecha que rebasear no está ayudando en esta zona
        // puntual, y recién ahí se cae al camino anterior (fallback
        // en BigFloat, o ignorar la señal sin presupuesto).
        // --------------------------------------------------------

        int refIndex = startN;
        int iterationsSinceRebase = REBASE_MIN_ITERATIONS_BEFORE_RETRY;

        for (int n = startN; n < maxIterations; ++n)
        {
            if (refIndex >= refLength)
            {
                // La referencia se acabó (su órbita escapó antes que la
                // de este píxel). Mismo rebase exacto que ante una
                // cancelación (ver "Rebasing" más arriba): como Z_0 = 0,
                // dz = z_n - Z_0 = z_n, y se sigue desde el principio de
                // la referencia. Antes el píxel se daba por interior:
                // con el centro de la cámara afuera del conjunto (lo
                // normal en el borde) y maxIterations más largo que su
                // órbita, eso pintaba de negro todo lo que tardaba más
                // en escapar que el propio centro. Medido en una
                // minicopia de período 1312 a 3.5e-20: 100% de la
                // imagen negra sin SA, bloques negros por tile con SA.
                dzReal += zr;
                dzImag += zi;
                zr = 0.0;
                zi = 0.0;
                refIndex = 0;
                iterationsSinceRebase = 0;
            }

            const double zFullRealOld = zr + dzReal;
            const double zFullImagOld = zi + dzImag;

            // dz_{n+1} = 2·Z_n·dz_n + dz_n² + dc
            const double newDzReal =
                2.0 * (zr * dzReal - zi * dzImag)
                + (dzReal * dzReal - dzImag * dzImag)
                + dcReal;

            const double newDzImag =
                2.0 * (zr * dzImag + zi * dzReal)
                + 2.0 * dzReal * dzImag
                + dcImag;

            dzReal = newDzReal;
            dzImag = newDzImag;

            const double newDr = 2.0 * (zFullRealOld * dr - zFullImagOld * di) + 1.0;
            const double newDi = 2.0 * (zFullRealOld * di + zFullImagOld * dr);

            dr = newDr;
            di = newDi;

            const double dMagSq = dr * dr + di * di;

            if (dMagSq > 1e250)
            {
                dr *= 1e-150;
                di *= 1e-150;
            }

            zr = orbit.zReal[refIndex];
            zi = orbit.zImag[refIndex];
            ++refIndex;

            const double actualReal = zr + dzReal;
            const double actualImag = zi + dzImag;

            const double actualMagSq = actualReal * actualReal + actualImag * actualImag;
            const double dzMagSq = dzReal * dzReal + dzImag * dzImag;

            if (dzMagSq > 0.0 && actualMagSq < dzMagSq * GLITCH_MAGNITUDE_RATIO)
            {
                if (iterationsSinceRebase >= REBASE_MIN_ITERATIONS_BEFORE_RETRY)
                {
                    // Ver "Rebasing" más arriba: exacto, no una
                    // aproximación, así que no hace falta
                    // presupuesto de fallback para esto. Deliberado
                    // no limitarlo con un presupuesto compartido
                    // (se probó y empeoraba las cosas): una vez
                    // agotado, el píxel cae a "ignorar la señal y
                    // seguir con dz corrupto" (ver más abajo), que
                    // rara vez escapa limpio y termina corriendo el
                    // maxIterations COMPLETO de todas formas — más
                    // caro que dejar rebasear, no más barato.
                    dzReal = actualReal;
                    dzImag = actualImag;
                    zr = 0.0;
                    zi = 0.0;
                    refIndex = 0;
                    iterationsSinceRebase = 0;
                    continue;
                }

                // Rebasear hace poco no evitó que la cancelación
                // volviera casi de inmediato: cae al camino
                // anterior, igual que antes de que existiera
                // rebasing.
                if (allowFallback)
                {
                    return PerturbationResult{ EscapeResult{n + 1, actualReal, actualImag}, true };
                }
            }

            ++iterationsSinceRebase;

            // Solo vale comparar z = Z + dz en double si dz sobrevive a
            // la suma. En zoom profundo dz queda muy por debajo de la
            // precisión de Z, z en double es solo Z, y cuando la
            // referencia sombrea el ciclo de una minicopia cercana sus
            // valores se repiten en double: la comparación detectaba
            // el "ciclo" de la referencia, no el del píxel, y lo daba
            // por interior. Medido en una minicopia de período 1312 a
            // 3.5e-20: todos los píxeles cortaban en n=10814, y en
            // BigFloat escapaban en 37062, 81697... Un píxel interior
            // de verdad pasa cerca de 0 en cada período, rebasea, y
            // ahí dz pasa a ser el z completo: la detección sigue
            // funcionando para él.
            const bool dzResolved = dzMagSq > actualMagSq * 1e-20;

            if (dzResolved && actualReal == checkReal && actualImag == checkImag)
            {
                return PerturbationResult{ EscapeResult{maxIterations, actualReal, actualImag}, false };
            }

            if (++checkCounter >= checkPeriod)
            {
                checkCounter = 0;
                checkPeriod *= 2;
                checkReal = actualReal;
                checkImag = actualImag;
            }

            if (actualMagSq > 4.0)
            {
                const LightingNormal normal =
                    computeLightingNormal(actualReal, actualImag, dr, di);

                return PerturbationResult{
                    EscapeResult{n + 1, actualReal, actualImag, normal.re, normal.im}, false
                };
            }
        }

        return PerturbationResult{ EscapeResult{maxIterations, zr + dzReal, zi + dzImag}, false };
    }

    // --------------------------------------------------------
    // Perturbación de a 4 píxeles (AVX2)
    //
    // Una iteración de computeEscapePerturbation es una cadena de
    // multiplicaciones y sumas donde cada paso espera al anterior:
    // el procesador pasa la mayor parte del tiempo esperando
    // resultados, no calculando. iteratePerturbationAvx2 lleva 4
    // píxeles independientes en los 4 carriles de un registro AVX2:
    // las mismas instrucciones avanzan los 4 a la vez.
    //
    // Hace exactamente las mismas operaciones, en el mismo orden y
    // sin FMA (que redondea distinto), que computeEscapePerturbation:
    // el resultado de cada píxel es idéntico bit a bit. Lo raro
    // (rebase, fin de la referencia, reescalar la derivada) se aplica
    // con máscaras solo cuando algún carril lo necesita. Cuando un
    // píxel termina (escapa, cierra un ciclo, llega a maxIterations o
    // pide fallback), se entrega su resultado y el carril pasa al
    // píxel siguiente, así los 4 carriles siguen ocupados aunque cada
    // píxel tarde distinto.
    //
    // nextTask(task) da el próximo píxel (false si no hay más);
    // finish(task, result) recibe cada resultado y puede agregar
    // píxeles nuevos (las submuestras de un píxel de borde).
    // --------------------------------------------------------

    struct PerturbationTask
    {
        double dcReal = 0.0;
        double dcImag = 0.0;
        int skipIterations = 0;
        int id = 0;
        bool allowFallback = false;
    };

    // Con FRACTAL_SCALAR=1 en el entorno se usa siempre el camino de
    // a un píxel, para comparar las dos versiones sin recompilar.
    bool useAvx2Perturbation()
    {
#if FRACTAL_HAS_AVX2_PATH
        static const bool available = []
        {
            const char* forceScalar = std::getenv("FRACTAL_SCALAR");
            if (forceScalar != nullptr && forceScalar[0] == '1')
            {
                return false;
            }
#if defined(_MSC_VER)
            int info[4] = {};
            __cpuid(info, 0);
            if (info[0] < 7)
            {
                return false;
            }
            __cpuid(info, 1);
            const bool osSavesYmm = (info[2] & (1 << 27)) != 0 && (_xgetbv(0) & 0x6) == 0x6;
            const bool hasAvx = (info[2] & (1 << 28)) != 0;
            __cpuidex(info, 7, 0);
            const bool hasAvx2 = (info[1] & (1 << 5)) != 0;
            return osSavesYmm && hasAvx && hasAvx2;
#else
            __builtin_cpu_init();
            return __builtin_cpu_supports("avx2") != 0;
#endif
        }();
        return available;
#else
        return false;
#endif
    }

#if FRACTAL_HAS_AVX2_PATH
    template <typename NextTask, typename Finish>
    FRACTAL_TARGET_AVX2 void iteratePerturbationAvx2(
        const ReferenceOrbit& orbit,
        int maxIterations,
        NextTask&& nextTask,
        Finish&& finish
    )
    {
        constexpr int LANES = 4;

        const int refLength = static_cast<int>(orbit.zReal.size());

        if (refLength == 0)
        {
            PerturbationTask task;
            while (nextTask(task))
            {
                finish(task, computeEscapePerturbation(
                    task.dcReal, task.dcImag, orbit, maxIterations, task.allowFallback, task.skipIterations
                ));
            }
            return;
        }

        // Estado de los carriles en memoria. Lo vectorial se lee a
        // registros al empezar un tramo de iteraciones rápidas y se
        // vuelve a escribir al salir; los contadores enteros de cada
        // píxel (n, índice de referencia, iteraciones desde el último
        // rebase, contador del chequeo de ciclo) no se tocan en el
        // bucle rápido: avanzan todos juntos, así que alcanza con un
        // solo contador k y sumarlo al salir.
        alignas(32) double zr[LANES], zi[LANES], dzr[LANES], dzi[LANES];
        alignas(32) double dr[LANES], di[LANES], dcr[LANES], dci[LANES];
        alignas(32) double ckr[LANES], cki[LANES], ar[LANES], ai[LANES];
        alignas(32) double active[LANES];
        int n[LANES], ref[LANES], isr[LANES], ckc[LANES], ckp[LANES];
        bool isActive[LANES], allow[LANES];
        PerturbationTask tasks[LANES];

        const double allOnes = []
        {
            double d;
            const uint64_t bits = ~uint64_t{0};
            std::memcpy(&d, &bits, sizeof(d));
            return d;
        }();

        // Carga en el carril el próximo píxel; los que terminan antes
        // de empezar (la serie ya los dejó en maxIterations) se
        // entregan en el momento. Sin más píxeles, el carril queda
        // inactivo: sigue iterando ceros (su máscara apaga todo lo que
        // pudiera disparar) para no ramificar el bucle rápido.
        const auto fill = [&](int lane) -> bool
        {
            PerturbationTask task;
            while (nextTask(task))
            {
                const PerturbationStart start =
                    startPerturbation(task.dcReal, task.dcImag, orbit, task.skipIterations);

                if (start.startN >= maxIterations)
                {
                    finish(task, PerturbationResult{
                        EscapeResult{maxIterations, start.zr + start.dzReal, start.zi + start.dzImag}, false
                    });
                    continue;
                }

                tasks[lane] = task;
                zr[lane] = start.zr;
                zi[lane] = start.zi;
                dzr[lane] = start.dzReal;
                dzi[lane] = start.dzImag;
                dr[lane] = start.dr;
                di[lane] = start.di;
                dcr[lane] = task.dcReal;
                dci[lane] = task.dcImag;
                ckr[lane] = 0.0;
                cki[lane] = 0.0;
                active[lane] = allOnes;
                isActive[lane] = true;
                allow[lane] = task.allowFallback;
                n[lane] = start.startN;
                ref[lane] = start.startN;
                isr[lane] = REBASE_MIN_ITERATIONS_BEFORE_RETRY;
                ckc[lane] = 0;
                ckp[lane] = 1;
                return true;
            }

            zr[lane] = zi[lane] = dzr[lane] = dzi[lane] = 0.0;
            dr[lane] = di[lane] = dcr[lane] = dci[lane] = 0.0;
            ckr[lane] = cki[lane] = 0.0;
            active[lane] = 0.0;
            isActive[lane] = false;
            allow[lane] = false;
            n[lane] = ref[lane] = isr[lane] = ckc[lane] = 0;
            ckp[lane] = 1;
            return false;
        };

        int activeLanes = 0;
        for (int lane = 0; lane < LANES; ++lane)
        {
            activeLanes += fill(lane) ? 1 : 0;
        }

        const double* pairs = orbit.zPairs.data();

        const __m256d two = _mm256_set1_pd(2.0);
        const __m256d one = _mm256_set1_pd(1.0);
        const __m256d four = _mm256_set1_pd(4.0);
        const __m256d glitchRatio = _mm256_set1_pd(GLITCH_MAGNITUDE_RATIO);
        const __m256d derivativeLimit = _mm256_set1_pd(1e250);

        while (activeLanes > 0)
        {
            // Cuántas iteraciones rápidas pueden correr antes de que
            // algún carril necesite el camino lento por su contador:
            // fin de la referencia (arriba de la iteración), o
            // maxIterations / renovar el punto del chequeo de ciclo
            // (al final).
            int topEvent = std::numeric_limits<int>::max();
            int endEvent = std::numeric_limits<int>::max();
            for (int lane = 0; lane < LANES; ++lane)
            {
                topEvent = std::min(topEvent, refLength - ref[lane]);
                if (isActive[lane])
                {
                    endEvent = std::min(endEvent, maxIterations - n[lane]);
                    endEvent = std::min(endEvent, ckp[lane] - ckc[lane]);
                }
            }

            __m256d ZR = _mm256_load_pd(zr), ZI = _mm256_load_pd(zi);
            __m256d DZR = _mm256_load_pd(dzr), DZI = _mm256_load_pd(dzi);
            __m256d DR = _mm256_load_pd(dr), DI = _mm256_load_pd(di);
            const __m256d DCR = _mm256_load_pd(dcr), DCI = _mm256_load_pd(dci);
            const __m256d CKR = _mm256_load_pd(ckr), CKI = _mm256_load_pd(cki);
            const __m256d ACT = _mm256_load_pd(active);
            __m256d AR = _mm256_setzero_pd(), AI = _mm256_setzero_pd();

            const double* ref0 = pairs + 2 * static_cast<ptrdiff_t>(ref[0]);
            const double* ref1 = pairs + 2 * static_cast<ptrdiff_t>(ref[1]);
            const double* ref2 = pairs + 2 * static_cast<ptrdiff_t>(ref[2]);
            const double* ref3 = pairs + 2 * static_cast<ptrdiff_t>(ref[3]);

            int k = 0;
            bool stoppedAtTop = false;

            for (;;)
            {
                if (k >= topEvent)
                {
                    stoppedAtTop = true;
                    break;
                }

                const __m256d zFullR = _mm256_add_pd(ZR, DZR);
                const __m256d zFullI = _mm256_add_pd(ZI, DZI);

                // dz = 2·Z·dz + dz² + dc
                const __m256d newDzR = _mm256_add_pd(
                    _mm256_add_pd(
                        _mm256_mul_pd(two, _mm256_sub_pd(_mm256_mul_pd(ZR, DZR), _mm256_mul_pd(ZI, DZI))),
                        _mm256_sub_pd(_mm256_mul_pd(DZR, DZR), _mm256_mul_pd(DZI, DZI))
                    ),
                    DCR
                );
                const __m256d newDzI = _mm256_add_pd(
                    _mm256_add_pd(
                        _mm256_mul_pd(two, _mm256_add_pd(_mm256_mul_pd(ZR, DZI), _mm256_mul_pd(ZI, DZR))),
                        _mm256_mul_pd(_mm256_mul_pd(two, DZR), DZI)
                    ),
                    DCI
                );
                DZR = newDzR;
                DZI = newDzI;

                const __m256d newDR = _mm256_add_pd(
                    _mm256_mul_pd(two, _mm256_sub_pd(_mm256_mul_pd(zFullR, DR), _mm256_mul_pd(zFullI, DI))),
                    one
                );
                const __m256d newDI =
                    _mm256_mul_pd(two, _mm256_add_pd(_mm256_mul_pd(zFullR, DI), _mm256_mul_pd(zFullI, DR)));
                DR = newDR;
                DI = newDI;

                // Z_ref de cada carril: (re, im) de dos carriles por
                // registro y después se separan reales e imaginarios.
                const ptrdiff_t offset = 2 * static_cast<ptrdiff_t>(k);
                const __m256d pairs02 = _mm256_insertf128_pd(
                    _mm256_castpd128_pd256(_mm_loadu_pd(ref0 + offset)), _mm_loadu_pd(ref2 + offset), 1
                );
                const __m256d pairs13 = _mm256_insertf128_pd(
                    _mm256_castpd128_pd256(_mm_loadu_pd(ref1 + offset)), _mm_loadu_pd(ref3 + offset), 1
                );
                ZR = _mm256_unpacklo_pd(pairs02, pairs13);
                ZI = _mm256_unpackhi_pd(pairs02, pairs13);
                ++k;

                AR = _mm256_add_pd(ZR, DZR);
                AI = _mm256_add_pd(ZI, DZI);

                const __m256d actualMagSq = _mm256_add_pd(_mm256_mul_pd(AR, AR), _mm256_mul_pd(AI, AI));
                const __m256d dzMagSq = _mm256_add_pd(_mm256_mul_pd(DZR, DZR), _mm256_mul_pd(DZI, DZI));
                const __m256d dMagSq = _mm256_add_pd(_mm256_mul_pd(DR, DR), _mm256_mul_pd(DI, DI));

                // Lo que necesita el camino lento: cancelación (rebase
                // o fallback), escape, derivada por reescalar, o un
                // posible ciclo (z igual al punto guardado).
                const __m256d rare = _mm256_and_pd(
                    _mm256_or_pd(
                        _mm256_or_pd(
                            _mm256_cmp_pd(actualMagSq, _mm256_mul_pd(dzMagSq, glitchRatio), _CMP_LT_OQ),
                            _mm256_cmp_pd(actualMagSq, four, _CMP_GT_OQ)
                        ),
                        _mm256_or_pd(
                            _mm256_cmp_pd(dMagSq, derivativeLimit, _CMP_GT_OQ),
                            _mm256_and_pd(_mm256_cmp_pd(AR, CKR, _CMP_EQ_OQ), _mm256_cmp_pd(AI, CKI, _CMP_EQ_OQ))
                        )
                    ),
                    ACT
                );

                if (_mm256_movemask_pd(rare) != 0 || k >= endEvent)
                {
                    break;
                }
            }

            _mm256_store_pd(zr, ZR); _mm256_store_pd(zi, ZI);
            _mm256_store_pd(dzr, DZR); _mm256_store_pd(dzi, DZI);
            _mm256_store_pd(dr, DR); _mm256_store_pd(di, DI);
            _mm256_store_pd(ar, AR); _mm256_store_pd(ai, AI);

            if (stoppedAtTop)
            {
                // k iteraciones completas, todas por el camino rápido.
                // Después, el rebase de fin de referencia de
                // computeEscapePerturbation, en todos los carriles.
                for (int lane = 0; lane < LANES; ++lane)
                {
                    ref[lane] += k;
                    n[lane] += k;
                    isr[lane] += k;
                    ckc[lane] += k;

                    if (ref[lane] >= refLength)
                    {
                        dzr[lane] += zr[lane];
                        dzi[lane] += zi[lane];
                        zr[lane] = 0.0;
                        zi[lane] = 0.0;
                        ref[lane] = 0;
                        isr[lane] = 0;
                    }
                }
                continue;
            }

            // La última iteración llegó hasta leer Z y calcular z: lo
            // que sigue es el resto de esa iteración, carril por
            // carril, igual que en computeEscapePerturbation.
            for (int lane = 0; lane < LANES; ++lane)
            {
                ref[lane] += k;
                n[lane] += k - 1;
                isr[lane] += k - 1;
                ckc[lane] += k - 1;

                if (!isActive[lane])
                {
                    continue;
                }

                const double dMagSq = dr[lane] * dr[lane] + di[lane] * di[lane];
                if (dMagSq > 1e250)
                {
                    dr[lane] *= 1e-150;
                    di[lane] *= 1e-150;
                }

                const double actualReal = ar[lane];
                const double actualImag = ai[lane];
                const double actualMagSq = actualReal * actualReal + actualImag * actualImag;
                const double dzMagSq = dzr[lane] * dzr[lane] + dzi[lane] * dzi[lane];

                bool done = false;
                PerturbationResult result{};

                if (dzMagSq > 0.0 && actualMagSq < dzMagSq * GLITCH_MAGNITUDE_RATIO
                    && isr[lane] >= REBASE_MIN_ITERATIONS_BEFORE_RETRY)
                {
                    dzr[lane] = actualReal;
                    dzi[lane] = actualImag;
                    zr[lane] = 0.0;
                    zi[lane] = 0.0;
                    ref[lane] = 0;
                    isr[lane] = 0;

                    if (++n[lane] >= maxIterations)
                    {
                        result = PerturbationResult{EscapeResult{maxIterations, actualReal, actualImag}, false};
                        done = true;
                    }
                }
                else if (dzMagSq > 0.0 && actualMagSq < dzMagSq * GLITCH_MAGNITUDE_RATIO && allow[lane])
                {
                    result = PerturbationResult{EscapeResult{n[lane] + 1, actualReal, actualImag}, true};
                    done = true;
                }
                else
                {
                    ++isr[lane];

                    const bool dzResolved = dzMagSq > actualMagSq * 1e-20;

                    if (dzResolved && actualReal == ckr[lane] && actualImag == cki[lane])
                    {
                        result = PerturbationResult{EscapeResult{maxIterations, actualReal, actualImag}, false};
                        done = true;
                    }
                    else
                    {
                        if (++ckc[lane] >= ckp[lane])
                        {
                            ckc[lane] = 0;
                            ckp[lane] *= 2;
                            ckr[lane] = actualReal;
                            cki[lane] = actualImag;
                        }

                        if (actualMagSq > 4.0)
                        {
                            const LightingNormal normal =
                                computeLightingNormal(actualReal, actualImag, dr[lane], di[lane]);
                            result = PerturbationResult{
                                EscapeResult{n[lane] + 1, actualReal, actualImag, normal.re, normal.im}, false
                            };
                            done = true;
                        }
                        else if (++n[lane] >= maxIterations)
                        {
                            result = PerturbationResult{EscapeResult{maxIterations, actualReal, actualImag}, false};
                            done = true;
                        }
                    }
                }

                if (done)
                {
                    finish(tasks[lane], result);
                    activeLanes -= fill(lane) ? 0 : 1;
                }
            }
        }

        _mm256_zeroupper();
    }
#endif

    // Recalculo directo en BigFloat para los píxeles marcados como
    // glitch: más lento (aritmética de precisión arbitraria por
    // iteración en vez de un double normal), pero exacto, y son una
    // minoría de píxeles — el costo total sigue siendo bajo.
    EscapeResult computeEscapeBigFloatFallback(
        const BigFloat& centerX,
        const BigFloat& centerY,
        double dcReal,
        double dcImag,
        int maxIterations
    )
    {
        const BigFloat cx = centerX + BigFloat::fromDouble(dcReal);
        const BigFloat cy = centerY + BigFloat::fromDouble(dcImag);

        BigFloat zx;
        BigFloat zy;

        // Misma detección de periodicidad que en el camino
        // principal (ver computeEscape): acá cada iteración es
        // aritmética BigFloat, mucho más cara, así que un píxel
        // interior sin esto sería el caso más costoso posible.
        //
        // El chequeo debe hacerse sobre el z DESPUÉS de actualizar
        // (como en computeEscape), nunca antes: z arranca en 0
        // exactamente igual que el centinela inicial de
        // checkX/checkY (también 0), así que comparar contra el z
        // de ANTES de la primera actualización disparaba un "ciclo"
        // falso en la primerísima iteración — este camino
        // devolvía SIEMPRE "interior" (negro) sin importar el
        // punto, para cualquier entrada. Como es el único camino
        // que resuelve los píxeles más difíciles (los que
        // necesitan corrección en BigFloat), este bug era en la
        // práctica una fuente directa de manchas negras.
        double checkX = 0.0;
        double checkY = 0.0;
        int checkPeriod = 1;
        int checkCounter = 0;

        // Misma derivada d(z)/d(c) que en computeEscape, en double
        // normal (ver "Sombreado pseudo-3D"): no hace falta
        // precisión BigFloat para esto, solo para la posición.
        double dr = 0.0;
        double di = 0.0;

        int iteration = 0;
        bool cycleDetected = false;
        double zxd = zx.toDouble();
        double zyd = zy.toDouble();

        while (zxd * zxd + zyd * zyd <= 4.0 && iteration < maxIterations)
        {
            const double newDr = 2.0 * (zxd * dr - zyd * di) + 1.0;
            const double newDi = 2.0 * (zxd * di + zyd * dr);

            const BigFloat newZx = zx * zx - zy * zy + cx;
            const BigFloat newZy = (zx * zy + zx * zy) + cy;

            zx = newZx;
            zy = newZy;
            dr = newDr;
            di = newDi;

            const double dMagSq = dr * dr + di * di;

            if (dMagSq > 1e250)
            {
                dr *= 1e-150;
                di *= 1e-150;
            }

            ++iteration;

            zxd = zx.toDouble();
            zyd = zy.toDouble();

            if (zxd == checkX && zyd == checkY)
            {
                iteration = maxIterations;
                cycleDetected = true;
                break;
            }

            if (++checkCounter >= checkPeriod)
            {
                checkCounter = 0;
                checkPeriod *= 2;
                checkX = zxd;
                checkY = zyd;
            }
        }

        const LightingNormal normal = computeLightingNormal(zxd, zyd, dr, di);

        return EscapeResult{iteration, zxd, zyd, normal.re, normal.im, cycleDetected};
    }

    template <typename Coord>
    void generateRows(
        const MandelbrotConfig& config,
        const Coord& centerX,
        const Coord& centerY,
        int rowStart,
        int rowEnd,
        int colStart,
        int colEnd,
        std::vector<PixelData>& pixelBuffer,
        PartialStats& stats,
        const std::atomic<bool>* cancelFlag
    )
    {
        const int width = config.width;
        const int height = config.height;

        const double aspectRatio =
            static_cast<double>(width) /
            static_cast<double>(height);

        // Offset de cada píxel respecto del centro, rotado por
        // config.rotation (ver ViewRotation).
        const ViewRotation rotation(config.rotation);
        const double xMin = -config.scale * aspectRatio;
        const double xRange = config.scale * aspectRatio * 2.0;
        const double yMin = -config.scale;
        const double yRange = config.scale * 2.0;
        const double dxStep = xRange / width;
        const double dyStep = yRange / height;

        const auto pointAt = [&](double offsetX, double offsetY, Coord& x, Coord& y)
        {
            double rx = 0.0;
            double ry = 0.0;
            rotation.apply(offsetX, offsetY, rx, ry);
            x = centerX + rx;
            y = centerY + ry;
        };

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

            const double offsetY =
                yMin + yRange * (static_cast<double>(py) / height);

            for (int px = colStart; px < colEnd; ++px)
            {
                const double offsetX =
                    xMin + xRange * (static_cast<double>(px) / width);

                Coord x{};
                Coord y{};
                pointAt(offsetX, offsetY, x, y);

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

                const int index = py * width + px;

                // Si centerInterior, el buffer queda en el
                // centinela (negro sólido en la segunda pasada): es
                // el único caso sin ambigüedad de "esto es del
                // conjunto". Todo lo demás se resuelve con la
                // paleta recién en colorizeBuffer, una vez que se
                // conoce el rango real de todo el fotograma.
                if (centerInterior)
                {
                    pixelBuffer[index] = PixelData{INTERIOR_SENTINEL, 0.0, 0.0};
                    continue;
                }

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
                    // segundos. El vector normal (ver más abajo) no
                    // se promedia entre submuestras: usa siempre la
                    // del píxel central. El ruido de alta frecuencia
                    // que eso deja (normales muy distintas entre
                    // píxeles vecinos cerca de dinámica caótica) se
                    // limpia después, en colorizeBuffer (blurNormal),
                    // con un blur espacial sobre el fotograma
                    // completo — más barato que promediar acá.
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
                            Coord sampleX{};
                            Coord sampleY{};
                            pointAt(offsetX + dxStep * offset[0], offsetY + dyStep * offset[1], sampleX, sampleY);

                            const EscapeResult sample = computeEscape(
                                sampleX, sampleY, config.maxIterations
                            );

                            smoothSum += isInterior(sample, config.maxIterations)
                                ? static_cast<double>(config.maxIterations)
                                : computeSmoothIterations(sample);
                        }

                        smoothSum *= 0.25;
                    }

                    ++localInterestingCount;
                    stats.minInterestingSmooth = std::min(stats.minInterestingSmooth, smoothSum);
                    stats.maxInterestingSmooth = std::max(stats.maxInterestingSmooth, smoothSum);
                }

                pixelBuffer[index] = rotation.screenPixel(smoothSum, centerEscape);
            }
        }

        stats.interestingCount += localInterestingCount;
    }

    // Espejo de generateRows() para el camino de perturbación: la
    // diferencia central es que px/py se convierten a un OFFSET
    // desde el centro (dcReal/dcImag, siempre del orden de
    // config.scale, nunca necesita más que un double) en vez de a
    // una coordenada absoluta en Coord. El resto —paleta,
    // supersampleo, detección de "interesante"— es idéntico a
    // generateRows() a propósito, para no arriesgar una segunda
    // implementación de esa lógica que pueda divergir con el
    // tiempo.
    void generatePerturbationRows(
        const MandelbrotConfig& config,
        const BigFloat& centerX,
        const BigFloat& centerY,
        const ReferenceOrbit& orbit,
        const SkipGrid& skipGrid,
        const MinibrotInteriorModel& minibrotInterior,
        int rowStart,
        int rowEnd,
        int colStart,
        int colEnd,
        double refOffsetReal,
        double refOffsetImag,
        std::atomic<int64_t>& fallbackBudget,
        std::vector<PixelData>& pixelBuffer,
        PartialStats& stats,
        const std::atomic<bool>* cancelFlag
    )
    {
        const int width = config.width;
        const int height = config.height;

        const double aspectRatio =
            static_cast<double>(width) / static_cast<double>(height);

        const double xMin = -config.scale * aspectRatio;
        const double xRange = config.scale * aspectRatio * 2.0;
        const double yMin = -config.scale;
        const double yRange = config.scale * 2.0;

        const double dxStep = xRange / width;
        const double dyStep = yRange / height;

        const ViewRotation rotation(config.rotation);

        // dc de un píxel: su offset (girado) respecto del centro de la
        // vista, más el del centro respecto de la referencia (ver
        // MandelbrotConfig::referenceX).
        const auto toDc = [&](double offsetX, double offsetY, double& dcReal, double& dcImag)
        {
            rotation.apply(offsetX, offsetY, dcReal, dcImag);
            dcReal += refOffsetReal;
            dcImag += refOffsetImag;
        };

        // fallbackBudget: ver MAX_FALLBACK_FRACTION. Es uno solo por
        // fotograma, compartido entre los hilos.

        // Techo de iteraciones para UNA sola llamada de fallback,
        // independiente de config.maxIterations: sin esto, un
        // único píxel que no escape rápido ni quede atrapado en un
        // ciclo detectable corre el maxIterations COMPLETO en
        // BigFloat (~200x el costo de una iteración normal) — con
        // maxIterations en los miles en zoom profundo, ESE SOLO
        // píxel ya alcanza para colgar el fotograma varios
        // segundos, sin importar qué tan chico sea
        // MAX_FALLBACK_FRACTION (ese presupuesto acota CUÁNTOS
        // píxeles pueden pedir fallback, no cuánto puede costar
        // CADA UNO). Con este techo, el costo de cualquier llamada
        // de fallback queda acotado a una constante. Si no se
        // resuelve dentro de este límite, se lo da por interior
        // (negro): una aproximación potencialmente incorrecta para
        // un puñado de píxeles muy puntuales, preferible a
        // arriesgar que el fotograma entero se cuelgue.
        constexpr int MAX_FALLBACK_ITERATIONS = 500;

        // Resultado final de un píxel a partir del de la perturbación:
        // corrige en BigFloat si pidió fallback.
        const auto completePixel = [&](const PerturbationResult& result, double dcReal, double dcImag, int skipIterations) -> EscapeResult
        {
            // result.needsFallback solo puede ser true si
            // allowFallback ya era true (ver el parámetro en
            // computeEscapePerturbation): nunca vamos a encontrarnos
            // acá con presupuesto agotado y un resultado que
            // necesite corrección.
            if (result.needsFallback)
            {
                const int fallbackCap = std::min(config.maxIterations, MAX_FALLBACK_ITERATIONS);

                // El fallback arranca de cero y corta en fallbackCap:
                // solo resuelve el píxel si escapa antes de ese tope o
                // si cierra un ciclo antes. result.escape.iteration es
                // la iteración a la que la perturbación llegó sin
                // escapar; si ya pasó el tope, el fallback no puede
                // verlo escapar. Medido en la cadena EJS (1e-12 a
                // 1e-25, 1366x768): ninguno de los fallbacks resolvía
                // nada, y costaban hasta 38 s de CPU por cuadro (a
                // 1e-25, 5618 píxeles x 500 iteraciones BigFloat).
                if (result.escape.iteration < fallbackCap)
                {
                    fallbackBudget.fetch_sub(1, std::memory_order_relaxed);

                    EscapeResult fallback = computeEscapeBigFloatFallback(
                        centerX, centerY, dcReal, dcImag, fallbackCap
                    );

                    const bool escaped =
                        fallback.zx * fallback.zx + fallback.zy * fallback.zy > 4.0;

                    if (escaped || fallback.iteration >= config.maxIterations)
                    {
                        return fallback;
                    }

                    // El fallback se detuvo en su tope sin que el píxel
                    // escapara. Antes ese resultado (iteración 500, |z|
                    // <= 2) se devolvía tal cual: isInterior lo daba por
                    // exterior (500 < maxIterations) y el valor suave
                    // salía ~501, o NaN si |z| < 1 (pintado de negro).
                    // Medido: en la cadena EJS, entre 139 (1e-12) y
                    // ~1000 (1e-20, 1e-25) puntos negros falsos por
                    // cuadro en el exterior; en minicopias de 1e-27 a
                    // 1e-95, interiores pintados como exterior.
                    if (fallback.cycleDetected)
                    {
                        // Cerró un ciclo: interior seguro.
                        fallback.iteration = config.maxIterations;
                        return fallback;
                    }
                }

                // Sin resolver: igual que cuando no queda presupuesto,
                // la perturbación ignora la señal de glitch y sigue.
                return computeEscapePerturbation(
                    dcReal, dcImag, orbit, config.maxIterations, false, skipIterations
                ).escape;
            }

            return result.escape;
        };

        const auto resolvePixel = [&](double dcReal, double dcImag, int skipIterations) -> EscapeResult
        {
            const bool allowFallback = fallbackBudget.load(std::memory_order_relaxed) > 0;

            return completePixel(
                computeEscapePerturbation(dcReal, dcImag, orbit, config.maxIterations, allowFallback, skipIterations),
                dcReal, dcImag, skipIterations
            );
        };

        size_t localInterestingCount = 0;

#if FRACTAL_HAS_AVX2_PATH
        if (useAvx2Perturbation())
        {
            // Mismo resultado que el bucle de abajo, pero cada tramo se
            // resuelve como una cola de píxeles para
            // iteratePerturbationAvx2: primero los centros y, a medida
            // que un centro resulta de borde, sus 3 submuestras. Cada
            // píxel se termina igual que abajo (mismo orden de suma).
            struct PendingPixel
            {
                int index = 0;
                EscapeResult center{};
                double samples[3] = {};
                int samplesLeft = 0;
            };

            std::vector<PendingPixel> pending;
            std::vector<PerturbationTask> queue;
            pending.reserve(static_cast<size_t>(colEnd - colStart));
            queue.reserve(static_cast<size_t>(colEnd - colStart) * 4);

            static constexpr double SAMPLE_OFFSETS[3][2] =
            {
                {0.5, 0.0},
                {0.0, 0.5},
                {0.5, 0.5}
            };

            for (int py = rowStart; py < rowEnd; ++py)
            {
                if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
                {
                    break;
                }

                const double offsetY =
                    yMin + yRange * (static_cast<double>(py) / height);

                const int tileY = py / SA_TILE_SIZE;

                pending.clear();
                queue.clear();

                for (int px = colStart; px < colEnd; ++px)
                {
                    const double offsetX =
                        xMin + xRange * (static_cast<double>(px) / width);

                    double dcReal = 0.0;
                    double dcImag = 0.0;
                    toDc(offsetX, offsetY, dcReal, dcImag);

                    const int index = py * width + px;

                    if (minibrotInterior.enabled && minibrotInterior.contains(dcReal, dcImag))
                    {
                        pixelBuffer[index] = PixelData{INTERIOR_SENTINEL, 0.0, 0.0};
                        continue;
                    }

                    PerturbationTask task;
                    task.dcReal = dcReal;
                    task.dcImag = dcImag;
                    task.skipIterations = skipGrid.at(px / SA_TILE_SIZE, tileY);
                    // id = 4·(píxel pendiente) + (0 centro, 1-3 submuestra)
                    task.id = static_cast<int>(pending.size()) * 4;
                    queue.push_back(task);

                    PendingPixel pixel;
                    pixel.index = index;
                    pending.push_back(pixel);
                }

                const auto finalizePixel = [&](PendingPixel& pixel)
                {
                    double smoothSum = computeSmoothIterations(pixel.center);

                    if (pixel.center.iteration >= 4)
                    {
                        if (config.allowSupersampling)
                        {
                            for (double sample : pixel.samples)
                            {
                                smoothSum += sample;
                            }

                            smoothSum *= 0.25;
                        }

                        ++localInterestingCount;
                        stats.minInterestingSmooth = std::min(stats.minInterestingSmooth, smoothSum);
                        stats.maxInterestingSmooth = std::max(stats.maxInterestingSmooth, smoothSum);
                    }

                    pixelBuffer[pixel.index] = rotation.screenPixel(smoothSum, pixel.center);
                };

                size_t queueHead = 0;

                const auto nextTask = [&](PerturbationTask& task) -> bool
                {
                    if (queueHead >= queue.size())
                    {
                        return false;
                    }

                    task = queue[queueHead++];
                    task.allowFallback = fallbackBudget.load(std::memory_order_relaxed) > 0;
                    return true;
                };

                const auto finishTask = [&](const PerturbationTask& task, const PerturbationResult& result)
                {
                    const EscapeResult escape = completePixel(result, task.dcReal, task.dcImag, task.skipIterations);
                    PendingPixel& pixel = pending[static_cast<size_t>(task.id / 4)];
                    const int sampleIndex = task.id % 4;

                    if (sampleIndex == 0)
                    {
                        if (isInterior(escape, config.maxIterations))
                        {
                            pixelBuffer[pixel.index] = PixelData{INTERIOR_SENTINEL, 0.0, 0.0};
                            return;
                        }

                        pixel.center = escape;

                        if (escape.iteration >= 4 && config.allowSupersampling)
                        {
                            const int px = pixel.index - py * width;
                            const double offsetX =
                                xMin + xRange * (static_cast<double>(px) / width);

                            for (int s = 0; s < 3; ++s)
                            {
                                PerturbationTask sample;
                                toDc(
                                    offsetX + dxStep * SAMPLE_OFFSETS[s][0], offsetY + dyStep * SAMPLE_OFFSETS[s][1],
                                    sample.dcReal, sample.dcImag
                                );
                                sample.skipIterations = task.skipIterations;
                                sample.id = task.id + s + 1;
                                queue.push_back(sample);
                            }

                            pixel.samplesLeft = 3;
                            return;
                        }

                        finalizePixel(pixel);
                        return;
                    }

                    pixel.samples[sampleIndex - 1] = isInterior(escape, config.maxIterations)
                        ? static_cast<double>(config.maxIterations)
                        : computeSmoothIterations(escape);

                    if (--pixel.samplesLeft == 0)
                    {
                        finalizePixel(pixel);
                    }
                };

                iteratePerturbationAvx2(orbit, config.maxIterations, nextTask, finishTask);
            }

            stats.interestingCount += localInterestingCount;
            return;
        }
#endif

        for (int py = rowStart; py < rowEnd; ++py)
        {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
            {
                break;
            }

            const double offsetY =
                yMin + yRange * (static_cast<double>(py) / height);

            const int tileY = py / SA_TILE_SIZE;

            for (int px = colStart; px < colEnd; ++px)
            {
                const double offsetX =
                    xMin + xRange * (static_cast<double>(px) / width);

                double dcReal = 0.0;
                double dcImag = 0.0;
                toDc(offsetX, offsetY, dcReal, dcImag);

                const int index = py * width + px;

                if (minibrotInterior.enabled && minibrotInterior.contains(dcReal, dcImag))
                {
                    pixelBuffer[index] = PixelData{INTERIOR_SENTINEL, 0.0, 0.0};
                    continue;
                }

                const int tileX = px / SA_TILE_SIZE;
                const int skipIterations = skipGrid.at(tileX, tileY);

                const EscapeResult centerEscape = resolvePixel(dcReal, dcImag, skipIterations);
                const bool centerInterior = isInterior(centerEscape, config.maxIterations);

                const bool isNearBoundary =
                    centerEscape.iteration >= 4 && !centerInterior;

                if (centerInterior)
                {
                    pixelBuffer[index] = PixelData{INTERIOR_SENTINEL, 0.0, 0.0};
                    continue;
                }

                double smoothSum = computeSmoothIterations(centerEscape);

                if (isNearBoundary)
                {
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
                            double sampleReal = 0.0;
                            double sampleImag = 0.0;
                            toDc(offsetX + dxStep * offset[0], offsetY + dyStep * offset[1], sampleReal, sampleImag);

                            const EscapeResult sample = resolvePixel(
                                sampleReal, sampleImag, skipIterations
                            );

                            smoothSum += isInterior(sample, config.maxIterations)
                                ? static_cast<double>(config.maxIterations)
                                : computeSmoothIterations(sample);
                        }

                        smoothSum *= 0.25;
                    }

                    ++localInterestingCount;
                    stats.minInterestingSmooth = std::min(stats.minInterestingSmooth, smoothSum);
                    stats.maxInterestingSmooth = std::max(stats.maxInterestingSmooth, smoothSum);
                }

                pixelBuffer[index] = rotation.screenPixel(smoothSum, centerEscape);
            }
        }

        stats.interestingCount += localInterestingCount;
    }

    // Presupuesto de fallback: sin esto, un fotograma donde
    // muchos píxeles necesiten recalcularse en BigFloat (cerca
    // de una minicopia del conjunto, donde la perturbación
    // falla más seguido) podía tardar decenas de segundos —
    // cada píxel en BigFloat cuesta ~200x lo que uno normal.
    // Una vez agotado el presupuesto del fotograma, se acepta el
    // resultado aproximado de la perturbación en vez de pagar ese
    // costo: alguna imprecisión puntual de color es preferible a
    // que el screensaver se cuelgue.
    constexpr double MAX_FALLBACK_FRACTION = 0.05;

    // Reparte el fotograma entre hilos en tramos de una fila y hasta
    // PARALLEL_SEGMENT_WIDTH píxeles, a demanda (un contador atómico):
    // cada hilo toma el tramo siguiente apenas termina el suyo. Antes cada hilo recibía un bloque fijo de filas, y en
    // zoom profundo las que cruzan una minicopia (píxeles interiores
    // que llegan a maxIterations) cuestan muchísimo más que el
    // resto: el fotograma tardaba lo que el hilo más cargado. Medido
    // al final de la cadena EJS a 137x77 con 16 hilos: 4.3 a 6.2
    // veces más lento que el reparto ideal.
    // Con filas enteras de a una seguía en 2.5-4.4: a renderScale bajo
    // hay pocas filas (77) y una sola fila cara ya marca el tiempo.
    //
    // rowsFn(row, colStart, colEnd, stats) calcula ese tramo y acumula
    // en stats (de ese hilo). Una excepción adentro se guarda en
    // partials[i] para relanzarla en el hilo que llamó a
    // generateMandelbrot: sin capturarla, std::terminate mataría el
    // proceso (las excepciones no cruzan el límite de un
    // std::thread).
    constexpr int PARALLEL_SEGMENT_WIDTH = 32;

    // Prioridad de los hilos de cálculo: un poco por debajo de la
    // normal. Son tantos como procesadores lógicos; a la misma
    // prioridad que el hilo principal (el que dibuja y anima el zoom
    // digital), este esperaba turno y el bucle se trababa mientras
    // durara un cuadro caro. Medido en vivo con el presupuesto de
    // 1/12 s: vueltas de hasta 93 ms (con 1/30 s, hasta 46 ms). Con
    // menos prioridad el principal pasa primero cuando lo necesita,
    // que es poco tiempo, y el cálculo usa el resto.
    void lowerCurrentThreadPriority()
    {
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    }

    template <typename RowsFn>
    void runRowsInParallel(
        int height,
        int width,
        unsigned int threadCount,
        std::vector<PartialStats>& partials,
        const std::atomic<bool>* cancelFlag,
        const RowsFn& rowsFn
    )
    {
        std::atomic<int> nextUnit{0};

        const int segmentsPerRow = (width + PARALLEL_SEGMENT_WIDTH - 1) / PARALLEL_SEGMENT_WIDTH;
        const int unitCount = height * segmentsPerRow;

        const auto work = [&](unsigned int i)
        {
            try
            {
                for (int unit = nextUnit.fetch_add(1, std::memory_order_relaxed);
                     unit < unitCount;
                     unit = nextUnit.fetch_add(1, std::memory_order_relaxed))
                {
                    if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
                    {
                        break;
                    }

                    const int row = unit / segmentsPerRow;
                    const int colStart = (unit % segmentsPerRow) * PARALLEL_SEGMENT_WIDTH;
                    const int colEnd = std::min(colStart + PARALLEL_SEGMENT_WIDTH, width);

                    rowsFn(row, colStart, colEnd, partials[i]);
                }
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
        };

        if (threadCount <= 1)
        {
            work(0);
            return;
        }

        std::vector<std::thread> workers;
        workers.reserve(threadCount);

        for (unsigned int i = 0; i < threadCount; ++i)
        {
            workers.emplace_back([&work, i]
            {
                lowerCurrentThreadPriority();
                work(i);
            });
        }

        for (auto& worker : workers)
        {
            worker.join();
        }
    }

    // Camino de perturbación: centerX/centerY es la REFERENCIA (la
    // órbita es la suya) y refOffset el del centro de la vista
    // respecto de ella (ver MandelbrotConfig::referenceX).
    void runPerturbationGeneration(
        const MandelbrotConfig& config,
        const BigFloat& centerX,
        const BigFloat& centerY,
        double refOffsetReal,
        double refOffsetImag,
        const ReferenceOrbit& orbit,
        const SkipGrid& skipGrid,
        const MinibrotInteriorModel& minibrotInterior,
        unsigned int threadCount,
        std::vector<PixelData>& pixelBuffer,
        std::vector<PartialStats>& partials,
        const std::atomic<bool>* cancelFlag
    )
    {
        std::atomic<int64_t> fallbackBudget{static_cast<int64_t>(
            static_cast<double>(config.width) * config.height * MAX_FALLBACK_FRACTION
        )};

        runRowsInParallel(
            config.height, config.width, threadCount, partials, cancelFlag,
            [&](int row, int colStart, int colEnd, PartialStats& stats)
            {
                generatePerturbationRows(
                    config, centerX, centerY, orbit, skipGrid, minibrotInterior, row, row + 1, colStart, colEnd,
                    refOffsetReal, refOffsetImag, fallbackBudget, pixelBuffer, stats, cancelFlag
                );
            }
        );
    }

    // Camino directo, templado sobre Coord (double o DoubleDouble).
    template <typename Coord>
    void runGeneration(
        const MandelbrotConfig& config,
        const Coord& centerX,
        const Coord& centerY,
        unsigned int threadCount,
        std::vector<PixelData>& pixelBuffer,
        std::vector<PartialStats>& partials,
        const std::atomic<bool>* cancelFlag
    )
    {
        runRowsInParallel(
            config.height, config.width, threadCount, partials, cancelFlag,
            [&](int row, int colStart, int colEnd, PartialStats& stats)
            {
                generateRows<Coord>(
                    config, centerX, centerY, row, row + 1, colStart, colEnd, pixelBuffer, stats, cancelFlag
                );
            }
        );
    }

    // Segunda pasada, de vuelta en un solo hilo (barata: solo
    // interpola colores ya calculados, no vuelve a iterar el
    // fractal): convierte el buffer intermedio de
    // smoothIterations a los píxeles RGB finales, ya con el rango
    // [minInteresting, maxInteresting] de TODO el fotograma
    // conocido (ver HUE_CYCLES_PER_FRAME en palette.hpp). Separar
    // el color del cálculo del escape es lo que permite normalizar
    // al rango real de cada fotograma en vez de a una fórmula
    // absoluta que se aplana en zoom profundo.
    // Dirección de luz fija (arriba-izquierda, el ángulo clásico
    // para que el relieve se lea como "iluminado desde arriba" en
    // vez de invertido) y término ambiente (evita que la cara de
    // sombra quede en negro puro, que se confundiría con el
    // interior del conjunto).
    constexpr double LIGHT_RE = -0.70710678118654752440; // cos(135°)
    constexpr double LIGHT_IM = 0.70710678118654752440;  // sin(135°)
    constexpr double LIGHT_AMBIENT = 1.0;

    // El vector normal de un solo píxel (z/D en ese punto exacto)
    // es extremadamente sensible: la dinámica caótica cerca del
    // borde del conjunto hace que dos píxeles vecinos, con el
    // mismo recuento de escape, puedan tener normales casi
    // opuestas. Sin filtrar, eso se ve como "ruido de estática"
    // — puntitos que brillan o cambian de color de a uno, en vez
    // de un relieve continuo. Promediar cada normal con sus 8
    // vecinos (un blur de caja simple, 3x3) antes de combinarla
    // con la luz elimina ese ruido de alta frecuencia (escala de
    // un solo píxel) sin aplanar el relieve real, que varía en
    // una escala mucho más amplia. Los píxeles del interior
    // (normal centinela {0,0}) participan del promedio sin caso
    // especial: contribuyen como "sin relieve", que es exactamente
    // lo correcto justo en el borde sólido del conjunto.
    LightingNormal blurNormal(const std::vector<PixelData>& pixelBuffer, int width, int height, int px, int py)
    {
        double sumRe = 0.0;
        double sumIm = 0.0;
        int sampleCount = 0;

        for (int oy = -1; oy <= 1; ++oy)
        {
            const int ny = py + oy;

            if (ny < 0 || ny >= height)
            {
                continue;
            }

            for (int ox = -1; ox <= 1; ++ox)
            {
                const int nx = px + ox;

                if (nx < 0 || nx >= width)
                {
                    continue;
                }

                const PixelData& neighbor = pixelBuffer[static_cast<size_t>(ny) * width + nx];
                sumRe += neighbor.normalReal;
                sumIm += neighbor.normalImag;
                ++sampleCount;
            }
        }

        return LightingNormal{sumRe / sampleCount, sumIm / sampleCount};
    }

    void colorizeBuffer(
        const std::vector<PixelData>& pixelBuffer,
        int width,
        int height,
        double minInteresting,
        double maxInteresting,
        int paletteIndex,
        std::vector<uint8_t>& pixels
    )
    {
        const size_t pixelCount = pixelBuffer.size();

        for (size_t i = 0; i < pixelCount; ++i)
        {
            const PixelData& data = pixelBuffer[i];
            const size_t base = i * 3;

            if (data.smoothIterations == INTERIOR_SENTINEL)
            {
                pixels[base + 0] = 0;
                pixels[base + 1] = 0;
                pixels[base + 2] = 0;
                continue;
            }

            const double brightness = resolveBrightness(data.smoothIterations);
            const double phase = resolveHuePhase(data.smoothIterations, minInteresting, maxInteresting);
            const PaletteColor color = resolveColorFromPhase(phase, brightness, paletteIndex);

            // Sombreado pseudo-3D: combina el vector normal (ver
            // computeLightingNormal y blurNormal más arriba) con la
            // luz fija para simular una superficie con relieve en
            // vez de un degradado plano — el mismo recuento de
            // escape ya no se ve idéntico entre dos píxeles vecinos
            // si la estructura real entre ellos cambia.
            const int px = static_cast<int>(i % static_cast<size_t>(width));
            const int py = static_cast<int>(i / static_cast<size_t>(width));
            const LightingNormal normal = blurNormal(pixelBuffer, width, height, px, py);

            const double diffuse = normal.re * LIGHT_RE + normal.im * LIGHT_IM;

            const double rawLighting = std::clamp(
                (diffuse + LIGHT_AMBIENT) / (1.0 + LIGHT_AMBIENT), 0.0, 1.0
            );

            // Curva suave de brillo: mezcla lineal con la raíz
            // cuadrada, que aclara medios tonos y sombras sin tocar
            // los extremos (0 sigue en negro, 1 sigue en 1). Solo dos
            // operaciones por píxel, sin pow() costoso.
            const double lighting = 0.5 * rawLighting + 0.5 * std::sqrt(rawLighting);

            // Dithering: sumamos un ruido de ±0.5 LSB antes de
            // redondear a 8 bits. Sin esto, los degradados suaves se
            // ven como escalones de color (bandas). El ruido sale de
            // un hash del índice del píxel, así que es fijo de un
            // fotograma al otro (no parpadea en las zonas quietas).
            const uint32_t hash = static_cast<uint32_t>(i) * 2654435761u;
            const double dither = static_cast<double>(hash >> 8) / 16777216.0 - 0.5;

            const auto toByte = [dither](double channel) -> uint8_t
            {
                return static_cast<uint8_t>(
                    std::clamp(std::floor(channel + dither + 0.5), 0.0, 255.0)
                );
            };

            pixels[base + 0] = toByte(color.r * lighting);
            pixels[base + 1] = toByte(color.g * lighting);
            pixels[base + 2] = toByte(color.b * lighting);
        }
    }

    // --------------------------------------------------------
    // Búsqueda automática del núcleo de una minicopia embebida
    // ("zoom infinito": ver findMinibrotInView más abajo). Un núcleo
    // es el punto c donde la órbita CRÍTICA (arranca en z=0) es
    // EXACTAMENTE periódica: F^p(0,c)=0 para algún período p — el
    // centro exacto de una copia en miniatura del propio conjunto.
    // Todo en BigFloat: la versión anterior en DoubleDouble no podía
    // ubicar núcleos de minicopias más chicas que ~1e-30.
    //
    // Todas aceptan cancelFlag (el mismo patrón que
    // generateMandelbrot): main.cpp corre la búsqueda en un hilo
    // aparte y la cancela si cambia de objetivo o si el programa
    // termina. Se revisa en cada iteración de la órbita, así que la
    // cancelación tarda una iteración BigFloat (microsegundos).
    // --------------------------------------------------------

    bool searchCancelled(const std::atomic<bool>* cancelFlag)
    {
        return cancelFlag && cancelFlag->load(std::memory_order_relaxed);
    }

    // Órbita crítica de c (z_0 = 0) en BigFloat, junto con su derivada
    // d/dc z_n. Se usa en BigFloat (y no en double-double) porque para
    // encontrar el núcleo exacto de una minicopia de escala ~s hace
    // falta c con error << s, y por debajo de ~1e-30 eso ya no entra
    // en double-double. Devuelve false si se canceló a mitad de camino.
    //   z_(n+1) = z_n² + c,   d_(n+1) = 2·z_n·d_n + 1,   d_0 = 0
    bool iterateCriticalOrbitBF(
        const BigFloat& cReal,
        const BigFloat& cImag,
        int period,
        BigFloat& zRealOut,
        BigFloat& zImagOut,
        BigFloat& dzdcRealOut,
        BigFloat& dzdcImagOut,
        const std::atomic<bool>* cancelFlag = nullptr
    )
    {
        const BigFloat two = BigFloat::fromDouble(2.0);
        const BigFloat one = BigFloat::fromDouble(1.0);

        BigFloat zReal;
        BigFloat zImag;
        BigFloat dzdcReal;
        BigFloat dzdcImag;

        for (int i = 0; i < period; ++i)
        {
            if (searchCancelled(cancelFlag))
            {
                return false;
            }

            const BigFloat newDzdcReal = (zReal * dzdcReal - zImag * dzdcImag) * two + one;
            const BigFloat newDzdcImag = (zReal * dzdcImag + zImag * dzdcReal) * two;

            const BigFloat newZReal = zReal * zReal - zImag * zImag + cReal;
            const BigFloat newZImag = (zReal * zImag) * two + cImag;

            zReal = newZReal;
            zImag = newZImag;
            dzdcReal = newDzdcReal;
            dzdcImag = newDzdcImag;
        }

        zRealOut = zReal;
        zImagOut = zImag;
        dzdcRealOut = dzdcReal;
        dzdcImagOut = dzdcImag;
        return true;
    }

    struct NucleusRefineResultBF
    {
        BigFloat cReal;
        BigFloat cImag;
        bool converged;

        // |d/dc F^p(0,c)| en el núcleo. Su recíproco NO es el tamaño
        // de la minicopia (lo sobreestima; ver minibrotSizeBF).
        double dzdcMagnitudeAtNucleus;
    };

    // Newton sobre g(c) = F^p(0,c): c ← c − g(c)/g'(c), en BigFloat.
    //
    // El criterio de convergencia es el residuo |z_p|, que es RELATIVO
    // a la escala del componente: cerca del núcleo, z_p ≈ (dz/dc)·(c −
    // núcleo), así que |z_p| ≈ |c − núcleo| / u, con u = 1/|dz/dc|.
    // |z_p| < NEWTON_RESIDUAL_TOLERANCE deja c a menos de 1e-30·u del
    // núcleo a cualquier profundidad; el piso de redondeo de BigFloat
    // (~1e-462/u) no molesta hasta u ~ 1e-400.
    //
    // Antes el criterio era absoluto (paso < 1e-50) y fallaba con
    // componentes más chicos que eso: todos los pasos ya medían menos
    // de 1e-50, así que el primero se daba por convergido. Medido con
    // los minibrots reales de período 100-160 junto a c=-2 (u de 6e-60
    // a 4e-96): el resultado quedaba a 0.3·u del núcleo, otro punto.
    constexpr double NEWTON_RESIDUAL_TOLERANCE = 1e-30;

    NucleusRefineResultBF findNucleusBF(
        const BigFloat& c0Real,
        const BigFloat& c0Imag,
        int period,
        const std::atomic<bool>* cancelFlag = nullptr,
        int maxNewtonIterations = 60
    )
    {
        BigFloat cReal = c0Real;
        BigFloat cImag = c0Imag;

        for (int iter = 0; iter < maxNewtonIterations; ++iter)
        {
            BigFloat zReal, zImag, dzdcReal, dzdcImag;

            if (!iterateCriticalOrbitBF(cReal, cImag, period, zReal, zImag, dzdcReal, dzdcImag, cancelFlag))
            {
                return NucleusRefineResultBF{cReal, cImag, false, 0.0};
            }

            // hypot y no la suma de cuadrados: |dz/dc|² desborda un
            // double desde |dz/dc| ~ 1e154 (núcleos de tamaño < 1e-154).
            const double residual = std::hypot(zReal.toDouble(), zImag.toDouble());
            const double dzdcMag = std::hypot(dzdcReal.toDouble(), dzdcImag.toDouble());

            if (residual < NEWTON_RESIDUAL_TOLERANCE)
            {
                return NucleusRefineResultBF{cReal, cImag, true, dzdcMag};
            }

            if (!(dzdcMag > 1e-140))
            {
                // Derivada degenerada: c0 mal elegido o punto crítico.
                return NucleusRefineResultBF{cReal, cImag, false, 0.0};
            }

            // delta = z / dzdc, en BigFloat
            const BigFloat denom = dzdcReal * dzdcReal + dzdcImag * dzdcImag;
            const BigFloat deltaReal = (zReal * dzdcReal + zImag * dzdcImag) / denom;
            const BigFloat deltaImag = (zImag * dzdcReal - zReal * dzdcImag) / denom;

            cReal = cReal - deltaReal;
            cImag = cImag - deltaImag;
        }

        return NucleusRefineResultBF{cReal, cImag, false, 0.0};
    }

    // --------------------------------------------------------
    // Minicopia dentro del cuadro (etapa 3 del zoom infinito)
    // --------------------------------------------------------

    // Período por bola (de primer orden): la bola B(c, r) se lleva por
    // F^n a ~B(z_n, r·|dz_n/dc|); el primer n en que esa imagen contiene
    // a 0 es el período del átomo de menor período cuyo núcleo cae
    // (aproximadamente) dentro de la bola. Es el método estándar para
    // ubicar la minicopia "dominante" de una vista: a diferencia del
    // acercamiento más fuerte de la órbita de UN punto (la versión
    // anterior), mira toda la bola, así que lo que encuentra está en
    // cuadro. dz/dc en double alcanza: la condición se cumple antes de
    // que r·|dz| pase de 2, y r >= 1e-300. -1 si la órbita del centro
    // escapa antes (no hay átomo en la bola) o se cancela.
    int ballPeriodBF(
        const BigFloat& cReal,
        const BigFloat& cImag,
        double radius,
        int maxPeriod,
        const std::atomic<bool>* cancelFlag
    )
    {
        const BigFloat two = BigFloat::fromDouble(2.0);
        BigFloat zReal;
        BigFloat zImag;
        double dzReal = 0.0;
        double dzImag = 0.0;

        for (int n = 1; n <= maxPeriod; ++n)
        {
            if (searchCancelled(cancelFlag))
            {
                return -1;
            }

            const double zr = zReal.toDouble();
            const double zi = zImag.toDouble();
            const double newDzReal = 2.0 * (zr * dzReal - zi * dzImag) + 1.0;
            const double newDzImag = 2.0 * (zr * dzImag + zi * dzReal);
            dzReal = newDzReal;
            dzImag = newDzImag;

            const BigFloat newZReal = zReal * zReal - zImag * zImag + cReal;
            const BigFloat newZImag = (zReal * zImag) * two + cImag;
            zReal = newZReal;
            zImag = newZImag;

            const double zMag = std::hypot(zReal.toDouble(), zImag.toDouble());

            if (zMag < radius * std::hypot(dzReal, dzImag))
            {
                return n;
            }

            if (zMag > 2.0)
            {
                return -1;
            }
        }

        return -1;
    }

    // Tamaño complejo S de la minicopia de núcleo c y período p
    // (m_d_size de mathr, mandelbrot-numerics): la minicopia es
    // aproximadamente c + S·M, con M el conjunto entero (núcleo de su
    // cardioide en 0, punta de la antena en -2). |S| es su escala y
    // arg(S) su giro.
    //   l = 1, b = 1, z = 0;  para i = 1..p-1:  z = z²+c, l = 2·z·l,
    //   b += 1/l;   S = 1/(b·l²)
    // 1/|dz/dc| (lo que se usaba antes) vale |S·l|: sobreestimaba la
    // minicopia en un factor |l|, medido de 1e4 a 1e8 en los objetivos.
    // l se guarda con exponente aparte porque se sale del rango de
    // double. Devuelve false si S no es representable en double.
    bool minibrotSizeBF(
        const BigFloat& cReal,
        const BigFloat& cImag,
        int period,
        double& sizeReal,
        double& sizeImag,
        const std::atomic<bool>* cancelFlag
    )
    {
        const BigFloat two = BigFloat::fromDouble(2.0);
        BigFloat zReal;
        BigFloat zImag;

        // l = (lReal + i·lImag)·2^lExponent, con |mantisa| en [0.5, 1)
        double lReal = 1.0;
        double lImag = 0.0;
        long long lExponent = 0;
        double bReal = 1.0;
        double bImag = 0.0;

        for (int i = 1; i < period; ++i)
        {
            if (searchCancelled(cancelFlag))
            {
                return false;
            }

            const BigFloat newZReal = zReal * zReal - zImag * zImag + cReal;
            const BigFloat newZImag = (zReal * zImag) * two + cImag;
            zReal = newZReal;
            zImag = newZImag;

            const double zr = 2.0 * zReal.toDouble();
            const double zi = 2.0 * zImag.toDouble();
            const double newLReal = zr * lReal - zi * lImag;
            const double newLImag = zr * lImag + zi * lReal;

            int exponent = 0;
            const double mag = std::hypot(newLReal, newLImag);

            if (!(mag > 0.0) || !std::isfinite(mag))
            {
                return false;
            }

            std::frexp(mag, &exponent);
            lReal = std::ldexp(newLReal, -exponent);
            lImag = std::ldexp(newLImag, -exponent);
            lExponent += exponent;

            // b += 1/l; los términos con l enorme ya no aportan.
            if (lExponent < 1000)
            {
                const double inverseNorm = 1.0 / (lReal * lReal + lImag * lImag);
                const int shift = static_cast<int>(-lExponent);
                bReal += std::ldexp(lReal * inverseNorm, shift);
                bImag += std::ldexp(-lImag * inverseNorm, shift);
            }
        }

        // S = 1/(b·l²) = 1/(b·m²) · 2^(-2·lExponent)
        const double m2Real = lReal * lReal - lImag * lImag;
        const double m2Imag = 2.0 * lReal * lImag;
        const double denomReal = bReal * m2Real - bImag * m2Imag;
        const double denomImag = bReal * m2Imag + bImag * m2Real;
        const double denomNorm = denomReal * denomReal + denomImag * denomImag;
        const long long shift = -2 * lExponent;

        if (!(denomNorm > 0.0) || !std::isfinite(denomNorm) || shift < -1000 || shift > 1000)
        {
            return false;
        }

        sizeReal = std::ldexp(denomReal / denomNorm, static_cast<int>(shift));
        sizeImag = std::ldexp(-denomImag / denomNorm, static_cast<int>(shift));
        const double magnitude = std::hypot(sizeReal, sizeImag);
        return magnitude > 0.0 && std::isfinite(magnitude);
    }

    // ¿Isla (minicopia con cardioide) o satélite (bulbo con forma de
    // disco pegado a otro componente)? Solo las islas son copias del
    // conjunto entero. En una isla, c + S·(0.4+0.2i) cae afuera, más
    // allá de la cúspide, y escapa en ~35 períodos (medido igual a
    // profundidades de 1e-2 a 1e-18). En un disco de radio ~0.5·|S|
    // cae adentro y no escapa nunca. Fuera del eje real a propósito:
    // en el eje real todo punto entre -2 y 0.25 pertenece al
    // conjunto (sin ser interior), y la prueba no distinguiría nada.
    bool isIslandBF(
        const BigFloat& cReal,
        const BigFloat& cImag,
        int period,
        double sizeReal,
        double sizeImag,
        const std::atomic<bool>* cancelFlag
    )
    {
        constexpr double PROBE_REAL = 0.4;
        constexpr double PROBE_IMAG = 0.2;
        constexpr int PROBE_PERIODS = 64;

        const BigFloat probeReal = cReal + BigFloat::fromDouble(sizeReal * PROBE_REAL - sizeImag * PROBE_IMAG);
        const BigFloat probeImag = cImag + BigFloat::fromDouble(sizeReal * PROBE_IMAG + sizeImag * PROBE_REAL);

        BigFloat zReal;
        BigFloat zImag;
        const long long limit = static_cast<long long>(PROBE_PERIODS) * period;

        for (long long n = 0; n < limit; ++n)
        {
            if (searchCancelled(cancelFlag))
            {
                return false;
            }

            const BigFloat xy = zReal * zImag;
            const BigFloat newZReal = zReal * zReal - zImag * zImag + probeReal;
            zImag = xy + xy + probeImag;
            zReal = newZReal;

            const double x = zReal.toDouble();
            const double y = zImag.toDouble();

            if (x * x + y * y > 4.0)
            {
                return true;
            }
        }

        return false;
    }
}


MandelbrotResult generateMandelbrot(
    const MandelbrotConfig& config,
    const std::atomic<bool>* cancelFlag
)
{
    const size_t pixelCount =
        static_cast<size_t>(config.width) * config.height;

    // Buffer intermedio: guarda smoothIterations (o
    // INTERIOR_SENTINEL) y el vector normal por píxel durante el
    // cálculo, antes de saber el rango real de la escena — ver
    // colorizeBuffer más abajo.
    std::vector<PixelData> pixelBuffer(pixelCount);
    std::vector<uint8_t> pixels(pixelCount * 3);

    // --------------------------------------------------------
    // El cálculo por píxel es independiente, así que repartimos
    // las filas entre varios hilos. Esto es lo que hace viable
    // recalcular el fractal a ~30-60 fps por CPU.
    // --------------------------------------------------------

    const unsigned int hwThreads = std::thread::hardware_concurrency();
    const unsigned int availableThreads = hwThreads == 0 ? 4u : hwThreads;
    const unsigned int threadCount = std::clamp(
        config.maxThreads > 0 ? std::min(config.maxThreads, availableThreads) : availableThreads,
        1u,
        static_cast<unsigned int>(config.height)
    );

    std::vector<PartialStats> partials(threadCount);

    double referenceSeconds = 0.0;

    if (config.scale < EXTENDED_PRECISION_THRESHOLD)
    {
        // Teoría de perturbación en vez de DoubleDouble puro por
        // píxel (ver el comentario junto a ReferenceOrbit más
        // arriba): una sola órbita de referencia en BigFloat por
        // fotograma, y cada píxel se resuelve barato en double
        // normal como una perturbación de esa referencia. Esto no
        // tiene techo de profundidad real (BigFloat tiene ~462
        // dígitos decimales de margen) y es más rápido que el
        // camino DoubleDouble anterior en vez de más lento.
        // Referencia de la perturbación: la pedida si queda cerca de
        // la vista, si no el centro (ver MandelbrotConfig::referenceX).
        BigFloat centerX = config.centerX;
        BigFloat centerY = config.centerY;
        double refOffsetReal = 0.0;
        double refOffsetImag = 0.0;

        if (config.hasReference)
        {
            const double offsetReal = (config.centerX - config.referenceX).toDouble();
            const double offsetImag = (config.centerY - config.referenceY).toDouble();

            if (std::hypot(offsetReal, offsetImag) <= REFERENCE_MAX_OFFSET_SCALES * config.scale)
            {
                centerX = config.referenceX;
                centerY = config.referenceY;
                refOffsetReal = offsetReal;
                refOffsetImag = offsetImag;
            }
        }

        // Vive para toda la duración del proceso, no por llamada:
        // es lo que le permite reconocer que el centro no cambió
        // respecto al fotograma anterior y extender en vez de
        // recalcular (ver ReferenceOrbitCache).
        static ReferenceOrbitCache referenceOrbitCache;

        const auto referenceStart = std::chrono::steady_clock::now();

        const ReferenceOrbit& orbit = referenceOrbitCache.getOrbit(
            centerX, centerY, config.maxIterations, config.scale
        );

        referenceSeconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - referenceStart
        ).count();

        // Un salto por tile en vez de uno solo para todo el
        // fotograma (ver "Salto de SA por tile" junto a
        // buildSkipGrid): la mayoría de los píxeles están más cerca
        // del centro que la esquina más lejana, y su propia serie
        // de Taylor sigue siendo válida bastante más allá del salto
        // compartido que se usaba antes.
        const SkipGrid skipGrid = buildSkipGrid(
            orbit, config.width, config.height, config.scale, config.maxIterations,
            std::hypot(refOffsetReal, refOffsetImag)
        );

        const MinibrotInteriorModel minibrotInterior =
            buildMinibrotInteriorModel(config, centerX, centerY, orbit);

        runPerturbationGeneration(
            config, centerX, centerY, refOffsetReal, refOffsetImag, orbit, skipGrid,
            minibrotInterior, threadCount, pixelBuffer, partials, cancelFlag
        );
    }
    else
    {
        runGeneration<double>(
            config, config.centerX.toDouble(), config.centerY.toDouble(),
            threadCount, pixelBuffer, partials, cancelFlag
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
    double rawMinInteresting = std::numeric_limits<double>::infinity();
    double rawMaxInteresting = -std::numeric_limits<double>::infinity();

    for (const auto& partial : partials)
    {
        totalInteresting += partial.interestingCount;
        rawMinInteresting = std::min(rawMinInteresting, partial.minInterestingSmooth);
        rawMaxInteresting = std::max(rawMaxInteresting, partial.maxInterestingSmooth);
    }

    double minInteresting = 0.0;
    double maxInteresting = 0.0;

    updateColorRange(config.scale, rawMinInteresting, rawMaxInteresting, minInteresting, maxInteresting);

    colorizeBuffer(pixelBuffer, config.width, config.height, minInteresting, maxInteresting, config.palette, pixels);

    const double totalPixels =
        static_cast<double>(config.width) * config.height;

    return MandelbrotResult
    {
        std::move(pixels),
        static_cast<double>(totalInteresting) / totalPixels,
        rawMinInteresting,
        referenceSeconds
    };
}

MinibrotSearchResult findMinibrotInView(
    const BigFloat& centerX,
    const BigFloat& centerY,
    double radius,
    int maxPeriod,
    const std::atomic<bool>* cancelFlag
)
{
    const MinibrotSearchResult notFound{false, BigFloat(), BigFloat(), 0, 0.0, 0.0};

    // Si en la bola del cuadro el átomo de menor período es un
    // satélite (lo normal en los valles de la cardioide principal),
    // se achica la bola alrededor del centro hasta dar con una isla.
    // Medido: "Lightning" a 0.1 da un bulbo de período 4; con la bola
    // en 3e-4, una isla de período 77 y tamaño 4e-7.
    constexpr double RADIUS_FACTORS[] = {1.0, 0.3, 0.1, 0.03, 0.01, 0.003, 0.001};

    for (double factor : RADIUS_FACTORS)
    {
        const double r = radius * factor;
        const int period = ballPeriodBF(centerX, centerY, r, maxPeriod, cancelFlag);

        if (period < 2)
        {
            // Sin átomo antes de que escape la órbita del centro: con
            // una bola más chica tampoco aparece uno.
            return notFound;
        }

        const NucleusRefineResultBF nucleus = findNucleusBF(centerX, centerY, period, cancelFlag);

        if (!nucleus.converged)
        {
            continue;
        }

        double sizeReal = 0.0;
        double sizeImag = 0.0;

        if (!minibrotSizeBF(nucleus.cReal, nucleus.cImag, period, sizeReal, sizeImag, cancelFlag))
        {
            continue;
        }

        // Validación: dentro de la bola (con margen) y más chica que
        // ella. Newton puede converger a un núcleo de período menor
        // que divide a p (F^p también se anula ahí); entonces el
        // tamaño sale absurdo (medido: 1e141) y queda descartado acá.
        const double distance = std::hypot(
            (nucleus.cReal - centerX).toDouble(), (nucleus.cImag - centerY).toDouble()
        );
        const double sizeMagnitude = std::hypot(sizeReal, sizeImag);

        if (!(sizeMagnitude < r) || distance > 1.5 * r)
        {
            continue;
        }

        if (!isIslandBF(nucleus.cReal, nucleus.cImag, period, sizeReal, sizeImag, cancelFlag))
        {
            continue;
        }

        return MinibrotSearchResult{true, nucleus.cReal, nucleus.cImag, period, sizeReal, sizeImag};
    }

    return notFound;
}
