#pragma once

#include <QColor>
#include <QFont>
#include <QString>

class QComboBox;

// Global look: one QSS theme from a small set of colour tokens. Fonts use
// family stacks with installed-family detection.
namespace theme {

void loadFonts();      // the bundled IBM Plex faces; call once before any font lookup
QFont sansFont();      // IBM Plex Sans -> Segoe UI
QFont monoFont();      // IBM Plex Mono -> Cascadia Mono -> Consolas
QString monoFamily();
QString stylesheet();  // the whole app theme; call once on the QApplication

// Channels as the meter shows them. With its Swap CH1/CH2 on (DISP:SWAP? 1),
// physical input 1 is labeled CH2 in CH2's color and vice versa; SCPI stays physical.
void setChannelsSwapped(bool on);
bool channelsSwapped();
QColor channelColor(int c);  // c: physical input 0/1
QColor errorColor();         // error text and marks (the stylesheet's error red)
QColor warnColor();          // partial / ambiguous / note marks
int channelNumber(int c);    // 1 or 2 as on the meter's screen
QString channelName(int c);  // "CH1" / "CH2"
int physicalChannel(int d);  // display position 0/1 -> physical input

// A combo box item the meter cannot use: greyed out, with the reason as its tooltip (empty: usable again).
void setItemUsable(QComboBox *box, int index, bool usable, const QString &why = QString());

} // namespace theme
