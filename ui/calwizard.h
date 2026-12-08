#pragma once

#include <QDialog>
#include <QElapsedTimer>
#include <QVector>
#include <functional>

#include "core/devicestate.h"
#include "core/framepump.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QListWidget;
class QProgressBar;
class QPushButton;
class QRadioButton;
class QStackedWidget;
class QTableWidget;
class QTimer;

// Scope calibration guide. The meter runs the procedures from its own menu
// (Settings > Device > Scope calibration); OpenOSC has no SCPI to start them.
// The app checks the result before and after each one with its own captures:
// zero error per range and position, gain against a known DC reference,
// CH1/CH2 amplitude match on the calibration output, and the CH1 interleave
// offset (ZT703S). The scope settings are restored when it closes.
class CalWizard : public QDialog {
    Q_OBJECT
public:
    explicit CalWizard(QWidget *parent = nullptr);

    static constexpr int kTagFirst = 200; // DISP:DATA? screen, ACQ:INT? state
    static constexpr int kTagLast = 209;

    void setLink(bool scope, const QString &model); // connected in scope mode (model "ZT703S")
    void setCalCaps(const QStringList &cal);        // SYST:CAP? CAL=: procedures the app can start
    void onFrame(const WaveFrame &f);
    void onState(const DeviceState &s);
    void onReply(int tag, const QString &text, const QByteArray &raw);
    bool restoring() const; // the user's settings are still being sent back

signals:
    void wantChannel(int ch, int field, double value); // FramePump::setChannelValue
    void wantTimeScale(double s);                      // FramePump::stepTimeScale
    void wantTrigger(int field, double value);         // FramePump::setTriggerValue
    void wantRunStop(bool run);
    void wantSet(const QString &cmd);                  // FramePump::sendCommand
    void wantRequest(int tag, const QString &cmd, bool raw);
    void wantPumpPause(bool pause); // the meter refuses ACQ:INT while the app fetches records

protected:
    void closeEvent(QCloseEvent *e) override;
    void reject() override;

private:
    // One capture configuration and what to collect from it.
    struct Chan { bool on = false; double scal = 0, offs = 0, prob = 1; bool ac = false; };
    struct Setup { Chan ch[2]; double tscal = 1e-3; bool raw = false, intl = false; }; // intl: wait for ACQ:INT:STAT? 1
    struct Stats {
        int n = 0;
        double sum[2] = {}, sum2[2] = {}, yinc[2] = {}, offs[2] = {};
        double lo[2] = {1e9, 1e9}, hi[2] = {-1e9, -1e9};
        double top[2] = {}, bottom[2] = {}; // two-level means (square wave)
        int levels[2] = {};                 // frames that had both levels
        double even = 0, odd = 0;           // CH1 raw sample parity means, codes
        int parityFrames = 0;
        double mean(int c) const { return n ? sum[c] / n : 0; }
        // Past the ADC's range (codes from the screen center, about +-127).
        bool clipped(int c) const { return yinc[c] > 0 && ((hi[c] + offs[c]) / yinc[c] > 120 || (lo[c] + offs[c]) / yinc[c] < -120); }
    };
    using Done = std::function<void(bool ok, const Stats &s, const QString &why)>;

    enum class Action { None, Measure, Meter };
    struct Step {
        QString title, text;
        Action action = Action::None;
        std::function<void()> run; // Measure: starts the check
        QString result;
        QString cal, calCmd;       // Meter: SYST:CAL kind (ZERO, GAIN, INT) and its start
    };

    QWidget *buildSetup();
    void begin();       // Setup page -> steps
    void buildSteps();
    void showStep(int i);
    void finishStep(const QString &result);
    void restore();     // the user's scope settings, once
    void take();        // ... taken before the app changes them
    bool restoreStep();  // one pass of the restore; true once all is back
    bool apply(const Setup &s, bool hidden = false); // hidden: also set channels left off; true: all in force
    void measure(const Setup &s, int frames, Done done);
    void measureNext(); // runs the queued points of a sweep
    void fail(const QString &why);
    void tick();
    void updateSpan();
    QString summaryHtml() const;
    void saveReport();

    // Checks.
    void zeroSweep(bool after);
    void gainPart(bool after, bool reference);
    void matchCheck(bool after);
    void interleaveCheck(bool after);

    static QString mv(double v); // "12.3 mV"

