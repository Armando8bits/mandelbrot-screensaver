# Fractal Screensaver

Protector de pantalla de zoom infinito sobre el conjunto de Mandelbrot, en C++ con OpenGL/GLFW.

## Coordenadas del fractal

Los puntos de interés en `src/main.cpp` (arreglo `TARGETS`) no fueron escritos de memoria: se tomaron de fuentes públicas verificables, para evitar que una coordenada imprecisa desvíe la cámara hacia una zona sin estructura al hacer zoom profundo. Cada objetivo es en realidad una **cadena de waypoints** (`chain`): a medida que el zoom se acerca al límite de precisión verificado de una coordenada, se pasa a la siguiente, ya confirmada por la misma fuente para ese mismo lugar (no calculada ni adivinada). El umbral (`threshold`) del último eslabón de cada objetivo es, además, el límite de zoom seguro: al caer por debajo, se pasa al siguiente punto de `TARGETS`.

**Regla:** `minScale`/`threshold` nunca va más profundo que la magnificación que la fuente documenta explícitamente. Si la fuente no da ninguna magnificación, el punto se trata como "panorámico" (`minScale = 0.1`): da variedad de forma general, pero no se le exige zoom profundo porque no hay nada que respalde que la coordenada siga siendo precisa más allá de eso.

> Nota: una primera versión de esta lista incluyó varios puntos "nucleus of..." de la página de Misiurewicz points, confundidos con puntos de Misiurewicz genuinos. Un *nucleus* es el centro exacto del **interior** de un mini-Mandelbrot (el punto menos interesante posible de zoomear), no un punto del borde — por eso esos zooms caían en zonas completamente vacías. Se quitaron de la lista.

- **Seahorse Valley** (`-0.743643887037151, 0.131825904205330`) — la coordenada más citada del conjunto de Mandelbrot, coincide con la secuencia de zoom del artículo de Wikipedia y con innumerables videos de zoom independientes. Un solo eslabón, válido hasta `1e-13`.
  Fuente: [Mandelbrot set — Wikipedia](https://en.wikipedia.org/wiki/Mandelbrot_set)

- **Secuencia hacia un conjunto de Julia incrustado ("EJS")**, dentro de Seahorse Valley — cadena de 8 eslabones, cada uno la coordenada que la fuente documenta como válida a partir de su propia magnificación (de `1e-4` hasta `9.375e-13`; la fuente sigue afinándola más allá, pero ahí ya se topa con el límite de precisión de un double, no del dato).
  Fuente: [Seahorse Valley, Mu-Ency at MROB](http://www.mrob.com/pub/muency/seahorsevalley.html) (Robert Munafo)

- **Elephant Valley** (`0.29833, 0.00111`) — la cúspide R2.C(0), documentada hasta magnificación `0.1` exactamente. Panorámico.
  Fuente: [Elephant Valley, Mu-Ency at MROB](http://www.mrob.com/pub/muency/elephantvalley.html) (Robert Munafo)

- **Lightning** (`-1.25066, 0.02012`) — dendritas del borde occidental. Sin magnificación documentada. Panorámico.
  Fuente: [Mandelbrot Set Explorer — miniwebtool.com](https://miniwebtool.com/mandelbrot-set-explorer/)

- **Punta de la antena occidental** (`-1.790327491999346, 0.0`) — punto de Misiurewicz R2F(1/2B1)S (sección "tip refinement" de la fuente, no "nucleus"), 16 dígitos con magnificación documentada directamente. Válido hasta `8.4e-13`.
  Fuente: [Misiurewicz Point, Mu-Ency at MROB](http://www.mrob.com/pub/muency/misiurewiczpoint.html) (Robert Munafo)

- **Triple Spiral Valley** (`0.088, 0.654`), **Quad Spiral Valley** (`0.274, 0.482`), **Double Scepter Valley** (`0.100, 0.838`) y **Scepter Valley** (`-1.36, 0.005`) — "cusp" en esta notación es una región externa cerca de un punto de tangencia, no una coordenada exacta del borde; sin magnificación documentada. Panorámicos.
  Fuente: [Valley, Mu-Ency at MROB](http://www.mrob.com/pub/muency/valley.html) (Robert Munafo)
