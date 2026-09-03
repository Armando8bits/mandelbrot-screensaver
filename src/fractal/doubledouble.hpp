#pragma once

#include <cmath>

// --------------------------------------------------------------
// Aritmética "double-double": representa un número como la suma
// exacta de dos doubles (hi + lo), dando ~30-32 dígitos decimales
// significativos en vez de los ~15-17 de un double normal. Es el
// truco estándar para extender la profundidad de zoom alcanzable
// en el conjunto de Mandelbrot sin pagar el costo de una
// biblioteca de precisión arbitraria completa.
//
// Algoritmos de Dekker/Knuth, usando FMA (fused multiply-add)
// para el término de error del producto.
// --------------------------------------------------------------

struct DoubleDouble
{
    double hi;
    double lo;

    constexpr DoubleDouble() : hi(0.0), lo(0.0) {}
    constexpr DoubleDouble(double h) : hi(h), lo(0.0) {}
    constexpr DoubleDouble(double h, double l) : hi(h), lo(l) {}
};

inline DoubleDouble quickTwoSum(double a, double b)
{
    const double s = a + b;
    const double e = b - (s - a);
    return DoubleDouble(s, e);
}

inline DoubleDouble twoSum(double a, double b)
{
    const double s = a + b;
    const double bb = s - a;
    const double e = (a - (s - bb)) + (b - bb);
    return DoubleDouble(s, e);
}

inline DoubleDouble twoProd(double a, double b)
{
    const double p = a * b;
    const double e = std::fma(a, b, -p);
    return DoubleDouble(p, e);
}

inline DoubleDouble operator+(const DoubleDouble& a, const DoubleDouble& b)
{
    DoubleDouble s = twoSum(a.hi, b.hi);
    s.lo += a.lo + b.lo;
    return quickTwoSum(s.hi, s.lo);
}

inline DoubleDouble operator-(const DoubleDouble& a)
{
    return DoubleDouble(-a.hi, -a.lo);
}

inline DoubleDouble operator-(const DoubleDouble& a, const DoubleDouble& b)
{
    return a + (-b);
}

inline DoubleDouble operator*(const DoubleDouble& a, const DoubleDouble& b)
{
    DoubleDouble p = twoProd(a.hi, b.hi);
    p.lo += a.hi * b.lo + a.lo * b.hi;
    return quickTwoSum(p.hi, p.lo);
}

// Multiplicación por un double simple (por ejemplo, la fracción
// px/width del mapeo de píxel a coordenada): más barata que una
// multiplicación double-double completa.
inline DoubleDouble operator*(const DoubleDouble& a, double b)
{
    DoubleDouble p = twoProd(a.hi, b);
    p.lo += a.lo * b;
    return quickTwoSum(p.hi, p.lo);
}

// División double-double (Dekker): refina el cociente en 3 pasos de
// residuo decreciente, cada uno corrigiendo el error del anterior.
inline DoubleDouble operator/(const DoubleDouble& a, const DoubleDouble& b)
{
    const double q1 = a.hi / b.hi;
    DoubleDouble r = a - b * q1;

    const double q2 = r.hi / b.hi;
    r = r - b * q2;

    const double q3 = r.hi / b.hi;

    DoubleDouble q = quickTwoSum(q1, q2);
    return q + DoubleDouble(q3);
}

inline double toDouble(const DoubleDouble& a)
{
    return a.hi + a.lo;
}

// Overloads "identidad" para que el mismo código de plantilla
// (ver mandelbrot.cpp) compile igual de bien instanciado sobre
// double normal que sobre DoubleDouble, sin ramas ni costo extra
// en el camino rápido.
constexpr double toDouble(double a)
{
    return a;
}

constexpr double approx(double a)
{
    return a;
}

inline double approx(const DoubleDouble& a)
{
    return a.hi;
}
