#include <GL/glew.h>
#include <GLFW/glfw3.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "errorlog.hpp"
#include "fractal/mandelbrot.hpp"
#include "renderer/renderer.hpp"
#include "settings.hpp"

namespace
{
    // --------------------------------------------------------
    // Animación
    // --------------------------------------------------------

    constexpr double START_SCALE = 3.2;

    // Fracción de la escala que se recorre en un segundo de
    // reloj; aplicada por segundo (no por fotograma) para no
    // depender de los FPS reales.
    constexpr double ZOOM_SPEED_PER_SECOND = 0.406;   // ~0.985^60

    constexpr int BASE_ITERATIONS = 150;

    // Iteraciones que se suman por cada octava de zoom (cada vez
    // que scale se reduce a la mitad). Con el coeficiente y el
    // techo anteriores (40 y 1500) el límite se alcanzaba a
    // scale ~2.2e-10 — mucho antes de que los objetivos más
    // profundos terminaran su recorrido (Seahorse Valley llega a
    // 1e-13, la cadena EJS a 1.172e-17). A partir de ahí,
    // cualquier píxel del borde que necesitara más iteraciones
    // para escapar se clasificaba como "interior" (ver
    // escapeToT en mandelbrot.cpp) y se pintaba negro por error:
    // eso es lo que se veía como zonas negras crecientes en las
    // fases finales, dando la falsa sensación de que el zoom
    // había "terminado" en vez de seguir revelando detalle.
    constexpr double ITERATIONS_PER_OCTAVE = 90.0;
    // Techo de iteraciones. La fórmula por profundidad lo alcanza
    // recién en scale ~1e-99, pero los pisos de abajo (por el escape
    // más temprano del cuadro y por el período de la minicopia hacia
    // la que se va) piden más cerca de una minicopia: al final de la
    // cadena EJS, ~21000. El techo solo acota el peor caso.
    constexpr int MAX_ITERATIONS_CAP = 120000;

    // Piso de maxIterations: este múltiplo del escape más temprano del
    // último cuadro (ver MandelbrotResult::minEscapeIteration). Medido
    // en la cadena EJS: con 3x, de 0.4% a ~1% de píxeles negros de más;
    // con la fórmula sola, hasta 96%.
    constexpr double ITERATIONS_PER_MIN_ESCAPE = 3.0;

    // Piso de maxIterations al ir hacia una minicopia de período p: los
    // píxeles de alrededor dan del orden de decenas de vueltas al ciclo
    // antes de escapar. Medido en la de período 1312 de EJS: con 16·p
    // (21000) queda 0.4% de negro de más; con 4·p, 96%.
    constexpr int ITERATIONS_PER_MINIBROT_PERIOD = 16;

    // maxIterations cambia en pasos fijos de esta cantidad, no en
    // cada fotograma. Si cambiara en cada fotograma, los píxeles
    // cerca del borde del conjunto (que escapan justo en esa
    // franja de iteraciones) cambiarían de color de un fotograma al
    // siguiente: el "hervor" de puntos blancos y negros. Con pasos
    // fijos los cambios ocurren en bloques espaciados, no a cada
    // instante. Debe dividir a MAX_ITERATIONS_CAP.
    constexpr int MAX_ITERATIONS_STEP = 25;

    // --------------------------------------------------------
    // Presupuesto de rendimiento
    //
    // maxIterations se fija solo por el nivel de zoom: bajarlo
    // dinámicamente para ganar velocidad hace que píxeles con
    // color real (que habrían escapado un poco más tarde) se
    // corten antes de tiempo y se pinten negros por error. En
    // vez de eso, cuando un fotograma tarda más de la cuenta
    // reducimos la RESOLUCIÓN interna del cálculo (no la
    // precisión del color) y dejamos que la GPU la estire con
    // filtrado bilineal; se nota como una leve pérdida de
    // nitidez, nunca como pérdida de detalle/color.
    // --------------------------------------------------------

    // Se probó subir esto a 0.4s (más margen bajo el ~1s que el
    // zoom digital puede disimular, ver MAX_DIGITAL_ZOOM_FACTOR)
    // para que renderScale no se recortara tan agresivamente en
    // estructura difícil. Resultado medido en vivo: PEOR, no mejor
    // — con más margen, renderScale se queda más alto durante más
    // tiempo, así que cuando la cámara entra a una franja bastante
    // más densa que la anterior, el salto de costo golpea a una
    // resolución todavía alta y el fotograma se dispara mucho más
    // allá del presupuesto antes de que la corrección (reactiva,
    // solo actúa DESPUÉS de medir un fotograma) alcance a bajarla
    // — se registraron fotogramas de hasta ~4s (vs. cero fotogramas
    // >1s con el valor original de 1/30s en la prueba equivalente).
    // El presupuesto ajustado no es solo "cuánto tarda en promedio",
    // es el margen de seguridad contra un salto brusco de densidad
    // de estructura; 1/30s da ~30x de margen bajo el techo de ~1s,
    // suficiente para absorber esos saltos. Revertido.
    //
    // Subido después a 1/12 s: en zoom profundo renderScale quedaba
    // clavado en el mínimo (0.10 a 1366x768, ~137x77 píxeles) porque
    // ni así un cuadro entraba en 33 ms. Con 83 ms la resolución sube
    // ~1.5 veces en esos tramos, y el zoom digital cubre el 7.5% que
    // avanza la cámara entre un resultado y el siguiente. El margen
    // contra saltos de densidad es menor (12x bajo el techo de ~1 s en
    // vez de 30x); lo sigue acotando la corrección inmediata cuando un
    // cuadro pasa el doble del presupuesto (ver más abajo).
    constexpr double TARGET_FRAME_SECONDS = 1.0 / 12.0;

    // El cálculo del fractal corre en un hilo de fondo (ver
    // FractalWorker más abajo), así que un fotograma caro ya no
    // congela la respuesta al mouse/teclado: este piso dejó de
    // ser una medida de emergencia contra eso. Ahora es puramente
    // una cuestión de fluidez — una resolución más baja significa
    // resultados más frecuentes del hilo de fondo, así que el
    // zoom da menos saltos visibles en los momentos más caros a
    // costa de una imagen algo menos nítida en esos instantes.
    //
    // Bajado de 0.3 a 0.1: cerca de estructura muy fina (donde
    // incluso con series approximation y rebasing activos un píxel
    // "difícil" sigue necesitando buena parte de maxIterations para
    // resolverse bien) un fotograma medía hasta ~0.7s todavía en el
    // piso de 0.15 — dentro de lo que el zoom digital puede
    // disimular (~1s, ver MAX_DIGITAL_ZOOM_FACTOR), pero pegado a
    // ese límite y sin margen: cualquier objetivo un poco más denso
    // volvía a mostrar la imagen "congelada" (pegada al tope del
    // zoom digital) mientras scale seguía cambiando por debajo, y
    // el renderScale nunca se recuperaba mientras durara el tramo
    // difícil (la fórmula de recuperación solo sube renderScale
    // cuando un fotograma tarda menos de la mitad del presupuesto
    // normal, algo que no pasaba ni en el piso de 0.15). 0.1 le da
    // a la corrección automática de renderScale margen real para
    // bajar lo suficiente en esos tramos puntuales y volver a subir
    // en cuanto la zona se vuelve más liviana.
    constexpr double MIN_RENDER_SCALE = 0.1;

    // Hilos de cálculo en la vista previa (/p). El recuadro del
    // selector tiene ~150x110 píxeles y el diálogo puede quedar
    // abierto mucho rato: con 2 hilos la máquina no se calienta ni
    // hace ruido, y renderScale compensa en el zoom profundo.
    constexpr unsigned int PREVIEW_MAX_THREADS = 2;

    // HUD de diagnóstico (magnificación y coordenadas del centro,
    // abajo a la izquierda): solo en compilaciones Debug. CMake define
    // NDEBUG en Release, así que el protector instalado no lo muestra.
#ifdef NDEBUG
    constexpr bool SHOW_DIAGNOSTIC_HUD = false;
#else
    constexpr bool SHOW_DIAGNOSTIC_HUD = true;
#endif

    // Acumulación temporal (ver Renderer::accumulateFrame): cada
    // cuadro se calcula con la grilla corrida una fracción de texel
    // distinta y se suma a una historia a resolución de pantalla. En
    // zoom profundo, donde un cuadro solo alcanza a calcular el 1-2%
    // de los píxeles, la historia junta las muestras de los últimos
    // ~10 cuadros.
    constexpr bool ENABLE_TEMPORAL_ACCUMULATION = true;

    // La acumulación solo vale la pena con resolución baja: con
    // resolución alta el corrimiento de la grilla y la reproyección
    // desenfocan cerca de 1 píxel sin sumar detalle (medido en vivo: a
    // 10^7.5, renderScale 0.9-1.0, la imagen quedaba claramente más
    // blanda). Hasta ACCUMULATION_FULL_RENDER_SCALE es completa; desde
    // ACCUMULATION_OFF_RENDER_SCALE no hay corrimiento ni historia (la
    // imagen es el cuadro tal cual); en el medio, proporcional.
    constexpr double ACCUMULATION_FULL_RENDER_SCALE = 0.35;
    constexpr double ACCUMULATION_OFF_RENDER_SCALE = 0.7;

    double accumulationStrength(double frameRenderScale)
    {
        if (!ENABLE_TEMPORAL_ACCUMULATION)
        {
            return 0.0;
        }

        return std::clamp(
            (ACCUMULATION_OFF_RENDER_SCALE - frameRenderScale)
                / (ACCUMULATION_OFF_RENDER_SCALE - ACCUMULATION_FULL_RENDER_SCALE),
            0.0, 1.0
        );
    }

    // Zoom más lento en lo profundo: por debajo de esta resolución
    // interna la velocidad baja en proporción (renderScale /
    // DEEP_ZOOM_SLOWDOWN_RENDER_SCALE), hasta DEEP_ZOOM_MIN_SPEED.
    // Cada zona recibe así más cuadros y la acumulación junta más
    // muestras: es como darle más tiempo a cada cuadro, sin bajar los
    // cuadros por segundo.
    constexpr double DEEP_ZOOM_SLOWDOWN_RENDER_SCALE = 0.3;
    constexpr double DEEP_ZOOM_MIN_SPEED = 0.5;

    // Rapidez con que la velocidad sigue a renderScale (fracción por
    // segundo): renderScale cambia a saltos y el zoom no debe notarlo.
    constexpr double DEEP_ZOOM_SPEED_RAMP_PER_SECOND = 0.5;

    // Secuencia de Halton (base 2 y 3): corrimientos de la grilla que
    // cubren la celda de forma pareja sin repetirse. Devuelve un valor
    // en [-0.5, 0.5).
    double haltonOffset(int index, int base)
    {
        double result = 0.0;
        double fraction = 1.0 / base;

        for (int i = index; i > 0; i /= base)
        {
            result += fraction * (i % base);
            fraction /= base;
        }

        return result - 0.5;
    }

    // Estabilidad de renderScale: cada cambio de resolución mueve la
    // rejilla de muestreo y los píxeles cerca del borde cambian de
    // color (el "hervor"). Por eso renderScale no reacciona a cada
    // fotograma: baja tras varios fotogramas seguidos por encima del
    // presupuesto (o de inmediato si uno se pasa del doble), y sube
    // solo tras un tramo sostenido por debajo de la mitad. Los
    // fotogramas intermedios no lo cambian.
    constexpr int RENDER_SCALE_DOWN_HOLD_FRAMES = 3;
    //
    // La subida espera 8 fotogramas por debajo de la mitad del
    // presupuesto, a lo sumo ~0.33 s con el presupuesto de 1/12 s
    // (antes eran 15, a lo sumo ~0.25 s con 1/30 s): con 15 cada paso
    // de subida tardaría más del doble en tiempo real.
    constexpr int RENDER_SCALE_UP_HOLD_FRAMES = 8;
    constexpr double RENDER_SCALE_UP_STEP = 1.03;

    // Por debajo de este renderScale se desactiva el supersampleo
    // de los bordes (ver allowSupersampling en mandelbrot.hpp):
    // es el gasto más caro, y en los momentos donde ya hace falta
    // bajar tanto la resolución no vale la pena pagarlo también.
    constexpr double SUPERSAMPLING_MIN_RENDER_SCALE = 0.5;

    // --------------------------------------------------------
    // Detección de zonas planas
    //
    // Si durante un buen tramo de tiempo real casi no hay
    // píxeles "interesantes" (la cámara quedó sobre una zona
    // interior u exterior sin detalle visible), saltamos al
    // siguiente punto de interés en vez de seguir acercando el
    // zoom a algo que no muestra estructura. Se mide en
    // segundos reales (no en fotogramas) para no depender de
    // los FPS.
    // --------------------------------------------------------

