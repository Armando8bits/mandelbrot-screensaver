#pragma once

#include <chrono>
#include <ctime>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>

// --------------------------------------------------------------
// El screensaver puede correr sin consola visible (lanzado por el
// selector de protectores de Windows, o por doble clic): si algo
// falla, lo que se escriba en std::cerr no llega a ningún lado y
// el proceso simplemente desaparece sin dejar rastro. logError
// deja constancia en un archivo junto al directorio de trabajo,
// para poder diagnosticar un cierre inesperado sin tener que
// reproducirlo bajo un depurador. Segura de llamar desde
// cualquier hilo.
// --------------------------------------------------------------

inline void logError(const std::string& message)
{
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);

    std::ofstream log("fractal_screensaver_error.log", std::ios::app);

    if (log)
    {
        const std::time_t now =
            std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

        char timeBuffer[32] = {};

        // Protegido por mutex_: std::localtime usa un buffer
        // estático interno que no es thread-safe por sí solo, pero
        // acá nunca hay dos hilos llamándolo a la vez.
        const std::tm* tm = std::localtime(&now);

        if (tm != nullptr)
        {
            std::strftime(timeBuffer, sizeof(timeBuffer), "%Y-%m-%d %H:%M:%S", tm);
        }

        log << "[" << timeBuffer << "] " << message << "\n";
    }

    std::cerr << message << "\n";
}
