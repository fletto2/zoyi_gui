#pragma once

#include <QElapsedTimer>
#include <QDeadlineTimer>
#include <QMainWindow>

#include "core/devicestate.h"
#include "core/mcpserver.h"

class QComboBox;
class QPushButton;
class QPlainTextEdit;
class QLineEdit;
class QLabel;
class QThread;
class QTimer;
class ScpiClient;
class FramePump;
class WaveView;
class ControlDock;
class HorizBar;

// Main window: link toolbar (port picker, connect, status chip, IDN),
// central waveform view (frame pump + plot), and a bottom SCPI console
// dock that echoes client traffic and sends manual commands.
class MainWindow : public QMainWindow, public McpHost {
    Q_OBJECT
public:
    explicit MainWindow(const QString &autoPort = QString(),
                        bool verbose = false,
                        int mcpPort = 0, // > 0: start the MCP server on it
                        bool timing = false, // --timing: link and GUI timing summary on stderr
                        QWidget *parent = nullptr);
    ~MainWindow() override;

signals:
    void wantOpen(const QString &port);
    void wantClose();
    void wantLeave(const QString &cmd); // ScpiClient::leaveThenClose
    void wantModeSwitch(const QString &cmd); // ScpiClient::commandThenClose
    void wantCommand(const QString &cmd, qint64 cookie);
    void wantQuery(const QString &cmd, qint64 cookie);
    void wantRunStop(bool run);
    void wantArm();
    void wantAutoscale();
    void wantRequest(int tag, const QString &cmd, bool raw); // FramePump::request
    void wantLatestRequest(int tag, const QString &cmd, bool raw, const QString &key); // ... requestLatest
    void wantSet(const QString &cmd);                       // FramePump::sendCommand
    void wantPumpStart(); // 5: the scope pump runs only in SCOP mode
    void wantPumpStop();  // the meter left SCOP mode on the same link

protected:
    void closeEvent(QCloseEvent *event) override; // QSettings

private slots:
    void onPumpReply(int tag, const QString &text, const QByteArray &raw);
    void onAcqStatus(const QString &stat); // TRIG:STAT? -> chip + Run button
    void refreshPorts();
    void autoConnect(); // the last port when it is back, else the only ZOYI meter
    void toggleConnect();
    void onOpened(const QString &port);
    void onClosed();
    void onFailed(const QString &what);
    void onTraffic(const QString &line);
    void onResponse(qint64 cookie, const QString &cmd, const QString &answer);
    void onScpiError(const QString &err, const QString &cmd);
    void sendManual();
    void onCaps(const DeviceCaps &caps); // SYST:CAP?: Analysis dock

public:
    Status mcpStatus() const override;
    int holdRemote(bool hold) override;
    bool mcpSwitchMode(const QString &mode, QString *why) override;
    bool mcpMeasurements(int ch, meas::Result &out, QString *why) const override;

private:
    void switchMode(const QString &want); // SCOP, DMM or GEN
    void setMcp(bool on, quint16 port);
    void setChipState(const QString &cls, const QString &text);
    void setLinkChip(const QString &ledColor, const QString &text);

