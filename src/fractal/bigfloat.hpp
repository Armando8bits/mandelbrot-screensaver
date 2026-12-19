#pragma once

#include <array>
#include <cmath>
#include <cstdint>

#include "doubledouble.hpp"

// --------------------------------------------------------------
// Punto flotante de precisión arbitraria (fija, pero generosa) para
// la órbita de referencia de la teoría de perturbación (ver
// mandelbrot.cpp). No hace falta para el cálculo por píxel — ahí
// los deltas siguen siendo double/DoubleDouble normales, chicos sin
// importar la profundidad del zoom — solo para ubicar con
// exactitud el punto central de la cámara, que si necesita tantos
// dígitos como octavas de zoom se hayan acumulado.
//
// Representación: signo + mantisa normalizada de LIMB_COUNT*32 bits
// (entero sin signo interpretado como fracción en [0.5, 1)) +
// exponente en base 2. valor = signo * (mantisa / 2^TOTAL_BITS) *
// 2^exponente. Con LIMB_COUNT = 48 son ~1536 bits (~462 dígitos
// decimales) de precisión — muy por encima de cualquier zoom que
// esta aplicación vaya a alcanzar en una sesión real.
//
// Implementa suma, resta, multiplicación, división (recíproco por
// Newton, ver reciprocal()) y conversión a/desde double y
// DoubleDouble: lo necesario para iterar z = z² + c y para refinar
// núcleos de minicopias por Newton. No hay parseo de texto.
// --------------------------------------------------------------

class BigFloat
{
public:
    static constexpr int LIMB_COUNT = 48;
    static constexpr int TOTAL_BITS = LIMB_COUNT * 32;

    constexpr BigFloat() : negative_(false), mantissa_{}, exponent_(0) {}

    static BigFloat fromDouble(double value)
    {
        BigFloat result;

        if (value == 0.0)
        {
            return result;
        }

        result.negative_ = (value < 0.0);

        int exp = 0;
        const double m = std::frexp(std::fabs(value), &exp);

        // m está en [0.5, 1); m * 2^53 es un entero exacto de 53
        // bits (un double no tiene más precisión que esa, así que
        // esto captura el valor completo sin redondeo adicional).
        const uint64_t bits53 = static_cast<uint64_t>(std::ldexp(m, 53));

        // Los 53 bits van al principio de la mantisa (limbs más
        // significativos primero); el resto queda en cero.
        result.mantissa_[0] = static_cast<uint32_t>(bits53 >> 21);
        result.mantissa_[1] = static_cast<uint32_t>((bits53 << 11) & 0xFFFFFFFFu);
        result.exponent_ = exp;

        return result;
    }

    static BigFloat fromDoubleDouble(const DoubleDouble& value)
    {
        return fromDouble(value.hi) + fromDouble(value.lo);
    }

    double toDouble() const
    {
        if (isZero())
        {
            return 0.0;
        }

        const uint64_t top64 =
            (static_cast<uint64_t>(mantissa_[0]) << 32) | mantissa_[1];

        const double m = static_cast<double>(top64) * std::ldexp(1.0, -64);
        const double value = std::ldexp(m, static_cast<int>(exponent_));

        return negative_ ? -value : value;
    }

    // hi captura los primeros ~53 bits (como toDouble()); lo
    // captura el residuo con otros ~53 bits más, dando en conjunto
    // ~106 bits — de sobra para los usos de la órbita de
    // referencia (ver mandelbrot.cpp), que no necesita más
    // precisión que esa por valor de la órbita.
    DoubleDouble toDoubleDouble() const
    {
        const double hi = toDouble();
        const BigFloat residual = *this - BigFloat::fromDouble(hi);
        const double lo = residual.toDouble();

        return DoubleDouble(hi, lo);
    }

    bool isZero() const
    {
        for (uint32_t limb : mantissa_)
        {
            if (limb != 0)
            {
                return false;
            }
        }

        return true;
    }

    BigFloat operator-() const
    {
        BigFloat result = *this;

        if (!result.isZero())
        {
            result.negative_ = !result.negative_;
        }

        return result;
    }

    BigFloat operator+(const BigFloat& other) const
    {
        if (isZero())
        {
            return other;
        }

        if (other.isZero())
        {
            return *this;
        }

        const BigFloat* larger = this;
        const BigFloat* smaller = &other;

        if (exponent_ < other.exponent_)
        {
            larger = &other;
            smaller = this;
        }

        const int64_t expDiff = larger->exponent_ - smaller->exponent_;

        std::array<uint32_t, LIMB_COUNT> smallerShifted = smaller->mantissa_;

        if (expDiff >= TOTAL_BITS)
        {
            smallerShifted.fill(0);
        }
        else if (expDiff > 0)
        {
            shiftRight(smallerShifted, static_cast<int>(expDiff));
        }

        BigFloat result;
        result.exponent_ = larger->exponent_;

        if (larger->negative_ == smaller->negative_)
        {
            result.negative_ = larger->negative_;

            bool carryOut = false;
            result.mantissa_ = addMagnitude(larger->mantissa_, smallerShifted, carryOut);

            if (carryOut)
            {
                // El resultado tiene TOTAL_BITS + 1 bits: se
                // desplaza 1 a la derecha (perdiendo el bit menos
                // significativo, redondeo aceptable dado el margen
                // enorme de precisión) y se reinserta el bit de
                // acarreo como el nuevo bit más significativo.
                shiftRight(result.mantissa_, 1);
                result.mantissa_[0] |= 0x80000000u;
                result.exponent_ += 1;
            }
        }
        else
        {
            const int cmp = compareMagnitude(larger->mantissa_, smallerShifted);

            if (cmp == 0)
            {
                return BigFloat();
            }
            else if (cmp > 0)
            {
                result.negative_ = larger->negative_;
                result.mantissa_ = subMagnitude(larger->mantissa_, smallerShifted);
            }
            else
            {
                result.negative_ = smaller->negative_;
                result.mantissa_ = subMagnitude(smallerShifted, larger->mantissa_);
            }
        }

        result.normalize();
        return result;
    }