    QStackedWidget *m_pages = nullptr;
    QListWidget *m_list = nullptr;
    QLabel *m_title = nullptr, *m_text = nullptr, *m_status = nullptr, *m_screen = nullptr;
    QTableWidget *m_table = nullptr;
    QProgressBar *m_progress = nullptr;
    QPushButton *m_back = nullptr, *m_act = nullptr, *m_next = nullptr, *m_start = nullptr;
    QCheckBox *m_doZero = nullptr, *m_doGain = nullptr, *m_doMatch = nullptr, *m_doIntl = nullptr;
    QRadioButton *m_hwZero = nullptr, *m_swZero = nullptr;
    QComboBox *m_gainCh = nullptr, *m_gainRange = nullptr, *m_matchRange = nullptr;
    QDoubleSpinBox *m_gainRef = nullptr, *m_gainProbe = nullptr, *m_matchProbe = nullptr;
    QLabel *m_span = nullptr, *m_linkInfo = nullptr;
    QTimer *m_timer = nullptr;

    bool m_scope = false;
    QString m_model;
    bool m_oneCh = false; // ZT702S: CH1 alone
    DeviceState m_state;
    bool m_stateKnown = false;
    double m_tscal = 0; // last frame's s/div
    // The user's settings, taken at Start.
    DeviceState m_saved;
    double m_savedT = 0;
    int m_savedSweep = 0;
    bool m_savedRun = true, m_running = true;
    QString m_savedIntl; // ACQ:INT? answer, empty: not asked or not served
    QString m_savedOutp; // OUTP? answer: the match check turns the output off
    bool m_restoreDeferred = false; // closed without a scope link: restored once it is back
    bool m_taken = false, m_restored = true;
    Setup m_restore;            // staged like a check, until it is in force or 10 s pass
    QElapsedTimer m_restoring;
    bool m_intlActive = false;  // ACQ:INT:STAT? said 1 during this check
    QElapsedTimer m_intlAsked, m_intlOn;
    int m_intlTries = 0;        // ACQ:INT restore: checked and re-sent after the timebase is back
    void checkIntl();
    void startOnMeter();                     // the step's SYST:CAL start
    void calStatus(const QString &answer);   // SYST:CAL:STAT?
    void calButton(const QString &text, const QString &cmd); // the step's action: a SYST:CAL command
    QStringList m_calCaps;
    void calEnd(const QString &statusHtml);  // the run is over: buttons back, fetching on
    void calIdle();                          // m_cal None, fetching on, Back is Back
    void offerStart();                       // the step's action: Start on the meter
    void stopRun();                          // Base: dropped; Sent: ABOR (now or once the link is back)
    void sendAbort();
    bool restoreActive() const;              // the restore's own loop (not the wait for an aborted run)
    QElapsedTimer m_calPress;                // a gain button pressed: enabled again if nothing changes
    // A run started from the app: Base (STAT? before the start), Sent (followed), Abort (ABOR sent: the
    // restore waits for IDLE). The fetching stays paused throughout: a leased record blocks the meter.
    enum class Cal { None, Base, Sent, Abort };
    Cal m_cal = Cal::None;
    bool m_abortPending = false;             // ABOR owed once the link is back
    int m_calGen = 0;                        // a start's delayed send checks it is still that run
    QElapsedTimer m_calAsked, m_calStart, m_calStateAt;
    QString m_calKind, m_calBase, m_calState; // STAT? kind (HZERO, SZERO, GAIN, INT), its run count before, the last state
    bool m_calSeen = false;                  // a reply other than the baseline: this run's
    bool calBusy() const { return m_cal != Cal::None; }
    void setInterleave(const QString &value); // ON/OFF/AUTO with the fetching paused

    QVector<Step> m_steps;
    int m_cur = -1;

    // Measurement in progress.
    bool m_busy = false;
    struct Sent { double value = 0; QElapsedTimer at; };
    Sent m_sent[2][DeviceState::FieldCount]; // last set per channel and field, not repeated while in flight
    QElapsedTimer m_tsent, m_levSent;
    Setup m_want;
    Done m_done;
    int m_frames = 0, m_skip = 0;
    QString m_miss;     // why the last frame didn't match the requested settings
    QString m_zeroFail; // the zero sweep's first failure
    Stats m_acc;
    QElapsedTimer m_since;
    QVector<std::function<void()>> m_queue; // sweep points left

    // Results.
    struct ZeroRow { double codes[2] = {qQNaN(), qQNaN()}; double vdiv = 0; int pos = 0; };
    QVector<ZeroRow> m_zero[2]; // [before, after]
    double m_gainGnd[2] = {qQNaN(), qQNaN()}, m_gainErr[2] = {qQNaN(), qQNaN()};
    double m_matchDiff[2] = {qQNaN(), qQNaN()};
    double m_intl[2] = {qQNaN(), qQNaN()};
    int m_shotTag = 0;
    QElapsedTimer m_shotSent;
};
