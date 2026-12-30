#include "settings.hpp"

#include "fractal/palette.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <filesystem>
#include <fstream>

#include "errorlog.hpp"
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>

// Controles con el estilo visual actual de Windows (Common Controls
// 6) en vez del aspecto clásico de Windows 95.
#ifdef _MSC_VER
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif
#endif

namespace
{
    constexpr int ZOOM_SPEED_COUNT = 3;
    constexpr double ZOOM_SPEED_FACTORS[ZOOM_SPEED_COUNT] = {0.6, 1.0, 1.6};

    constexpr int CPU_USAGE_COUNT = 2;

    // Un valor fuera de rango (registro editado a mano, o guardado
    // por una versión con más opciones) vuelve al valor por defecto.
    ScreensaverSettings sanitize(ScreensaverSettings settings)
    {
        const ScreensaverSettings defaults;

        if (settings.palette < 0 || settings.palette >= PALETTE_COUNT)
        {
            settings.palette = defaults.palette;
        }

        if (settings.zoomSpeed < 0 || settings.zoomSpeed >= ZOOM_SPEED_COUNT)
        {
            settings.zoomSpeed = defaults.zoomSpeed;
        }

        if (settings.cpuUsage < 0 || settings.cpuUsage >= CPU_USAGE_COUNT)
        {
            settings.cpuUsage = defaults.cpuUsage;
        }

        return settings;
    }
}

double zoomSpeedFactor(const ScreensaverSettings& settings)
{
    return ZOOM_SPEED_FACTORS[sanitize(settings).zoomSpeed];
}

unsigned int threadLimit(const ScreensaverSettings& settings)
{
    if (sanitize(settings).cpuUsage == 1)
    {
        const unsigned int hardwareThreads = std::thread::hardware_concurrency();
        return std::max(1u, (hardwareThreads == 0 ? 4u : hardwareThreads) / 2);
    }

    return 0;
}

namespace
{
    // Una paleta al azar que no sea lastPalette (si es válida).
    int randomPaletteExcept(int lastPalette)
    {
        std::random_device device;
        std::mt19937 rng(device());

        const bool hasLast = lastPalette >= 0 && lastPalette < PALETTE_COUNT;
        std::uniform_int_distribution<int> pick(0, PALETTE_COUNT - (hasLast ? 2 : 1));

        int chosen = pick(rng);
        if (hasLast && chosen >= lastPalette)
        {
            ++chosen;
        }

        return chosen;
    }

    // Nombres de cada opción en texto (línea de comandos y archivo de
    // configuración de Linux), en el orden de sus índices.
    const char* const PALETTE_KEYS[PALETTE_COUNT] =
    {
        "deep-ocean", "aurora", "sunset", "ember", "bosque", "neon", "oro",
        "plata", "rosa", "boreal", "vino", "clasico", "psicodelica",
    };

    const char* const SPEED_KEYS[ZOOM_SPEED_COUNT] = {"lenta", "normal", "rapida"};
    const char* const CPU_KEYS[CPU_USAGE_COUNT] = {"todos", "mitad"};

    // Minúsculas, sin tildes y sin espacios, guiones ni guiones bajos:
    // "Deep Ocean", "deep_ocean" y "deepocean" valen lo mismo, igual
    // que "Psicodélica" y "psicodelica".
    std::string normalizeKey(const std::string& text)
    {
        std::string out;

        for (size_t i = 0; i < text.size(); ++i)
        {
            const unsigned char c = static_cast<unsigned char>(text[i]);

            // Vocales con tilde, ü y ñ en UTF-8 (minúsculas y mayúsculas).
            if (c == 0xC3 && i + 1 < text.size())
            {
                switch (static_cast<unsigned char>(text[++i]))
                {
                case 0xA1: case 0x81: out += 'a'; break;
                case 0xA9: case 0x89: out += 'e'; break;
                case 0xAD: case 0x8D: out += 'i'; break;
                case 0xB3: case 0x93: out += 'o'; break;
                case 0xBA: case 0x9A: case 0xBC: case 0x9C: out += 'u'; break;
                case 0xB1: case 0x91: out += 'n'; break;
                default: break;
                }
                continue;
            }

            if (c == ' ' || c == '-' || c == '_' || c == '\t' || c == '\r')
            {
                continue;
            }

            out += static_cast<char>(std::tolower(c));
        }

        return out;
    }