    constexpr double INTERESTING_THRESHOLD = 0.05;
    constexpr double BORING_TIME_LIMIT_SECONDS = 0.1;

    // Justo después de saltar a un objetivo nuevo, la cámara
    // parte de START_SCALE mostrando el conjunto completo: ahí
    // el borde ocupa una fracción mínima de la pantalla, así que
    // interestingFraction cae por debajo del umbral casi siempre
    // aunque no haya nada realmente aburrido todavía. Mientras
    // scale no haya bajado de esta fracción de START_SCALE,
    // boringSeconds no se acumula.
    constexpr double BOREDOM_GRACE_SCALE_FRACTION = 0.5;

    // El margen anterior por sí solo ya no alcanza desde que
    // BORING_TIME_LIMIT_SECONDS bajó a 0.1s: scale cruza la mitad
    // de START_SCALE en menos de un segundo, y muchos objetivos
    // siguen sin mostrar suficiente borde tan poco tiempo después
    // del salto — el resultado era un bucle de reinicios
    // constantes que nunca llegaba a zoom real (se veía como que
    // el zoom quedaba "trabado" siempre en la vista panorámica).
    // Este segundo margen, en tiempo real desde que arrancó el
    // objetivo, le da a la vista panorámica un mínimo de tiempo
    // para revelar estructura antes de que el detector de
    // aburrimiento pueda actuar — independiente de qué tan rápido
    // avance scale.
    constexpr double BOREDOM_GRACE_MIN_SECONDS = 3.0;

    // Mientras la zona esté aburrida, el zoom se acelera (mismo
    // punto fijo, solo se atraviesa más rápido) para llegar antes
    // a un nivel de profundidad con más detalle, en vez de
    // resetear de inmediato a otro objetivo. Se suaviza para que
    // el cambio de velocidad no se note como un salto, y vuelve a
    // la velocidad normal en cuanto reaparece estructura. El
    // reset por tiempo sigue existiendo como último recurso.
    constexpr double BOREDOM_ZOOM_BOOST = 4.0;
    constexpr double BOREDOM_BOOST_RAMP_PER_SECOND = 0.8;

    // --------------------------------------------------------
    // Cadena de waypoints por objetivo
    //
    // Cada punto de interés no es una sola coordenada: es una
    // cadena de coordenadas cada vez más precisas, todas
    // publicadas por la misma fuente para el mismo lugar físico
    // (no puntos distintos adivinados por interpolación). A
    // medida que el zoom se acerca al límite de precisión
    // verificado de un eslabón, se pasa al siguiente, que ya
    // viene confirmado por la fuente en vez de calculado en
    // tiempo real. Eslabones consecutivos difieren solo en los
    // últimos dígitos decimales, pero esa diferencia —chica en
    // términos absolutos— sigue siendo grande respecto al scale
    // ya alcanzado al momento del cambio: sin disimularlo, se
    // nota como una corrección brusca de cámara en el eje X o Y
    // (ver WAYPOINT_TRANSITION_DURATION_SECONDS más abajo).
    //
    // El threshold del ÚLTIMO eslabón de cada objetivo funciona
    // además como el límite de zoom seguro de ese objetivo: al
    // caer por debajo, se pasa al siguiente punto de TARGETS.
    // --------------------------------------------------------

    constexpr int WAYPOINT_CHAIN_LENGTH = 12;

    // Al cambiar de eslabón dentro de la misma cadena, el centro
    // usado para renderizar se interpola gradualmente desde el
    // punto que se estaba mostrando hacia el nuevo eslabón a lo
    // largo de este tiempo, en vez de saltar de golpe a la nueva
    // coordenada (ver displayedCenterX/Y más abajo). No hace falta
    // combinarlo con un crossfade de textura como en el cambio de
    // objetivo (TRANSITION_DURATION_SECONDS): el corrimiento es lo
    // bastante chico como para que interpolar solo la posición ya
    // alcance a disimularlo.
    constexpr double WAYPOINT_TRANSITION_DURATION_SECONDS = 2.0;

    // --------------------------------------------------------
    // Zoom infinito: de la minicopia al conjunto entero
    //
    // Al final de la cadena publicada de un objetivo, en vez de
    // volver de golpe a START_SCALE, se busca la minicopia ("isla")
    // dominante del cuadro final (findMinibrotInView), se acerca la
    // cámara hasta tenerla entera en pantalla, y ahí se cambia a las
    // coordenadas del conjunto entero: una minicopia profunda es el
    // conjunto entero escalado |S| y girado arg(S) (S es su tamaño
    // complejo), así que la forma es la misma y el zoom sigue sin
    // corte hacia el objetivo siguiente, con la vista girada arg(S)
    // para que nada rote en pantalla.
    //
    // Dos diferencias, medidas con el renderizador real en las
    // minicopias de Seahorse, EJS y Lightning:
    // - Iteraciones: n iteraciones del conjunto entero equivalen a
    //   ~n·período en la minicopia. Calculada con 16·período, la
    //   minicopia muestra lo que el conjunto entero con 16: si el
    //   entero arrancara con las ~225 de la fórmula por profundidad,
    //   el color cambiaría de golpe (la normalización por cuadro lo
    //   oscurece). Arranca con las equivalentes y sube de a poco
    //   (MINIBROT_SWAP_ITERATION_GROWTH_PER_SECOND): la imagen se
    //   va afinando en vez de saltar.
    // - El halo: alrededor de la minicopia hay anillos de filamentos
    //   de los niveles de afuera, que el conjunto entero no tiene
    //   (~2-3% de los píxeles cambian de interior a exterior, y el
    //   color del exterior es otro). Se disuelve con un crossfade
    //   más largo que el de los reinicios
    //   (MINIBROT_SWAP_FADE_SECONDS).
    //
    // Por qué no seguir bajando de minicopia en minicopia: medido
    // alrededor de la de período 1312, las siguientes tienen ~4 veces
    // el período (5267-5377) y hacen falta ~16 iteraciones por unidad
    // de período: a las dos o tres bajadas cada cuadro tardaría
    // decenas de segundos. Con el cambio al conjunto entero la
    // profundidad (y el costo) queda acotada por la del objetivo más
    // profundo, y el zoom no termina nunca.
    // --------------------------------------------------------

    // Escala (en unidades de |S|) a la que se hace el cambio: la
    // minicopia entera en pantalla, con margen.
    constexpr double MINIBROT_SWAP_SCALE = 1.6;

    // Centro de la vista al hacer el cambio, en coordenadas del
    // conjunto entero (el medio de su caja: va de -2 a 0.47).
    constexpr double MINIBROT_FRAME_CENTER_REAL = -0.75;

    // Período máximo que se busca (cada iteración del barrido cuesta
    // unos microsegundos en BigFloat).
    constexpr int MINIBROT_SEARCH_MAX_PERIOD = 100000;

    // Si al llegar al final de la cadena la búsqueda todavía no
    // terminó, el zoom sigue hacia el último eslabón hasta esta
    // fracción de su umbral; si para entonces no hay resultado, se
    // pasa al objetivo siguiente como antes (con crossfade).
    constexpr double MINIBROT_WAIT_SCALE_FACTOR = 0.1;

    // Crossfade del cambio (ver "El halo" más arriba).
    constexpr double MINIBROT_SWAP_FADE_SECONDS = 1.5;

    // Después del cambio, el techo de maxIterations arranca en las
    // iteraciones equivalentes del último cuadro de la minicopia y se
    // multiplica por esto cada segundo hasta alcanzar la fórmula por
    // profundidad (de 16 a ~225 en unos 4 segundos).
    constexpr double MINIBROT_SWAP_ITERATION_GROWTH_PER_SECOND = 2.0;

    // Mínimo de maxIterations: por debajo, ni la forma del conjunto
    // entero se reconoce.
    constexpr int MIN_ITERATIONS = 12;

    // --------------------------------------------------------
    // Transición visual entre objetivos
    //
    // Cuando el zoom llega al límite de un objetivo (o la zona
    // resulta aburrida) la cámara vuelve a START_SCALE de un
    // fotograma a otro: sin nada más, ese salto se ve como un
    // "zoom out" instantáneo que rompe la sensación de zoom
    // eterno. En vez de ocultar el salto, lo disolvemos: se
    // congela la última imagen (Renderer::beginTransition) y se
    // hace un crossfade hacia la nueva vista panorámica durante
    // TRANSITION_DURATION_SECONDS.
    // --------------------------------------------------------

    constexpr double TRANSITION_DURATION_SECONDS = 0.6;

    // El cálculo del fractal corre en un hilo de fondo (ver
    // FractalWorker) y puede quedar atrás de la animación real en
    // los momentos más caros del zoom (maxIterations alto,
    // aritmética double-double). Mientras eso pasa, en vez de
    // dejar la imagen congelada hasta el próximo resultado real,
    // se acerca digitalmente la última textura calculada para
    // seguir dando sensación de movimiento continuo. Este techo
    // evita que un atraso extremo se vea como una mancha
    // borrosa sin límite.
    constexpr double MAX_DIGITAL_ZOOM_FACTOR = 4.0;

    // El zoom digital de arriba disimula el atraso, pero cuanto más
    // cerca está zoomFactor de MAX_DIGITAL_ZOOM_FACTOR, más se nota
    // el estirado de la última textura real (más borrosa, sin
    // detalle nuevo). En vez de esperar a que llegue a ese límite,
    // el avance del zoom REAL se frena a sí mismo a medida que
    // zoomFactor sube — dándole al hilo de fondo más tiempo real
    // para ponerse al día antes de que el estiramiento se note.
    // Frena solo en el momento en que hace falta (zoomFactor
    // elevado): en tramos livianos, donde zoomFactor se mantiene en
    // 1, el zoom corre a velocidad normal sin ningún cambio. Nunca
    // llega a 0 (ver el uso más abajo): un piso evita que el
    // avance se vea como un freno total, aunque el hilo de fondo
    // esté muy atrasado.
    //
    // Probado en vivo con una respuesta lineal y piso 0.2: el frenado
    // se sentía insuficiente en los tramos moderadamente atrasados
    // (zoomFactor ~1.5-2.5, no hace falta llegar cerca del tope para
    // que se note el estirado). Ajustado a una respuesta cuadrática
    // (ver el uso más abajo) para que el frenado reaccione con más
    // fuerza apenas zoomFactor empieza a subir, no solo cerca del
    // tope, y el piso bajó a 0.1 para permitir un frenado más
    // profundo en el peor caso.
    constexpr double MIN_ZOOM_THROTTLE = 0.1;

    struct Waypoint
    {
        // En double-double: por debajo de ~1e-13 de escala, un
        // double normal ya no distingue puntos vecinos entre sí
        // (ver src/fractal/doubledouble.hpp).
        DoubleDouble x;
        DoubleDouble y;

        // Escala a partir de la cual conviene pasar al
        // siguiente eslabón (o, en el último, al siguiente
        // objetivo de TARGETS).
        double threshold;
    };

    struct Target
    {
        std::array<Waypoint, WAYPOINT_CHAIN_LENGTH> chain;
    };

    // Repite el mismo punto en toda la cadena: para objetivos
    // que solo tienen una coordenada verificada (sin secuencia
    // de refinamiento publicada), válida hasta minScale.
    constexpr std::array<Waypoint, WAYPOINT_CHAIN_LENGTH> singleWaypoint(
        DoubleDouble x,
        DoubleDouble y,
        double minScale
    )
    {
        std::array<Waypoint, WAYPOINT_CHAIN_LENGTH> chain{};

        for (auto& waypoint : chain)
        {
            waypoint = Waypoint{x, y, minScale};
        }

        return chain;
    }

