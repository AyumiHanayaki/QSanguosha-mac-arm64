#ifndef _QT6COMPAT_H
#define _QT6COMPAT_H

// Qt 5 functions that were removed in Qt 6 and whose exact behaviour the game
// depends on (random sequences per thread, ordering of equal elements when
// sorting). Re-implemented here with Qt 5 semantics instead of rewriting the
// ~100 call sites, so game logic stays bit-for-bit what it was.
//
// qSort below is reproduced from Qt 5.15 qalgorithms.h
// (Copyright (C) 2016 The Qt Company Ltd., LGPLv3 / GPLv2 / GPLv3).

#include <QtGlobal>
#include <QList>
#include <QSet>
#include <algorithm>
#include <stdlib.h>

// --- qsrand / qrand -------------------------------------------------------
// Qt 5 on Unix (Linux and macOS): a per-thread seed (default 1 when qsrand
// was never called in that thread) fed to rand_r().
namespace QSanguoshaQt6Compat {
inline unsigned int &qrandSeed()
{
    thread_local unsigned int seed = 1;
    return seed;
}
}

inline void qsrand(uint seed)
{
    QSanguoshaQt6Compat::qrandSeed() = seed;
}

inline int qrand()
{
    return rand_r(&QSanguoshaQt6Compat::qrandSeed());
}

// --- qSort (iterator + lessThan form, the only one used) -----------------
namespace QSanguoshaQt6Compat {
template <typename RandomAccessIterator, typename LessThan>
void qSortHelper(RandomAccessIterator start, RandomAccessIterator end, LessThan lessThan)
{
top:
    int span = int(end - start);
    if (span < 2)
        return;

    --end;
    RandomAccessIterator low = start, high = end - 1;
    RandomAccessIterator pivot = start + span / 2;

    if (lessThan(*end, *start))
        qSwap(*end, *start);
    if (span == 2)
        return;

    if (lessThan(*pivot, *start))
        qSwap(*pivot, *start);
    if (lessThan(*end, *pivot))
        qSwap(*end, *pivot);
    if (span == 3)
        return;

    qSwap(*pivot, *end);

    while (low < high) {
        while (low < high && lessThan(*low, *end))
            ++low;

        while (high > low && lessThan(*end, *high))
            --high;

        if (low < high) {
            qSwap(*low, *high);
            ++low;
            --high;
        } else {
            break;
        }
    }

    if (lessThan(*low, *end))
        ++low;

    qSwap(*end, *low);
    qSortHelper(start, low, lessThan);

    start = low + 1;
    ++end;
    goto top;
}
}

template <typename RandomAccessIterator, typename LessThan>
inline void qSort(RandomAccessIterator start, RandomAccessIterator end, LessThan lessThan)
{
    if (start != end)
        QSanguoshaQt6Compat::qSortHelper(start, end, lessThan);
}

// --- QList::toSet() (removed in Qt 6) ------------------------------------
template <typename T>
inline QSet<T> qListToSet(const QList<T> &list)
{
    return QSet<T>(list.begin(), list.end());
}

// --- qStableSort ----------------------------------------------------------
// A stable sort has exactly one possible result, so std::stable_sort is
// equivalent to Qt 5's implementation.
template <typename RandomAccessIterator, typename LessThan>
inline void qStableSort(RandomAccessIterator start, RandomAccessIterator end, LessThan lessThan)
{
    std::stable_sort(start, end, lessThan);
}

#endif