    // Índice del nombre, o también el número tal como aparece en la
    // lista (contando desde 1). -1 si no es ninguno.
    int findKey(const std::string& value, const char* const* keys, int count)
    {
        const std::string wanted = normalizeKey(value);

        for (int i = 0; i < count; ++i)
        {
            if (normalizeKey(keys[i]) == wanted)
            {
                return i;
            }
        }

        char* end = nullptr;
        const long number = std::strtol(wanted.c_str(), &end, 10);

        if (!wanted.empty() && end != nullptr && *end == '\0' && number >= 1 && number <= count)
        {
            return static_cast<int>(number) - 1;
        }

        return -1;
    }

    std::string joinKeys(const char* const* keys, int count)
    {
        std::string out;

        for (int i = 0; i < count; ++i)
        {
            out += (i == 0 ? "" : ", ");
            out += keys[i];
        }

        return out;
    }
}

bool applySettingOption(
    ScreensaverSettings& settings, const std::string& name, const std::string& value, std::string& error
)
{
    const std::string option = normalizeKey(name);

    if (option == "paleta" || option == "colores")
    {
        if (normalizeKey(value) == "aleatoria")
        {
            settings.randomPalette = true;
            return true;
        }

        const int index = findKey(value, PALETTE_KEYS, PALETTE_COUNT);

        if (index < 0)
        {
            error = "paleta desconocida \"" + value + "\" (opciones: "
                + joinKeys(PALETTE_KEYS, PALETTE_COUNT) + " o aleatoria)";
            return false;
        }

        settings.palette = index;
        settings.randomPalette = false;
        return true;
    }

    if (option == "velocidad")
    {
        const int index = findKey(value, SPEED_KEYS, ZOOM_SPEED_COUNT);

        if (index < 0)
        {
            error = "velocidad desconocida \"" + value + "\" (opciones: "
                + joinKeys(SPEED_KEYS, ZOOM_SPEED_COUNT) + ")";
            return false;
        }

        settings.zoomSpeed = index;
        return true;
    }

    if (option == "procesador")
    {
        const int index = findKey(value, CPU_KEYS, CPU_USAGE_COUNT);

        if (index < 0)
        {
            error = "uso del procesador desconocido \"" + value + "\" (opciones: "
                + joinKeys(CPU_KEYS, CPU_USAGE_COUNT) + ")";
            return false;
        }

        settings.cpuUsage = index;
        return true;
    }

    error = "opción desconocida \"" + name + "\" (opciones: paleta, velocidad, procesador)";
    return false;
}

std::string settingsHelpText()
{
    return
        "Fractal Screensaver: zoom infinito sobre el conjunto de Mandelbrot.\n"
        "\n"
        "Uso: FractalScreensaver [opciones]\n"
        "\n"
        "--paleta <nombre>\n"
        "    " + joinKeys(PALETTE_KEYS, PALETTE_COUNT) + ",\n"
        "    o aleatoria (una distinta en cada arranque)\n"
        "--velocidad <valor>\n"
        "    " + joinKeys(SPEED_KEYS, ZOOM_SPEED_COUNT) + "\n"
        "--procesador <valor>\n"
        "    todos o mitad (de los núcleos)\n"
        "--ayuda\n"
        "    este texto\n"
        "\n"
        "Ejemplo: FractalScreensaver --paleta psicodelica --velocidad rapida\n"
        "\n"
        "Las opciones tienen prioridad sobre la configuración guardada"
#ifdef _WIN32
        " (botón Configuración del selector de protectores, o /c).\n";
#else
        "\n(archivo " + settingsFilePath() + "; /c lo crea si no existe).\n";
#endif
}

#ifndef _WIN32

// --------------------------------------------------------------
// Configuración en Linux: un archivo de texto "opción = valor" con
// las mismas opciones y nombres que la línea de comandos, en la
// carpeta de configuración del usuario (XDG). La última paleta
// sorteada (opción aleatoria) va aparte, en la carpeta de estado,
// para no reescribir el archivo que edita el usuario.
// --------------------------------------------------------------