    // Puntos de interés sobre el borde del conjunto, tomados de
    // fuentes públicas verificables (no escritos de memoria) y
    // usados en orden para dar variedad a un screensaver que
    // puede pasar horas corriendo sin supervisión. La cámara se
    // centra en uno de ellos desde el primer fotograma (no hay
    // paneo): con START_SCALE de por medio, cualquiera de estos
    // puntos ya muestra el conjunto completo, así que acercar el
    // zoom hacia el mismo punto todo el recorrido es lo que
    // produce el efecto de "zoom hacia un objeto".
    constexpr std::array<Target, 8> TARGETS =
    {{
        // Seahorse Valley — la coordenada más citada del
        // Mandelbrot (coincide con la secuencia de zoom del
        // artículo de Wikipedia). Precisión de 15 dígitos,
        // suficiente para acercar hasta el límite práctico de
        // un double de 64 bits.
        Target{ singleWaypoint(
            DoubleDouble(-0.743643887037151, 7.923796441900777e-18),
            DoubleDouble(0.13182590420533,   3.245485645493318e-18),
            1e-13
        ) },

        // Secuencia de zoom anidado dentro de Seahorse Valley,
        // hacia un conjunto de Julia incrustado ("EJS") — Mu-Ency
        // (mrob.com), Robert Munafo. Cada eslabón es la
        // coordenada que la fuente documenta como válida a partir
        // de esa magnificación. Los últimos 4 eslabones (desde
        // 6.0e-15) ya superan lo que un double normal puede
        // representar (17 dígitos): están escritos en
        // double-double (par hi/lo calculado con precisión
        // decimal exacta, no a mano) para aprovechar esa
        // precisión extra en vez de perderla al convertir a un
        // solo double.
        Target{{{
            { DoubleDouble(-0.74453892,         -7.039773208816769e-18),  DoubleDouble(0.12172418,          -1.2671463878177747e-18), 1e-4     },
            { DoubleDouble(-0.744539761,        -3.3371406971127724e-17), DoubleDouble(0.121724001,          1.6596715113337268e-18), 6.25e-6  },
            { DoubleDouble(-0.7445398671,       -2.5379938506375767e-17), DoubleDouble(0.1217237421,        -4.1626520896898e-18),    3.906e-7 },
            { DoubleDouble(-0.74453985651,      -1.3422047686617588e-17), DoubleDouble(0.12172377365,       -5.597249241873214e-18),  3.072e-8 },
            { DoubleDouble(-0.7445398603558,    -1.6406836948590354e-18), DoubleDouble(0.1217237736544,      1.4491976116914884e-19), 9.6e-10  },
            { DoubleDouble(-0.7445398603559,     2.9453835031745257e-17), DoubleDouble(0.12172377389443,     4.265565842160868e-18),  6.0e-11  },
            { DoubleDouble(-0.744539860355905,   2.545744584494969e-17),  DoubleDouble(0.121723773894425,    2.691766553652997e-19),  7.5e-12  },
            { DoubleDouble(-0.7445398603559061,  3.568047047010623e-17),  DoubleDouble(0.1217237738944253,  -5.042155116552749e-18),  9.375e-13},
            { DoubleDouble(-0.7445398603559084, -2.387348027958069e-17),  DoubleDouble(0.12172377389442482,  4.680418156953238e-18),  6.0e-15  },
            { DoubleDouble(-0.7445398603559084, -2.447348027958069e-17),  DoubleDouble(0.12172377389442482,  4.8804181569532374e-18), 7.5e-16  },
            { DoubleDouble(-0.7445398603559084, -2.468348027958069e-17),  DoubleDouble(0.12172377389442482,  4.890418156953237e-18),  9.375e-17},
            { DoubleDouble(-0.7445398603559084, -2.399348027958069e-17),  DoubleDouble(0.12172377389442482,  3.0904181569532373e-18), 1.172e-17},
        }}},

        // --------------------------------------------------
        // Regla estricta para todo lo que sigue: minScale nunca
        // va más profundo que la magnificación que la fuente
        // documenta explícitamente. Si la fuente no da ninguna
        // magnificación, se trata como punto "panorámico"
        // (minScale = 0.1): sirve para variedad de forma general,
        // no para zoom profundo, porque no hay nada que respalde
        // que la coordenada siga siendo precisa más allá de eso.
        // --------------------------------------------------

        // Elephant Valley (cúspide R2.C(0)) — Mu-Ency (mrob.com).
        // Documentada hasta magnificación 0.1 exactamente.
        Target{ singleWaypoint(0.29833, 0.00111, 0.1) },

        // "Lightning" (dendritas del borde occidental) —
        // coincide con el catálogo de miniwebtool.com, que no
        // documenta magnificación. Panorámico.
        Target{ singleWaypoint(-1.25066, 0.02012, 0.1) },

        // NOTA: hubo un objetivo aquí, la punta de la antena
        // occidental (-1.790327491999346, 0.0), un punto de
        // Misiurewicz sobre el eje real con magnificación
        // documentada (8.4e-13) — la coordenada en sí era
        // correcta. Se quitó porque, por el teorema de Tan Lei,
        // la estructura local de un punto de Misiurewicz se
        // parece al conjunto de Julia de ese punto, y los
        // conjuntos de Julia cerca de puntas de antena sobre el
        // eje real suelen ser dendritas delgadas (casi
        // unidimensionales), no espirales 2D. A zoom profundo y
        // sostenido eso se ve como una línea sin nada alrededor.

        // Triple Spiral Valley, R2.C(1/3) — Mu-Ency (mrob.com).
        // "Cusp" aquí es una región externa, no un punto exacto
        // del borde; sin magnificación documentada. Panorámico.
        Target{ singleWaypoint(0.088, 0.654, 0.1) },

        // Quad Spiral Valley, R2.C(1/4) — Mu-Ency (mrob.com).
        // Mismo caso que el anterior. Panorámico.
        Target{ singleWaypoint(0.274, 0.482, 0.1) },

        // Double Scepter Valley, R2.1/3.C(1/2) — Mu-Ency
        // (mrob.com). Panorámico.
        Target{ singleWaypoint(0.100, 0.838, 0.1) },

        // Scepter Valley (Seahorse Valley West),
        // R2.1/2.C(1/2) — Mu-Ency (mrob.com). Panorámico.
        Target{ singleWaypoint(-1.36, 0.005, 0.1) },
    }};

    // --------------------------------------------------------
    // Cálculo del fractal en un hilo de fondo
    //
    // generateMandelbrot puede tardar bastante en zoom profundo
    // (maxIterations alto, aritmética double-double). Si se
    // llamara directamente desde el bucle principal, ese hilo no
    // podría volver a glfwPollEvents() hasta terminar: el
    // mouse/teclado para cerrar el screensaver tardaría en
    // reaccionar exactamente lo que tarde ese fotograma.
    //
    // FractalWorker corre generateMandelbrot en un hilo aparte.
    // El hilo principal publica la configuración deseada en cada
    // vuelta del bucle (submit reemplaza cualquier pendiente aún
    // no tomada: solo interesa la más reciente) y recoge el
    // último resultado terminado sin bloquearse nunca
    // (tryTakeResult); si todavía no hay uno nuevo, sigue
    // mostrando el último fotograma ya subido. Todas las llamadas
    // a OpenGL siguen en el hilo principal — este hilo solo hace
    // la parte puramente numérica.
    // --------------------------------------------------------

    struct FractalFrame
    {
        MandelbrotResult result;
        int width = 0;
        int height = 0;
        double computeSeconds = 0.0;

        // scale con el que se calculó este fotograma: permite
        // comparar contra el scale actual (que sigue avanzando en
        // tiempo real aunque este resultado haya quedado atrás) y
        // así saber cuánto "zoom digital" hace falta para disimular
        // la espera (ver zoomFactor en el bucle principal).
        double scale = 0.0;

        // maxIterations con el que se calculó (ver el piso de
        // iteraciones en el bucle principal).
        int maxIterations = 0;

        // Generación de coordenadas con que se pidió (ver
        // frameGeneration en el bucle principal): un fotograma de una
        // generación anterior está en otro sistema de coordenadas.
        int generation = 0;

        // Vista del cuadro para la acumulación temporal (ver
        // FrameView): centro sin el corrimiento, corrimiento y giro.
        BigFloat viewCenterX{};
        BigFloat viewCenterY{};
        double jitterX = 0.0;
        double jitterY = 0.0;
        double rotation = 0.0;
    };

    // Lo que la acumulación temporal necesita saber de un pedido y
    // que MandelbrotConfig no guarda: el centro de la vista sin el
    // corrimiento de la grilla (config.centerX ya lo incluye) y el
    // corrimiento en texeles.
    struct FrameView
    {
        BigFloat centerX{};
        BigFloat centerY{};
        double jitterX = 0.0;
        double jitterY = 0.0;
    };

    class FractalWorker
    {
    public:
        void start()
        {
            thread_ = std::thread(&FractalWorker::run, this);
        }

        // Si el hilo está a mitad de un cómputo caro, no espera a
        // que termine solo: además de stopRequested_ pone
        // cancelCurrent_, la bandera que se pasa como cancelFlag a
        // generateMandelbrot, así que el
        // cálculo en curso corta casi al instante (ver el chequeo
        // por fila en generateRows) en vez de correr hasta el
        // final. Sin esto, cerrar el screensaver justo en ese
        // instante quedaría tan trabado como el problema original
        // que este hilo de fondo vino a resolver.
        void stop()
        {
            if (!thread_.joinable())
            {
                return;
            }

            stopRequested_.store(true, std::memory_order_relaxed);
            cancelCurrent_.store(true, std::memory_order_relaxed);

            configCv_.notify_one();
            thread_.join();
        }

        ~FractalWorker()
        {
            stop();
        }

        void submit(const MandelbrotConfig& config, int generation, const FrameView& view)
        {
            {
                std::lock_guard<std::mutex> lock(configMutex_);
                pendingConfig_ = config;
                pendingGeneration_ = generation;
                pendingView_ = view;

                // El cuadro en curso es de coordenadas viejas (ver
                // FractalFrame::generation): se corta en vez de esperarlo,
                // que en una minicopia profunda puede tardar segundos.
                if (generation != runningGeneration_)
                {
                    cancelCurrent_.store(true, std::memory_order_relaxed);
                }
                hasPendingConfig_ = true;
            }

            configCv_.notify_one();
        }

        // Si hay un resultado nuevo listo, lo entrega (moviéndolo)
        // y devuelve true; si no, devuelve false sin bloquear.
        bool tryTakeResult(FractalFrame& out)
        {
            std::lock_guard<std::mutex> lock(resultMutex_);

            if (!hasResult_)
            {
                return false;
            }

            out = std::move(latestFrame_);
            hasResult_ = false;
            return true;
        }

    private:
        void run()
        {
            while (!stopRequested_.load(std::memory_order_relaxed))
            {
                MandelbrotConfig config;
                int generation = 0;
                FrameView view;

                {
                    std::unique_lock<std::mutex> lock(configMutex_);

                    configCv_.wait(lock, [this]
                    {
                        return hasPendingConfig_ ||
                               stopRequested_.load(std::memory_order_relaxed);
                    });

                    if (stopRequested_.load(std::memory_order_relaxed))
                    {
                        return;
                    }

                    config = pendingConfig_;
                    generation = pendingGeneration_;
                    view = pendingView_;
                    runningGeneration_ = generation;
                    cancelCurrent_.store(false, std::memory_order_relaxed);
                    hasPendingConfig_ = false;
                }

                // Una excepción que escapara de run() (el propio
                // punto de entrada del hilo) terminaría todo el
                // proceso vía std::terminate sin ningún log visible
                // — exactamente el cierre sin explicación reportado.
                // Se atrapa acá, se deja constancia, y se descarta
                // este fotograma en vez de morir: el screensaver
                // sigue mostrando el último resultado válido y
                // reintenta con la siguiente configuración.
                try
                {
                    const double start = glfwGetTime();
                    MandelbrotResult result = generateMandelbrot(config, &cancelCurrent_);
                    const double elapsed = glfwGetTime() - start;

                    if (stopRequested_.load(std::memory_order_relaxed))
                    {
                        // Se pidió salir a mitad de este cálculo: el
                        // resultado quedó incompleto (cortado por
                        // cancelFlag), así que se descarta en vez de
                        // publicarlo.
                        return;
                    }

                    if (cancelCurrent_.load(std::memory_order_relaxed))
                    {
                        // Cortado por una generación nueva (ver submit):
                        // incompleto, y de todos modos ya no sirve.
                        continue;
                    }

                    std::lock_guard<std::mutex> lock(resultMutex_);

                    latestFrame_ = FractalFrame
                    {
                        std::move(result),
                        config.width,
                        config.height,
                        elapsed,
                        config.scale,
                        config.maxIterations,
                        generation
                    };

                    latestFrame_.viewCenterX = view.centerX;
                    latestFrame_.viewCenterY = view.centerY;
                    latestFrame_.jitterX = view.jitterX;
                    latestFrame_.jitterY = view.jitterY;
                    latestFrame_.rotation = config.rotation;

                    hasResult_ = true;
                }
                catch (const std::exception& e)
                {
                    logError(std::string("FractalWorker: ") + e.what());
                }
                catch (...)
                {
                    logError("FractalWorker: excepción desconocida");
                }
            }
        }

        std::thread thread_;

        std::mutex configMutex_;
        std::condition_variable configCv_;
        MandelbrotConfig pendingConfig_{};
        int pendingGeneration_ = 0;
        FrameView pendingView_{};

        // Generación del cuadro en curso; protegida por configMutex_.
        int runningGeneration_ = 0;

