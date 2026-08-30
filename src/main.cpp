#include <GL/glew.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#include "fractal/mandelbrot.hpp"
#include "renderer/renderer.hpp"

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
    constexpr int MAX_ITERATIONS_CAP = 1500;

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

    constexpr double TARGET_FRAME_SECONDS = 1.0 / 30.0;
    constexpr double MIN_RENDER_SCALE = 0.35;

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
    constexpr double BORING_TIME_LIMIT_SECONDS = 3.0;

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
    // tiempo real. Como eslabones consecutivos difieren solo en
    // los últimos dígitos decimales —mucho menos que la escala
    // a la que se activan—, el cambio de coordenada es
    // imperceptible: no hay salto, solo más precisión.
    //
    // El threshold del ÚLTIMO eslabón de cada objetivo funciona
    // además como el límite de zoom seguro de ese objetivo: al
    // caer por debajo, se pasa al siguiente punto de TARGETS.
    // --------------------------------------------------------

    constexpr int WAYPOINT_CHAIN_LENGTH = 8;

    struct Waypoint
    {
        double x;
        double y;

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
        double x,
        double y,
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
    constexpr std::array<Target, 9> TARGETS =
    {{
        // Seahorse Valley — la coordenada más citada del
        // Mandelbrot (coincide con la secuencia de zoom del
        // artículo de Wikipedia). Precisión de 15 dígitos,
        // suficiente para acercar hasta el límite práctico de
        // un double de 64 bits.
        Target{ singleWaypoint(
            -0.743643887037151, 0.131825904205330, 1e-13
        ) },

        // Secuencia de zoom anidado dentro de Seahorse Valley,
        // hacia un conjunto de Julia incrustado ("EJS") — Mu-Ency
        // (mrob.com), Robert Munafo. Cada eslabón es la
        // coordenada que la fuente documenta como válida a partir
        // de esa magnificación; el último ya está en el límite de
        // precisión de un double, no del dato original (la fuente
        // sigue afinándolo hasta 9.375e-17).
        Target{{{
            { -0.74453892,         0.12172418,          1e-4    },
            { -0.744539761,        0.121724001,         6.25e-6 },
            { -0.7445398671,       0.1217237421,        3.906e-7},
            { -0.74453985651,      0.12172377365,       3.072e-8},
            { -0.7445398603558,    0.1217237736544,     9.6e-10 },
            { -0.74453986035590,   0.12172377389443,    6.0e-11 },
            { -0.744539860355905,  0.121723773894425,   7.5e-12 },
            { -0.7445398603559061, 0.1217237738944253,  9.375e-13},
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

        // Punta de la antena occidental (R2F(1/2B1)S) — Mu-Ency
        // (mrob.com), sección "tip refinement" (no "nucleus"). 16
        // dígitos con magnificación documentada directamente por
        // la fuente.
        Target{ singleWaypoint(
            -1.790327491999346, 0.0, 8.4e-13
        ) },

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

    struct AppState
    {
        bool exitRequested = false;

        bool mousePositionKnown = false;
        double lastMouseX = 0.0;
        double lastMouseY = 0.0;
    };

    void onKey(GLFWwindow* window, int, int, int action, int)
    {
        if (action != GLFW_PRESS)
        {
            return;
        }

        auto* state = static_cast<AppState*>(glfwGetWindowUserPointer(window));
        state->exitRequested = true;
    }

    void onMouseButton(GLFWwindow* window, int, int action, int)
    {
        if (action != GLFW_PRESS)
        {
            return;
        }

        auto* state = static_cast<AppState*>(glfwGetWindowUserPointer(window));
        state->exitRequested = true;
    }

    void onCursorPos(GLFWwindow* window, double x, double y)
    {
        auto* state = static_cast<AppState*>(glfwGetWindowUserPointer(window));

        // La primera llamada solo registra la posición inicial:
        // algunos sistemas "mueven" el cursor al centro al
        // entrar en pantalla completa y eso no debe contar como
        // interacción del usuario.
        if (!state->mousePositionKnown)
        {
            state->lastMouseX = x;
            state->lastMouseY = y;
            state->mousePositionKnown = true;
            return;
        }

        constexpr double MOVEMENT_THRESHOLD = 5.0;

        const double dx = x - state->lastMouseX;
        const double dy = y - state->lastMouseY;

        if (std::sqrt(dx * dx + dy * dy) > MOVEMENT_THRESHOLD)
        {
            state->exitRequested = true;
        }
    }
}

int main(int argc, char** argv)
{
    // --------------------------------------------------------
    // Argumentos al estilo de los screensavers de Windows.
    //
    // No implementamos vista previa incrustada (/p) ni diálogo
    // de configuración (/c); simplemente evitamos abrir una
    // ventana de pantalla completa cuando el sistema los invoca
    // para no interferir con el selector de protectores.
    // --------------------------------------------------------

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];

        if (arg.size() >= 2 && arg[0] == '/' &&
            (arg[1] == 'p' || arg[1] == 'P' ||
             arg[1] == 'c' || arg[1] == 'C'))
        {
            return 0;
        }
    }

    // --------------------------------------------------------
    // Inicializar GLFW
    // --------------------------------------------------------

    if (!glfwInit())
    {
        std::cerr << "Error: no se pudo inicializar GLFW\n";
        return -1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);

    // --------------------------------------------------------
    // Crear ventana
    // --------------------------------------------------------

    GLFWmonitor* monitor = glfwGetPrimaryMonitor();

    const GLFWvidmode* mode = glfwGetVideoMode(monitor);

    if (!mode)
    {
        std::cerr << "Error: no se pudo obtener el monitor\n";
        glfwTerminate();
        return -1;
    }

    GLFWwindow* window = glfwCreateWindow(
        mode->width,
        mode->height,
        "Fractal Screensaver",
        monitor,
        nullptr
    );

    if (!window)
    {
        std::cerr << "Error: no se pudo crear la ventana\n";
        glfwTerminate();
        return -1;
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    // --------------------------------------------------------
    // Cargar funciones de OpenGL
    // --------------------------------------------------------

    glewExperimental = GL_TRUE;

    if (glewInit() != GLEW_OK)
    {
        std::cerr << "Error: no se pudo inicializar GLEW\n";
        glfwDestroyWindow(window);
        glfwTerminate();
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

    glfwSetWindowUserPointer(window, &state);
    glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_HIDDEN);

    glfwSetKeyCallback(window, onKey);
    glfwSetMouseButtonCallback(window, onMouseButton);
    glfwSetCursorPosCallback(window, onCursorPos);

    // --------------------------------------------------------
    // Fractal y renderer
    // --------------------------------------------------------

    Renderer renderer(framebufferWidth, framebufferHeight);

    double scale = START_SCALE;

    // Orden en el que se visitan los puntos de TARGETS. Se
    // baraja al arrancar y cada vez que se completa una vuelta
    // completa, para que la secuencia no sea siempre la misma
    // ni se sienta repetitiva en una ejecución larga.
    std::mt19937 rng(std::random_device{}());

    std::array<size_t, TARGETS.size()> visitOrder{};
    std::iota(visitOrder.begin(), visitOrder.end(), size_t{0});
    std::shuffle(visitOrder.begin(), visitOrder.end(), rng);

    size_t visitPosition = 0;

    double lastTime = glfwGetTime();

    double renderScale = 1.0;
    double boringSeconds = 0.0;

    // --------------------------------------------------------
    // Loop principal
    // --------------------------------------------------------

    while (!glfwWindowShouldClose(window) && !state.exitRequested)
    {
        glfwPollEvents();

        const double now = glfwGetTime();
        const double dt = now - lastTime;
        lastTime = now;

        // --------------------------------------------
        // Animación del zoom (independiente de los FPS)
        //
        // Sin paneo: la cámara está centrada en el punto
        // objetivo desde el primer fotograma, y solo cambia el
        // nivel de zoom. Así nunca queda a medio camino entre
        // dos puntos sin estructura visible cerca.
        // --------------------------------------------

        scale *= std::pow(ZOOM_SPEED_PER_SECOND, dt);

        const double targetMinScale =
            TARGETS[visitOrder[visitPosition]]
                .chain[WAYPOINT_CHAIN_LENGTH - 1].threshold;

        if (scale < targetMinScale || boringSeconds > BORING_TIME_LIMIT_SECONDS)
        {
            ++visitPosition;

            if (visitPosition >= visitOrder.size())
            {
                visitPosition = 0;
                std::shuffle(visitOrder.begin(), visitOrder.end(), rng);
            }

            scale = START_SCALE;
            renderScale = 1.0;
            boringSeconds = 0.0;
        }

        // Eslabón activo de la cadena: el más profundo cuyo
        // umbral ya superamos (ver "Cadena de waypoints por
        // objetivo" más arriba).
        const auto& chain = TARGETS[visitOrder[visitPosition]].chain;

        int activeWaypoint = 0;

        for (int i = 0; i < WAYPOINT_CHAIN_LENGTH - 1; ++i)
        {
            if (scale < chain[i].threshold)
            {
                activeWaypoint = i + 1;
            }
        }

        const double centerX = chain[activeWaypoint].x;
        const double centerY = chain[activeWaypoint].y;

        // Cuanto más cerca del borde del fractal estamos, más
        // iteraciones hacen falta para conservar el detalle.
        // Esto nunca se reduce por rendimiento: ver el bloque de
        // "Presupuesto de rendimiento" más arriba.
        const int maxIterations = std::min(
            MAX_ITERATIONS_CAP,
            BASE_ITERATIONS + static_cast<int>(
                40.0 * std::log2(START_SCALE / scale)
            )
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

        const MandelbrotConfig config
        {
            renderWidth,
            renderHeight,
            centerX,
            centerY,
            scale,
            maxIterations
        };

        const double computeStart = glfwGetTime();

        const MandelbrotResult result = generateMandelbrot(config);

        const double computeSeconds = glfwGetTime() - computeStart;

        if (computeSeconds > TARGET_FRAME_SECONDS)
        {
            renderScale = std::max(MIN_RENDER_SCALE, renderScale * 0.9);
        }
        else if (computeSeconds < TARGET_FRAME_SECONDS * 0.5)
        {
            renderScale = std::min(1.0, renderScale * 1.03);
        }

        if (result.interestingFraction < INTERESTING_THRESHOLD)
        {
            boringSeconds += dt;
        }
        else
        {
            boringSeconds = 0.0;
        }

        renderer.updateTexture(renderWidth, renderHeight, result.pixels);
        renderer.render();

        glfwSwapBuffers(window);
    }

    // --------------------------------------------------------
    // Liberar recursos
    // --------------------------------------------------------

    glfwDestroyWindow(window);
    glfwTerminate();

    return 0;
}
