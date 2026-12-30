# Herramientas

Programas y scripts para medir el generador y el renderer, y para comparar versiones del protector. Nada de esto entra en el protector instalado.

## Compilar

Desde un `cmd` parado en `c/`, con el entorno de MSVC cargado (ver el README principal):

```bat
cmake -B build-tools -G Ninja -DCMAKE_BUILD_TYPE=Release -DFRACTAL_BUILD_TESTS=ON -DFRACTAL_BUILD_TOOLS=ON
cmake --build build-tools
ctest --test-dir build-tools --output-on-failure
```

Los ejecutables quedan en `build-tools\tools\` y la prueba en `build-tools\tests\`. Si `build\` ya está configurado, se puede evitar volver a descargar GLFW y GLEW agregando `-DFETCHCONTENT_SOURCE_DIR_GLFW=build/_deps/glfw-src -DFETCHCONTENT_SOURCE_DIR_GLEW=build/_deps/glew-src`. Use rutas absolutas si CMake no las encuentra.

Los programas escriben sus archivos en la carpeta actual o en la que se les indique. Conviene correrlos desde una carpeta de trabajo fuera del repositorio.

## Pruebas

**`stability_tests`** (en `tests/`) llama varias veces al generador con la misma vista, por el camino double (0.01) y por el de perturbación (1e-12). Falla si:

- cambia algún píxel entre llamadas;
- un píxel pasa de interior a exterior o al revés;
- un color deriva.

## Generador (sin ventana)

**`perf`** mide cuánto tarda `generateMandelbrot` en seis vistas fijas de zoom profundo: dos de la cadena EJS y cuatro del acercamiento a la minicopia de período 1312, con su interior conocido. Antes de medir, calcula la órbita de referencia aparte. Por defecto usa 204x115, un hilo y el mejor tiempo de 3. Es la medida que sirvió para la serie de orden 32 y para el interior de la minicopia.

```bat
perf
perf --size 683x384 --threads 16
perf --save antes
perf --save despues
perf --compare antes despues
```

`--save` guarda cada vista como PPM. `--compare` cuenta los píxeles distintos entre dos corridas. Una optimización que no debe cambiar el resultado tiene que dar 0 % en todas las vistas.

Con `FRACTAL_SCALAR=1` en el entorno, el generador usa el camino de a un píxel en lugar del de 4 píxeles con AVX2. Sirve para comparar los dos con el mismo ejecutable (`set FRACTAL_SCALAR=1` en `cmd`). Lo respeta cualquier programa que use el generador, el protector incluido.

**`zoom_render <prefijo> <tope_iteraciones> <exp> [exp ...]`** renderiza la vista EJS a 1366x768 a escala 10^-exp y la guarda en PNG con el tiempo que tardó. Por ejemplo, `zoom_render z 12000 10 13 15` sirve para mirar la calidad a distintas profundidades.

**`reference_image <archivo.ppm> <ancho> <alto> <scale> <iteraciones>`** genera una imagen de referencia de la vista EJS con todos los píxeles calculados. La que se usó hasta ahora es `reference_image gt.ppm 2732 1536 6e-16 12000`.

## Acumulación temporal

**`accum_bench <prefijo> <rs> <zoom_por_cuadro> <cuadros> <scale_final> <giro> <mover_centro> [referencia.ppm]`** usa el `Renderer` real en una ventana oculta. Hace una secuencia de zoom con cuadros reducidos y corridos por Halton, y deja tres imágenes:

- `<prefijo>_acum.ppm`: el resultado con acumulación;
- `<prefijo>_base.ppm`: el último cuadro estirado, sin acumulación;
- `<prefijo>_ideal.ppm`: todos los píxeles calculados.

Con `referencia.ppm`, los cuadros se muestrean de esa imagen. Los colores quedan fijos, así que se mide solo la acumulación. Con esto se midió la trama de σ 0.6 frente a σ 1.0:

```bat
accum_bench g17 0.17 1.045 40 1e-15 30 0
```

**`scripts/accum_sim.py <referencia.ppm> '<JSON>'`** simula en numpy el mismo algoritmo del shader y mide tres cosas: el error contra la referencia, la trama y el detalle. Sirve para probar parámetros sin recompilar. Necesita numpy, Pillow y scipy.

Para medir la trama en capturas o en las salidas de `accum_bench`:

- **`scripts/grid_peak.py <período> <imágenes>`**: altura del pico del espectro en el período 1/rs. Sin trama da alrededor de 1.5 a 2.5.
- **`scripts/grid_period.py <imágenes>`**: los picos más altos del espectro, para encontrar un patrón de período desconocido.
- **`scripts/grid_autocorr.py <imagen>:<rs> ...`**: autocorrelación del detalle fino entre 1 y 15 píxeles.

## Protector en el monitor

**`screen_capture <carpeta> <cantidad> <intervalo_ms> [espera_ms]`** captura el monitor principal con DXGI Desktop Duplication y guarda `c001.bmp`, `c002.bmp`, etc. Ve el protector a pantalla completa, algo que una captura GDI no logra.

**`preview_host <protector.exe> [ancho] [alto] [segundos]`** imita el recuadro de vista previa del selector de protectores: lanza `/p <ventana>`, captura la imagen, comprueba que pasar el mouse no lo cierre, mide la CPU y comprueba que salga al cerrar el recuadro.

**`scripts/run_ab.ps1 -Exe <protector.exe> -Out <carpeta>`** corre el protector con `/s` durante `-Seconds` (150 por defecto) mientras `screen_capture` toma una imagen cada `-IntervalMs`. Al terminar mueve el mouse para cerrarlo. Para comparar dos versiones conviene compilar cada una con diagnóstico:

```bat
cmake -B build-diag -G Ninja -DCMAKE_BUILD_TYPE=Release -DFRACTAL_DIAG=ON
cmake --build build-diag
```

Con `FRACTAL_DIAG`, el protector hace dos cosas más:

- Escribe cada 60 cuadros una línea `DIAG` en `fractal_screensaver_error.log`, en la carpeta `-Out`. La línea incluye profundidad, `rs`, iteraciones, el peor cuadro y otros datos.
- Respeta `-Order` (por defecto `"31"`), que fija los primeros objetivos del recorrido para que las dos versiones pasen por los mismos lugares.

Para la comparación, copie el `.exe` de cada versión a un nombre propio antes de recompilar.