        // cancelFlag del cuadro en curso: lo ponen stop() y submit()
        // con una generación nueva.
        std::atomic<bool> cancelCurrent_{false};
        bool hasPendingConfig_ = false;
        std::atomic<bool> stopRequested_{false};

        std::mutex resultMutex_;
        FractalFrame latestFrame_{};
        bool hasResult_ = false;
    };

    // --------------------------------------------------------
    // Búsqueda de la minicopia en segundo plano
    //
    // findMinibrotInView trabaja en BigFloat y tarda ~0.1-0.4 s con
    // los objetivos actuales (más con períodos más altos). En el hilo
    // principal eso congelaba la imagen. Corre en un hilo propio, uno
    // por objetivo: se lanza apenas empieza el objetivo, desde su
    // último eslabón publicado (que ya se conoce), así que el
    // resultado está listo mucho antes de llegar al final de la
    // cadena.
    // --------------------------------------------------------
    struct MinibrotSearchOutcome
    {
        MinibrotSearchResult result;
        double seconds;
    };

    class MinibrotSearch
    {
    public:
        MinibrotSearch() = default;
        MinibrotSearch(const MinibrotSearch&) = delete;
        MinibrotSearch& operator=(const MinibrotSearch&) = delete;

        ~MinibrotSearch()
        {
            cancel();
        }

        // Lanza una búsqueda, cancelando la anterior si la hubiera. Los
        // argumentos se copian: el hilo no comparte nada con el bucle
        // principal salvo cancelFlag_.
        void start(const BigFloat& x, const BigFloat& y, double radius, int maxPeriod)
        {
            cancel();
            cancelFlag_.store(false, std::memory_order_relaxed);

            future_ = std::async(std::launch::async, [this, x, y, radius, maxPeriod]
            {
                const auto t0 = std::chrono::steady_clock::now();
                MinibrotSearchResult result = findMinibrotInView(x, y, radius, maxPeriod, &cancelFlag_);
                const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - t0;
                return MinibrotSearchOutcome{std::move(result), elapsed.count()};
            });
        }

        // Si la búsqueda ya terminó, deja el resultado en out y
        // devuelve true (una sola vez por búsqueda). No bloquea.
        bool tryTakeResult(MinibrotSearchOutcome& out)
        {
            if (!future_.valid() ||
                future_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            {
                return false;
            }

            try
            {
                out = future_.get();
            }
            catch (const std::exception& e)
            {
                logError(std::string("MinibrotSearch: ") + e.what());
                out = MinibrotSearchOutcome{MinibrotSearchResult{false, BigFloat(), BigFloat(), 0, 0.0, 0.0}, 0.0};
            }

            return true;
        }

        // Descarta la búsqueda pendiente, si hay. Espera a que el hilo
        // termine, pero eso tarda una iteración BigFloat
        // (microsegundos): findMinibrotInView revisa cancelFlag_ en
        // cada iteración.
        void cancel()
        {
            if (future_.valid())
            {
                cancelFlag_.store(true, std::memory_order_relaxed);
                future_.wait();
                future_ = std::future<MinibrotSearchOutcome>();
            }
        }

    private:
        std::atomic<bool> cancelFlag_{false};
        std::future<MinibrotSearchOutcome> future_;
    };

    // Algunos sistemas reposicionan el cursor más de una vez al
    // entrar en pantalla completa (por ejemplo, un primer ajuste
    // y luego otro al terminar de acomodar varios monitores o el
    // escalado de DPI) — no es interacción real del usuario, pero
    // el screensaver no puede distinguirla de un movimiento real
    // salvo por CUÁNDO ocurre. Cualquier salto de cursor dentro de
    // este margen desde el arranque se trata como reacomodo del
    // sistema (se registra como nueva posición base, sin disparar
    // salida) en vez de solo perdonar la primerísima llamada.
    constexpr double STARTUP_MOVEMENT_GRACE_SECONDS = 1.0;

    struct AppState
    {
        bool exitRequested = false;

        bool mousePositionKnown = false;
        double lastMouseX = 0.0;
        double lastMouseY = 0.0;

        double ignoreMovementUntil = 0.0;
    };

    void onKey(GLFWwindow* window, int, int, int action, int)
    {
        if (action != GLFW_PRESS)
        {
            return;
        }

        logError("Salida solicitada: tecla presionada.");

        auto* state = static_cast<AppState*>(glfwGetWindowUserPointer(window));
        state->exitRequested = true;
    }

    void onMouseButton(GLFWwindow* window, int, int action, int)
    {
        if (action != GLFW_PRESS)
        {
            return;
        }

        logError("Salida solicitada: clic de mouse.");

        auto* state = static_cast<AppState*>(glfwGetWindowUserPointer(window));
        state->exitRequested = true;
    }

    void onCursorPos(GLFWwindow* window, double x, double y)
    {
        auto* state = static_cast<AppState*>(glfwGetWindowUserPointer(window));

        // Ver STARTUP_MOVEMENT_GRACE_SECONDS: cualquier salto
        // dentro del margen desde el arranque (no solo la
        // primerísima llamada) se toma como reacomodo del sistema,
        // no como interacción real.
        const bool withinStartupGrace =
            glfwGetTime() < state->ignoreMovementUntil;

        if (!state->mousePositionKnown || withinStartupGrace)
        {
            state->lastMouseX = x;
            state->lastMouseY = y;
            state->mousePositionKnown = true;

            logError(
                "onCursorPos: posición base (re)establecida ("
                + std::to_string(x) + ", " + std::to_string(y) + ")"
                + (withinStartupGrace ? " [margen de arranque]." : ".")
            );

            return;
        }

        constexpr double MOVEMENT_THRESHOLD = 5.0;

        const double dx = x - state->lastMouseX;
        const double dy = y - state->lastMouseY;
        const double distance = std::sqrt(dx * dx + dy * dy);

        state->lastMouseX = x;
        state->lastMouseY = y;

        if (distance > MOVEMENT_THRESHOLD)
        {
            logError(
                "Salida solicitada: movimiento de mouse de "
                + std::to_string(distance) + "px (de ("
                + std::to_string(state->lastMouseX - dx) + ", "
                + std::to_string(state->lastMouseY - dy) + ") a ("
                + std::to_string(x) + ", " + std::to_string(y) + "))."
            );

            state->exitRequested = true;
        }
    }

    // --------------------------------------------------------
    // Errores al arrancar
    //
    // El protector corre sin consola (subsistema Windows, ver
    // CMakeLists.txt): un error que solo se escribiera en std::cerr
    // no lo vería nadie, y el protector simplemente no aparecería.
    // El caso esperable es una PC sin OpenGL 3.3 (sin controlador de
    // video instalado, o una tarjeta muy vieja): se avisa con una
    // ventana de mensaje que dice qué hacer.
    // --------------------------------------------------------

    // Último error informado por GLFW (por ejemplo "WGL: The driver
    // does not appear to support OpenGL"), para el detalle técnico.
    std::string lastGlfwError;

    void onGlfwError(int code, const char* description)
    {
        lastGlfwError = description != nullptr ? description : "";
        logError("GLFW " + std::to_string(code) + ": " + lastGlfwError);
    }

    // En la vista previa no se muestra la ventana: aparecería cada
    // vez que se abre el selector de protectores. Ahí solo queda en
    // el registro.
#ifdef _WIN32
    std::wstring widen(const std::string& utf8)
    {
        const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
        std::wstring wide(static_cast<size_t>(std::max(length, 1)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), length);
        wide.resize(static_cast<size_t>(std::max(length - 1, 0)));
        return wide;
    }
#endif

    // Texto informativo (--ayuda): en Windows el programa no tiene
    // consola, así que va en una ventana de mensaje.
    void showInfo(const std::string& text)
    {
#ifdef _WIN32
        MessageBoxW(nullptr, widen(text).c_str(), L"Fractal Screensaver", MB_OK | MB_ICONINFORMATION);
#else
        std::cout << text;
#endif
    }

    void showError(const std::string& text, bool previewMode)
    {
        logError("Error mostrado: " + text);

#ifdef _WIN32
        if (previewMode)
        {
            return;
        }

        MessageBoxW(
            nullptr, widen(text).c_str(), L"Fractal Screensaver",
            MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND
        );
#else
        // Sin ventana de mensaje: logError ya lo escribió también en
        // la consola, que en Linux es donde se ve.
        (void)previewMode;
#endif
    }

    std::string openGlErrorText(const std::string& step)
    {
        std::string text =
            "No se pudo iniciar el protector de pantalla: " + step + ".\n\n"
            "Necesita una tarjeta de video compatible con OpenGL 3.3 o superior, "
            "con su controlador instalado. "
#ifdef _WIN32
            "Instale el controlador de video más reciente desde la página del "
            "fabricante (NVIDIA, AMD o Intel) y vuelva a intentarlo.";
#else
            "Instale los controladores de video de su distribución (Mesa) o los "
            "del fabricante, y vuelva a intentarlo.";
#endif

        if (!lastGlfwError.empty())
        {
            text += "\n\nDetalle técnico: " + lastGlfwError;
        }

        return text;
    }
}

namespace
{
    // Argumentos en UTF-8. En Windows, argv viene en la página de
    // códigos del sistema (una "é" de --paleta Psicodélica no llega
    // como UTF-8), así que se leen de la línea de comandos Unicode.
    std::vector<std::string> utf8Arguments(int argc, char** argv)
    {
#ifdef _WIN32
        int count = 0;
        LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &count);

        if (wide != nullptr)
        {
            std::vector<std::string> args;

            for (int i = 0; i < count; ++i)
            {
                const int length = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, nullptr, 0, nullptr, nullptr);
                std::string text(static_cast<size_t>(std::max(length, 1)), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, text.data(), length, nullptr, nullptr);
                text.resize(static_cast<size_t>(std::max(length - 1, 0)));
                args.push_back(std::move(text));
            }

            LocalFree(wide);
            return args;
        }
#endif
        return std::vector<std::string>(argv, argv + argc);
    }
}