namespace
{
    std::filesystem::path userFolder(const char* xdgVariable, const char* fallbackUnderHome)
    {
        const char* xdg = std::getenv(xdgVariable);

        if (xdg != nullptr && xdg[0] == '/')
        {
            return xdg;
        }

        const char* home = std::getenv("HOME");
        return std::filesystem::path(home != nullptr ? home : ".") / fallbackUnderHome;
    }

    std::filesystem::path lastPalettePath()
    {
        return userFolder("XDG_STATE_HOME", ".local/state") / "fractal-screensaver-ultima-paleta";
    }

    std::string trim(const std::string& text)
    {
        const size_t first = text.find_first_not_of(" \t\r");
        const size_t last = text.find_last_not_of(" \t\r");
        return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
    }
}

std::string settingsFilePath()
{
    return (userFolder("XDG_CONFIG_HOME", ".config") / "fractal-screensaver.conf").string();
}

ScreensaverSettings loadSettings()
{
    ScreensaverSettings settings;
    std::ifstream file(settingsFilePath());
    std::string line;
    int lineNumber = 0;

    while (std::getline(file, line))
    {
        ++lineNumber;
        line = trim(line.substr(0, line.find('#')));

        if (line.empty())
        {
            continue;
        }

        const size_t equals = line.find('=');
        std::string error;

        if (equals == std::string::npos)
        {
            error = "falta \"=\"";
        }
        else
        {
            applySettingOption(settings, trim(line.substr(0, equals)), trim(line.substr(equals + 1)), error);
        }

        if (!error.empty())
        {
            logError(settingsFilePath() + ", línea " + std::to_string(lineNumber) + ": " + error);
        }
    }

    return sanitize(settings);
}

bool saveSettings(const ScreensaverSettings&)
{
    return false;
}

int choosePalette(const ScreensaverSettings& settings, bool remember)
{
    if (!settings.randomPalette)
    {
        return sanitize(settings).palette;
    }

    int last = -1;
    std::ifstream(lastPalettePath()) >> last;

    const int chosen = randomPaletteExcept(last);

    if (remember)
    {
        std::error_code ignored;
        std::filesystem::create_directories(lastPalettePath().parent_path(), ignored);
        std::ofstream(lastPalettePath()) << chosen << "\n";
    }

    return chosen;
}

std::string prepareSettingsFile()
{
    const std::string path = settingsFilePath();
    std::error_code ignored;

    if (std::filesystem::exists(path, ignored))
    {
        return "La configuración está en " + path + "\n(opciones: FractalScreensaver --ayuda).\n";
    }

    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ignored);
    std::ofstream file(path);

    if (!file)
    {
        return "No se pudo crear " + path + "\n";
    }

    file
        << "# Configuración de Fractal Screensaver.\n"
        << "# Las opciones al ejecutarlo (por ejemplo --paleta psicodelica)\n"
        << "# tienen prioridad sobre este archivo.\n"
        << "\n"
        << "# " << joinKeys(PALETTE_KEYS, PALETTE_COUNT) << "\n"
        << "# o aleatoria (una distinta en cada arranque)\n"
        << "paleta = deep-ocean\n"
        << "\n"
        << "# " << joinKeys(SPEED_KEYS, ZOOM_SPEED_COUNT) << "\n"
        << "velocidad = normal\n"
        << "\n"
        << "# todos o mitad (de los núcleos del procesador)\n"
        << "procesador = todos\n";

    return "Se creó " + path + " con los valores por defecto: edítalo para cambiarlos.\n";
}

#else

namespace
{
    constexpr wchar_t SETTINGS_KEY[] = L"Software\\FractalScreensaver";
    constexpr wchar_t VALUE_PALETTE[] = L"Paleta";
    constexpr wchar_t VALUE_ZOOM_SPEED[] = L"VelocidadZoom";
    constexpr wchar_t VALUE_CPU_USAGE[] = L"UsoProcesador";
    constexpr wchar_t VALUE_RANDOM_PALETTE[] = L"PaletaAleatoria";
    constexpr wchar_t VALUE_LAST_PALETTE[] = L"UltimaPaleta";

