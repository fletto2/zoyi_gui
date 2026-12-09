#!/bin/bash
# Windows 7 build: the official shared Qt 5.15.2 (MinGW 8.1, 64-bit), which
# still supports Windows 7; Qt 6 needs Windows 10. CI runs it from Git Bash:
#   QT_DIR=<Qt>/5.15.2/mingw81_64 PATH=<Qt>/Tools/mingw810_64/bin:$PATH ./build_win7.sh
# The result is build/win7/zoyi_gui-win7/ (zoyi_gui-win7.exe plus the Qt and
# MinGW DLLs); the whole folder is needed to run it.
set -euo pipefail
cd "$(dirname "$0")"
: "${QT_DIR:?set QT_DIR to the Qt 5.15 mingw81_64 folder}"
# A D:\... path breaks PATH (the colon) in Git Bash.
command -v cygpath >/dev/null && QT_DIR=$(cygpath -u "$QT_DIR")

BUILD=build/win7
OUT=$BUILD/zoyi_gui-win7
INC="-isystem $QT_DIR/include"
for m in QtCore QtGui QtWidgets QtSerialPort QtNetwork; do INC="$INC -isystem $QT_DIR/include/$m"; done
CXXFLAGS="-std=c++17 -O2 -g -Wall -Wextra -DQT_NO_DEBUG -DZOYI_SHARED_QT -DUNICODE -D_UNICODE \
  -DQT_CORE_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB -DQT_SERIALPORT_LIB -DQT_NETWORK_LIB $INC -I."
MOC_HEADERS="core/scpiclient.h core/framepump.h core/mcpserver.h ui/mainwindow.h ui/waveview.h \
  ui/overview.h ui/controldock.h ui/measbar.h ui/dmmpanel.h ui/genpanel.h ui/analysispanel.h ui/calwizard.h ui/menupanel.h \
  ui/decoderpanel.h"

mkdir -p "$BUILD/moc" "$OUT"
objs=()
for h in $MOC_HEADERS; do
    m="$BUILD/moc/moc_$(echo "$h" | tr / _ | sed 's/\.h$//').cpp"
    "$QT_DIR/bin/moc" -I. "$h" -o "$m"
    o="${m%.cpp}.o"
    g++ $CXXFLAGS -c "$m" -o "$o"
    objs+=("$o")
done
for s in main.cpp core/*.cpp ui/*.cpp; do
    o="$BUILD/$(echo "$s" | tr / _ | sed 's/\.cpp$//').o"
    g++ $CXXFLAGS -c "$s" -o "$o"
    objs+=("$o")
done
g++ -mwindows -o "$OUT/zoyi_gui-win7.exe" "${objs[@]}" -L"$QT_DIR/lib" \
    -lQt5SerialPort -lQt5Network -lQt5Widgets -lQt5Gui -lQt5Core -ldbghelp
# The files it needs, copied by hand (windeployqt 5.15 did not find the platform plugin here).
for d in Qt5Core Qt5Gui Qt5Widgets Qt5SerialPort Qt5Network; do cp "$QT_DIR/bin/$d.dll" "$OUT/"; done
mkdir -p "$OUT/platforms" "$OUT/styles"
cp "$QT_DIR/plugins/platforms/qwindows.dll" "$OUT/platforms/"
cp "$QT_DIR/plugins/styles/qwindowsvistastyle.dll" "$OUT/styles/"
gxx=$(dirname "$(command -v g++)")
for d in libgcc_s_seh-1 libstdc++-6 libwinpthread-1; do cp "$gxx/$d.dll" "$OUT/"; done
