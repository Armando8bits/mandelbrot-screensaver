#include "mandelbrot.hpp"
#include "palette.hpp"
#include "bigfloat.hpp"
#include "../errorlog.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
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

        // Vector 2D (normalizado) usado para el sombreado pseudo-3D
        // (ver computeLightingNormal): 0,0 por defecto para los
        // puntos interiores o de fallback donde no hace falta
        // calcularlo (nunca se colorean con la paleta).
        double normalReal = 0.0;
        double normalImag = 0.0;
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
        const bool isNewTarget = scale > lastColorRangeScale;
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

    struct ReferenceOrbit
    {
        std::vector<double> zReal;
        std::vector<double> zImag;

        // Coeficientes A,B,C (complejos) de la serie de Taylor de
        // dz_n en función de dc — ver "Series approximation" más
        // abajo. Misma indexación que zReal/zImag: el índice k
        // corresponde a la iteración k+1 (dz_{k+1} ≈ A[k]·dc +
        // B[k]·dc² + C[k]·dc³).
        std::vector<double> aReal;
        std::vector<double> aImag;
        std::vector<double> bReal;
        std::vector<double> bImag;
        std::vector<double> cReal;
        std::vector<double> cImag;
    };

    ReferenceOrbit computeReferenceOrbit(
        const BigFloat& centerX,
        const BigFloat& centerY,
        int maxIterations
    )
    {
        ReferenceOrbit orbit;
        orbit.zReal.reserve(maxIterations);
        orbit.zImag.reserve(maxIterations);
        orbit.aReal.reserve(maxIterations);
        orbit.aImag.reserve(maxIterations);
        orbit.bReal.reserve(maxIterations);
        orbit.bImag.reserve(maxIterations);
        orbit.cReal.reserve(maxIterations);
        orbit.cImag.reserve(maxIterations);

        BigFloat zx;
        BigFloat zy;

        // Coeficientes de la serie, acumulados en double normal: no
        // necesitan más precisión que dz mismo (ver el comentario
        // junto a ReferenceOrbit sobre por qué dz alcanza con
        // double).
        double aReal = 0.0, aImag = 0.0;
        double bReal = 0.0, bImag = 0.0;
        double cReal = 0.0, cImag = 0.0;

        for (int i = 0; i < maxIterations; ++i)
        {
            // Z_n (antes de este paso) para la recurrencia de los
            // coeficientes — misma idea que zFullRealOld en
            // computeEscapePerturbation.
            const double zxOld = zx.toDouble();
            const double zyOld = zy.toDouble();

            // A_{n+1} = 2·Z_n·A_n + 1
            const double newAReal = 2.0 * (zxOld * aReal - zyOld * aImag) + 1.0;
            const double newAImag = 2.0 * (zxOld * aImag + zyOld * aReal);

            // B_{n+1} = 2·Z_n·B_n + A_n²
            const double aSqReal = aReal * aReal - aImag * aImag;
            const double aSqImag = 2.0 * aReal * aImag;
            const double newBReal = 2.0 * (zxOld * bReal - zyOld * bImag) + aSqReal;
            const double newBImag = 2.0 * (zxOld * bImag + zyOld * bReal) + aSqImag;

            // C_{n+1} = 2·Z_n·C_n + 2·A_n·B_n
            const double abReal = 2.0 * (aReal * bReal - aImag * bImag);
            const double abImag = 2.0 * (aReal * bImag + aImag * bReal);
            const double newCReal = 2.0 * (zxOld * cReal - zyOld * cImag) + abReal;
            const double newCImag = 2.0 * (zxOld * cImag + zyOld * cReal) + abImag;

            aReal = newAReal; aImag = newAImag;
            bReal = newBReal; bImag = newBImag;
            cReal = newCReal; cImag = newCImag;

            const BigFloat newZx = zx * zx - zy * zy + centerX;
            const BigFloat newZy = (zx * zy + zx * zy) + centerY;

            zx = newZx;
            zy = newZy;

            const double zxd = zx.toDouble();
            const double zyd = zy.toDouble();

            orbit.zReal.push_back(zxd);
            orbit.zImag.push_back(zyd);
            orbit.aReal.push_back(aReal);
            orbit.aImag.push_back(aImag);
            orbit.bReal.push_back(bReal);
            orbit.bImag.push_back(bImag);
            orbit.cReal.push_back(cReal);
            orbit.cImag.push_back(cImag);

            if (zxd * zxd + zyd * zyd > 4.0)
            {
                break;
            }
        }

        return orbit;
    }

    // --------------------------------------------------------
    // Series approximation (SA)
    //
    // Saltea de un salto los primeros S pasos de CADA píxel del
    // fotograma, comunes a todos ellos mientras dc (el offset del
    // píxel respecto al centro) siga siendo chico: en vez de
    // arrancar dz en 0 e iterar paso a paso desde n=0, se evalúa la
    // serie de Taylor de dz_n en dc (coeficientes A,B,C de
    // ReferenceOrbit, calculados una sola vez por fotograma junto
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
    // S tal que el término cúbico siga siendo despreciable frente
    // al lineal. SA_TOLERANCE es deliberadamente estricto: prioriza
    // no saltear nada antes que arriesgar un resultado incorrecto
    // por una aproximación dudosa.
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
        const int refLength = static_cast<int>(orbit.zReal.size());
        const int searchLimit = std::min(refLength, maxIterations);

        const double dc2Real = cornerDcReal * cornerDcReal - cornerDcImag * cornerDcImag;
        const double dc2Imag = 2.0 * cornerDcReal * cornerDcImag;

        const double dc3Real = dc2Real * cornerDcReal - dc2Imag * cornerDcImag;
        const double dc3Imag = dc2Real * cornerDcImag + dc2Imag * cornerDcReal;

        int safeSkip = 0;

        for (int n = 0; n < searchLimit; ++n)
        {
            const double term1Real = orbit.aReal[n] * cornerDcReal - orbit.aImag[n] * cornerDcImag;
            const double term1Imag = orbit.aReal[n] * cornerDcImag + orbit.aImag[n] * cornerDcReal;

            const double term3Real = orbit.cReal[n] * dc3Real - orbit.cImag[n] * dc3Imag;
            const double term3Imag = orbit.cReal[n] * dc3Imag + orbit.cImag[n] * dc3Real;

            const double term1Mag = std::sqrt(term1Real * term1Real + term1Imag * term1Imag);
            const double term3Mag = std::sqrt(term3Real * term3Real + term3Imag * term3Imag);

            if (term3Mag > SA_TOLERANCE * std::max(term1Mag, 1e-300))
            {
                break;
            }

            safeSkip = n + 1;
        }

        return safeSkip >= SA_MIN_USEFUL_SKIP ? safeSkip : 0;
    }

    // Umbral de la heurística de glitch: si el punto "real" (Z_n +
    // dz_n) sale más de ~1000x más chico que la propia perturbación
    // dz_n, es que hubo cancelación entre ambos — señal de que la
    // referencia ya no describe bien la órbita de este píxel en
    // esta iteración.
    constexpr double GLITCH_MAGNITUDE_RATIO = 1e-6;

    // Cuántas iteraciones VERDADERAS (no de índice de referencia)
    // deben pasar desde el último rebase antes de intentar otro
    // (ver "Rebasing" junto a computeEscapePerturbation): si la
    // cancelación reaparece casi de inmediato después de rebasear,
    // es señal de que rebasear no está ayudando en esta zona
    // puntual, y hay que caer al camino anterior (fallback en
    // BigFloat, o ignorar la señal sin presupuesto) en vez de
    // rebasear en bucle sin avanzar de verdad.
    constexpr int REBASE_MIN_ITERATIONS_BEFORE_RETRY = 8;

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
    PerturbationResult computeEscapePerturbation(
        double dcReal,
        double dcImag,
        const ReferenceOrbit& orbit,
        int maxIterations,
        bool allowFallback,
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

            const double aReal = orbit.aReal[s - 1];
            const double aImag = orbit.aImag[s - 1];
            const double bReal = orbit.bReal[s - 1];
            const double bImag = orbit.bImag[s - 1];
            const double cReal = orbit.cReal[s - 1];
            const double cImag = orbit.cImag[s - 1];

            const double dc2Real = dcReal * dcReal - dcImag * dcImag;
            const double dc2Imag = 2.0 * dcReal * dcImag;

            const double dc3Real = dc2Real * dcReal - dc2Imag * dcImag;
            const double dc3Imag = dc2Real * dcImag + dc2Imag * dcReal;

            dzReal = (aReal * dcReal - aImag * dcImag)
                   + (bReal * dc2Real - bImag * dc2Imag)
                   + (cReal * dc3Real - cImag * dc3Imag);

            dzImag = (aReal * dcImag + aImag * dcReal)
                   + (bReal * dc2Imag + bImag * dc2Real)
                   + (cReal * dc3Imag + cImag * dc3Real);

            // D_S = d(dz_S)/d(dc) = A_S + 2·B_S·dc + 3·C_S·dc²:
            // derivada de la serie evaluada en este dc, da la
            // derivada correcta en el punto de salto sin necesitar
            // una serie aparte solo para la iluminación.
            dr = aReal + 2.0 * (bReal * dcReal - bImag * dcImag)
               + 3.0 * (cReal * dc2Real - cImag * dc2Imag);

            di = aImag + 2.0 * (bReal * dcImag + bImag * dcReal)
               + 3.0 * (cReal * dc2Imag + cImag * dc2Real);

            zr = orbit.zReal[s - 1];
            zi = orbit.zImag[s - 1];

            startN = s;
        }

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

            if (refIndex >= refLength)
            {
                // La referencia se acabó (escapó antes que este
                // píxel) sin que este píxel se resolviera todavía:
                // no queda ninguna Z válida para seguir combinando
                // con dz de forma barata. A diferencia de una
                // cancelación (donde el z real es CHICO, y por eso
                // vale rebasear contra Z_0=0 sin aproximar nada, ver
                // "Rebasing" más arriba), acá zr ya tiene magnitud
                // mayor a 2 —es justo por eso que la referencia paró
                // ahí—: no hay ninguna base chica y confiable desde
                // la cual reiniciar. (Una versión anterior de este
                // bloque intentaba un chequeo "proxy" con zr+dzReal
                // para adivinar si ya había escapado: resultó ser
                // casi una tautología —con zr ya por encima del
                // radio de escape, casi cualquier dz deja la suma
                // por encima de 4— así que declaraba "escapado" de
                // forma prematura para píxeles que en realidad
                // seguían resolviéndose mucho más adelante o nunca.
                // Hace falta precisión completa para saber qué pasa
                // de verdad.)
                if (!allowFallback)
                {
                    return PerturbationResult{ EscapeResult{maxIterations, 0.0, 0.0}, false };
                }

                return PerturbationResult{ EscapeResult{n, 0.0, 0.0}, true };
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

            if (actualReal == checkReal && actualImag == checkImag)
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

        return EscapeResult{iteration, zxd, zyd, normal.re, normal.im};
    }

    template <typename Coord>
    void generateRows(
        const MandelbrotConfig& config,
        const Coord& centerX,
        const Coord& centerY,
        int rowStart,
        int rowEnd,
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
                    // del píxel central, que ya representa bien el
                    // detalle fino que el relieve quiere resaltar.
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
                    stats.minInterestingSmooth = std::min(stats.minInterestingSmooth, smoothSum);
                    stats.maxInterestingSmooth = std::max(stats.maxInterestingSmooth, smoothSum);
                }

                pixelBuffer[index] = PixelData{smoothSum, centerEscape.normalReal, centerEscape.normalImag};
            }
        }

        stats.interestingCount = localInterestingCount;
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
        int skipIterations,
        int rowStart,
        int rowEnd,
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

        // Presupuesto de fallback: sin esto, un fotograma donde
        // muchos píxeles necesiten recalcularse en BigFloat (cerca
        // de una minicopia del conjunto, donde la perturbación
        // falla más seguido) podía tardar decenas de segundos —
        // cada píxel en BigFloat cuesta ~200x lo que uno normal.
        // Una vez agotado el presupuesto de esta franja de filas,
        // se acepta el resultado aproximado de la perturbación en
        // vez de pagar ese costo: alguna imprecisión puntual de
        // color es preferible a que el screensaver se cuelgue.
        constexpr double MAX_FALLBACK_FRACTION = 0.05;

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

        int64_t fallbackBudget = static_cast<int64_t>(
            (rowEnd - rowStart) * static_cast<int64_t>(width) * MAX_FALLBACK_FRACTION
        );

        const auto resolvePixel = [&](double dcReal, double dcImag) -> EscapeResult
        {
            const bool allowFallback = fallbackBudget > 0;

            const PerturbationResult result = computeEscapePerturbation(
                dcReal, dcImag, orbit, config.maxIterations, allowFallback, skipIterations
            );

            // result.needsFallback solo puede ser true si
            // allowFallback ya era true (ver el parámetro en
            // computeEscapePerturbation): nunca vamos a encontrarnos
            // acá con presupuesto agotado y un resultado que
            // necesite corrección.
            if (result.needsFallback)
            {
                --fallbackBudget;
                return computeEscapeBigFloatFallback(
                    centerX, centerY, dcReal, dcImag,
                    std::min(config.maxIterations, MAX_FALLBACK_ITERATIONS)
                );
            }

            return result.escape;
        };

        size_t localInterestingCount = 0;

        for (int py = rowStart; py < rowEnd; ++py)
        {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
            {
                break;
            }

            const double dcImag =
                yMin + yRange * (static_cast<double>(py) / height);

            for (int px = 0; px < width; ++px)
            {
                const double dcReal =
                    xMin + xRange * (static_cast<double>(px) / width);

                const EscapeResult centerEscape = resolvePixel(dcReal, dcImag);
                const bool centerInterior = isInterior(centerEscape, config.maxIterations);

                const bool isNearBoundary =
                    centerEscape.iteration >= 4 && !centerInterior;

                const int index = py * width + px;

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
                            const EscapeResult sample = resolvePixel(
                                dcReal + dxStep * offset[0],
                                dcImag + dyStep * offset[1]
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

                pixelBuffer[index] = PixelData{smoothSum, centerEscape.normalReal, centerEscape.normalImag};
            }
        }

        stats.interestingCount = localInterestingCount;
    }

    // Reparte las filas de generatePerturbationRows entre hilos.
    // No está templada como runGeneration porque este camino tiene
    // parámetros propios (centerX/centerY en BigFloat, la órbita de
    // referencia compartida) que no encajan en esa plantilla.
    void runPerturbationGeneration(
        const MandelbrotConfig& config,
        const BigFloat& centerX,
        const BigFloat& centerY,
        const ReferenceOrbit& orbit,
        int skipIterations,
        unsigned int threadCount,
        std::vector<PixelData>& pixelBuffer,
        std::vector<PartialStats>& partials,
        const std::atomic<bool>* cancelFlag
    )
    {
        if (threadCount <= 1)
        {
            generatePerturbationRows(
                config, centerX, centerY, orbit, skipIterations, 0, config.height,
                pixelBuffer, partials[0], cancelFlag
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

            // Ver el comentario equivalente en runGeneration: una
            // excepción acá adentro sin capturar mataría todo el
            // proceso vía std::terminate.
            workers.emplace_back(
                [&config, &centerX, &centerY, &orbit, skipIterations, rowStart, rowEnd, &pixelBuffer, &partials, i, cancelFlag]()
                {
                    try
                    {
                        generatePerturbationRows(
                            config, centerX, centerY, orbit, skipIterations, rowStart, rowEnd,
                            pixelBuffer, partials[i], cancelFlag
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
        std::vector<PixelData>& pixelBuffer,
        std::vector<PartialStats>& partials,
        const std::atomic<bool>* cancelFlag
    )
    {
        if (threadCount <= 1)
        {
            generateRows<Coord>(
                config, centerX, centerY, 0, config.height, pixelBuffer, partials[0], cancelFlag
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
                [&config, &centerX, &centerY, rowStart, rowEnd, &pixelBuffer, &partials, i, cancelFlag]()
                {
                    try
                    {
                        generateRows<Coord>(
                            config, centerX, centerY, rowStart, rowEnd,
                            pixelBuffer, partials[i], cancelFlag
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
    constexpr double LIGHT_AMBIENT = 1.5;

    void colorizeBuffer(
        const std::vector<PixelData>& pixelBuffer,
        double minInteresting,
        double maxInteresting,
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
            const PaletteColor color = resolveColorFromPhase(phase, brightness);

            // Sombreado pseudo-3D: combina el vector normal (ver
            // computeLightingNormal) con la luz fija para simular
            // una superficie con relieve en vez de un degradado
            // plano — el mismo recuento de escape ya no se ve
            // idéntico entre dos píxeles vecinos si la estructura
            // real entre ellos cambia.
            const double diffuse =
                data.normalReal * LIGHT_RE + data.normalImag * LIGHT_IM;

            const double lighting = std::clamp(
                (diffuse + LIGHT_AMBIENT) / (1.0 + LIGHT_AMBIENT), 0.0, 1.0
            );

            pixels[base + 0] = static_cast<uint8_t>(color.r * lighting);
            pixels[base + 1] = static_cast<uint8_t>(color.g * lighting);
            pixels[base + 2] = static_cast<uint8_t>(color.b * lighting);
        }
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
    const unsigned int threadCount = std::clamp(
        hwThreads == 0 ? 4u : hwThreads,
        1u,
        static_cast<unsigned int>(config.height)
    );

    std::vector<PartialStats> partials(threadCount);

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
        const BigFloat centerX = BigFloat::fromDoubleDouble(config.centerX);
        const BigFloat centerY = BigFloat::fromDoubleDouble(config.centerY);

        const ReferenceOrbit orbit =
            computeReferenceOrbit(centerX, centerY, config.maxIterations);

        // Peor caso de dc para todo el fotograma: la esquina más
        // lejana del centro (ver "Series approximation"). Si la
        // serie es válida ahí, es válida en cualquier píxel más
        // cercano al centro.
        const double aspectRatio =
            static_cast<double>(config.width) / static_cast<double>(config.height);

        const int skipIterations = computeSeriesApproxSkip(
            orbit, config.scale * aspectRatio, config.scale, config.maxIterations
        );

        runPerturbationGeneration(
            config, centerX, centerY, orbit, skipIterations,
            threadCount, pixelBuffer, partials, cancelFlag
        );
    }
    else
    {
        runGeneration<double>(
            config, approx(config.centerX), approx(config.centerY),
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

    colorizeBuffer(pixelBuffer, minInteresting, maxInteresting, pixels);

    const double totalPixels =
        static_cast<double>(config.width) * config.height;

    return MandelbrotResult
    {
        std::move(pixels),
        static_cast<double>(totalInteresting) / totalPixels
    };
}
