#pragma once

#include "core/devicestate.h"

#include <QFrame>

class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QSpinBox;

// Generator page. Shown when the meter is in GEN mode
// (SYST:MODE GEN). Reads every SOUR:* setting and OUTP? on entry and after
// each set (tags 40-49 through MainWindow -> FramePump::request). A shape
// change with the output on goes OUTP 0, SOUR:FUNC, OUTP 1, since the
// firmware refuses SOUR:FUNC while the output runs (-221).
class GenPanel : public QFrame {
    Q_OBJECT
public:
    explicit GenPanel(QWidget *parent = nullptr);

    static constexpr int kTagFirst = 40;
    static constexpr int kTagLast = 59;

    void setActive(bool on);
    // SYST:CAP? GEN=: PIN is a square at a fixed level, without the DAC level rows.
    // AWG: volts, ramp symmetry and the trapezoid in place of the DAC rows. GENLEV=, GENOFF= and
    // GENF= (OpenOSC Panel's) set the ranges: with GENLEV the amplitude is peak-to-peak.
    void setGenerator(const DeviceCaps &caps);
    void onReply(int tag, const QString &text);

signals:
    void wantRequest(int tag, const QString &cmd, bool raw);
    void wantSet(const QString &cmd);

private:
    enum Tag { TFunc = 40, TFreq, TDuty, TProf, TLow, THigh, TDrive, TPath, TOut, TStart,
               TAmpl, TOffs, TSymm, TRise, TTop, TFall };
    void readAll();
    void updateFreqRange();
    void set(const QString &cmd);

    bool m_active = false;
    bool m_outOn = false;
    bool m_pin = false;
    bool m_awg = false;
    double m_pinMax = 10e6; // GEN=PIN: 5 MHz on the ZT702S
    QMap<QString, QPair<double, double>> m_genFreq; // GENF=: Hz by SOUR:FUNC
    struct AwgRow {
        int tag;
        const char *cmd;
        QDoubleSpinBox *box;
    };
    QList<AwgRow> m_awgRows;
    QFormLayout *m_form = nullptr;
    QComboBox *m_shape = nullptr;
    QDoubleSpinBox *m_freq = nullptr;
    QDoubleSpinBox *m_duty = nullptr;
    QComboBox *m_prof = nullptr;
    QSpinBox *m_low = nullptr;
    QSpinBox *m_high = nullptr;
    QHBoxLayout *m_codes = nullptr;
    QComboBox *m_drive = nullptr;
    QLabel *m_path = nullptr;
    QLabel *m_pinLevel = nullptr;
    QComboBox *m_startup = nullptr;
    QPushButton *m_out = nullptr;
};
