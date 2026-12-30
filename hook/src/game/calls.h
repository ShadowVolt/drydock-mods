// SPDX-License-Identifier: MIT
// How the game's functions are called. x64: `this` is the first argument, or the second after a hidden place for a returned object.
#pragma once

#include "core/binding.h"
#include "names.h"
#include "osm.h"

#include <QString>

#include <cstring>
#include <type_traits>

namespace ship {

// AuPoint, and AuMatrix4x4, which begins with its 16 numbers, column by column (math/aupoint.h:53, math/aumatrix4x4.h:60-62).
struct Point
{
    double x = 0, y = 0, z = 0;
};
struct Matrix
{
    double m[16];
    double inverse[16];
    bool hasInverse;
};

// Sets a function pointer to the game's function of that name; null when there is none.
template <class F> void take(const Binding& game, F& to, const char* name)
{
    to = reinterpret_cast<F>(game.fn(name));
}

// The entry `slot` of an object's own table of virtual functions.
template <class F> F entryOf(const void* object, int slot)
{
    return reinterpret_cast<F>((*static_cast<void* const* const*>(object))[slot]);
}

template <class T> T readAt(const void* object, int offset)
{
    static_assert(std::is_trivially_copyable<T>::value, "only numbers");
    T v;
    std::memcpy(&v, static_cast<const char*>(object) + offset, sizeof v);
    return v;
}

// UTF-8 with a 0 behind it, cut between two letters.
template <int N> void putText(char (&to)[N], const QString& text)
{
    const QByteArray all = text.toUtf8();
    int n = all.size();
    if (n > N - 1) {
        n = N - 1;
        while (n > 0 && (uchar(all.at(n)) & 0xc0) == 0x80)
            --n;
    }
    std::memset(to, 0, N);
    std::memcpy(to, all.constData(), size_t(n));
}

} // namespace ship
