#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QVector>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QPushButton;
class QLabel;
class QTabWidget;
class QTimer;

// One plot: x linear or log, y in dB (or degrees), one or two traces,
// a hover readout. Gaps (NaN y) break the line.
class AnalysisPlot : public QWidget {
    Q_OBJECT
public:
    explicit AnalysisPlot(QWidget *parent = nullptr);
    struct Trace {
        QVector<double> x, y;
        QColor color;
        QString unit;          // "dBV", "dB", "deg"
        bool rightAxis = false; // phase on the right scale
    };
    void setTraces(const QVector<Trace> &traces);
    void setLogX(bool on);
    void setMarker(double x, const QString &text); // NaN x: none
    void setEmptyText(const QString &text);

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void leaveEvent(QEvent *) override;

private:
    double toX(double v, const QRectF &r) const;
    double fromX(double px, const QRectF &r) const;
    QVector<Trace> m_traces;
    bool m_logX = false;
    double m_x0 = 0, m_x1 = 1;
    double m_markerX = qQNaN();
    QString m_markerText, m_empty;
    int m_hoverX = -1;
};

// FFT and Bode from the meter (OpenOSC SYST:CAP? DATA SPEC / BODE).
// FFT: WAV:SPEC? every 250 ms while shown; the meter must show its FFT
// view (Analyze > Display > FFT), otherwise the answer is empty.
// Bode: BODE:STAT? every 500 ms; BODE:DATA? when the sweep or its
// measured count changed. Tags 80-89 through MainWindow -> FramePump::request.
class AnalysisPanel : public QWidget {
    Q_OBJECT
public:
    explicit AnalysisPanel(QWidget *parent = nullptr);

    static constexpr int kTagFirst = 100; // a range per request kind, cycled: replies to
    static constexpr int kTagLast = 199;  // an earlier copy are told apart and dropped

    static constexpr int kSetupFirst = 210; // Bode setup: OPT? first page 210+row, later pages 216+row, CONT? 222+row
    static constexpr int kSetupLast = 229;

    void setAvailable(bool spec, bool bode, bool control = false); // from SYST:CAP?
    void setBodeReason(const QString &why); // a meter that cannot sweep (ZT702S): the Bode tab's tooltip
    void setActive(bool on);                 // connected, scope mode, dock shown
    void reset();                            // link closed: no data, old replies dropped
    void onReply(int tag, const QString &text, const QByteArray &raw);

signals:
    void wantRequest(int tag, const QString &cmd, bool raw, const QString &key); // FramePump::requestLatest
    void wantSet(const QString &cmd);                                             // FramePump::sendCommand

private:
    enum Kind { KSpec, KStat, KData, KindCount };
    static constexpr int kRange[KindCount][2] = {{100, 139}, {140, 169}, {170, 199}};
    static_assert(kRange[0][0] == kTagFirst && kRange[KindCount - 1][1] == kTagLast && kTagLast <= 255,
                  "tags fit FramePump::request's 8 bits and MainWindow's routing range");
    static_assert(kRange[1][0] == kRange[0][1] + 1 && kRange[2][0] == kRange[1][1] + 1, "contiguous ranges");
    // One outstanding request a kind: its tag, sent at most kBusyMs ago (a reply lost to a
    // timeout or resync must not stop the polling; its late reply no longer matches).
    static constexpr int kBusyMs = 3000;
    struct Pending { int tag = -1, next = 0; QElapsedTimer sent; };
    Pending m_req[KindCount];
    bool outstanding(Kind k) const { return m_req[k].tag >= 0 && m_req[k].sent.elapsed() < kBusyMs; }
    void send(Kind k, const QString &cmd, bool raw);
    void tick();
    void showSpectrum(const QByteArray &raw);
    void showBode(const QByteArray &raw);
    bool m_spec = false, m_bode = false, m_known = false, m_active = false;
    int m_userTab = 0;       // the tab the user picked (kept across reconnects)
    bool m_tabSync = false;  // setAvailable is moving the tab, not the user
    QString m_bodeHave;      // "sweep,measured" of the points shown
    QString m_bodeGen;       // ... their sweep
    int m_bodeBad = 0;       // ... their invalid points
    int m_bodeShown = 0;     // ... the points plotted
    int m_specEmpty = 0;     // empty WAV:SPEC? answers in a row
    QTabWidget *m_tabs = nullptr;
    AnalysisPlot *m_fft = nullptr, *m_gain = nullptr;
    QLabel *m_fftInfo = nullptr, *m_bodeInfo = nullptr;
    QCheckBox *m_fftLog = nullptr;
    QTimer *m_timer = nullptr;
    int m_tick = 0;
    // Bode control (BODECTL): the meter's Analyze > Bode panel driven from here.
    static constexpr int kSetupRows = 6; // START STOP DENSITY SETTLE AVERAGES DRIVE
    void bodeAction(const char *action);
    void loadSetup();
    void setupReply(int tag, const QString &text);
    bool m_control = false;
    QWidget *m_ctl = nullptr;
    QPushButton *m_open = nullptr, *m_run = nullptr, *m_stop = nullptr, *m_close = nullptr;
    QComboBox *m_setup[kSetupRows] = {};
    QStringList m_options[kSetupRows];
    QVector<int> m_pageAt[kSetupRows]; // later pages in flight, by start (replies come in order)
    unsigned m_pageSeq = 0;           // unique keys: no page request is dropped, so the order holds
    int m_values[kSetupRows] = {-1, -1, -1, -1, -1, -1}; // applied once its options are in
    QLabel *m_setupInfo = nullptr;
};