    int readValue(const wchar_t* name, int fallback)
    {
        DWORD value = 0;
        DWORD size = sizeof(value);

        const LSTATUS status = RegGetValueW(
            HKEY_CURRENT_USER, SETTINGS_KEY, name, RRF_RT_REG_DWORD, nullptr, &value, &size
        );

        return status == ERROR_SUCCESS ? static_cast<int>(value) : fallback;
    }

    bool writeValue(const wchar_t* name, int value)
    {
        const DWORD data = static_cast<DWORD>(value);

        return RegSetKeyValueW(
            HKEY_CURRENT_USER, SETTINGS_KEY, name, REG_DWORD, &data, sizeof(data)
        ) == ERROR_SUCCESS;
    }
}

ScreensaverSettings loadSettings()
{
    const ScreensaverSettings defaults;

    ScreensaverSettings settings;
    settings.palette = readValue(VALUE_PALETTE, defaults.palette);
    settings.zoomSpeed = readValue(VALUE_ZOOM_SPEED, defaults.zoomSpeed);
    settings.cpuUsage = readValue(VALUE_CPU_USAGE, defaults.cpuUsage);
    settings.randomPalette = readValue(VALUE_RANDOM_PALETTE, defaults.randomPalette ? 1 : 0) == 1;

    return sanitize(settings);
}

int choosePalette(const ScreensaverSettings& settings, bool remember)
{
    if (!settings.randomPalette)
    {
        return sanitize(settings).palette;
    }

    const int chosen = randomPaletteExcept(readValue(VALUE_LAST_PALETTE, -1));

    if (remember)
    {
        writeValue(VALUE_LAST_PALETTE, chosen);
    }

    return chosen;
}

bool saveSettings(const ScreensaverSettings& settings)
{
    const ScreensaverSettings clean = sanitize(settings);

    // Las tres, aunque falle una: lo que se pudo guardar queda.
    const bool palette = writeValue(VALUE_PALETTE, clean.palette);
    const bool speed = writeValue(VALUE_ZOOM_SPEED, clean.zoomSpeed);
    const bool cpu = writeValue(VALUE_CPU_USAGE, clean.cpuUsage);
    const bool random = writeValue(VALUE_RANDOM_PALETTE, clean.randomPalette ? 1 : 0);

    return palette && speed && cpu && random;
}

// --------------------------------------------------------------
// Ventana de configuración
//
// Una ventana Win32 común con controles hijos, sin archivo de
// recursos: el diseño está en coordenadas a 96 ppp y se escala con
// la escala de pantalla del sistema (125%, 150%, ...). La tecla Tab
// recorre los controles, Enter acepta y Esc cancela
// (IsDialogMessage en el bucle de mensajes).
// --------------------------------------------------------------

namespace
{
    enum ControlId
    {
        ID_PALETTE = 101,
        ID_SWATCH,
        ID_SPEED,
        ID_CPU,
        ID_RESET,
        ID_HINT
    };

    // Las paletas en el orden de paletteStops, y al final la opción
    // aleatoria (índice PALETTE_COUNT en la lista).
    const wchar_t* const PALETTE_NAMES[PALETTE_COUNT + 1] =
    {
        L"Deep Ocean (azules)",
        L"Aurora (índigo, turquesa y coral)",
        L"Sunset (púrpura, naranja y dorado)",
        L"Ember (fuego: rojo, naranja y ámbar)",
        L"Bosque (verdes y amarillo pálido)",
        L"Neón (violeta, magenta y cian)",
        L"Oro (bronce, dorado y crema)",
        L"Plata (grises fríos)",
        L"Rosa (ciruela, rosa viejo y durazno)",
        L"Boreal (petróleo, verde agua y menta)",
        L"Vino (bordó, granate y rosa)",
        L"Clásico (azul, blanco y naranja)",
        L"Psicodélica (todos los colores, muy saturada)",
        L"Aleatoria (una distinta en cada arranque)",
    };

    constexpr int RANDOM_PALETTE_ITEM = PALETTE_COUNT;

    const wchar_t* const SPEED_NAMES[ZOOM_SPEED_COUNT] =
    {
        L"Lenta",
        L"Normal",
        L"Rápida",
    };

    const wchar_t* const CPU_NAMES[CPU_USAGE_COUNT] =
    {
        L"Todos los núcleos (más nitidez)",
        L"La mitad de los núcleos (menos calor y ruido)",
    };