    BigFloat operator-(const BigFloat& other) const
    {
        return *this + (-other);
    }

    BigFloat operator*(const BigFloat& other) const
    {
        if (isZero() || other.isZero())
        {
            return BigFloat();
        }

        BigFloat result;
        result.negative_ = (negative_ != other.negative_);

        std::array<uint32_t, 2 * LIMB_COUNT> fullProduct{};
        multiplyMagnitudes(mantissa_, other.mantissa_, fullProduct);

        // Ambos operandos estaban normalizados en [0.5, 1), así que
        // el producto de mantisas está en [0.25, 1): tomamos los
        // LIMB_COUNT limbs más significativos del producto
        // completo (truncando el resto — el error relativo
        // introducido es del orden de 2^-(TOTAL_BITS), invisible
        // dado el margen de precisión) y renormalizamos.
        for (int i = 0; i < LIMB_COUNT; ++i)
        {
            result.mantissa_[i] = fullProduct[i];
        }

        result.exponent_ = exponent_ + other.exponent_;
        result.normalize();

        return result;
    }

    // Recíproco por Newton: x ← x·(2 − b·x). Cada paso duplica los
    // bits correctos; arrancando de un double (~53 bits), 6 pasos
    // cubren los ~1536 bits de la mantisa. Solo usa suma, resta y
    // multiplicación, así que no hace falta una división de mantisas.
    //
    // La semilla sale solo de la mantisa (en [0.5, 1)) y el exponente
    // se resta aparte. Sacarla de toDouble() fallaba fuera del rango
    // de double (|valor| < ~1e-308 o > ~1e308): la semilla quedaba en
    // 0 o en infinito y el recíproco valía 0. Eso pasa, por ejemplo,
    // con |dz/dc|² de un núcleo de tamaño < 1e-154 (ver findNucleusBF
    // en mandelbrot.cpp).
    BigFloat reciprocal() const
    {
        if (isZero())
        {
            return BigFloat();
        }

        const uint64_t top64 =
            (static_cast<uint64_t>(mantissa_[0]) << 32) | mantissa_[1];
        const double mantissa = static_cast<double>(top64) * std::ldexp(1.0, -64);

        BigFloat x = fromDouble(1.0 / mantissa);
        x.exponent_ -= exponent_;
        x.negative_ = negative_;

        const BigFloat two = fromDouble(2.0);

        for (int step = 0; step < 6; ++step)
        {
            x = x * (two - *this * x);
        }

        return x;
    }

    BigFloat operator/(const BigFloat& other) const
    {
        return *this * other.reciprocal();
    }

    bool operator==(const BigFloat& other) const
    {
        return negative_ == other.negative_ &&
               exponent_ == other.exponent_ &&
               mantissa_ == other.mantissa_;
    }

    bool operator!=(const BigFloat& other) const
    {
        return !(*this == other);
    }

private:
    bool negative_;
    std::array<uint32_t, LIMB_COUNT> mantissa_;
    int64_t exponent_;

    static int countLeadingZeroBits(const std::array<uint32_t, LIMB_COUNT>& m)
    {
        for (int i = 0; i < LIMB_COUNT; ++i)
        {
            if (m[i] != 0)
            {
                uint32_t v = m[i];
                int bit = 0;

                while ((v & 0x80000000u) == 0)
                {
                    v <<= 1;
                    ++bit;
                }

                return i * 32 + bit;
            }
        }

        return TOTAL_BITS;
    }

    static void shiftLeft(std::array<uint32_t, LIMB_COUNT>& m, int bits)
    {
        if (bits <= 0)
        {
            return;
        }

        if (bits >= TOTAL_BITS)
        {
            m.fill(0);
            return;
        }

        const std::array<uint32_t, LIMB_COUNT> src = m;
        const int limbShift = bits / 32;
        const int bitShift = bits % 32;

        for (int i = 0; i < LIMB_COUNT; ++i)
        {
            const int srcIdx = i + limbShift;
            uint32_t value = 0;

            if (srcIdx < LIMB_COUNT)
            {
                value = src[srcIdx] << bitShift;

                if (bitShift != 0 && srcIdx + 1 < LIMB_COUNT)
                {
                    value |= src[srcIdx + 1] >> (32 - bitShift);
                }
            }

            m[i] = value;
        }
    }

