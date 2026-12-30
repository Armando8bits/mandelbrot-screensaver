*[Read this in English](README.md)*

# Fractal Screensaver

Protector de pantalla para Windows con zoom infinito sobre el conjunto de Mandelbrot, en C++ con OpenGL/GLFW.

## Qué hace

- **Zoom sin fin:** la cámara se acerca a puntos de interés tomados de fuentes públicas (ver [Coordenadas del fractal](#coordenadas-del-fractal)). Cuando llega a una minicopia del conjunto, la reemplaza por el conjunto entero con un fundido y sigue acercándose. Así el zoom no tiene que reiniciarse.
- **Precisión profunda:** pasado `2e-8` de escala, un `double` ya no alcanza. A partir de ahí cada píxel se calcula por perturbación sobre una órbita de referencia en precisión extendida (`src/fractal/bigfloat.hpp`).
- **Resolución adaptativa:** cada cuadro tiene 1/12 s para calcularse. La resolución sube o baja para cumplir ese tiempo, y entre cuadro y cuadro un zoom digital mantiene el movimiento suave. El cálculo se reparte entre todos los núcleos del procesador con prioridad baja, para que la animación no dé tirones.
- **Diagnóstico:** cualquier error o motivo de salida se anota en `fractal_screensaver_error.log`, en la carpeta desde la que se ejecutó.

## Requisitos

- Windows 10 u 11 con una placa de video que soporte OpenGL 3.3.
- Visual Studio 2022 o posterior con la carga de trabajo **"Desarrollo para el escritorio con C++"**. Trae el compilador MSVC, CMake y Ninja.
- Git y conexión a internet la primera vez, para descargar GLFW y GLEW.

## Compilar

El compilador de MSVC tiene que estar cargado en el entorno; si no, `cl.exe` no encuentra ni los headers estándar. Desde un `cmd` común, parado en `c/`, el comando completo es:

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" && cmake --build build
```

La ruta de `vcvars64.bat` depende de la instalación de Visual Studio: la edición puede ser `Community` o `Professional` en vez de `Enterprise`, y la versión puede ser `2022` en vez de `18`. Otra opción es abrir **"x64 Native Tools Command Prompt"** desde el menú de Windows, que ya tiene el entorno cargado, y correr solo `cmake --build build`.

La primera vez, o si se borró `build/`, hay que configurar antes. Este paso descarga GLFW y GLEW:

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" && cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
```

Sin `-DCMAKE_BUILD_TYPE=Release` el programa queda compilado sin optimizaciones y el zoom profundo se ve con mucha menos resolución.

Para diagnóstico, una compilación con `-DCMAKE_BUILD_TYPE=Debug` (en otra carpeta, por ejemplo `-B build-debug`) muestra abajo a la izquierda la magnificación y las coordenadas del centro. La compilación Release no las muestra.

### Pruebas y herramientas

Las pruebas del generador y las herramientas de medición (tiempo por vista, banco de la acumulación, captura del monitor; ver [`tools/README.md`](tools/README.md)) se compilan aparte, con dos opciones de CMake:

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" && cmake -B build-tools -G Ninja -DCMAKE_BUILD_TYPE=Release -DFRACTAL_BUILD_TESTS=ON -DFRACTAL_BUILD_TOOLS=ON && cmake --build build-tools && ctest --test-dir build-tools --output-on-failure
```

## Ejecutar

Desde `cmd`, parado en `c/`:

```bat
build\FractalScreensaver.exe /s
```

Abre en pantalla completa en el monitor principal. Se cierra al tocar una tecla, hacer clic o mover el mouse.

`/s` es el argumento con el que Windows lanza los protectores de pantalla; el programa también arranca sin él. Windows usa además `/p <ventana>` para dibujar la vista previa dentro del recuadro del selector: ahí el mouse no lo cierra y usa solo 2 hilos de cálculo. Termina solo cuando se cierra el diálogo o se elige otro protector. Con `/c` abre la configuración (ver más abajo).

Las opciones de la configuración también se pueden cambiar para una sola ejecución, por encima de lo guardado, y en los dos sistemas:

```bat
build\FractalScreensaver.exe --paleta psicodelica --velocidad rapida --procesador mitad
```

`--paleta` acepta el nombre de cualquiera de las 13 (sin importar mayúsculas ni tildes), su número del 1 al 13, o `aleatoria`; `--velocidad`, `lenta`, `normal` o `rapida`; `--procesador`, `todos` o `mitad`. `--ayuda` muestra la lista. Una opción que no entiende se avisa y el programa no arranca.

### Instalarlo como protector de pantalla

Windows reconoce un protector de pantalla por la extensión `.scr`. Desde un `cmd` abierto **como administrador**, parado en `c/`:

```bat
copy build\FractalScreensaver.exe %SystemRoot%\System32\FractalScreensaver.scr
```

Después se elige en *Configuración → Personalización → Pantalla de bloqueo → Protector de pantalla*, donde el recuadro de muestra ya lo va mostrando.

El botón **Configuración** de ese mismo diálogo abre las opciones del protector: la paleta de colores (13 para elegir: Deep Ocean, Aurora, Sunset, Ember, Bosque, Neón, Oro, Plata, Rosa, Boreal, Vino, Clásico y Psicodélica, con una muestra de cada una; o **Aleatoria**, que elige una distinta de la anterior en cada arranque), la velocidad del zoom (lenta, normal o rápida) y cuántos núcleos usa (todos, o la mitad para que el equipo se caliente menos). Se guardan en el registro del usuario (`HKEY_CURRENT_USER\Software\FractalScreensaver`) y se aplican la próxima vez que arranca, sin recompilar. También se abre con `build\FractalScreensaver.exe /c`.

El archivo `.scr` funciona por sí solo: la biblioteca de C++, GLFW, GLEW y los shaders van dentro del ejecutable. Se puede copiar igual a otra PC con Windows de 64 bits, y no hace falta tener instalado Visual Studio ni el "Visual C++ Redistributable". Lo único que necesita es una tarjeta de video con OpenGL 3.3 y su controlador instalado. Si falta, al arrancar avisa con una ventana de mensaje que dice qué instalar.

### Linux

También compila y corre en Linux (probado en Ubuntu 24.04 con GCC, en X11), pero como programa a pantalla completa: no se integra como protector de pantalla del sistema. Dependencias en Ubuntu/Debian:

```sh
sudo apt install build-essential cmake ninja-build git pkg-config libgl-dev libegl-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libxkbcommon-dev libwayland-dev wayland-protocols
```

Para compilar y ejecutar, parado en `c/`:

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
build/FractalScreensaver
```

Se cierra igual que en Windows: con una tecla, un clic o al mover el mouse. Si no hay OpenGL 3.3, el aviso sale en la consola.

En Linux no hay ventana de configuración: las mismas opciones van en el archivo `~/.config/fractal-screensaver.conf` (o en `$XDG_CONFIG_HOME`), una por línea, con los mismos valores que en la línea de comandos:

```ini
paleta = psicodelica
velocidad = normal
procesador = todos
```

`build/FractalScreensaver /c` lo crea con los valores por defecto y una explicación de cada opción si todavía no existe; si ya existe, dice dónde está. Con `paleta = aleatoria`, la última paleta usada se anota en `~/.local/state/fractal-screensaver-ultima-paleta` para no repetirla.

## Contribuciones

Este es un proyecto personal hecho como hobby, pero el repositorio es público y toda ayuda es bienvenida — no hace falta ser experto en fractales ni en C++ para aportar algo útil. Algunas formas concretas de ayudar:

- **Reportar bugs**: algo que se cuelga, se ve mal, o se comporta distinto a lo esperado. Un issue con los pasos para reproducirlo (y, si es posible, el sistema operativo/GPU) ya es de mucha ayuda.
- **Proponer coordenadas nuevas**: puntos de interés adicionales para `TARGETS` en `src/main.cpp`, siempre que vengan de una fuente pública verificable (ver la sección de abajo) — no coordenadas escritas de memoria o adivinadas.
- **Mejoras de rendimiento o precisión**: el código y sus comentarios documentan bastante del razonamiento detrás de cada decisión; si algo no está claro o creés que hay una forma mejor de resolverlo, abrí un issue para discutirlo antes de un PR grande.
- **Cualquier otra sugerencia**: si algo te resulta confuso, lento, o simplemente se te ocurre una idea mejor, un issue alcanza — no hace falta que vengas con la solución ya resuelta.

Un pull request o un issue en GitHub es el mejor lugar para cualquiera de estas.

## Coordenadas del fractal

Los puntos de interés en `src/main.cpp` (arreglo `TARGETS`) no fueron escritos de memoria: se tomaron de fuentes públicas verificables, para evitar que una coordenada imprecisa desvíe la cámara hacia una zona sin estructura al hacer zoom profundo. Cada objetivo es en realidad una **cadena de waypoints** (`chain`): a medida que el zoom se acerca al límite de precisión verificado de una coordenada, se pasa a la siguiente, ya confirmada por la misma fuente para ese mismo lugar (no calculada ni adivinada). El umbral (`threshold`) del último eslabón de cada objetivo es, además, el límite de zoom seguro. En ese último eslabón se busca una minicopia en la vista: si aparece, la cámara se acerca a ella y la cambia por el conjunto entero; si no aparece antes del límite, o la zona se vuelve aburrida, se pasa al siguiente punto de `TARGETS`.

**Regla:** `minScale`/`threshold` nunca va más profundo que la magnificación que la fuente documenta explícitamente. Si la fuente no da ninguna magnificación, el punto se trata como "panorámico" (`minScale = 0.1`): da variedad de forma general, pero no se le exige zoom profundo porque no hay nada que respalde que la coordenada siga siendo precisa más allá de eso.

> Nota: una primera versión de esta lista incluyó varios puntos "nucleus of..." de la página de Misiurewicz points, confundidos con puntos de Misiurewicz genuinos. Un *nucleus* es el centro exacto del **interior** de un mini-Mandelbrot (el punto menos interesante posible de zoomear), no un punto del borde — por eso esos zooms caían en zonas completamente vacías. Se quitaron de la lista.

- **Seahorse Valley** (`-0.743643887037151, 0.131825904205330`) — la coordenada más citada del conjunto de Mandelbrot, coincide con la secuencia de zoom del artículo de Wikipedia y con innumerables videos de zoom independientes. Un solo eslabón, válido hasta `1e-13`.
  Fuente: [Mandelbrot set — Wikipedia](https://en.wikipedia.org/wiki/Mandelbrot_set)

- **Secuencia hacia un conjunto de Julia incrustado ("EJS")**, dentro de Seahorse Valley — cadena de 12 eslabones, cada uno la coordenada que la fuente documenta como válida a partir de su propia magnificación (de `1e-4` hasta `1.172e-17`). Los últimos 4 eslabones (desde `6.0e-15`) ya superan lo que un `double` normal puede representar (17 dígitos): están escritos en double-double (`src/fractal/doubledouble.hpp`), con el par hi/lo calculado con aritmética decimal exacta (Python, no a mano).
  Fuente: [Seahorse Valley, Mu-Ency at MROB](http://www.mrob.com/pub/muency/seahorsevalley.html) (Robert Munafo)

- **Elephant Valley** (`0.29833, 0.00111`) — la cúspide R2.C(0), documentada hasta magnificación `0.1` exactamente. Panorámico.
  Fuente: [Elephant Valley, Mu-Ency at MROB](http://www.mrob.com/pub/muency/elephantvalley.html) (Robert Munafo)

- **Lightning** (`-1.25066, 0.02012`) — dendritas del borde occidental. Sin magnificación documentada. Panorámico.
  Fuente: [Mandelbrot Set Explorer — miniwebtool.com](https://miniwebtool.com/mandelbrot-set-explorer/)

> Nota 2: también se probó la "punta de la antena occidental" (`-1.790327491999346, 0.0`), un punto de Misiurewicz R2F(1/2B1)S con magnificación documentada (`8.4e-13`) — la coordenada en sí era correcta. Se quitó porque, por el teorema de Tan Lei, la estructura local de un punto de Misiurewicz se parece al conjunto de Julia de ese mismo punto, y los conjuntos de Julia cerca de puntas de antena sobre el eje real suelen ser dendritas delgadas (casi unidimensionales), no espirales 2D — a zoom profundo y sostenido eso se ve como una línea sin nada alrededor, no como estructura explorable.

- **Triple Spiral Valley** (`0.088, 0.654`), **Quad Spiral Valley** (`0.274, 0.482`), **Double Scepter Valley** (`0.100, 0.838`) y **Scepter Valley** (`-1.36, 0.005`) — "cusp" en esta notación es una región externa cerca de un punto de tangencia, no una coordenada exacta del borde; sin magnificación documentada. Panorámicos.
  Fuente: [Valley, Mu-Ency at MROB](http://www.mrob.com/pub/muency/valley.html) (Robert Munafo)

## Licencia

MIT — ver [LICENSE](LICENSE).