    struct DialogState
    {
        ScreensaverSettings settings;
        UINT dpi = 96;
        HFONT font = nullptr;
        HWND palette = nullptr;
        HWND swatch = nullptr;
        HWND speed = nullptr;
        HWND cpu = nullptr;
        bool done = false;
    };

    int scaled(int value, UINT dpi)
    {
        return MulDiv(value, static_cast<int>(dpi), 96);
    }

    int selectedIndex(HWND combo)
    {
        return static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    }

    void selectIndex(HWND combo, int index)
    {
        SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    }

    // Diseño en coordenadas de 96 ppp.
    constexpr int MARGIN = 12;
    constexpr int LABEL_WIDTH = 130;
    constexpr int CONTROL_X = MARGIN + LABEL_WIDTH + 8;
    constexpr int CONTROL_WIDTH = 270;
    constexpr int CLIENT_WIDTH = CONTROL_X + CONTROL_WIDTH + MARGIN;
    constexpr int BUTTON_WIDTH = 92;
    constexpr int BUTTON_HEIGHT = 26;
    constexpr int BUTTONS_Y = 194;
    constexpr int CLIENT_HEIGHT = BUTTONS_Y + BUTTON_HEIGHT + MARGIN;

    HWND createControl(
        HWND parent, DialogState& state, const wchar_t* className, const wchar_t* text,
        DWORD style, int x, int y, int width, int height, int id
    )
    {
        const UINT dpi = state.dpi;

        HWND control = CreateWindowExW(
            0, className, text, WS_CHILD | WS_VISIBLE | style,
            scaled(x, dpi), scaled(y, dpi), scaled(width, dpi), scaled(height, dpi),
            parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr
        );

        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(state.font), TRUE);
        return control;
    }

    HWND createCombo(
        HWND parent, DialogState& state, int y, int id,
        const wchar_t* const* items, int itemCount, int selected
    )
    {
        // La altura de un combo desplegable es la de la lista abierta:
        // alcanza para ver todas las opciones sin barra de desplazamiento.
        HWND combo = createControl(
            parent, state, WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL,
            CONTROL_X, y, CONTROL_WIDTH, 30 + 18 * itemCount, id
        );

        for (int i = 0; i < itemCount; ++i)
        {
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[i]));
        }

        selectIndex(combo, selected);
        return combo;
    }

    void createControls(HWND window, DialogState& state)
    {
        const ScreensaverSettings& s = state.settings;

        createControl(window, state, WC_STATICW, L"Colores:", SS_LEFT, MARGIN, 17, LABEL_WIDTH, 20, -1);
        state.palette = createCombo(
            window, state, 14, ID_PALETTE, PALETTE_NAMES, PALETTE_COUNT + 1,
            s.randomPalette ? RANDOM_PALETTE_ITEM : s.palette
        );

        // Muestra de la paleta elegida (dibujada en WM_DRAWITEM).
        state.swatch = createControl(
            window, state, WC_STATICW, L"", SS_OWNERDRAW, CONTROL_X, 46, CONTROL_WIDTH, 26, ID_SWATCH
        );

        createControl(window, state, WC_STATICW, L"Velocidad del zoom:", SS_LEFT, MARGIN, 91, LABEL_WIDTH, 20, -1);
        state.speed = createCombo(window, state, 88, ID_SPEED, SPEED_NAMES, ZOOM_SPEED_COUNT, s.zoomSpeed);

        createControl(window, state, WC_STATICW, L"Uso del procesador:", SS_LEFT, MARGIN, 125, LABEL_WIDTH, 20, -1);
        state.cpu = createCombo(window, state, 122, ID_CPU, CPU_NAMES, CPU_USAGE_COUNT, s.cpuUsage);

        createControl(
            window, state, WC_STATICW,
            L"Los cambios se aplican la próxima vez que arranque el protector.",
            SS_LEFT, MARGIN, 160, CLIENT_WIDTH - 2 * MARGIN, 20, ID_HINT
        );

        createControl(
            window, state, WC_BUTTONW, L"Restablecer", BS_PUSHBUTTON | WS_TABSTOP,
            MARGIN, BUTTONS_Y, BUTTON_WIDTH + 8, BUTTON_HEIGHT, ID_RESET
        );
        createControl(
            window, state, WC_BUTTONW, L"Aceptar", BS_DEFPUSHBUTTON | WS_TABSTOP,
            CLIENT_WIDTH - MARGIN - 2 * BUTTON_WIDTH - 8, BUTTONS_Y, BUTTON_WIDTH, BUTTON_HEIGHT, IDOK
        );
        createControl(
            window, state, WC_BUTTONW, L"Cancelar", BS_PUSHBUTTON | WS_TABSTOP,
            CLIENT_WIDTH - MARGIN - BUTTON_WIDTH, BUTTONS_Y, BUTTON_WIDTH, BUTTON_HEIGHT, IDCANCEL
        );

        SetFocus(state.palette);
    }

    // Una vuelta completa de la paleta, de izquierda a derecha, con
    // la misma interpolación que usa el fractal, en la franja
    // [top, top + height) del rectángulo interior.
    void drawPaletteBand(HDC dc, int left, int top, int width, int height, int paletteIndex)
    {
        if (width <= 0 || height <= 0)
        {
            return;
        }

        std::vector<uint32_t> row(static_cast<size_t>(width));

        for (int x = 0; x < width; ++x)
        {
            const PaletteColor c = samplePalette((x + 0.5) / width, paletteIndex);
            row[static_cast<size_t>(x)] = (static_cast<uint32_t>(c.r) << 16) | (static_cast<uint32_t>(c.g) << 8) | c.b;
        }

        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = 1;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;

        StretchDIBits(
            dc, left, top, width, height,
            0, 0, width, 1, row.data(), &info, DIB_RGB_COLORS, SRCCOPY
        );
    }

    // La paleta elegida; con "Aleatoria", todas una al lado de la otra.
    void drawSwatch(const DRAWITEMSTRUCT& item, int selectedItem)
    {
        const RECT& r = item.rcItem;
        const int innerWidth = r.right - r.left - 2;
        const int innerHeight = r.bottom - r.top - 2;

        if (innerWidth <= 0 || innerHeight <= 0)
        {
            return;
        }

        if (selectedItem == RANDOM_PALETTE_ITEM)
        {
            // Separadas por una línea del color de fondo.
            const RECT inner{r.left + 1, r.top + 1, r.right - 1, r.bottom - 1};
            FillRect(item.hDC, &inner, GetSysColorBrush(COLOR_BTNFACE));

            for (int i = 0; i < PALETTE_COUNT; ++i)
            {
                const int left = innerWidth * i / PALETTE_COUNT;
                const int right = innerWidth * (i + 1) / PALETTE_COUNT;
                const int gap = i + 1 < PALETTE_COUNT ? 1 : 0;
                drawPaletteBand(item.hDC, r.left + 1 + left, r.top + 1, right - left - gap, innerHeight, i);
            }
        }
        else
        {
            drawPaletteBand(item.hDC, r.left + 1, r.top + 1, innerWidth, innerHeight, selectedItem);
        }

        FrameRect(item.hDC, &r, GetSysColorBrush(COLOR_3DSHADOW));
    }

    LRESULT CALLBACK settingsWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        DialogState* state = reinterpret_cast<DialogState*>(GetWindowLongPtrW(window, GWLP_USERDATA));

        switch (message)
        {
        case WM_CREATE:
        {
            const CREATESTRUCTW* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            state = static_cast<DialogState*>(create->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            createControls(window, *state);
            return 0;
        }

        case WM_COMMAND:
        {
            if (state == nullptr)
            {
                break;
            }

            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);

            if (id == ID_PALETTE && code == CBN_SELCHANGE)
            {
                InvalidateRect(state->swatch, nullptr, FALSE);
                return 0;
            }

            if (id == ID_RESET && code == BN_CLICKED)
            {
                const ScreensaverSettings defaults;
                selectIndex(state->palette, defaults.palette);
                selectIndex(state->speed, defaults.zoomSpeed);
                selectIndex(state->cpu, defaults.cpuUsage);
                InvalidateRect(state->swatch, nullptr, FALSE);
                return 0;
            }

            if (id == IDOK)
            {
                const int paletteItem = selectedIndex(state->palette);
                state->settings.randomPalette = paletteItem == RANDOM_PALETTE_ITEM;

                // Con "Aleatoria" queda guardada la última fija.
                if (!state->settings.randomPalette)
                {
                    state->settings.palette = paletteItem;
                }

                state->settings.zoomSpeed = selectedIndex(state->speed);
                state->settings.cpuUsage = selectedIndex(state->cpu);

                if (!saveSettings(state->settings))
                {
                    MessageBoxW(
                        window, L"No se pudo guardar la configuración en el registro.",
                        L"Fractal Screensaver", MB_OK | MB_ICONERROR
                    );
                    return 0;
                }

                state->done = true;
                return 0;
            }

            if (id == IDCANCEL)
            {
                state->done = true;
                return 0;
            }

            break;
        }

        case WM_DRAWITEM:
        {
            const DRAWITEMSTRUCT* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);

            if (state != nullptr && item->CtlID == ID_SWATCH)
            {
                drawSwatch(*item, std::max(0, selectedIndex(state->palette)));
                return TRUE;
            }

            break;
        }

        case WM_CTLCOLORSTATIC:
        {
            const HDC dc = reinterpret_cast<HDC>(wParam);
            const bool isHint = GetDlgCtrlID(reinterpret_cast<HWND>(lParam)) == ID_HINT;
            SetTextColor(dc, GetSysColor(isHint ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT));
            SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        }

        case WM_CLOSE:
            if (state != nullptr)
            {
                state->done = true;
            }
            return 0;
        }

        return DefWindowProcW(window, message, wParam, lParam);
    }
}