    static void shiftRight(std::array<uint32_t, LIMB_COUNT>& m, int bits)
    {
        if (bits <= 0)
        {
            return;
        }

        if (bits >= TOTAL_BITS)
        {
            m.fill(0);
            return;
        }

        const std::array<uint32_t, LIMB_COUNT> src = m;
        const int limbShift = bits / 32;
        const int bitShift = bits % 32;

        for (int i = LIMB_COUNT - 1; i >= 0; --i)
        {
            const int srcIdx = i - limbShift;
            uint32_t value = 0;

            if (srcIdx >= 0)
            {
                value = src[srcIdx] >> bitShift;

                if (bitShift != 0 && srcIdx - 1 >= 0)
                {
                    value |= src[srcIdx - 1] << (32 - bitShift);
                }
            }

            m[i] = value;
        }
    }

    void normalize()
    {
        if (isZero())
        {
            exponent_ = 0;
            negative_ = false;
            return;
        }

        const int lz = countLeadingZeroBits(mantissa_);

        if (lz > 0)
        {
            shiftLeft(mantissa_, lz);
            exponent_ -= lz;
        }
    }

    static int compareMagnitude(
        const std::array<uint32_t, LIMB_COUNT>& a,
        const std::array<uint32_t, LIMB_COUNT>& b
    )
    {
        for (int i = 0; i < LIMB_COUNT; ++i)
        {
            if (a[i] != b[i])
            {
                return (a[i] < b[i]) ? -1 : 1;
            }
        }

        return 0;
    }

    static std::array<uint32_t, LIMB_COUNT> addMagnitude(
        const std::array<uint32_t, LIMB_COUNT>& a,
        const std::array<uint32_t, LIMB_COUNT>& b,
        bool& carryOut
    )
    {
        std::array<uint32_t, LIMB_COUNT> result{};
        uint64_t carry = 0;

        for (int i = LIMB_COUNT - 1; i >= 0; --i)
        {
            const uint64_t sum = static_cast<uint64_t>(a[i]) + b[i] + carry;
            result[i] = static_cast<uint32_t>(sum);
            carry = sum >> 32;
        }

        carryOut = (carry != 0);
        return result;
    }

    // Requiere a >= b (magnitud).
    static std::array<uint32_t, LIMB_COUNT> subMagnitude(
        const std::array<uint32_t, LIMB_COUNT>& a,
        const std::array<uint32_t, LIMB_COUNT>& b
    )
    {
        std::array<uint32_t, LIMB_COUNT> result{};
        int64_t borrow = 0;

        for (int i = LIMB_COUNT - 1; i >= 0; --i)
        {
            int64_t diff = static_cast<int64_t>(a[i]) - b[i] - borrow;

            if (diff < 0)
            {
                diff += (int64_t{1} << 32);
                borrow = 1;
            }
            else
            {
                borrow = 0;
            }

            result[i] = static_cast<uint32_t>(diff);
        }

        return result;
    }

    // Multiplicación escolar clásica O(n²): de sobra para
    // LIMB_COUNT = 48, dado que esto solo corre una vez por
    // iteración de la órbita de referencia (no por píxel).
    static void multiplyMagnitudes(
        const std::array<uint32_t, LIMB_COUNT>& a,
        const std::array<uint32_t, LIMB_COUNT>& b,
        std::array<uint32_t, 2 * LIMB_COUNT>& result
    )
    {
        // Copias en orden little-endian (índice 0 = menos
        // significativo) para que la propagación de acarreos sea
        // directa; se reordena a big-endian al final.
        std::array<uint32_t, LIMB_COUNT> aLE{};
        std::array<uint32_t, LIMB_COUNT> bLE{};

        for (int i = 0; i < LIMB_COUNT; ++i)
        {
            aLE[i] = a[LIMB_COUNT - 1 - i];
            bLE[i] = b[LIMB_COUNT - 1 - i];
        }

        std::array<uint32_t, 2 * LIMB_COUNT> productLE{};

        for (int i = 0; i < LIMB_COUNT; ++i)
        {
            if (aLE[i] == 0)
            {
                continue;
            }

            uint64_t carry = 0;

            for (int j = 0; j < LIMB_COUNT; ++j)
            {
                const uint64_t sum =
                    static_cast<uint64_t>(aLE[i]) * static_cast<uint64_t>(bLE[j])
                    + productLE[i + j] + carry;

                productLE[i + j] = static_cast<uint32_t>(sum);
                carry = sum >> 32;
            }

            int k = i + LIMB_COUNT;

            while (carry != 0)
            {
                const uint64_t sum = static_cast<uint64_t>(productLE[k]) + carry;
                productLE[k] = static_cast<uint32_t>(sum);
                carry = sum >> 32;
                ++k;
            }
        }

        for (int i = 0; i < 2 * LIMB_COUNT; ++i)
        {
            result[i] = productLE[2 * LIMB_COUNT - 1 - i];
        }
    }
};
