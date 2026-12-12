#ifndef PCH_H
#define PCH_H

#ifdef _MSC_VER
#pragma execution_character_set("utf-8")
#endif

//#define LOGNETWORK

#include <ft2build.h>

#ifdef __cplusplus

#include <QtCore>
#include <QtNetwork>
#include <QtGui>
#include <QtWidgets>

#include "src/core/qt6compat.h"

#if !defined(Q_OS_WINRT) && !defined(QSGS_NO_QTQUICK1) // QSGS_NO_QTQUICK1: QtQuick 1 (QDeclarative) does not exist in Qt 6, see PHASE1-REPORT
#include <QtDeclarative>
#endif

//#include <fmod.hpp>

#endif

#endif // PCH_H