int main(int argc, char** argv)
{
    logError("--- Arrancando FractalScreensaver ---");

    const std::vector<std::string> args = utf8Arguments(argc, argv);
    const int argCount = static_cast<int>(args.size());

    // --------------------------------------------------------
    // Argumentos al estilo de los screensavers de Windows:
    //
    //   /s          pantalla completa (también sin argumentos).
    //   /p <hwnd>   vista previa dentro del recuadro del selector
    //               de protectores; Windows pasa la ventana de ese
    //               recuadro como número, a veces como "/p:<hwnd>".
    //   /c          ventana de configuración (ver settings.cpp);
    //               Windows pasa la ventana del selector como
    //               dueña, como "/c:<hwnd>" (o sin número).
    //   --paleta, --velocidad, --procesador <valor> (o =<valor>)
    //               cambian esa opción solo en esta ejecución, por
    //               encima de lo guardado (ver applySettingOption).
    //   --ayuda     lista las opciones y sus valores.
    // --------------------------------------------------------

#ifdef _WIN32
    HWND previewParent = nullptr;
#endif
    bool previewMode = false;
    std::vector<std::pair<std::string, std::string>> settingOverrides;

    for (int i = 1; i < argCount; ++i)
    {
        const std::string& arg = args[i];

        if (arg == "--ayuda" || arg == "--help" || arg == "-h" || arg == "/?")
        {
            showInfo(settingsHelpText());
            return 0;
        }

        if (arg.size() > 2 && arg[0] == '-' && arg[1] == '-')
        {
            const size_t equals = arg.find('=');
            std::string name = arg.substr(2, equals == std::string::npos ? std::string::npos : equals - 2);
            std::string value;

            if (equals != std::string::npos)
            {
                value = arg.substr(equals + 1);
            }
            else if (i + 1 < argCount)
            {
                value = args[++i];
            }

            settingOverrides.emplace_back(std::move(name), std::move(value));
            continue;
        }

        if (arg.size() < 2 || (arg[0] != '/' && arg[0] != '-'))
        {
            continue;
        }

        const char option = static_cast<char>(std::tolower(static_cast<unsigned char>(arg[1])));

        if (option == 'c')
        {
#ifdef _WIN32
            HWND owner = nullptr;

            if (arg.size() > 3 && arg[2] == ':')
            {
                owner = reinterpret_cast<HWND>(
                    static_cast<uintptr_t>(std::strtoull(arg.c_str() + 3, nullptr, 10))
                );
            }
            else if (i + 1 < argCount && !args[i + 1].empty() && std::isdigit(static_cast<unsigned char>(args[i + 1][0])))
            {
                owner = reinterpret_cast<HWND>(
                    static_cast<uintptr_t>(std::strtoull(args[i + 1].c_str(), nullptr, 10))
                );
            }
            // Sin número (por ejemplo "Configurar" en el menú del
            // archivo .scr) queda sin dueña. La documentación vieja
            // de Windows sugiere usar la ventana activa, pero esa
            // puede ser de cualquier otro programa, y la ventana de
            // configuración deshabilita a su dueña mientras está
            // abierta.

            runSettingsDialog(owner);
#else
            // Sin ventana: la configuración es un archivo de texto.
            std::cout << prepareSettingsFile();
#endif
            return 0;
        }

        if (option == 'p')
        {
            std::string handleText;

            if (arg.size() > 3 && arg[2] == ':')
            {
                handleText = arg.substr(3);
            }
            else if (i + 1 < argCount)
            {
                handleText = args[++i];
            }

#ifdef _WIN32
            previewParent = reinterpret_cast<HWND>(
                static_cast<uintptr_t>(std::strtoull(handleText.c_str(), nullptr, 10))
            );

            if (previewParent == nullptr || !IsWindow(previewParent))
            {
                logError("Vista previa: ventana inválida '" + handleText + "'.");
                return 0;
            }

            previewMode = true;
#else
            return 0;
#endif
        }
    }

    if (previewMode)
    {
        logError("Modo vista previa.");
    }

    // Opciones guardadas (ventana de configuración en Windows,
    // archivo en Linux), con las de la línea de comandos encima.
    ScreensaverSettings settings = loadSettings();

    for (const auto& [name, value] : settingOverrides)
    {
        std::string error;

        if (!applySettingOption(settings, name, value, error))
        {
            showError("Opción --" + name + ": " + error + ".\n\nFractalScreensaver --ayuda lista las opciones.", previewMode);
            return 2;
        }
    }

    const int paletteIndex = choosePalette(settings, !previewMode);
    const double zoomSpeedSetting = zoomSpeedFactor(settings);
    const unsigned int computeThreads = previewMode ? PREVIEW_MAX_THREADS : threadLimit(settings);

    logError(
        "Configuración: paleta " + std::to_string(paletteIndex)
        + (settings.randomPalette ? " (aleatoria)" : "")
        + ", velocidad " + std::to_string(settings.zoomSpeed)
        + ", procesador " + std::to_string(settings.cpuUsage)
    );

    // --------------------------------------------------------
    // Inicializar GLFW
    // --------------------------------------------------------

    glfwSetErrorCallback(onGlfwError);

    if (!glfwInit())
    {
        showError(openGlErrorText("no se pudo inicializar el sistema de ventanas (GLFW)"), previewMode);
        return -1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);

    // --------------------------------------------------------
    // Crear ventana
    // --------------------------------------------------------

    GLFWwindow* window = nullptr;

#ifdef _WIN32
    if (previewMode)
    {
        // GLFW no sabe crear una ventana hija de otra: se crea
        // oculta y sin borde del tamaño del recuadro, y después se
        // la convierte en hija con Win32 (estilo WS_CHILD antes de
        // SetParent, como pide la documentación de SetParent).
        RECT parentRect{};
        GetClientRect(previewParent, &parentRect);
        const int previewWidth = std::max(1, static_cast<int>(parentRect.right - parentRect.left));
        const int previewHeight = std::max(1, static_cast<int>(parentRect.bottom - parentRect.top));

        glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);

        window = glfwCreateWindow(previewWidth, previewHeight, "Fractal Screensaver", nullptr, nullptr);

        if (window)
        {
            const HWND hwnd = glfwGetWin32Window(window);
            SetWindowLongPtrW(hwnd, GWL_STYLE, WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
            SetParent(hwnd, previewParent);
            SetWindowPos(
                hwnd, nullptr, 0, 0, previewWidth, previewHeight,
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW
            );
        }
    }
    else
#endif
    {
        GLFWmonitor* monitor = glfwGetPrimaryMonitor();

        const GLFWvidmode* mode = glfwGetVideoMode(monitor);

        if (!mode)
        {
            glfwTerminate();
            showError("No se pudo iniciar el protector de pantalla: no se encontró ningún monitor.", previewMode);
            return -1;
        }

        window = glfwCreateWindow(
            mode->width,
            mode->height,
            "Fractal Screensaver",
            monitor,
            nullptr
        );
    }

    if (!window)
    {
        glfwTerminate();
        showError(openGlErrorText("no se pudo crear la ventana de OpenGL 3.3"), previewMode);
        return -1;
    }

    // En la vista previa el proceso termina cuando Windows cierra el
    // recuadro (al elegir otro protector o cerrar el diálogo): eso
    // destruye también la ventana hija, así que se vigila al padre.
    const auto previewClosed = [&]()
    {
#ifdef _WIN32
        return previewMode && !IsWindow(previewParent);
#else
        return false;
#endif
    };

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    // --------------------------------------------------------
    // Cargar funciones de OpenGL
    // --------------------------------------------------------

    glewExperimental = GL_TRUE;

    if (glewInit() != GLEW_OK)
    {
        glfwDestroyWindow(window);
        glfwTerminate();
        showError(openGlErrorText("no se pudieron cargar las funciones de OpenGL"), previewMode);
        return -1;
    }

    // --------------------------------------------------------
    // Tamaño real del framebuffer
    //
    // En monitores con escalado de Windows (125%/150%/200%),
    // el tamaño en píxeles del framebuffer no coincide con
    // mode->width/height (que está en coordenadas de pantalla).
    // Si el viewport no se ajusta explícitamente al framebuffer
    // real, OpenGL solo dibuja sobre una parte de él y el resto
    // queda con contenido sin inicializar: se ve como si la
    // pantalla estuviera partida en dos mitades inconexas.
    // --------------------------------------------------------

    int framebufferWidth = 0;
    int framebufferHeight = 0;

    glfwGetFramebufferSize(window, &framebufferWidth, &framebufferHeight);
    glViewport(0, 0, framebufferWidth, framebufferHeight);

    // --------------------------------------------------------
    // Entrada: cualquier tecla, clic o movimiento de ratón
    // cierra el screensaver.
    // --------------------------------------------------------

    AppState state;
    state.ignoreMovementUntil = glfwGetTime() + STARTUP_MOVEMENT_GRACE_SECONDS;

    glfwSetWindowUserPointer(window, &state);

    // En la vista previa el mouse pasa por encima del recuadro sin
    // que eso signifique nada: ni se oculta el cursor ni se sale.
    if (!previewMode)
    {
        glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_HIDDEN);

        glfwSetKeyCallback(window, onKey);
        glfwSetMouseButtonCallback(window, onMouseButton);
        glfwSetCursorPosCallback(window, onCursorPos);
    }

    // --------------------------------------------------------
    // Fractal y renderer
    //
    // Todo lo que sigue queda envuelto en un try/catch: sin esto,
    // cualquier excepción no prevista (por ejemplo, un shader que
    // no compila en cierto driver, o algo escapando del hilo de
    // fondo pese a su propio try/catch) terminaba el proceso sin
    // ningún mensaje visible, ya que el screensaver corre sin
    // consola. Con esto, en el peor caso queda registrado en
    // fractal_screensaver_error.log en vez de desaparecer sin
    // explicación.
    // --------------------------------------------------------

    // Mensaje de un error fatal, para mostrarlo después de cerrar la
    // ventana de pantalla completa (si no, quedaría tapado).
    std::string fatalError;

    try
    {

    Renderer renderer(framebufferWidth, framebufferHeight);

    double scale = START_SCALE;

    // Orden en el que se visitan los puntos de TARGETS. Se
    // baraja al arrancar y cada vez que se completa una vuelta
    // completa, para que la secuencia no sea siempre la misma
    // ni se sienta repetitiva en una ejecución larga.
    //
    // Los objetivos con cadena de waypoints profunda sostienen
    // muchos más segundos reales de zoom que los panorámicos
    // (minScale = 0.1, agotados en pocos segundos) antes de
    // saltar al siguiente. Si todos entran una sola vez por
    // vuelta, la mayoría de las veces el "zoom eterno" dura
    // apenas unos segundos. Para que se sienta como un
    // acercamiento largo la mayor parte del tiempo, cada
    // objetivo se repite en el orden de visita proporcionalmente
    // a los "octavos" de zoom que aguanta (log2 del rango entre
    // START_SCALE y su umbral final); los panorámicos se siguen
    // visitando, solo que con menos frecuencia.
    std::mt19937 rng(std::random_device{}());

    std::vector<size_t> visitOrder;

    for (size_t i = 0; i < TARGETS.size(); ++i)
    {
        const double octaves = std::log2(
            START_SCALE / TARGETS[i].chain[WAYPOINT_CHAIN_LENGTH - 1].threshold
        );

        const int weight = std::clamp(
            static_cast<int>(std::round(octaves / 5.0)),
            1,
            8
        );

        visitOrder.insert(visitOrder.end(), static_cast<size_t>(weight), i);
    }

    std::shuffle(visitOrder.begin(), visitOrder.end(), rng);

    size_t visitPosition = 0;

#ifdef FRACTAL_DIAG
    // Compilación de diagnóstico (opción FRACTAL_DIAG de CMake): la
    // variable de entorno FRACTAL_DIAG_ORDER fija los primeros
    // objetivos del orden de visita (índices de TARGETS, un dígito
    // cada uno, p. ej. "31"), para comparar dos versiones recorriendo
    // el mismo camino.
    if (const char* forced = std::getenv("FRACTAL_DIAG_ORDER"))
    {
        std::vector<size_t> first;
        for (const char* p = forced; *p; ++p)
        {
            if (*p >= '0' && *p <= '9') first.push_back(static_cast<size_t>(*p - '0'));
        }
        std::vector<size_t> rest;
        for (size_t v : visitOrder)
        {
            if (std::find(first.begin(), first.end(), v) == first.end()) rest.push_back(v);
        }
        first.insert(first.end(), rest.begin(), rest.end());
        visitOrder = first;
    }
#endif

    // Pasa al objetivo siguiente del orden de visita (rebarajando al
    // terminar una vuelta) sin repetir el actual: Seahorse y EJS
    // tienen varias entradas cada uno, y con el zoom continuo entre
    // minicopias repetir el mismo objetivo es recorrer dos veces el
    // mismo camino.
    const auto advanceTarget = [&]
    {
        const size_t current = visitOrder[visitPosition];

        for (size_t attempt = 0; attempt < visitOrder.size(); ++attempt)
        {
            ++visitPosition;

            if (visitPosition >= visitOrder.size())
            {
                visitPosition = 0;
                std::shuffle(visitOrder.begin(), visitOrder.end(), rng);
            }

            if (visitOrder[visitPosition] != current)
            {
                break;
            }
        }
    };

    double lastTime = glfwGetTime();

    double renderScale = 1.0;
    int overBudgetFrames = 0;
    int underBudgetFrames = 0;
    double boringSeconds = 0.0;
    double zoomBoost = 1.0;
    double targetElapsedSeconds = 0.0;

    // zoomFactor del fotograma anterior (ver MIN_ZOOM_THROTTLE):
    // arranca en 1.0 porque el primer fotograma no tiene atraso
    // todavía.
    double lastZoomFactor = 1.0;

    bool transitionActive = false;
    double transitionElapsed = 0.0;

    // Duración del crossfade en curso: TRANSITION_DURATION_SECONDS en
    // los reinicios, MINIBROT_SWAP_FADE_SECONDS en los cambios de
    // minicopia.
    double transitionDuration = TRANSITION_DURATION_SECONDS;

    // lastFrameScale de la imagen congelada para el crossfade, si
    // tiene que seguir acercándose con la cámara (cambio de
    // minicopia); 0 = quieta (reinicios). Ver previousZoomFactor en
    // Renderer::render.
    double transitionFrameScale = 0.0;

    // --------------------------------------------------------
    // Primer fotograma: se calcula de forma síncrona antes de
    // arrancar el hilo de fondo, para no mostrar la textura del
    // Renderer sin inicializar mientras se espera el primer
    // resultado async.
    // --------------------------------------------------------

    MandelbrotConfig initialConfig
    {
        framebufferWidth,
        framebufferHeight,
        BigFloat::fromDoubleDouble(TARGETS[visitOrder[0]].chain[0].x),
        BigFloat::fromDoubleDouble(TARGETS[visitOrder[0]].chain[0].y),
        START_SCALE,
        BASE_ITERATIONS,
        true
    };
    initialConfig.maxThreads = computeThreads;
    initialConfig.palette = paletteIndex;

    const MandelbrotResult initialResult = generateMandelbrot(initialConfig);
    renderer.updateTexture(framebufferWidth, framebufferHeight, initialResult.pixels);

    double lastInterestingFraction = initialResult.interestingFraction;

    // scale con el que se generó el último fotograma recibido.
    double lastFrameScale = START_SCALE;

    // Scale que en verdad se está mostrando en pantalla, contando
    // el recorte digital (ver zoomFactor más abajo). Es una
    // cantidad absoluta (mismas unidades que scale), no un factor
    // relativo a lastFrameScale — a propósito, porque lastFrameScale
    // cambia de golpe cada vez que llega un fotograma nuevo del
    // hilo de fondo, y un factor relativo a una referencia que
    // salta así se traduce en un pequeño "retroceso" de zoom
    // visible en cada entrega de fotograma (dos intentos previos
    // de disimular esto —perseguir el factor con un filtro, y
    // luego con un límite de velocidad de bajada— seguían
    // heredando ese salto de referencia). Al ser una cantidad
    // absoluta, se fuerza a que nunca pueda crecer (ver el min()
    // más abajo): sin importar cuándo cambie lastFrameScale, jamás
    // se puede mostrar una vista menos acercada que la anterior.
    double displayedScale = START_SCALE;

    // Centro que en verdad se usa para renderizar, resultado de
    // interpolar gradualmente entre eslabones de la cadena de
    // waypoints (ver WAYPOINT_TRANSITION_DURATION_SECONDS). Arranca
    // ya en el primer eslabón del primer objetivo, igual que
    // initialConfig más arriba.
    BigFloat displayedCenterX = BigFloat::fromDoubleDouble(TARGETS[visitOrder[0]].chain[0].x);
    BigFloat displayedCenterY = BigFloat::fromDoubleDouble(TARGETS[visitOrder[0]].chain[0].y);

    int lastActiveWaypoint = 0;
    BigFloat waypointTransitionFromX = displayedCenterX;
    BigFloat waypointTransitionFromY = displayedCenterY;

    // scale al empezar la transición de centro en curso (ver
    // waypointBlend más abajo).
    double waypointTransitionStartScale = START_SCALE;

    // Arranca "completa" (sin transición pendiente): el primer
    // fotograma ya debe mostrar el eslabón 0 directamente, no
    // interpolar hacia él.
    double waypointTransitionElapsed = WAYPOINT_TRANSITION_DURATION_SECONDS;

    // Giro de la vista (MandelbrotConfig::rotation): se acumula en
    // cada cambio de una minicopia al conjunto entero.
    double viewRotation = 0.0;

    // log10 de la magnificación ya recorrida en minicopias anteriores
    // (1/|S| por cada cambio): el HUD muestra la magnificación total,
    // que sigue creciendo aunque scale vuelva a valores chicos.
    double accumulatedLog10Zoom = 0.0;

    // Minicopia del objetivo actual (ver "Zoom infinito" más arriba).
    bool minibrotSearchDone = false;
    MinibrotSearchResult minibrot{false, BigFloat(), BigFloat(), 0, 0.0, 0.0};

    // Activo desde que el centro empezó a ir hacia la minicopia.
    bool minibrotApproachActive = false;
    BigFloat minibrotFrameX{};
    BigFloat minibrotFrameY{};

    // Piso de maxIterations por el escape más temprano de los cuadros
    // recibidos (ver ITERATIONS_PER_MIN_ESCAPE). Solo sube dentro de un
    // objetivo; se reinicia al cambiar de objetivo.
    int iterationFloor = 0;

    // Se incrementa en cada cambio de objetivo o de minicopia: los
    // fotogramas pedidos antes quedan en coordenadas viejas (ver
    // FractalFrame::generation).
    int frameGeneration = 0;

    // Velocidad relativa del zoom en lo profundo (ver
    // DEEP_ZOOM_SLOWDOWN_RENDER_SCALE), suavizada.
    double deepZoomSpeed = 1.0;

    // Acumulación temporal: índice en la secuencia de Halton del
    // próximo pedido, y vista del último cuadro sumado a la historia
    // (para reproyectarla al siguiente).
    int jitterIndex = 1;
    int accumulatedGeneration = -1;
    double accumulatedScale = 0.0;
    BigFloat accumulatedCenterX{};
    BigFloat accumulatedCenterY{};

    // maxIterations del último fotograma mostrado, y techo de
    // iteraciones después de un cambio de minicopia (0 = sin techo;
    // ver MINIBROT_SWAP_ITERATION_GROWTH_PER_SECOND).
    int lastFrameMaxIterations = BASE_ITERATIONS;
    double iterationCeiling = 0.0;

    FractalWorker worker;
    worker.start();

    // Declarada después de worker, así que se destruye antes: su
    // destructor cancela una búsqueda en curso y espera al hilo.
    MinibrotSearch minibrotSearch;

    // Lanza la búsqueda de la minicopia del objetivo actual: desde su
    // último eslabón publicado, con la bola del tamaño de ese cuadro.
    const auto startMinibrotSearch = [&]
    {
        const Waypoint& last = TARGETS[visitOrder[visitPosition]].chain[WAYPOINT_CHAIN_LENGTH - 1];
        minibrotSearchDone = false;
        minibrot = MinibrotSearchResult{false, BigFloat(), BigFloat(), 0, 0.0, 0.0};
        minibrotApproachActive = false;
        minibrotSearch.start(
            BigFloat::fromDoubleDouble(last.x), BigFloat::fromDoubleDouble(last.y),
            last.threshold, MINIBROT_SEARCH_MAX_PERIOD
        );
    };

    startMinibrotSearch();

    // --------------------------------------------------------
    // Loop principal
    // --------------------------------------------------------

    while (!glfwWindowShouldClose(window) && !state.exitRequested)
    {
        glfwPollEvents();

        if (previewClosed())
        {
            break;
        }

        const double now = glfwGetTime();
        const double dt = now - lastTime;
        lastTime = now;

        if (transitionActive)
        {
            transitionElapsed += dt;
        }

        targetElapsedSeconds += dt;

        // --------------------------------------------
        // Animación del zoom (independiente de los FPS)
        //
        // Sin paneo: la cámara está centrada en el punto
        // objetivo desde el primer fotograma, y solo cambia el
        // nivel de zoom. Así nunca queda a medio camino entre
        // dos puntos sin estructura visible cerca.
        // --------------------------------------------

        // Frena el avance real cuanto más cerca está el fotograma
        // anterior de necesitar el estiramiento máximo del zoom
        // digital (ver MIN_ZOOM_THROTTLE) — en zonas livianas
        // (lastZoomFactor≈1) da 1.0, sin efecto. Elevado al cuadrado
        // para que el frenado reaccione fuerte apenas zoomFactor
        // empieza a subir (no recién cerca del tope): por ejemplo,
        // a zoomFactor=2 esto da throttle≈0.44 en vez de 0.67 con
        // una respuesta lineal.
        const double zoomSlackRatio = std::clamp(
            (MAX_DIGITAL_ZOOM_FACTOR - lastZoomFactor) / (MAX_DIGITAL_ZOOM_FACTOR - 1.0),
            0.0, 1.0
        );

        const double zoomThrottle = std::max(
            MIN_ZOOM_THROTTLE, zoomSlackRatio * zoomSlackRatio
        );

        const double deepZoomSpeedTarget = std::clamp(
            renderScale / DEEP_ZOOM_SLOWDOWN_RENDER_SCALE, DEEP_ZOOM_MIN_SPEED, 1.0
        );
        deepZoomSpeed += (deepZoomSpeedTarget - deepZoomSpeed)
            * (1.0 - std::pow(1.0 - DEEP_ZOOM_SPEED_RAMP_PER_SECOND, dt));

        scale *= std::pow(ZOOM_SPEED_PER_SECOND, dt * zoomBoost * zoomThrottle * deepZoomSpeed * zoomSpeedSetting);

        const double targetMinScale =
            TARGETS[visitOrder[visitPosition]]
                .chain[WAYPOINT_CHAIN_LENGTH - 1].threshold;

        const bool isBored = boringSeconds > BORING_TIME_LIMIT_SECONDS;

        // std::to_string trunca a 6 decimales fijos -- inutil
        // para scale/distancia en zoom profundo (imprime
        // "0.000000" para cualquier cosa por debajo de ~1e-7).
        // snprintf con %e dice la magnitud real.
        auto fmt = [](double v) -> std::string
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.6e", v);
            return std::string(buf);
        };

        // Eslabón activo de la cadena: el más profundo cuyo umbral ya
        // superamos (ver "Cadena de waypoints por objetivo" más arriba).
        const auto activeWaypointFor = [&](double currentScale)
        {
            const auto& targetChain = TARGETS[visitOrder[visitPosition]].chain;
            int active = 0;

            for (int i = 0; i < WAYPOINT_CHAIN_LENGTH - 1; ++i)
            {
                if (currentScale < targetChain[i].threshold)
                {
                    active = i + 1;
                }
            }

            return active;
        };

        // Arranca una transición de centro desde lo que se ve ahora
        // (ver waypointBlend más abajo).
        const auto beginCenterTransition = [&]
        {
            waypointTransitionFromX = displayedCenterX;
            waypointTransitionFromY = displayedCenterY;
            waypointTransitionElapsed = 0.0;
            waypointTransitionStartScale = scale;
        };

        // Resultado de la búsqueda de minicopia (lanzada al empezar el
        // objetivo; ver startMinibrotSearch).
        if (!minibrotSearchDone)
        {
            MinibrotSearchOutcome outcome{};

            if (minibrotSearch.tryTakeResult(outcome))
            {
                minibrotSearchDone = true;
                minibrot = outcome.result;

                if (minibrot.found)
                {
                    logError(
                        "[minicopia] encontrada periodo=" + std::to_string(minibrot.period)
                        + " tamano=" + fmt(std::hypot(minibrot.sizeReal, minibrot.sizeImag))
                        + " giro=" + fmt(std::atan2(minibrot.sizeImag, minibrot.sizeReal) * 57.29577951308232) + "grados"
                        + " busqueda=" + fmt(outcome.seconds) + "s"
                    );
                }
                else
                {
                    logError("[minicopia] no hay isla en el cuadro final, busqueda=" + fmt(outcome.seconds) + "s");
                }
            }
        }

        // Acercamiento: con la minicopia conocida y el último eslabón
        // publicado ya activo, el centro pasa a ir hacia el punto de la
        // minicopia que queda en el medio de la vista al hacer el cambio
        // (núcleo + S·MINIBROT_FRAME_CENTER_REAL). Está dentro del
        // cuadro final por construcción (la búsqueda usa su bola).
        if (minibrot.found && !minibrotApproachActive && !isBored &&
            activeWaypointFor(scale) == WAYPOINT_CHAIN_LENGTH - 1)
        {
            minibrotFrameX = minibrot.x + BigFloat::fromDouble(minibrot.sizeReal * MINIBROT_FRAME_CENTER_REAL);
            minibrotFrameY = minibrot.y + BigFloat::fromDouble(minibrot.sizeImag * MINIBROT_FRAME_CENTER_REAL);
            minibrotApproachActive = true;
            lastActiveWaypoint = WAYPOINT_CHAIN_LENGTH - 1;
            beginCenterTransition();

            logError("[minicopia] acercamiento desde scale=" + fmt(scale));
        }

        const double minibrotSize = std::hypot(minibrot.sizeReal, minibrot.sizeImag);

        const bool approachSettled =
            minibrotApproachActive &&
            waypointTransitionElapsed >= WAYPOINT_TRANSITION_DURATION_SECONDS;

        if (approachSettled && !isBored && scale <= MINIBROT_SWAP_SCALE * minibrotSize)
        {
            // ------------------------------------------------
            // Cambio al conjunto entero (ver "Zoom infinito" más
            // arriba): c = N + S·w, así que la vista actual (centro
            // c, escala s, giro φ) es la del conjunto entero con
            // centro w = (c - N)/S, escala s/|S| y giro φ - arg(S).
            // ------------------------------------------------
            const double sizeNorm = minibrot.sizeReal * minibrot.sizeReal + minibrot.sizeImag * minibrot.sizeImag;
            const double offsetReal = (displayedCenterX - minibrot.x).toDouble();
            const double offsetImag = (displayedCenterY - minibrot.y).toDouble();
            const double wReal = (offsetReal * minibrot.sizeReal + offsetImag * minibrot.sizeImag) / sizeNorm;
            const double wImag = (offsetImag * minibrot.sizeReal - offsetReal * minibrot.sizeImag) / sizeNorm;

            viewRotation = std::remainder(
                viewRotation - std::atan2(minibrot.sizeImag, minibrot.sizeReal), 2.0 * 3.14159265358979323846
            );
            scale /= minibrotSize;
            lastFrameScale /= minibrotSize;
            displayedScale /= minibrotSize;
            accumulatedLog10Zoom -= std::log10(minibrotSize);

            logError(
                "[minicopia] cambio al conjunto entero: periodo=" + std::to_string(minibrot.period)
                + " centro=(" + fmt(wReal) + "," + fmt(wImag) + ") scale=" + fmt(scale)
                + " giro=" + fmt(viewRotation * 57.29577951308232) + "grados"
            );

            // La forma es la misma; el crossfade disuelve el halo de
            // alrededor de la minicopia, que el conjunto entero no
            // tiene (ver "El halo" más arriba).
            renderer.beginTransition();
            transitionActive = true;
            transitionElapsed = 0.0;
            transitionDuration = MINIBROT_SWAP_FADE_SECONDS;
            transitionFrameScale = lastFrameScale;
            ++frameGeneration;

            advanceTarget();

            // El costo por píxel cae de golpe (el conjunto entero con
            // pocas iteraciones): sin esto renderScale subiría desde el
            // mínimo de la zona profunda de a un paso por vez, y la
            // vista panorámica se vería borrosa varios segundos. Igual
            // que en los reinicios; si es demasiado, la corrección de
            // presupuesto lo baja en un fotograma.
            renderScale = 1.0;
            boringSeconds = 0.0;
            zoomBoost = 1.0;
            targetElapsedSeconds = 0.0;
            iterationFloor = 0;
            iterationCeiling = std::max(
                static_cast<double>(MIN_ITERATIONS),
                static_cast<double>(lastFrameMaxIterations) / minibrot.period
            );

            // El zoom sigue desde acá hacia el primer eslabón del
            // objetivo siguiente, sin corte.
            displayedCenterX = BigFloat::fromDouble(wReal);
            displayedCenterY = BigFloat::fromDouble(wImag);
            lastActiveWaypoint = activeWaypointFor(scale);
            beginCenterTransition();

            startMinibrotSearch();
        }
        else if (isBored ||
                 (scale < targetMinScale && !minibrotApproachActive &&
                  (minibrotSearchDone || scale < targetMinScale * MINIBROT_WAIT_SCALE_FACTOR)))
        {
            if (isBored)
            {
                logError("[minicopia] zona aburrida en scale=" + fmt(scale) + ", objetivo siguiente");
            }
            else
            {
                logError("[minicopia] sin minicopia al final de la cadena, objetivo siguiente");
            }

            // Congela la vista actual antes de reemplazarla, para
            // que el salto a START_SCALE se disuelva en vez de
            // saltar de golpe (ver "Transición visual entre
            // objetivos" más arriba).
            renderer.beginTransition();
            transitionActive = true;
            transitionElapsed = 0.0;
            transitionDuration = TRANSITION_DURATION_SECONDS;
            transitionFrameScale = 0.0;
            ++frameGeneration;

            advanceTarget();

            scale = START_SCALE;
            renderScale = 1.0;
            boringSeconds = 0.0;
            zoomBoost = 1.0;
            iterationFloor = 0;
            iterationCeiling = 0.0;

            // Evita un zoomFactor sin sentido comparando el scale
            // profundo del objetivo anterior contra el START_SCALE
            // recién reiniciado (ver zoomFactor más abajo). Este
            // salto sí es instantáneo a propósito: ya tiene su
            // propio crossfade (transitionBlend), así que no hace
            // falta disimularlo también.
            lastFrameScale = scale;
            displayedScale = scale;
            targetElapsedSeconds = 0.0;

            // El objetivo nuevo ya tiene su propio crossfade de
            // textura (transitionBlend): no hace falta además
            // interpolar el centro, alcanza con aterrizar
            // directamente en su primer eslabón.
            lastActiveWaypoint = 0;
            displayedCenterX = BigFloat::fromDoubleDouble(TARGETS[visitOrder[visitPosition]].chain[0].x);
            displayedCenterY = BigFloat::fromDoubleDouble(TARGETS[visitOrder[visitPosition]].chain[0].y);
            waypointTransitionFromX = displayedCenterX;
            waypointTransitionFromY = displayedCenterY;
            waypointTransitionElapsed = WAYPOINT_TRANSITION_DURATION_SECONDS;
            waypointTransitionStartScale = scale;

            startMinibrotSearch();
        }

        const auto& chain = TARGETS[visitOrder[visitPosition]].chain;
        const int activeWaypoint = activeWaypointFor(scale);

        // Durante el acercamiento a la minicopia, el destino es el
        // punto de la minicopia que queda en el medio de la vista al
        // hacer el cambio, no el último eslabón publicado.
        const BigFloat waypointTargetX =
            minibrotApproachActive ? minibrotFrameX : BigFloat::fromDoubleDouble(chain[activeWaypoint].x);
        const BigFloat waypointTargetY =
            minibrotApproachActive ? minibrotFrameY : BigFloat::fromDoubleDouble(chain[activeWaypoint].y);

        // Si el eslabón activo cambió desde el fotograma anterior,
        // arranca una nueva transición desde el centro que se
        // estaba mostrando en verdad (no necesariamente el eslabón
        // anterior: podría estar todavía a mitad de camino de una
        // transición previa) hacia el nuevo eslabón. Durante el
        // acercamiento a la minicopia activeWaypoint ya es el último
        // y no cambia más.
        if (!minibrotApproachActive && activeWaypoint != lastActiveWaypoint)
        {
            beginCenterTransition();
            lastActiveWaypoint = activeWaypoint;
        }
        else
        {
            waypointTransitionElapsed += dt;
        }

        const double waypointBlend = std::clamp(
            waypointTransitionElapsed / WAYPOINT_TRANSITION_DURATION_SECONDS, 0.0, 1.0
        );

        // El destino nunca sale de pantalla: su offset EN PANTALLA
        // (en unidades de scale) se achica linealmente de su valor
        // inicial a 0, en vez de interpolar el centro en el plano c.
        // Con el zoom en curso (x6 en los 2 s de la transición), la
        // interpolación lineal en c dejaba el destino hasta 2.4 veces
        // más lejos del centro (en pantalla) a mitad de camino que al
        // empezar: con un destino cerca del borde del cuadro, salía de
        // pantalla y volvía. Con escala fija las dos coinciden.
        //   centro = destino - (destino - origen)·(scale/scale0)·(1 - b)
        const double remaining =
            std::min(1.0, scale / waypointTransitionStartScale) * (1.0 - waypointBlend);
        const BigFloat remainingFactor = BigFloat::fromDouble(remaining);

        displayedCenterX = waypointTargetX - (waypointTargetX - waypointTransitionFromX) * remainingFactor;
        displayedCenterY = waypointTargetY - (waypointTargetY - waypointTransitionFromY) * remainingFactor;

        const BigFloat& centerX = displayedCenterX;
        const BigFloat& centerY = displayedCenterY;

        // Cuanto más cerca del borde del fractal estamos, más
        // iteraciones hacen falta para conservar el detalle.
        // Esto nunca se reduce por rendimiento: ver el bloque de
        // "Presupuesto de rendimiento" más arriba. A la fórmula por
        // profundidad se le suman dos pisos: por el escape más
        // temprano de los cuadros recibidos (iterationFloor) y, yendo
        // hacia una minicopia, por su período.
        const double continuousIterations =
            BASE_ITERATIONS + ITERATIONS_PER_OCTAVE * std::log2(START_SCALE / scale);

        int wantedIterations = std::max(static_cast<int>(continuousIterations), iterationFloor);

        if (minibrotApproachActive)
        {
            wantedIterations = std::max(wantedIterations, ITERATIONS_PER_MINIBROT_PERIOD * minibrot.period);
        }

        if (iterationCeiling > 0.0)
        {
            iterationCeiling *= std::pow(MINIBROT_SWAP_ITERATION_GROWTH_PER_SECOND, dt);

            if (iterationCeiling >= wantedIterations)
            {
                iterationCeiling = 0.0;
            }
            else
            {
                wantedIterations = static_cast<int>(iterationCeiling);
            }
        }

        const int maxIterations = std::min(
            MAX_ITERATIONS_CAP,
            wantedIterations < 4 * MAX_ITERATIONS_STEP
                ? std::max(MIN_ITERATIONS, wantedIterations)
                : MAX_ITERATIONS_STEP * (wantedIterations / MAX_ITERATIONS_STEP)
        );

        // La resolución interna sí se ajusta dinámicamente: es
        // la palanca de rendimiento que no compromete el color.
        const int renderWidth = std::max(
            1,
            static_cast<int>(framebufferWidth * renderScale)
        );

        const int renderHeight = std::max(
            1,
            static_cast<int>(framebufferHeight * renderScale)
        );

        // --------------------------------------------
        // Calcular fractal y dibujar
        // --------------------------------------------

        const bool allowSupersampling =
            renderScale > SUPERSAMPLING_MIN_RENDER_SCALE;

        // Corrimiento de la grilla para la acumulación temporal: el
        // texel i se calcula en i + jitter (en texeles). El paso de un
        // texel es 2·scale/alto en ambos ejes (ver mandelbrot.cpp), y
        // el corrimiento va girado como el resto de la vista.
        FrameView frameView{centerX, centerY, 0.0, 0.0};
        BigFloat jitteredCenterX = centerX;
        BigFloat jitteredCenterY = centerY;

        const double jitterAmount = accumulationStrength(renderScale);

        if (jitterAmount > 0.0)
        {
            frameView.jitterX = jitterAmount * haltonOffset(jitterIndex, 2);
            frameView.jitterY = jitterAmount * haltonOffset(jitterIndex, 3);
            ++jitterIndex;

            const double step = 2.0 * scale / renderHeight;
            const double offsetX = frameView.jitterX * step;
            const double offsetY = frameView.jitterY * step;
            const double cosRotation = std::cos(viewRotation);
            const double sinRotation = std::sin(viewRotation);

            jitteredCenterX = centerX + BigFloat::fromDouble(offsetX * cosRotation - offsetY * sinRotation);
            jitteredCenterY = centerY + BigFloat::fromDouble(offsetX * sinRotation + offsetY * cosRotation);
        }

        MandelbrotConfig config
        {
            renderWidth,
            renderHeight,
            jitteredCenterX,
            jitteredCenterY,
            scale,
            maxIterations,
            allowSupersampling,
            viewRotation,

            // Referencia de la perturbación en el destino de la
            // transición, que nunca sale de pantalla (ver
            // waypointBlend): la órbita se calcula una vez por
            // eslabón en vez de en cada cuadro de la transición.
            true,
            waypointTargetX,
            waypointTargetY,

            computeThreads
        };

        config.palette = paletteIndex;

        // Atajo de interior para la minicopia del eslabón (ver
        // MandelbrotConfig::hasMinibrot); generateMandelbrot decide
        // si vale la pena según cuánto ocupa en el cuadro.
        if (minibrot.found)
        {
            config.hasMinibrot = true;
            config.minibrotX = minibrot.x;
            config.minibrotY = minibrot.y;
            config.minibrotPeriod = minibrot.period;
            config.minibrotSizeReal = minibrot.sizeReal;
            config.minibrotSizeImag = minibrot.sizeImag;
        }

        // Publica la configuración deseada para este instante (el
        // hilo de fondo la toma en cuanto termina con la anterior;
        // si todavía no llegó a tomarla, la reemplaza — nunca hace
        // falta calcular una configuración vieja de más) y recoge
        // el último resultado terminado sin bloquearse. Mientras
        // no haya uno nuevo, se sigue mostrando el último
        // fotograma ya subido: el bucle nunca espera al cálculo.
        worker.submit(config, frameGeneration, frameView);

        FractalFrame frame;

        if (worker.tryTakeResult(frame))
        {
            // Un fotograma que tarda más de ~1 segundo ya es más de
            // lo que el zoom digital puede disimular (ver
            // MAX_DIGITAL_ZOOM_FACTOR): se ve en pantalla como "la
            // imagen se detiene pero los indicadores (zoom/
            // coordenadas) siguen avanzando", porque el hilo de
            // fondo sigue atascado en ESTE fotograma mientras el
            // bucle principal, independiente, sigue animando scale.
            // Registrarlo ayuda a diagnosticar esos tramos sin tener
            // que reproducirlos bajo un depurador.
            if (frame.computeSeconds > 1.0)
            {
                logError(
                    "Fotograma anormalmente lento: " +
                    std::to_string(frame.computeSeconds) + "s (presupuesto " +
                    std::to_string(TARGET_FRAME_SECONDS) + "s), renderScale=" +
                    std::to_string(renderScale)
                );
            }

            // Sin la órbita de referencia (ver
            // MandelbrotResult::referenceSeconds): se paga una vez por
            // eslabón (50-170 ms en zoom profundo) y no depende de la
            // resolución. Contada, cada eslabón nuevo pasaba el doble
            // del presupuesto y bajaba renderScale de golpe, que
            // después volvía a subir de a un paso.
            const double pixelSeconds =
                std::max(0.0, frame.computeSeconds - frame.result.referenceSeconds);

            if (pixelSeconds > TARGET_FRAME_SECONDS)
            {
                // El costo por píxel escala aproximadamente con
                // renderScale², así que corregimos con la raíz
                // cuadrada de cuánto nos pasamos del presupuesto.
                // Esto reacciona de una sola vez a un salto grande
                // de costo (como entrar a double-double) en vez de
                // tardar decenas de fotogramas en converger con un
                // recorte fijo del 10%.
                const double correction =
                    std::sqrt(TARGET_FRAME_SECONDS / pixelSeconds);

                underBudgetFrames = 0;
                ++overBudgetFrames;

                if (pixelSeconds > 2.0 * TARGET_FRAME_SECONDS ||
                    overBudgetFrames >= RENDER_SCALE_DOWN_HOLD_FRAMES)
                {
                    overBudgetFrames = 0;

                    renderScale = std::max(
                        MIN_RENDER_SCALE,
                        renderScale * std::min(0.9, correction)
                    );
                }
            }
            else if (pixelSeconds < TARGET_FRAME_SECONDS * 0.5)
            {
                overBudgetFrames = 0;

                if (++underBudgetFrames >= RENDER_SCALE_UP_HOLD_FRAMES)
                {
                    underBudgetFrames = 0;
                    renderScale = std::min(1.0, renderScale * RENDER_SCALE_UP_STEP);
                }
            }
            else
            {
                overBudgetFrames = 0;
                underBudgetFrames = 0;
            }

            // Un fotograma pedido antes de un cambio de objetivo o de
            // minicopia está en las coordenadas viejas: solo sirve
            // para el presupuesto de arriba, no se muestra.
            if (frame.generation == frameGeneration)
            {
                lastInterestingFraction = frame.result.interestingFraction;
                lastFrameScale = frame.scale;
                lastFrameMaxIterations = frame.maxIterations;

                // Piso de iteraciones (ver ITERATIONS_PER_MIN_ESCAPE):
                // redondeado hacia arriba a cuartos de octava, para que
                // pequeñas variaciones del mínimo no cambien
                // maxIterations en cada fotograma (cada cambio altera
                // un poco los colores).
                if (std::isfinite(frame.result.minEscapeIteration) && frame.result.minEscapeIteration > 0.0)
                {
                    const double wanted = ITERATIONS_PER_MIN_ESCAPE * frame.result.minEscapeIteration;
                    const double quantized = std::exp2(std::ceil(4.0 * std::log2(wanted)) / 4.0);

                    iterationFloor = std::max(
                        iterationFloor,
                        static_cast<int>(std::min(quantized, static_cast<double>(MAX_ITERATIONS_CAP)))
                    );
                }

                if (ENABLE_TEMPORAL_ACCUMULATION)
                {
                    // Vista anterior en coordenadas de textura de la
                    // anterior: uOld = 0.5 + (u - 0.5)·(s/s0) + offset,
                    // con offset = giro⁻¹(c - c0) / (ancho, alto) de la
                    // vista anterior, en el plano.
                    const bool reset =
                        frame.generation != accumulatedGeneration || accumulatedScale <= 0.0;

                    float scaleRatio = 1.0f;
                    float offsetU = 0.0f;
                    float offsetV = 0.0f;

                    if (!reset)
                    {
                        const double dx = (frame.viewCenterX - accumulatedCenterX).toDouble();
                        const double dy = (frame.viewCenterY - accumulatedCenterY).toDouble();
                        const double cosRotation = std::cos(frame.rotation);
                        const double sinRotation = std::sin(frame.rotation);
                        const double localX = dx * cosRotation + dy * sinRotation;
                        const double localY = -dx * sinRotation + dy * cosRotation;
                        const double screenAspect =
                            static_cast<double>(framebufferWidth) / framebufferHeight;

                        scaleRatio = static_cast<float>(frame.scale / accumulatedScale);
                        offsetU = static_cast<float>(localX / (2.0 * accumulatedScale * screenAspect));
                        offsetV = static_cast<float>(localY / (2.0 * accumulatedScale));
                    }

                    const double frameRenderScale =
                        static_cast<double>(frame.height) / framebufferHeight;

                    renderer.accumulateFrame(
                        frame.width, frame.height, frame.result.pixels,
                        static_cast<float>(frame.jitterX), static_cast<float>(frame.jitterY),
                        scaleRatio, offsetU, offsetV, reset,
                        static_cast<float>(accumulationStrength(frameRenderScale))
                    );

                    accumulatedGeneration = frame.generation;
                    accumulatedScale = frame.scale;
                    accumulatedCenterX = frame.viewCenterX;
                    accumulatedCenterY = frame.viewCenterY;
                }
                else
                {
                    renderer.updateTexture(frame.width, frame.height, frame.result.pixels);
                }
            }
        }

        // Ver BOREDOM_GRACE_SCALE_FRACTION: no contamos como
        // aburrida la vista panorámica inicial de cada objetivo.
        // lastInterestingFraction queda del último resultado
        // recibido: puede quedar unos fotogramas "atrás" del
        // hilo de fondo en los momentos más caros, pero sigue
        // siendo una señal real, solo un poco demorada.
        const bool pastBoredomGrace =
            scale < START_SCALE * BOREDOM_GRACE_SCALE_FRACTION &&
            targetElapsedSeconds > BOREDOM_GRACE_MIN_SECONDS;

        if (pastBoredomGrace && lastInterestingFraction < INTERESTING_THRESHOLD)
        {
            boringSeconds += dt;
        }
        else
        {
            boringSeconds = 0.0;
        }

        // Acelera el zoom mientras la zona esté aburrida (mismo
        // punto fijo, solo se atraviesa más rápido); vuelve a
        // velocidad normal en cuanto reaparece estructura.
        // Suavizado para que el cambio de velocidad no se note
        // como un salto.
        const double zoomBoostTarget =
            (lastInterestingFraction < INTERESTING_THRESHOLD)
                ? BOREDOM_ZOOM_BOOST
                : 1.0;

        const double boostBlend =
            1.0 - std::pow(1.0 - BOREDOM_BOOST_RAMP_PER_SECOND, dt);

        zoomBoost += (zoomBoostTarget - zoomBoost) * boostBlend;

        if (transitionActive && transitionElapsed >= transitionDuration)
        {
            transitionActive = false;
        }

        const float transitionBlend = transitionActive
            ? static_cast<float>(transitionElapsed / transitionDuration)
            : 1.0f;

        // Piso de displayedScale: cuánto puede recortarse la
        // textura actual (lastFrameScale) sin pixelarse más allá de
        // MAX_DIGITAL_ZOOM_FACTOR. Baja solo cuando llega un
        // fotograma más profundo (lastFrameScale más chico), nunca
        // sube de golpe.
        const double minEffectiveScale = lastFrameScale / MAX_DIGITAL_ZOOM_FACTOR;

        // displayedScale sigue de cerca al scale real de la
        // animación (que se achica de forma continua) pero el min()
        // contra su propio valor anterior le impide crecer jamás:
        // no importa qué haga lastFrameScale al llegar un fotograma
        // nuevo, nunca se muestra una vista menos acercada que la
        // del fotograma anterior. El max() con el piso evita pedirle
        // a la textura actual más recorte del que puede dar sin
        // pixelarse.
        displayedScale = std::min(displayedScale, scale);
        displayedScale = std::max(displayedScale, minEffectiveScale);

        const double zoomFactor = std::clamp(
            lastFrameScale / displayedScale, 1.0, MAX_DIGITAL_ZOOM_FACTOR
        );

        // Para que zoomThrottle (ver MIN_ZOOM_THROTTLE) lo use en la
        // próxima vuelta del bucle, antes de actualizar scale.
        lastZoomFactor = zoomFactor;

#ifdef FRACTAL_DIAG
        // Compilación de diagnóstico: cada 60 cuadros, una línea DIAG
        // en el registro con el estado del zoom (profundidad, resolución
        // relativa, iteraciones, peor cuadro), para comparar versiones.
        {
            static int diagFrame = 0;
            static double diagMaxDt = 0.0;
            static double diagMaxCompute = 0.0;
            diagMaxDt = std::max(diagMaxDt, dt);
            diagMaxCompute = std::max(diagMaxCompute, frame.computeSeconds);

            if (++diagFrame % 60 == 0)
            {
                char diagBuf[320];
                std::snprintf(diagBuf, sizeof(diagBuf),
                    "DIAG t=%.2f obj=%zu scale=%.3e log10Z=%.2f zf=%.2f rs=%.2f it=%d piso=%d techo=%.0f boring=%.2f maxDt=%.3f acerc=%d gen=%d giro=%.1f fundido=%d cuadroMax=%.3f",
                    now, visitOrder[visitPosition], scale, std::log10(START_SCALE / scale) + accumulatedLog10Zoom,
                    zoomFactor, renderScale, maxIterations, iterationFloor, iterationCeiling, boringSeconds,
                    diagMaxDt, minibrotApproachActive ? 1 : 0, frameGeneration,
                    viewRotation * 57.29577951308232, transitionActive ? 1 : 0, diagMaxCompute);
                logError(diagBuf);
                diagMaxDt = 0.0;
                diagMaxCompute = 0.0;
            }
        }
#endif

        // HUD de diagnóstico (ver Renderer::drawOverlay): la
        // magnificación real (START_SCALE/scale, no acotada por
        // MAX_DIGITAL_ZOOM_FACTOR como zoomFactor: esa cota es solo
        // para el recorte de textura, no para lo que se reporta acá)
        // y las coordenadas del centro. displayedCenterX/Y están en
        // BigFloat; toDouble() alcanza y sobra para mostrar ~15
        // dígitos significativos en pantalla — más que eso ni cabe
        // ni aporta nada a simple vista.
        char zoomText[32];
        {
            // Magnificación total, contando las minicopias ya
            // atravesadas: puede pasar de 1e308, así que se arma
            // mantisa y exponente a mano.
            const double log10Zoom = std::log10(START_SCALE / scale) + accumulatedLog10Zoom;
            const double exponent = std::floor(log10Zoom);
            std::snprintf(
                zoomText, sizeof(zoomText), "Z:%.2fe%+d",
                std::pow(10.0, log10Zoom - exponent), static_cast<int>(exponent)
            );
        }

        char coordText[64];
        std::snprintf(
            coordText, sizeof(coordText), "C:%.10e %.10e",
            displayedCenterX.toDouble(), displayedCenterY.toDouble()
        );

        const double previousZoomFactor =
            transitionFrameScale > 0.0 ? std::max(1.0, transitionFrameScale / displayedScale) : 1.0;

        // HUD solo en compilaciones Debug (ver SHOW_DIAGNOSTIC_HUD), y
        // nunca en la vista previa: en un recuadro de ~150 px el texto
        // taparía casi todo el fractal.
        const bool showHud = SHOW_DIAGNOSTIC_HUD && !previewMode;

        renderer.render(
            transitionBlend, static_cast<float>(zoomFactor),
            showHud ? zoomText : "", showHud ? coordText : "",
            static_cast<float>(previousZoomFactor)
        );

        glfwSwapBuffers(window);
    }

    logError(
        std::string("Bucle principal terminado. glfwWindowShouldClose=")
        + (glfwWindowShouldClose(window) ? "true" : "false")
        + ", exitRequested=" + (state.exitRequested ? "true" : "false")
        + ", vistaPreviaCerrada=" + (previewClosed() ? "true" : "false")
    );

    // --------------------------------------------------------
    // Liberar recursos
    //
    // El hilo de fondo se detiene antes que nada: no llama
    // funciones de OpenGL, pero sí glfwGetTime(), que no es
    // seguro usar después de glfwTerminate().
    // --------------------------------------------------------

    worker.stop();

    }
    catch (const std::exception& e)
    {
        logError(std::string("Fatal: ") + e.what());
        fatalError = e.what();
    }
    catch (...)
    {
        logError("Fatal: excepción desconocida");
        fatalError = "excepción desconocida";
    }

    glfwDestroyWindow(window);
    glfwTerminate();

    if (!fatalError.empty())
    {
        // Un shader que no compila es lo más probable acá, y también
        // se arregla actualizando el controlador de video.
        showError(
            "El protector de pantalla se detuvo por un error:\n\n" + fatalError +
            "\n\nSi menciona shaders u OpenGL, instale el controlador de video más "
            "reciente desde la página del fabricante (NVIDIA, AMD o Intel).",
            previewMode
        );
        return 1;
    }

    return 0;
}
