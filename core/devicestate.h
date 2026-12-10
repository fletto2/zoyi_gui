#pragma once

#include <QMetaType>
#include <QString>
#include <QStringList>

// Device state model. The frame pump owns it: a full read at connect,
// then one poll query per frame gap (round-robin), so knob turns on the
// meter show in the app without pausing frames. The UI binds to it through
// FramePump::stateChanged().
struct ChannelState {
    bool disp = false;
    double scal = 0.0; // V/div (probe factor included)
    double offs = 0.0; // V (CHAN:OFFS, +-4 div in 1/20 div steps)
    bool ac = false;   // coupling AC (else DC; the firmware has no GND)
    double prob = 1.0; // probe factor
    int known = 0;     // bit per Field below: answered at least once
};

// Edge trigger. Answers per src/scpi/scope.cpp (upstream 0.16.1 tree).
struct TriggerState {
    int source = 1;      // TRIG:EDGE:SOUR CHAN1|CHAN2
    bool rising = true;  // TRIG:EDGE:SLOP POS|NEG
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
    enum Field { Disp = 0, Scal, Offs, Coup, Prob, FieldCount };
    enum TrigField { TSour = 0, TSlop, TLev, TSwe, TNrej, TMode, TrigFieldCount };
    enum TeleField { YSrat = 0, YMdep, YPerf, YRoll, YFcnt, YFqual, YSwap, YReduce, TeleFieldCount };
    // Poll index layout: channels 0-9 (ch * FieldCount + field), trigger
    // 10-15, telemetry 16-23.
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
    QString gen;        // its GEN=: DAC, SERIAL, or PIN (ZT702S: a logic-level square)
    bool spec = false;  // WAV:SPECtrum? (FFT view bins)
    bool bode = false;  // BODE:STATe? / BODE:DATA?
    bool bodeCtl = false; // BODE:ACT / BODE:CONT (sweep started and set up from here)
    bool peak = false;  // WAV:POIN:MODE PEAK (min/max decimation, 0.18.0)
    bool frame = false; // WAV:FRAMe? (batch 11 item 1)
    bool view = false;  // WAV:VIEW? (min/max preview that releases the lease immediately)
    bool env = false;   // WAV:ENVelope? (whole-record min/max envelope)
    bool meas = false;  // WAV:MEASure? (firmware readouts for decimated windows)
    bool done = false;
    // SYST:CAP? "KEY=value,..." (DATA: kinds separated by ';'); unknown keys are ignored.
    void parseCap(const QString &answer)
    {
        const QString t = answer.trimmed();
        cap = t.contains(QLatin1Char('=')); // a stray line or NAN is not an answer
        if (!cap)
            return;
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
        if (data.contains(QLatin1String("ENV")))
            env = true;
        if (data.contains(QLatin1String("MEAS")))
            meas = true;
    }
};
Q_DECLARE_METATYPE(DeviceCaps)