    QComboBox *m_ports = nullptr;
    QPushButton *m_connect = nullptr;
    QPushButton *m_refresh = nullptr;
    QPushButton *m_run = nullptr;    // Run / Stopped toggle (RUN / STOP)
    QPushButton *m_arm = nullptr;    // SING
    QPushButton *m_center = nullptr; // TIM:OFFS 0
    bool m_acqRunning = true;        // last TRIG:STAT? != STOP
    // Force, Autoscale, Screenshot, Remote, auto reconnect.
    QPushButton *m_force = nullptr;
    QPushButton *m_autoscale = nullptr;
    QPushButton *m_more = nullptr;
    class QAction *m_shotAct = nullptr;
    class QAction *m_remoteAct = nullptr;
    // DeviceCaps::remote: SYST:REM is on in scope mode, for more frames a second, unless turned off in
    // the menu (remembered). The action shows that choice, not the meter's state.
    bool m_remoteWant = true;
    bool m_remoteOn = false; // as last sent on this link
    bool m_shotHold = false; // the menu's screenshot is under way
    int m_remoteHold = 0;    // screenshots under way
    QTimer *m_shotTimer = nullptr; // the menu's screenshot had no reply
    QDeadlineTimer m_screenReady;  // the scope's screen has traces again after the remote mode
    double m_scal = 0.0;           // s/div of the last frame
    void updateRemote();
    void endShot();
    class QMenu *m_saveMenu = nullptr;
    class QAction *m_deviceAct = nullptr;
    class QAction *m_calAct = nullptr;
    class CalWizard *m_cal = nullptr; // scope calibration guide
    bool m_calWaited = false;         // quit waited once for its restore
    DeviceCaps m_caps;                 // SYST:CAP? of this link
    bool oneSession() const { return m_parallel || m_caps.keepsLink; } // a mode change keeps the USB link
    QString m_capsModel;               // SYST:CAP? MODEL= of this link
    int m_channels = 2;                // SYST:CAP? CHAN= (1 on the ZT702S)
    class QAction *m_autoReAct = nullptr;
    class QAction *m_parAct = nullptr; // SYST:PAR ON: mode changes keep the link (OpenOSC 0.22.10+)
    class QAction *m_rightAct = nullptr; // channel/trigger dock on the right edge
    class QAction *m_allPortsAct = nullptr; // list every serial port, not only ZOYI meters
    class QAction *m_wirelessAct = nullptr; // OpenOSC ESP32-C3 Wireless Module (TCP / WebSocket)
    bool m_parallel = false;  // SYST:PAR? answered 1 on this link
    bool m_parTried = false;  // SYST:PAR ON sent on this link
    bool m_parOurs = false;   // ours (kept over auto-reconnects): only then does Disconnect turn it off
    int m_parZeros = 0;       // 0 replies since our ON (the first may predate it)
    int m_parTick = 0;        // poll ticks: SYST:PAR? re-read every 5th while following
    bool m_parKnown = false;  // SYST:PAR? answered (0, 1 or not served) on this link
    int m_parAsks = 0;        // SYST:PAR? sent on this link (retried by the 2 s poll)
    bool leaveParallel();     // SYST:PAR OFF then close, if this app may have turned it on
    bool m_quitting = false;  // window close waits for leaveParallel's close
    bool m_leaving = false;   // SYST:PAR OFF queued, port not closed yet
    bool m_forceQuit = false; // quit's 4 s fallback ran out
    void updateModeTip();
    QString m_modeWant;       // a parallel-mode switch on its way: the poll leaves the box alone
    QElapsedTimer m_modeWantClock;
    QTimer *m_reTimer = nullptr;
    bool m_userClose = false;  // Disconnect pressed: no auto reconnect
    QString m_lastPort;        // port of the last good link
    void saveScreenshot(const QByteArray &bmp);
    // CSV save of the shown frame (whole = false) or the whole record.
    void saveCsv(bool whole);
    // Device info dialog (IDN, PERF, MEM, BOOT, STAL, clock, wireless).
    void showDeviceInfo();
    void showWirelessDialog();
    void rememberWirelessTarget(const QString &target);
    void startConnect(const QString &target);
    class QDialog *m_info = nullptr;
    QList<QLabel *> m_infoVals;
    // 5/6: meter mode (SYST:MODE?) picks the page: scope, DMM or generator.
    void setMeterMode(const QString &mode);
    class QStackedWidget *m_stack = nullptr;
    class DmmPanel *m_dmm = nullptr;
    class GenPanel *m_gen = nullptr;
    class AnalysisPanel *m_analysis = nullptr; // FFT and Bode (right dock)
    class QDockWidget *m_analysisDock = nullptr;
    class QAction *m_analysisAct = nullptr;
    bool m_analysisShown = false; // its dock on screen (not tabbed away)
    class DecoderPanel *m_decoder = nullptr; // protocol decoder on the PC (bottom dock)
    class QDockWidget *m_decoderDock = nullptr;
    class QAction *m_decoderAct = nullptr;
    class MenuPanel *m_menus = nullptr; // the meter's menus over SCPI (right dock)
    class QDockWidget *m_menusDock = nullptr;
    class QAction *m_menusAct = nullptr;
    bool m_menusShown = false;
    void updateMenus();
    QString m_capsShown;          // model + firmware announced this link
    void updateAnalysis(); // poll only online, in scope mode, dock shown
    QComboBox *m_mode = nullptr;
    QString m_meterMode;  // "SCOP" / "DMM" / "GEN", empty = not known yet
    QTimer *m_modeTimer = nullptr; // 2.5 s SYST:MODE? fallback
    QTimer *m_capTimer = nullptr;  // SYST:CAP? retry until it answers
    QTimer *m_modePoll = nullptr;  // SYST:MODE? every 2 s: a change on the meter keeps the link
    int m_capTries = 0;
    bool m_modeSwitching = false;  // SYST:MODE sent, link not yet closed: the poll leaves the box alone
    bool m_clean = false;          // Clean view active
    QByteArray m_normalState;      // dock layout saved before Clean/DMM/GEN hide
    class QDockWidget *m_leftDock = nullptr;
    QLabel *m_chip = nullptr;
    QLabel *m_link = nullptr;
    // Status bar: trigger state, acquisition, core clock.
    QLabel *m_statLed = nullptr;
    QLabel *m_statTrig = nullptr;
    QLabel *m_statAcq = nullptr;
    QLabel *m_statCore = nullptr;
    void setStatusTele(double srat, int mdep, double coreHz, int known);
    void applySwap(bool on); // the meter's Swap CH1/CH2 (DISP:SWAP?)
    void applyBoard(const DeviceCaps &caps); // what the pages show and grey out
    QPlainTextEdit *m_console = nullptr;
    QLineEdit *m_input = nullptr;
    WaveView *m_view = nullptr;
    ControlDock *m_controls = nullptr;
    HorizBar *m_horiz = nullptr;
    class MeasBar *m_meas = nullptr;
    ScpiClient *m_client = nullptr;
    FramePump *m_pump = nullptr;
    QThread *m_thread = nullptr;
    bool m_verbose = false;
    void startTiming(); // --timing: frames/s and event-loop lag every 2 s
    bool m_online = false;
    bool m_connecting = false; // async TCP/WebSocket connect in flight
    QString m_port;
    QString m_idn; // *IDN? of this link
    QString m_autoTried; // autoConnect opened it once and it is still listed: not again
    QString m_cliPort; // named on the command line: listed and opened even if not a ZOYI port
    QStringList m_wirelessTargets; // saved recent wireless targets (ws:// / tcp:// / ble://)
    QElapsedTimer m_netReClock; // rate-limit wireless auto-reconnect retries
    McpServer *m_mcp = nullptr;
    class QAction *m_mcpAct = nullptr;
    qint64 m_cookie = 0;
};
