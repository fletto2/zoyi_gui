#pragma once

#include <QList>
#include <QMap>
#include <QPair>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <cmath>

// Codes per vertical division (measured on the meter, 0.2-5 V/div at 10x).
constexpr double kCodesPerDiv = 80.0 / 3.0;

// Device state model. The frame pump owns it: a full read at connect,
// then one poll query per frame gap (round-robin), so knob turns on the
// meter show in the app without pausing frames. The UI binds to it through
// FramePump::stateChanged().
struct ChannelState {
    bool disp = false;
    double scal = 0.0; // V/div (probe factor included)
    double offs = 0.0; // V (CHAN:OFFS, +-4 div in 1/20 div steps)
    bool ac = false;   // coupling AC (else DC, or GND below)
    bool gnd = false;  // coupling GND (DeviceCaps::gnd)
    double prob = 1.0; // probe factor
    bool bwl = false;  // 20 MHz bandwidth limit (DeviceCaps::bwl)
    int known = 0;     // bit per Field below: answered at least once
};

// Edge trigger. Answers per src/scpi/scope.cpp (upstream 0.16.1 tree).
struct TriggerState {
    int source = 1;      // TRIG:EDGE:SOUR CHAN1|CHAN2
    bool rising = true;  // TRIG:EDGE:SLOP POS|NEG
    bool both = false;   // TRIG:EDGE:SLOP RFAL (DeviceCaps::bothSlopes)
    double level = 0.0;  // TRIG:EDGE:LEV, V (NAN when the channel is uncalibrated)
    int sweep = 0;       // TRIG:SWE: 0 AUTO, 1 NORM, 2 SING
    bool nrej = false;   // TRIG:EDGE:NREJ 0|1
    int mode = 0;        // TRIG:MODE: 0 EDGE, 1 PULS, 2 RUNT, 3 SLOP, 4 VID
    int known = 0;       // bit per TrigField
};

// Read-only telemetry for the status bar.
struct Telemetry {
    double srat = 0.0;   // ACQ:SRAT?, Hz
    int mdep = 0;        // ACQ:MDEP?, points
    double coreHz = 0.0; // SYST:PERF? field 2; USB data needs 200 MHz
    bool roll = true;    // ACQ:ROLL?: roll allowed at >= 200 ms/div in Auto
    // Hardware counter on the trigger channel. MEAS:FCNT? Hz and
    // MEAS:FCNT:QUAL? "CLEAN|FILTERED|UNVERIFIED|UNCERTAIN|CHANGING,<filter>".
    double fcnt = 0.0;
    int fqual = -1;      // index into the names above, -1 unknown
    bool swap = false;   // DISP:SWAP?: the meter shows input 1 as CH2 (firmware with DATA SWAP)
    int reduce = 0;      // DISP:CONT? REDUCTION: Samples 0 Peak, 1 HD mean, 2 Auto (firmware with DATA CONT)
    int known = 0;       // bit per TeleField
};

struct DeviceState {
    enum Field { Disp = 0, Scal, Offs, Coup, Prob, Bwl, FieldCount };
    enum TrigField { TSour = 0, TSlop, TLev, TSwe, TNrej, TMode, TrigFieldCount };
    enum TeleField { YSrat = 0, YMdep, YPerf, YRoll, YFcnt, YFqual, YSwap, YReduce, TeleFieldCount };
    // Poll index layout: channels 0-11 (ch * FieldCount + field), trigger
    // 12-17, telemetry 18-25.
    static constexpr int kTrigBase = 2 * FieldCount;
    static constexpr int kTeleBase = kTrigBase + TrigFieldCount;
    static constexpr int kPollCount = kTeleBase + TeleFieldCount;
    ChannelState ch[2];
    TriggerState trig;
    Telemetry tele;
};
Q_DECLARE_METATYPE(DeviceState)

