#pragma once

#include <string>

// --------------------------------------------------------------
// Opciones del protector que el usuario elige en la ventana de
// configuración (botón "Configuración" del selector de protectores
// de Windows, que lanza el programa con /c). Se guardan en el
// registro del usuario, en HKEY_CURRENT_USER\Software\FractalScreensaver,
// y el protector las lee al arrancar: cambiarlas no requiere
// recompilar. En Linux no hay ventana ni registro: las mismas
// opciones van en un archivo de texto (ver settingsFilePath). En los
// dos sistemas, las opciones de la línea de comandos (--paleta, ...)
// tienen prioridad sobre lo guardado.
// --------------------------------------------------------------

struct ScreensaverSettings
{
    // Índice de paletteStops (src/fractal/palette.hpp).
    int palette = 0;

    // Una paleta al azar en cada arranque, distinta de la anterior
    // (ver choosePalette); palette queda guardada para cuando se
    // vuelva a elegir una fija.
    bool randomPalette = false;

    // 0 lenta, 1 normal, 2 rápida (ver zoomSpeedFactor).
    int zoomSpeed = 1;

    // 0 todos los núcleos, 1 la mitad (ver threadLimit).
    int cpuUsage = 0;
};

ScreensaverSettings loadSettings();

// false si no se pudo escribir en el registro.
bool saveSettings(const ScreensaverSettings& settings);

// Paleta para esta ejecución: la elegida, o una al azar distinta de
// la última si randomPalette. Con remember, anota la sorteada como
// la última (la vista previa no lo hace: se abre cada vez que se
// mira el selector y gastaría el cambio antes de que arranque el
// protector de verdad).
int choosePalette(const ScreensaverSettings& settings, bool remember);

// Aplica una opción en texto, como las de la línea de comandos
// (--paleta psicodelica) o las líneas del archivo de configuración
// de Linux (paleta = psicodelica): nombre paleta, velocidad o
// procesador; el valor por su nombre (sin importar mayúsculas,
// tildes ni guiones) o por su número en la lista. Si no se entiende,
// devuelve false con el motivo en error.
bool applySettingOption(
    ScreensaverSettings& settings, const std::string& name, const std::string& value, std::string& error
);

// Texto de --ayuda.
std::string settingsHelpText();

// Multiplicador de la velocidad base del zoom.
double zoomSpeedFactor(const ScreensaverSettings& settings);

// Tope de hilos de cálculo para MandelbrotConfig::maxThreads
// (0 = todos los procesadores lógicos).
unsigned int threadLimit(const ScreensaverSettings& settings);

#ifndef _WIN32
// Ruta del archivo de configuración (~/.config/fractal-screensaver.conf,
// o en $XDG_CONFIG_HOME).
std::string settingsFilePath();

// Lo que hace /c en Linux: crea el archivo con los valores por
// defecto si no existe, y devuelve el mensaje para mostrar.
std::string prepareSettingsFile();
#endif

#ifdef _WIN32
// Muestra la ventana de configuración y vuelve al cerrarla. owner es
// la ventana del selector de protectores (el HWND que Windows pasa
// con /c), o nullptr. Se declara como void* para no incluir
// windows.h en este header.
void runSettingsDialog(void* owner);
#endif