void runSettingsDialog(void* ownerHandle)
{
    HWND owner = static_cast<HWND>(ownerHandle);

    if (owner != nullptr && !IsWindow(owner))
    {
        owner = nullptr;
    }

    // Escalado nítido con la escala de pantalla del sistema (sin esto
    // Windows estira la ventana como un mapa de bits y se ve borrosa).
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);

    INITCOMMONCONTROLSEX common{sizeof(common), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&common);

    DialogState state;
    state.settings = loadSettings();
    state.dpi = GetDpiForSystem();

    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, state.dpi);
    state.font = CreateFontIndirectW(&metrics.lfMessageFont);

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const wchar_t* const className = L"FractalScreensaverSettings";

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = settingsWindowProc;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    windowClass.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    windowClass.lpszClassName = className;
    windowClass.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512)); // IDI_APPLICATION
    RegisterClassExW(&windowClass);

    const DWORD style = WS_CAPTION | WS_SYSMENU | WS_POPUP;
    const DWORD exStyle = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;

    RECT frame{0, 0, scaled(CLIENT_WIDTH, state.dpi), scaled(CLIENT_HEIGHT, state.dpi)};
    AdjustWindowRectExForDpi(&frame, style, FALSE, exStyle, state.dpi);
    const int windowWidth = frame.right - frame.left;
    const int windowHeight = frame.bottom - frame.top;

    // Centrada sobre el selector de protectores, o en la pantalla.
    RECT area{};
    if (owner != nullptr)
    {
        GetWindowRect(owner, &area);
    }
    else
    {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    }

    const int x = area.left + (area.right - area.left - windowWidth) / 2;
    const int y = area.top + (area.bottom - area.top - windowHeight) / 2;

    HWND window = CreateWindowExW(
        exStyle, className, L"Configuración de Fractal Screensaver", style,
        x, y, windowWidth, windowHeight, owner, nullptr, instance, &state
    );

    if (window == nullptr)
    {
        DeleteObject(state.font);
        return;
    }

    // Modal: el selector queda deshabilitado mientras esta ventana
    // está abierta, como con cualquier diálogo.
    if (owner != nullptr)
    {
        EnableWindow(owner, FALSE);
    }

    ShowWindow(window, SW_SHOW);
    SetForegroundWindow(window);

    MSG message;
    while (!state.done && GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        if (!IsDialogMessageW(window, &message))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    // Rehabilitar al dueño antes de destruir la ventana: si no,
    // Windows le da el foco a otra aplicación.
    if (owner != nullptr)
    {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }

    DestroyWindow(window);
    DeleteObject(state.font);
}

#endif