// Capability probe at connect. A missing query answers NAN (and -113).
struct DeviceCaps {
    bool poin = false;  // WAV:POIN (screen-window decimation)
    bool stall = false; // SYST:STALl? (fletto2 diagnostics)
    bool boot = false;  // SYST:BOOT?
    bool cap = false;   // SYST:CAPabilities? (firmware that lists its data kinds)
    QString model, fw;  // its MODEL= and FW=
    QStringList data;   // its DATA= kinds (WAVE, SPEC, BODE, ...)
    QStringList cal;    // its CAL= procedures SYST:CAL starts (ZERO, GAIN, INT)
    int channels = 2;   // its CHAN= scope inputs (1 on the ZT702S)
    QString gen;        // its GEN=: DAC, SERIAL, PIN (a square at a fixed level) or AWG (levels in volts)
    bool spec = false;  // WAV:SPECtrum? (FFT view bins)
    bool bode = false;  // BODE:STATe? / BODE:DATA?
    bool bodeCtl = false; // BODE:ACT / BODE:CONT (sweep started and set up from here)
    bool peak = false;  // WAV:POIN:MODE PEAK (min/max decimation, 0.18.0)
    bool frame = false; // WAV:FRAMe? (batch 11 item 1)
    bool view = false;  // WAV:VIEW? (min/max preview that releases the lease immediately)
    bool env = false;   // WAV:ENVelope? (whole-record min/max envelope)
    bool meas = false;  // WAV:MEASure? (firmware readouts for decimated windows)
    // What another scope can do or does differently. The defaults are OpenOSC's, for a SYST:CAP?
    // without the key.
    double codesPerDiv = kCodesPerDiv; // CODES=
    double offsSteps = 20.0; // CHAN:OFFS steps per division: one code with CODES= (1/25 on a Hantek)
    double scalMin = 10e-9, scalMax = 20.0; // TIMEBASE=, s/div
    QList<double> vdivs;    // VDIV= at a 1X probe; empty: the meter's own steps
    QList<double> probes;   // PROBE=; empty: every preset
    bool gnd = false;       // COUP= has GND
    bool bwl = false;       // BWL=
    bool bothSlopes = false; // SLOPE= has RFAL
    double rollFrom = 0.2;  // ROLL=, s/div
    bool rollMode = false;  // ROLL=MODE: on by ACQ:ROLL alone, in any sweep; else only in Auto
    bool remote = false;    // REM=1: SYST:REM gives more frames a second
    bool trigFixed = false; // TRIGREC=FIXED: the preamble tells where the trigger is, not TRIG:POS
    bool seqFirst = false;  // DATA=FRAM: WAV:SEQ? answers at once, also when there is no new frame
    bool keepsLink = false; // DATA=FRAM: one session for every mode, without SYST:PAR
    bool counter = true;    // MEAS:FCNT? and SYST:PERF?; not with DATA=FRAM
    // OpenOSC Panel's keys of the generator: lowest..highest:step, the frequencies by waveform.
    double genLevMin = 0.0, genLevMax = 0.0, genLevStep = 0.0; // GENLEV=, V peak-to-peak of SOUR:VOLT
    double genOffMin = 0.0, genOffMax = 0.0;                   // GENOFF=, V
    QMap<QString, QPair<double, double>> genFreq;              // GENF=SIN:1..2.5e7;..., Hz
    bool done = false;
    // The 1-2-5 steps from scalMin to scalMax.
    QList<double> timebases() const
    {
        QList<double> out;
        for (int e = -9; e <= 3; ++e)
            for (const double m : {1.0, 2.0, 5.0}) {
                const double v = m * std::pow(10.0, e);
                if (v > scalMin * 0.99 && v < scalMax * 1.01)
                    out << v;
            }
        return out;
    }
    // SYST:CAP? "KEY=value,..." (DATA: kinds separated by ';'); unknown keys are ignored.
    void parseCap(const QString &answer)
    {
        const QString t = answer.trimmed();
        cap = t.contains(QLatin1Char('=')); // a stray line or NAN is not an answer
        if (!cap)
            return;
        // "lo..hi" or "lo..hi:step"
        const auto range = [](const QString &v, double &lo, double &hi, double *step) {
            bool okLo = false, okHi = false;
            const double l = v.section(QLatin1String(".."), 0, 0).toDouble(&okLo);
            const QString rest = v.section(QLatin1String(".."), 1);
            const double h = rest.section(QLatin1Char(':'), 0, 0).toDouble(&okHi);
            if (!okLo || !okHi || h <= l)
                return false;
            lo = l;
            hi = h;
            if (step)
                *step = rest.section(QLatin1Char(':'), 1).toDouble();
            return true;
        };
        const auto numbers = [](const QString &list) {
            QList<double> out;
            for (const QString &v : list.split(QLatin1Char(';')))
                if (v.toDouble() > 0.0)
                    out << v.toDouble();
            return out;
        };
        for (const QString &field : t.split(QLatin1Char(','))) {
            const int eq = field.indexOf(QLatin1Char('='));
            const QString key = field.left(eq), value = field.mid(eq + 1);
            if (key == QLatin1String("MODEL"))
                model = value;
            else if (key == QLatin1String("FW"))
                fw = value;
            else if (key == QLatin1String("DATA"))
                data = value.split(QLatin1Char(';'), Qt::SkipEmptyParts);
            else if (key == QLatin1String("CAL"))
                cal = value.split(QLatin1Char(';'), Qt::SkipEmptyParts);
            else if (key == QLatin1String("CHAN"))
                channels = value == QLatin1String("1") ? 1 : 2;
            else if (key == QLatin1String("GEN"))
                gen = value;
            else if (key == QLatin1String("CODES") && value.toDouble() > 0.0) {
                codesPerDiv = value.toDouble();
                offsSteps = qRound(codesPerDiv);
            } else if (key == QLatin1String("TIMEBASE")) {
                const double lo = value.section(QLatin1String(".."), 0, 0).toDouble();
                const double hi = value.section(QLatin1String(".."), 1).toDouble();
                if (lo > 0.0 && hi > lo) {
                    scalMin = lo;
                    scalMax = hi;
                }
            } else if (key == QLatin1String("VDIV"))
                vdivs = numbers(value);
            else if (key == QLatin1String("PROBE"))
                probes = numbers(value);
            else if (key == QLatin1String("COUP"))
                gnd = value.contains(QLatin1String("GND"));
            else if (key == QLatin1String("BWL"))
                bwl = true;
            else if (key == QLatin1String("SLOPE"))
                bothSlopes = value.contains(QLatin1String("RFAL"));
            else if (key == QLatin1String("ROLL")) {
                rollMode = value.startsWith(QLatin1String("MODE"));
                const QList<double> from = numbers(value);
                if (!from.isEmpty())
                    rollFrom = from.first();
            } else if (key == QLatin1String("REM"))
                remote = value == QLatin1String("1");
            else if (key == QLatin1String("TRIGREC"))
                trigFixed = value == QLatin1String("FIXED");
            else if (key == QLatin1String("GENLEV"))
                range(value, genLevMin, genLevMax, &genLevStep);
            else if (key == QLatin1String("GENOFF"))
                range(value, genOffMin, genOffMax, nullptr);
            else if (key == QLatin1String("GENF"))
                for (const QString &item : value.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
                    double lo = 0.0, hi = 0.0;
                    if (range(item.section(QLatin1Char(':'), 1), lo, hi, nullptr))
                        genFreq.insert(item.section(QLatin1Char(':'), 0, 0), {lo, hi});
                }
        }
        spec = data.contains(QLatin1String("SPEC"));
        bode = data.contains(QLatin1String("BODE"));
        bodeCtl = data.contains(QLatin1String("BODECTL"));
        view = data.contains(QLatin1String("VIEW"));
        if (data.contains(QLatin1String("WAVE"))) {
            frame = true;
            poin = true;
            peak = true;
        }
        seqFirst = keepsLink = data.contains(QLatin1String("FRAM"));
        // hantek2xx2-fw answers OpenOSC Panel's ROLL=<s/div> without MODE since its
        // commit 5e9e86a; its roll is still on by ACQ:ROLL alone.
        if (seqFirst)
            rollMode = true;
        counter = !seqFirst;
        if (data.contains(QLatin1String("ENV")))
            env = true;
        if (data.contains(QLatin1String("MEAS")))
            meas = true;
    }
};
Q_DECLARE_METATYPE(DeviceCaps)
