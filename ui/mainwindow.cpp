#include "mainwindow.h"
#include "theme.h"

#include "core/framepump.h"
#include "core/version.h"
#include "core/scpiclient.h"
#include "controldock.h"
#include "dmmpanel.h"
#include "genpanel.h"
#include "analysispanel.h"
#include "decoderpanel.h"
#include "menupanel.h"
#include "calwizard.h"
#include "measbar.h"
#include "overview.h"
#include "waveview.h"

#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QMenu>
#include <QSettings>
#include <QStackedWidget>
#include <QTextStream>
#include <QGuiApplication>
#include <QImage>
#include <QKeySequence>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMetaType>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSerialPortInfo>
#include <QSpinBox>
#include <QStatusBar>
#include <QStyle>
#include <QThread>
#include <QTime>
#include <QTimer>

#include <memory>
#include <QUrl>
#include <QVBoxLayout>
#ifdef ZOYI_HAS_BLUETOOTH
#include "core/bletransport.h"
#endif

#include <cmath>
#include <cstdio>

namespace {

// Dynamic-property states repaint only after a repolish.
void repolish(QWidget *w)
{
    w->style()->unpolish(w);
    w->style()->polish(w);
}

const qint16 kZoyiVid = 0x0483; // STMicro CDC
const qint16 kZoyiPid = 0x572A;
// hantek2xx2-fw (Hantek 2C42/2C72/2D42/2D72). Its USB IDs are temporary test ones that other
// devices use too, so the manufacturer string tells it. Windows reports the driver's maker in its
// place: there the port is picked by hand once (Show all serial ports).
bool isHantekPort(const QSerialPortInfo &p)
{
    return p.manufacturer() == QLatin1String("hantek2xx2-fw");
}

bool isZoyiPort(const QSerialPortInfo &p)
{
    return p.vendorIdentifier() == kZoyiVid && p.productIdentifier() == kZoyiPid;
}

const char kWirelessItemData[] = "__wireless__";

} // namespace

MainWindow::MainWindow(const QString &autoPort, bool verbose, int mcpPort, bool timing, QWidget *parent)
    : QMainWindow(parent)
    , m_verbose(verbose)
    , m_cliPort(ScpiClient::normalizeTarget(autoPort))
{
    setWindowTitle(tr("ZOYI ZT702S / ZT703S / ZT706S - zoyi_gui %1").arg(QLatin1String(ZOYI_GUI_VERSION)));
    resize(1440, 900);

    // --- Toolbar --------------------------------------
    auto *topbar = new QWidget(this);
    topbar->setObjectName(QStringLiteral("topbar"));
    topbar->setAttribute(Qt::WA_StyledBackground, true);
    auto *tlay = new QHBoxLayout(topbar);
    tlay->setContentsMargins(10, 7, 10, 7);
    tlay->setSpacing(10);

    m_chip = new QLabel(QStringLiteral("OFFLINE"), topbar);
    m_chip->setObjectName(QStringLiteral("stateChip"));
    m_chip->setAlignment(Qt::AlignCenter);
    setChipState(QStringLiteral("stop"), tr("OFFLINE"));
    tlay->addWidget(m_chip);

    // Scope chrome: Run/Stop, ARM, Center.
    m_run = new QPushButton(tr("Run"), topbar);
    m_run->setProperty("cls", QStringLiteral("primary"));
    m_run->setToolTip(tr("Start or stop capturing waveforms (Space)"));
    connect(m_run, &QPushButton::clicked, this,
            [this] { emit wantRunStop(!m_acqRunning); });
    tlay->addWidget(m_run);
    m_arm = new QPushButton(tr("Arm"), topbar);
    m_arm->setToolTip(tr("Arm one single capture; the meter holds it when triggered (A)"));
    connect(m_arm, &QPushButton::clicked, this, [this] { emit wantArm(); });
    tlay->addWidget(m_arm);
    m_center = new QPushButton(tr("Center"), topbar);
    m_center->setToolTip(tr("Center the trigger point horizontally (C)"));
    tlay->addWidget(m_center);
    // Force trigger, Autoscale.
    m_force = new QPushButton(tr("Force"), topbar);
    m_force->setToolTip(tr("Force one trigger now"));
    connect(m_force, &QPushButton::clicked, this, [this] { emit wantSet(QStringLiteral("TFOR")); });
    m_autoscale = new QPushButton(tr("Autoscale"), topbar);
    m_autoscale->setToolTip(tr("Let the meter pick V/div, timebase and trigger"));
    connect(m_autoscale, &QPushButton::clicked, this,
            [this] { emit wantAutoscale(); });
    for (QPushButton *b : {m_force, m_autoscale})
        tlay->addWidget(b);
    // Three-dots menu: Screenshot, Remote, Save, Device, Auto-reconnect.
    m_more = new QPushButton(QStringLiteral("..."), topbar);
    m_more->setToolTip(tr("More actions (Screenshot, Remote, Save, Device, Reconnect)"));
    {
        auto *menu = new QMenu(m_more);
        m_shotAct = menu->addAction(tr("Screenshot (Ctrl+P)"), this, [this] {
            if (m_shotHold)
                return;
            m_shotHold = true;
            const int wait = holdRemote(true);
            QTimer::singleShot(wait, this, [this] {
                if (m_online && m_shotHold)
                    emit wantRequest(1, QStringLiteral("DISP:DATA?"), true);
            });
            m_shotTimer->start(wait + 15000);
        });
        m_shotTimer = new QTimer(this);
        m_shotTimer->setSingleShot(true);
        connect(m_shotTimer, &QTimer::timeout, this, &MainWindow::endShot);
        m_remoteAct = menu->addAction(tr("Remote"));
        m_remoteAct->setCheckable(true);
        connect(m_remoteAct, &QAction::triggered, this, [this](bool on) {
            if (m_caps.remote) {
                m_remoteWant = on;
                QSettings().setValue(QStringLiteral("link/remote"), on);
                updateRemote();
                return;
            }
            emit wantSet(QStringLiteral("SYST:REM %1").arg(on ? 1 : 0));
            emit wantRequest(2, QStringLiteral("SYST:REM?"), false);
        });
        m_saveMenu = menu->addMenu(tr("Save"));
        m_saveMenu->addAction(tr("Shown frame (CSV)..."), this, [this] { saveCsv(false); });
        m_saveMenu->addAction(tr("Whole record (CSV)..."), this, [this] { saveCsv(true); });
        m_deviceAct = menu->addAction(tr("Device..."), this, &MainWindow::showDeviceInfo);
        m_calAct = menu->addAction(tr("Scope calibration guide..."), this, [this] {
            m_cal->show();
            m_cal->raise();
            m_cal->activateWindow();
        });
        m_calAct->setToolTip(tr("Step through the meter's scope calibration and check the result before and after"));
        m_analysisAct = menu->addAction(tr("FFT and Bode"));
        m_analysisAct->setCheckable(true);
        m_analysisAct->setEnabled(false);
        m_analysisAct->setToolTip(tr("Spectrum and Bode sweep from the meter (OpenOSC with SYST:CAP?)"));
        m_decoderAct = menu->addAction(tr("Protocol decoder"));
        m_decoderAct->setCheckable(true);
        m_decoderAct->setToolTip(tr("Decode UART, I2C, SPI and more from the whole record, on this computer"));
        m_menusAct = menu->addAction(tr("Meter menus"));
        m_menusAct->setCheckable(true);
        m_menusAct->setEnabled(false);
        m_menusAct->setToolTip(tr("The meter's own menus (Display, channels, DMM, layouts, colors) row by row"));
        menu->addSeparator();
        m_wirelessAct = menu->addAction(tr("Connect wireless..."), this, &MainWindow::showWirelessDialog);
        m_wirelessAct->setToolTip(tr("Connect to an OpenOSC ESP32-C3 Wireless Module over Wi-Fi (WebSocket/TCP) or BLE bridge"));
        m_autoReAct = menu->addAction(tr("Auto-reconnect"));
        m_autoReAct->setCheckable(true);
        m_autoReAct->setChecked(true);
        m_parAct = menu->addAction(tr("Keep the link on mode changes"));
        m_parAct->setCheckable(true);
        m_parAct->setChecked(false);
        m_allPortsAct = menu->addAction(tr("Show all serial ports"));
        m_allPortsAct->setCheckable(true);
        m_allPortsAct->setToolTip(tr("List every serial port, not only known meters. The app connects at startup "
                                     "only to a known meter or a port named on the command line."));
        m_parAct->setToolTip(tr("SYST:PAR ON (OpenOSC 0.22.10 or later): Scope, DMM and Generator share one "
                                "session, so a mode change keeps the USB link. Parallel mode belongs to the meter: "
                                "Disconnect and quit turn off one this app turned on (never one found on), but a "
                                "dropped link or a busy meter can leave it on. "
                                "Takes effect on the next connect."));
        m_rightAct = menu->addAction(tr("Controls on the right"));
        m_rightAct->setCheckable(true);
        m_rightAct->setToolTip(tr("Put the channel and trigger controls on the right side of the window"));
        menu->addSeparator();
        m_mcpAct = menu->addAction(tr("MCP server"));
        m_mcpAct->setCheckable(true);
        m_mcpAct->setToolTip(tr("Lets AI assistants and scripts on this computer use the meter through this "
                                "app (Model Context Protocol, http://127.0.0.1:PORT/mcp)"));
        m_more->setMenu(menu);
    }
    tlay->addWidget(m_more);
    // 5/6: meter mode. A change restarts the meter's USB link (not in SYST:PAR mode), Reconnect
    // brings it back and SYST:MODE? then picks the page.
    m_mode = new QComboBox(topbar);
    m_mode->addItem(tr("Scope"), QStringLiteral("SCOP"));
    m_mode->addItem(tr("DMM"), QStringLiteral("DMM"));
    m_mode->addItem(tr("Generator"), QStringLiteral("GEN"));
    m_mode->setToolTip(tr("Switch meter mode. The USB connection restarts on a change"));
    connect(m_mode, QOverload<int>::of(&QComboBox::activated), this,
            [this](int i) { switchMode(m_mode->itemData(i).toString()); });
    tlay->insertWidget(1, m_mode);
    for (QPushButton *b : {m_run, m_arm, m_center, m_force, m_autoscale})
        b->setEnabled(false);
    m_shotAct->setEnabled(false);
    m_remoteAct->setEnabled(false);
    m_saveMenu->setEnabled(false);
    m_deviceAct->setEnabled(false);
    m_mode->setEnabled(false);

    // No "Port" label and no spacer (test pass 1, bug 2): the combo takes
    // the spare width and shrinks cleanly without overlapping Refresh/Connect.
    m_ports = new QComboBox(topbar);
    m_ports->setObjectName(QStringLiteral("portCombo"));
    m_ports->setToolTip(tr("Serial port or wireless target of the meter"));
    m_ports->setMinimumWidth(80);
    m_ports->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_ports->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_ports->setMinimumContentsLength(6);
    connect(m_ports, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
        if (m_ports->itemData(i).toString() == QLatin1String(kWirelessItemData))
            showWirelessDialog();
    });
    tlay->addWidget(m_ports, 1);

    m_refresh = new QPushButton(tr("Refresh"), topbar);
    connect(m_refresh, &QPushButton::clicked, this, &MainWindow::refreshPorts);
    tlay->addWidget(m_refresh);

    m_connect = new QPushButton(tr("Connect"), topbar);
    m_connect->setProperty("cls", QStringLiteral("primary"));
    connect(m_connect, &QPushButton::clicked, this, &MainWindow::toggleConnect);
    tlay->addWidget(m_connect);

    m_reTimer = new QTimer(this);
    m_reTimer->setInterval(1500);
    connect(m_reTimer, &QTimer::timeout, this, &MainWindow::autoConnect);

    m_link = new QLabel(topbar);
    m_link->setObjectName(QStringLiteral("linkChip"));
    m_link->setProperty("cls", QStringLiteral("chip"));
    setLinkChip(QStringLiteral("#64748b"), tr("not connected"));
    // The link chip sits on the right of the status bar (added there below),
    // the toolbar has no room left for it on the Scope page.

    setMenuWidget(topbar);

    // --- Central waveform view ---------------------------------------
    // Plot over the buffer overview strip.
    auto *centerBox = new QWidget(this);
    auto *clay = new QVBoxLayout(centerBox);
    clay->setContentsMargins(0, 0, 0, 0);
    clay->setSpacing(0);
    m_horiz = new HorizBar(centerBox);
    clay->addWidget(m_horiz);
    m_view = new WaveView(centerBox);
    clay->addWidget(m_view, 1);
    clay->addWidget(new OverviewStrip(m_view, centerBox));
    // Bottom row: measurements and hardware counter.
    auto *bottom = new QWidget(centerBox);
    bottom->setObjectName(QStringLiteral("bottomRow"));
    bottom->setAttribute(Qt::WA_StyledBackground, true);
    auto *blay = new QHBoxLayout(bottom);
    blay->setContentsMargins(8, 3, 8, 3);
    blay->setSpacing(8);
    m_meas = new MeasBar(bottom);
    blay->addWidget(m_meas, 1);
    clay->addWidget(bottom);
    m_stack = new QStackedWidget(this);
    m_stack->addWidget(centerBox);
    m_dmm = new DmmPanel(m_stack);
    m_stack->addWidget(m_dmm);
    m_gen = new GenPanel(m_stack);
    m_gen->setActive(false);
    m_stack->addWidget(m_gen);
    setCentralWidget(m_stack);
    connect(m_dmm, &DmmPanel::wantRequest, this, &MainWindow::wantRequest);
    connect(m_dmm, &DmmPanel::wantSet, this, &MainWindow::wantSet);
    connect(m_dmm, &DmmPanel::notice, this, [this](const QString &text) { statusBar()->showMessage(text, 8000); });
    connect(m_gen, &GenPanel::wantRequest, this, &MainWindow::wantRequest);
    connect(m_gen, &GenPanel::wantSet, this, &MainWindow::wantSet);
    connect(m_center, &QPushButton::clicked, m_view, &WaveView::centerTrigger);
    connect(m_horiz, &HorizBar::timebaseStep, m_view, &WaveView::zoomStep);

    // --- Left control dock ------------------------
    m_controls = new ControlDock(this);
    auto *left = new QDockWidget(tr("Channels"), this);
    left->setObjectName(QStringLiteral("channelsDock"));
    m_leftDock = left;
    left->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    left->setFeatures(QDockWidget::DockWidgetMovable);
    left->setTitleBarWidget(new QWidget(left));
    // Scrolls when the cards (two channels + trigger) outgrow the window.
    auto *leftScroll = new QScrollArea(left);
    leftScroll->setFrameShape(QFrame::NoFrame);
    leftScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    leftScroll->setWidgetResizable(true);
    leftScroll->setWidget(m_controls);
    leftScroll->setFixedWidth(m_controls->width() + 10);
    left->setWidget(leftScroll);
    addDockWidget(Qt::LeftDockWidgetArea, left);

    // --- Right dock: FFT and Bode from the meter -------
    m_analysis = new AnalysisPanel(this);
    m_analysisDock = new QDockWidget(tr("FFT and Bode"), this);
    m_analysisDock->setObjectName(QStringLiteral("analysisDock"));
    m_analysisDock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);
    m_analysisDock->setWidget(m_analysis);
    addDockWidget(Qt::RightDockWidgetArea, m_analysisDock);
    m_analysisDock->hide();
    connect(m_analysis, &AnalysisPanel::wantRequest, this, &MainWindow::wantLatestRequest);
    connect(m_analysis, &AnalysisPanel::wantSet, this, &MainWindow::wantSet);
    connect(m_analysisAct, &QAction::toggled, m_analysisDock, &QDockWidget::setVisible);
    // --- Bottom dock: protocol decoder on the PC -------
    m_decoder = new DecoderPanel(this);
    m_decoderDock = new QDockWidget(tr("Protocol decoder"), this);
    m_decoderDock->setObjectName(QStringLiteral("decoderDock"));
    m_decoderDock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);
    m_decoderDock->setWidget(m_decoder);
    addDockWidget(Qt::BottomDockWidgetArea, m_decoderDock);
    m_decoderDock->hide();
    connect(m_decoder, &DecoderPanel::wantSet, this, &MainWindow::wantSet);
    connect(m_decoder, &DecoderPanel::showSpan, m_view, &WaveView::showSpan);
    connect(m_decoder, &DecoderPanel::decoded, m_view, &WaveView::setDecode);
    connect(m_decoderAct, &QAction::toggled, m_decoderDock, &QDockWidget::setVisible);
    connect(m_decoderDock, &QDockWidget::visibilityChanged, this, [this](bool) {
        const QSignalBlocker b(m_decoderAct);
        m_decoderAct->setChecked(m_decoderDock->isVisible());
    });
    m_menus = new MenuPanel(this);
    m_menusDock = new QDockWidget(tr("Meter menus"), this);
    m_menusDock->setObjectName(QStringLiteral("menusDock"));
    m_menusDock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    m_menusDock->setWidget(m_menus);
    addDockWidget(Qt::RightDockWidgetArea, m_menusDock);
    m_menusDock->hide();
    connect(m_menus, &MenuPanel::wantRequest, this, &MainWindow::wantLatestRequest);
    connect(m_menus, &MenuPanel::wantSet, this, &MainWindow::wantSet);
    connect(m_menusAct, &QAction::toggled, m_menusDock, &QDockWidget::setVisible);
    connect(m_menusDock, &QDockWidget::visibilityChanged, this, [this](bool shown) {
        m_menusShown = shown;
        const QSignalBlocker b(m_menusAct);
        m_menusAct->setChecked(m_menusDock->isVisible());
        updateMenus();
    });
    connect(m_analysisDock, &QDockWidget::visibilityChanged, this, [this](bool shown) {
        m_analysisShown = shown;
        const QSignalBlocker b(m_analysisAct);
        m_analysisAct->setChecked(m_analysisDock->isVisible());
        updateAnalysis();
    });

    // --- Status bar -----------------------------------
    auto *sb = new QStatusBar(this);
    sb->setObjectName(QStringLiteral("status"));
    sb->setSizeGripEnabled(false);
    m_statLed = new QLabel(sb);
    m_statTrig = new QLabel(sb);
    m_statAcq = new QLabel(sb);
    m_statCore = new QLabel(sb);
    m_statTrig->setToolTip(tr("Current trigger state"));
    m_statAcq->setToolTip(tr("Sample rate and memory depth"));
    m_statCore->setToolTip(tr("Meter processor clock (USB capture requires the high-speed clock profile)"));
    for (QLabel *l : {m_statLed, m_statTrig, m_statAcq, m_statCore})
        sb->addWidget(l);
    auto *appVersion = new QLabel(QStringLiteral("zoyi_gui %1").arg(QLatin1String(ZOYI_GUI_VERSION)), sb);
    appVersion->setToolTip(tr("Version of this app"));
    appVersion->setStyleSheet(QStringLiteral("color:#64748b"));
    sb->addPermanentWidget(appVersion);
    sb->addPermanentWidget(m_link);
    setStatusBar(sb);
    m_statLed->setText(QStringLiteral("<span style=\"color:#64748b\">&#9679;</span>"));
    m_statTrig->setText(tr("offline"));

    // --- SCPI console dock") ----------------
    auto *dock = new QDockWidget(tr("SCPI traffic (debug)"), this);
    dock->setObjectName(QStringLiteral("consoleDock"));
    dock->setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea);
    auto *body = new QWidget(dock);
    auto *lay = new QVBoxLayout(body);
    lay->setContentsMargins(6, 6, 6, 6);

    m_console = new QPlainTextEdit(body);
    m_console->setObjectName(QStringLiteral("console"));
    m_console->setReadOnly(true);
    m_console->setMaximumBlockCount(4000);
    m_console->setFont(theme::monoFont());
    lay->addWidget(m_console);

    auto *row = new QHBoxLayout;
    m_input = new QLineEdit(body);
    m_input->setObjectName(QStringLiteral("cmdInput"));
    m_input->setPlaceholderText(tr("SCPI command (Enter to send), e.g. *IDN?"));
    connect(m_input, &QLineEdit::returnPressed, this, &MainWindow::sendManual);
    row->addWidget(m_input, 1);
    auto *send = new QPushButton(tr("Send"), body);
    connect(send, &QPushButton::clicked, this, &MainWindow::sendManual);
    row->addWidget(send);
    lay->addLayout(row);

    dock->setWidget(body);
    addDockWidget(Qt::BottomDockWidgetArea, dock);

    // --- Worker thread + client + frame pump ------------------------------
    qRegisterMetaType<WaveFrame>("WaveFrame");
    qRegisterMetaType<DeviceState>("DeviceState");
    qRegisterMetaType<DeviceCaps>("DeviceCaps");
    qRegisterMetaType<meas::Result>("meas::Result");
    m_thread = new QThread(this);
    m_client = new ScpiClient; // no parent: lives in m_thread
    m_pump = new FramePump;    // ditto; drives the client directly in-thread
    m_pump->setClient(m_client);
    m_client->setTiming(timing);
    m_client->moveToThread(m_thread);
    m_pump->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_client, &QObject::deleteLater);
    connect(m_thread, &QThread::finished, m_pump, &QObject::deleteLater);

    connect(this, &MainWindow::wantOpen, m_client, &ScpiClient::openPort);
    connect(this, &MainWindow::wantClose, m_client, &ScpiClient::closePort);
    connect(this, &MainWindow::wantLeave, m_client, &ScpiClient::leaveThenClose);
    connect(this, &MainWindow::wantModeSwitch, m_client, &ScpiClient::commandThenClose);
    connect(this, &MainWindow::wantCommand, m_client, &ScpiClient::command);
    connect(this, &MainWindow::wantQuery, m_client, &ScpiClient::query);

    connect(m_client, &ScpiClient::opened, this, &MainWindow::onOpened);
    connect(m_client, &ScpiClient::closed, this, &MainWindow::onClosed);
    connect(m_client, &ScpiClient::failed, this, &MainWindow::onFailed);
    connect(m_client, &ScpiClient::traffic, this, &MainWindow::onTraffic);
    connect(m_client, &ScpiClient::response, this, &MainWindow::onResponse);
    connect(m_client, &ScpiClient::scpiError, this, &MainWindow::onScpiError);

    // Same-thread (direct) wiring inside the worker: the pump listens to
    // client responses and follows the link state.
    connect(m_client, &ScpiClient::response, m_pump, &FramePump::onText);
    connect(m_client, &ScpiClient::rawResponse, m_pump, &FramePump::onRaw);
    connect(m_client, &ScpiClient::resynced, m_pump, &FramePump::onResynced);
    // 5: the pump starts once SYST:MODE? says SCOP (setMeterMode).
    connect(this, &MainWindow::wantPumpStart, m_pump, &FramePump::start);
    connect(this, &MainWindow::wantPumpStop, m_pump, &FramePump::stop);
    connect(m_client, &ScpiClient::closed, m_pump, &FramePump::stop);
    connect(m_client, &ScpiClient::failed, m_pump, &FramePump::stop);

    // Frames and console notes cross back to the UI thread (queued).
    connect(m_pump, &FramePump::frame, m_view, &WaveView::setFrame);
    if (timing)
        startTiming();
    connect(m_pump, &FramePump::record, m_view, &WaveView::setRecord);
    connect(m_pump, &FramePump::record, m_decoder, &DecoderPanel::setRecord);
    connect(m_pump, &FramePump::stateChanged, m_decoder, &DecoderPanel::setState);
    connect(m_pump, &FramePump::frame, m_meas, &MeasBar::setFrame);
    connect(m_pump, &FramePump::measReady, m_meas, &MeasBar::setFirmwareMeas);
    connect(m_pump, &FramePump::status, this, &MainWindow::onAcqStatus);
    connect(this, &MainWindow::wantRunStop, m_pump, &FramePump::runStop);
    connect(this, &MainWindow::wantArm, m_pump, &FramePump::arm);
    connect(this, &MainWindow::wantAutoscale, m_pump, &FramePump::autoscale);
    connect(m_view, &WaveView::centerRequested, m_pump, &FramePump::center);
    connect(m_pump, &FramePump::info, this, &MainWindow::onTraffic);
    // One-off requests and sets from the UI (screenshot, remote, ...).
    connect(this, &MainWindow::wantRequest, m_pump, &FramePump::request);
    connect(this, &MainWindow::wantLatestRequest, m_pump, &FramePump::requestLatest);
    connect(this, &MainWindow::wantSet, m_pump, &FramePump::sendCommand);
    connect(m_pump, &FramePump::reply, this, &MainWindow::onPumpReply);
    m_cal = new CalWizard(this);
    connect(m_pump, &FramePump::frame, m_cal, &CalWizard::onFrame);
    connect(m_pump, &FramePump::stateChanged, m_cal, &CalWizard::onState);
    connect(m_cal, &CalWizard::wantChannel, m_pump, &FramePump::setChannelValue);
    connect(m_cal, &CalWizard::wantTimeScale, m_pump, &FramePump::stepTimeScale);
    connect(m_cal, &CalWizard::wantTrigger, m_pump, &FramePump::setTriggerValue);
    connect(m_cal, &CalWizard::wantRunStop, m_pump, &FramePump::runStop);
    connect(m_cal, &CalWizard::wantSet, m_pump, &FramePump::sendCommand);
    connect(m_cal, &CalWizard::wantRequest, this, &MainWindow::wantRequest);
    connect(m_cal, &CalWizard::wantPumpPause, this, [this](bool pause) {
        if (pause)
            emit wantPumpStop();
        else if (m_online && m_meterMode == QLatin1String("SCOP"))
            emit wantPumpStart();
    });
    connect(m_pump, &FramePump::capsKnown, this, &MainWindow::onCaps);
    auto *shotKey = new QShortcut(QKeySequence(QStringLiteral("Ctrl+P")), this);
    connect(shotKey, &QShortcut::activated, this, [this] {
        if (m_shotAct->isEnabled())
            m_shotAct->trigger();
    });
    // Shortcuts. Line edits and spin boxes keep their own keys (they
    // accept the ShortcutOverride for text keys).
    auto key = [this](const char *seq, QPushButton *b) {
        auto *sc = new QShortcut(QKeySequence(QString::fromLatin1(seq)), this);
        connect(sc, &QShortcut::activated, this, [this, b] {
            if (b->isEnabled() && m_stack->currentIndex() == 0)
                b->click();
        });
    };
    key("Space", m_run);
    key("A", m_arm);
    key("C", m_center);
    // Clean view (OBS capture): plot only, no toolbar, docks,
    // status bar or rows. F11 or the plot's context menu toggles it.
    auto cleanToggle = [this, bottom, dock] {
        const bool clean = menuWidget()->isVisible();
        if (clean && m_stack->currentIndex() == 0)
            m_normalState = saveState();
        m_clean = clean;
        menuWidget()->setVisible(!clean);
        statusBar()->setVisible(!clean);
        bottom->setVisible(!clean);
        m_horiz->setVisible(!clean);
        if (clean)
            dock->hide();
        if (m_leftDock)
            m_leftDock->setVisible(!clean && (m_meterMode.isEmpty() || m_meterMode == QLatin1String("SCOP")));
    };
    // A mode changed on the meter (or by another client) does not always restart its USB link.
    m_modePoll = new QTimer(this);
    m_modePoll->setInterval(2000);
    connect(m_modePoll, &QTimer::timeout, this, [this] {
        if (!m_online || m_leaving)
            return;
        emit wantLatestRequest(5, QStringLiteral("SYST:MODE?"), false, QStringLiteral("mode"));
        const bool recheck = m_parallel && ++m_parTick % 5 == 0; // turned off by another client
        if ((!m_parKnown && m_parAsks < 5) || recheck) { // or a reply lost in the connect burst
            ++m_parAsks;
            emit wantLatestRequest(6, QStringLiteral("SYST:PAR?"), false, QStringLiteral("par"));
        }
    });
    m_capTimer = new QTimer(this);
    m_capTimer->setInterval(3000);
    connect(m_capTimer, &QTimer::timeout, this, [this] {
        if (!m_online || ++m_capTries > 5) {
            m_capTimer->stop();
            return;
        }
        emit wantLatestRequest(4, QStringLiteral("SYST:CAP?"), false, QStringLiteral("cap"));
    });
    m_modeTimer = new QTimer(this);
    m_modeTimer->setSingleShot(true);
    connect(m_modeTimer, &QTimer::timeout, this, [this] {
        if (m_online && m_meterMode.isEmpty())
            setMeterMode(QStringLiteral("SCOP"));
    });
    auto *cleanKey = new QShortcut(QKeySequence(Qt::Key_F11), this);
    connect(cleanKey, &QShortcut::activated, this, cleanToggle);
    connect(m_view, &WaveView::cleanViewToggled, this, cleanToggle);
    auto *saveKey = new QShortcut(QKeySequence::Save, this);
    connect(saveKey, &QShortcut::activated, this, [this] {
        if (m_saveMenu->isEnabled() && m_stack->currentIndex() == 0)
            saveCsv(false);
    });

    // Device state model: the dock shows read-back values, its sets and
    // the ground tag drags go through the pump (set + read-back barrier).
    connect(m_pump, &FramePump::stateChanged, m_controls, &ControlDock::setState);
    connect(m_controls, &ControlDock::channelValue, m_pump, &FramePump::setChannelValue);
    // Trigger: dock + level tag drag -> pump; model -> view + status bar.
    connect(m_controls, &ControlDock::triggerValue, m_pump, &FramePump::setTriggerValue);
    connect(m_controls, &ControlDock::trigAlignChanged, m_pump, &FramePump::setTrigAlign);
    connect(m_controls, &ControlDock::triggerMidpoint, this, [this](int source) {
        // The meter has no SCPI for it: the middle of the shown frame's band.
        const ChannelFrame &cf = m_view->frame().ch[source - 1];
        if (!m_view->hasFrame() || !cf.valid || cf.v.isEmpty()) {
            statusBar()->showMessage(tr("50%: no %1 data yet").arg(theme::channelName(source - 1)), 4000);
            return;
        }
        float lo = cf.v.first(), hi = lo;
        for (float x : cf.v) {
            lo = qMin(lo, x);
            hi = qMax(hi, x);
        }
        for (float x : cf.vHi)
            hi = qMax(hi, x);
        // The pump lives in m_thread: queued to it, never called from the GUI thread.
        const double mid = (double(lo) + hi) / 2.0;
        QMetaObject::invokeMethod(
            m_pump, [p = m_pump, mid] { p->setTriggerValue(DeviceState::TLev, mid); },
            Qt::QueuedConnection);
    });
    connect(m_view, &WaveView::renderSincChanged, m_pump, &FramePump::setTrigAlignSinc);
    connect(m_controls, &ControlDock::cursorModeChanged, m_view, &WaveView::setCursorMode);
    connect(m_controls, &ControlDock::cursorChannelChanged, m_view, &WaveView::setCursorChannel);
    connect(m_view, &WaveView::cursorsChanged, m_controls, &ControlDock::setCursorReadout);
    connect(m_view, &WaveView::triggerLevelRequested, m_pump, [this](double v) {
        m_pump->setTriggerValue(DeviceState::TLev, v);
    });
    connect(m_pump, &FramePump::stateChanged, this, [this](const DeviceState &s) {
        applySwap(m_channels > 1 && (s.tele.known & (1 << DeviceState::YSwap)) && s.tele.swap);
        m_view->setMeterReduction((s.tele.known & (1 << DeviceState::YReduce)) ? s.tele.reduce : -1);
        m_view->setTrigger(s.trig.source, s.trig.level,
                           s.trig.known & (1 << DeviceState::TLev));
        setStatusTele(s.tele.srat, s.tele.mdep, s.tele.coreHz, s.tele.known);
        m_horiz->setRoll(s.tele.known & (1 << DeviceState::YRoll), s.tele.roll);
        m_meas->setCounter(s.tele.known & (1 << DeviceState::YFcnt), s.tele.fcnt,
                           (s.tele.known & (1 << DeviceState::YFqual)) ? s.tele.fqual : -1,
                           s.trig.source);
    });
    connect(m_horiz, &HorizBar::rollChanged, m_pump, &FramePump::setRoll);
    connect(m_view, &WaveView::channelOffsetRequested, m_pump,
            [this](int ch, double v) {
                m_pump->setChannelValue(ch, DeviceState::Offs, v);
            });
    connect(m_pump, &FramePump::frame, m_horiz,
            [this](const WaveFrame &f) {
                m_scal = f.scal;
                m_horiz->setHoriz(f.scal, f.pos);
            });

    // View-is-the-device: the wheel becomes TIM:SCAL, a drag a pan in
    // the record (running), or STAR/STOP re-fetches (stopped); coalesced
    // UI-lane groups in the pump. Render stats go to the console (debug
    // window).
    connect(m_view, &WaveView::scaleChangeRequested, m_pump,
            &FramePump::stepTimeScale);
    connect(m_view, &WaveView::viewShiftRequested, m_pump, &FramePump::setViewShift);
    connect(m_view, &WaveView::viewWindowChanged, m_pump,
            &FramePump::setViewWindow);
    connect(m_view, &WaveView::renderStats, this,
            [this](double fps, qreal ms, qreal drawMs) {
                onTraffic(QStringLiteral(". render %1 f/s, paint %2 ms, traces %3 ms")
                              .arg(fps, 0, 'f', 1)
                              .arg(ms, 0, 'f', 1)
                              .arg(drawMs, 0, 'f', 1));
            });
    m_thread->start();

    // Window layout, Reconnect and the last port (render options are
    // kept by WaveView itself, trace/*).
    {
        QSettings s;
        const QByteArray geometry = s.value(QStringLiteral("window/geometry")).toByteArray();
        if (geometry.isEmpty() || !restoreGeometry(geometry))
            setWindowState(windowState() | Qt::WindowMaximized); // first start: fill the screen
        restoreState(s.value(QStringLiteral("window/state")).toByteArray());
        dock->hide();
        auto syncLeftWidth = [this](bool collapsed) {
            const int w = collapsed ? 148 : 272;
            m_leftDock->setFixedWidth(w);
            resizeDocks({m_leftDock}, {w}, Qt::Horizontal);
        };
        auto placeControls = [this, syncLeftWidth](bool right) {
            addDockWidget(right ? Qt::RightDockWidgetArea : Qt::LeftDockWidgetArea, m_leftDock, Qt::Horizontal);
            m_controls->setOnRight(right);
            syncLeftWidth(m_controls->isCollapsed());
        };
        const bool right = s.value(QStringLiteral("ui/controlsRight"), false).toBool();
        m_rightAct->setChecked(right);
        connect(m_rightAct, &QAction::toggled, this, [placeControls](bool on) {
            QSettings().setValue(QStringLiteral("ui/controlsRight"), on);
            placeControls(on);
        });
        const bool collapsed = s.value(QStringLiteral("ui/controlsCollapsed"), false).toBool();
        m_controls->setCollapsed(collapsed);
        if (right || dockWidgetArea(m_leftDock) != Qt::LeftDockWidgetArea) placeControls(right);
        syncLeftWidth(collapsed);
        connect(m_controls, &ControlDock::collapsedChanged, this, [syncLeftWidth](bool c) {
            QSettings().setValue(QStringLiteral("ui/controlsCollapsed"), c);
            syncLeftWidth(c);
        });
        m_remoteWant = s.value(QStringLiteral("link/remote"), true).toBool();
        m_autoReAct->setChecked(s.value(QStringLiteral("link/reconnect"), true).toBool());
        m_parAct->setChecked(s.value(QStringLiteral("link/parallel"), false).toBool());
        m_allPortsAct->setChecked(s.value(QStringLiteral("link/allPorts"), false).toBool());
        for (const QString &t : s.value(QStringLiteral("link/wirelessTargets")).toStringList()) {
            const QString norm = ScpiClient::normalizeTarget(t);
            if (ScpiClient::isNetworkTarget(norm) && !m_wirelessTargets.contains(norm))
                m_wirelessTargets << norm;
        }
        connect(m_autoReAct, &QAction::toggled, this, [this](bool on) {
            if (on && !m_online && !m_userClose)
                m_reTimer->start();
        });
        connect(m_allPortsAct, &QAction::toggled, this, [this](bool on) {
            QSettings().setValue(QStringLiteral("link/allPorts"), on);
            refreshPorts();
        });
        const quint16 port = quint16(mcpPort > 0 ? mcpPort : s.value(QStringLiteral("mcp/port"), 8765).toInt());
        connect(m_mcpAct, &QAction::toggled, this, [this, port](bool on) {
            setMcp(on, port);
            QSettings().setValue(QStringLiteral("mcp/enabled"), m_mcpAct->isChecked()); // false if it failed
        });
        m_mcpAct->setText(tr("MCP server (port %1)").arg(port));
        if (mcpPort > 0 || s.value(QStringLiteral("mcp/enabled"), false).toBool()) {
            QSignalBlocker block(m_mcpAct);
            m_mcpAct->setChecked(true);
            setMcp(true, port);
        }
    }
    refreshPorts();
    {
        const QString last = QSettings().value(QStringLiteral("link/port")).toString();
        const int idx = last.isEmpty() ? -1 : m_ports->findData(last);
        if (idx >= 0)
            m_ports->setCurrentIndex(idx);
    }
    if (!m_cliPort.isEmpty()) {
        const int idx = m_ports->findData(m_cliPort);
        if (idx >= 0)
            m_ports->setCurrentIndex(idx);
    }
    // The port/target the command line named, else the only ZOYI meter (autoConnect), never another device.
    if (!m_cliPort.isEmpty() && m_ports->currentData().toString() == m_cliPort)
        QTimer::singleShot(250, this, &MainWindow::toggleConnect);
    else if (m_autoReAct->isChecked())
        QTimer::singleShot(250, this, [this] { autoConnect(); m_reTimer->start(); });
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_cal && m_cal->isVisible())
        m_cal->close(); // sends the scope settings back
    if (!m_forceQuit && !m_calWaited && m_cal && m_cal->restoring() && m_online) {
        m_calWaited = true; // one wait of up to 3 s for them
        QTimer::singleShot(3000, this, [this] { close(); });
        event->ignore();
        return;
    }
    // SYST:PAR OFF must reach the meter before the worker goes: onClosed (or 4 s) closes again.
    if (!m_forceQuit && (m_leaving || leaveParallel())) {
        if (!m_quitting)
            QTimer::singleShot(4000, this, [this] { m_forceQuit = true; close(); });
        m_quitting = m_userClose = true;
        m_reTimer->stop();
        event->ignore();
        return;
    }
    QSettings s;
    s.setValue(QStringLiteral("window/geometry"), saveGeometry());
    // Do not persist docks hidden by Clean view or DMM/GEN pages.
    if (!m_clean && m_stack->currentIndex() == 0)
        s.setValue(QStringLiteral("window/state"), saveState());
    else if (!m_normalState.isEmpty())
        s.setValue(QStringLiteral("window/state"), m_normalState);
    s.setValue(QStringLiteral("link/reconnect"), m_autoReAct->isChecked());
    s.setValue(QStringLiteral("link/parallel"), m_parAct->isChecked());
    if (!m_lastPort.isEmpty())
        s.setValue(QStringLiteral("link/port"), m_lastPort);
    m_userClose = true;
    m_reTimer->stop();
    m_modeTimer->stop();
    QMainWindow::closeEvent(event);
}

bool MainWindow::leaveParallel()
{
    // Only a parallel mode this app turned on (or may have: an unanswered ON); one found on
    // is another client's (a USBTMC script) and stays. OFF is always accepted when it is off.
    if (!m_online || !(m_parOurs || (m_parTried && !m_parKnown)))
        return false;
    emit wantPumpStop();
    emit wantLeave(QStringLiteral("SYST:PAR OFF")); // closes the port
    m_leaving = true;
    if (m_parTried && !m_parKnown)
        m_parOurs = true; // an unanswered ON: ours until a link reads 0
    m_parallel = m_parTried = false; // m_parOurs stays until a link reads 0: the OFF can be lost
    m_dmm->setPrefixed(false);
    m_mode->setEnabled(false);
    m_connect->setEnabled(false);
    m_connect->setText(tr("Disconnecting"));
    return true;
}

void MainWindow::switchMode(const QString &want)
{
    const int i = m_mode->findData(want);
    if (!m_online || i < 0 || want == m_meterMode)
        return;
    const bool wireless = ScpiClient::isNetworkTarget(m_port);
    if (oneSession() || wireless) { // one session for all modes: only the screen changes
        statusBar()->showMessage(tr("Switching the meter to %1").arg(m_mode->itemText(i)), 4000);
        m_modeWant = want;
        m_modeWantClock.start();
        emit wantSet(QStringLiteral("SYST:MODE %1").arg(want));
        emit wantLatestRequest(5, QStringLiteral("SYST:MODE?"), false, QStringLiteral("mode"));
        if (wireless)
            emit wantQuery(QStringLiteral("*IDN?"), ++m_cookie);
        return;
    }
    statusBar()->showMessage(tr("Switching the meter to %1, the USB link restarts")
                                 .arg(m_mode->itemText(i)),
                             6000);
    // The meter restarts its USB link for the new mode; Reconnect finds the new one and
    // SYST:MODE? picks the page.
    m_modeSwitching = true; // until this link closes
    emit wantModeSwitch(QStringLiteral("SYST:MODE %1").arg(want));
}

void MainWindow::updateRemote()
{
    if (!m_online || !m_caps.remote || m_meterMode.isEmpty())
        return;
    {
        const QSignalBlocker b(m_remoteAct);
        m_remoteAct->setChecked(m_remoteWant);
    }
    // Scope mode only: its message would cover the readings of the multimeter.
    const bool on = m_remoteWant && m_remoteHold == 0 && m_meterMode == QLatin1String("SCOP");
    if (on == m_remoteOn)
        return;
    m_remoteOn = on;
    emit wantSet(on ? QStringLiteral("SYST:REM ON") : QStringLiteral("SYST:REM OFF"));
}

int MainWindow::holdRemote(bool hold)
{
    const bool was = m_remoteOn;
    m_remoteHold = qMax(0, m_remoteHold + (hold ? 1 : -1));
    updateRemote();
    if (hold && was) {
        // A capture and its traces. A capture is up to 31 divisions long; from 100 ms/div on the
        // scope draws what there is of it four times a second.
        const int capture = m_scal < 0.1 * (1.0 - 1e-6) ? int(31000.0 * m_scal) : 250;
        m_screenReady.setRemainingTime(500 + capture);
    }
    return hold ? int(m_screenReady.remainingTime()) : 0;
}

void MainWindow::endShot()
{
    if (!m_shotHold)
        return;
    m_shotHold = false;
    m_shotTimer->stop();
    holdRemote(false);
}

MainWindow::Status MainWindow::mcpStatus() const
{
    Status st;
    st.online = m_online;
    st.port = m_port;
    st.idn = m_idn;
    st.mode = m_meterMode;
    st.parallel = m_parallel;
    st.keepsLink = m_caps.keepsLink;
    st.reconnect = m_autoReAct->isChecked();
    return st;
}

bool MainWindow::mcpSwitchMode(const QString &mode, QString *why)
{
    if (!m_online || !m_mode->isEnabled()) {
        *why = tr("The app cannot switch modes now (not connected, or a switch is under way).");
        return false;
    }
    switchMode(mode);
    return true;
}

bool MainWindow::mcpMeasurements(int ch, meas::Result &out, QString *why) const
{
    if (m_meterMode != QLatin1String("SCOP")) {
        *why = tr("The meter is not in scope mode.");
        return false;
    }
    return m_meas->shown(ch, out, why);
}

void MainWindow::setMcp(bool on, quint16 port)
{
    if (!on) {
        if (m_mcp && m_mcp->running())
            onTraffic(QStringLiteral(". MCP server stopped"));
        if (m_mcp)
            m_mcp->stop();
        return;
    }
    if (!m_mcp) {
        m_mcp = new McpServer(this, m_client, this);
        connect(m_client, &ScpiClient::response, m_mcp, &McpServer::onResponse);
        connect(m_client, &ScpiClient::rawResponse, m_mcp, &McpServer::onRawResponse);
        connect(m_client, &ScpiClient::closed, m_mcp, &McpServer::onLinkDown);
        connect(m_client, &ScpiClient::failed, m_mcp, &McpServer::onLinkDown);
        connect(m_mcp, &McpServer::log, this, &MainWindow::onTraffic);
    }
    QString why;
    if (m_mcp->start(port, &why)) {
        onTraffic(QStringLiteral(". MCP server on %1").arg(m_mcp->url()));
        return;
    }
    onTraffic(QStringLiteral("! MCP server: port %1: %2").arg(port).arg(why));
    QSignalBlocker block(m_mcpAct);
    m_mcpAct->setChecked(false);
}

void MainWindow::updateModeTip()
{
    const bool wireless = ScpiClient::isNetworkTarget(m_port);
    m_mode->setToolTip(wireless     ? tr("Switch meter mode (wireless link stays connected)")
                       : oneSession() ? tr("Switch meter mode (the USB link stays)")
                                    : tr("Switch meter mode. The USB connection restarts on a change"));
}

MainWindow::~MainWindow()
{
    m_thread->quit();
    m_thread->wait(2000);
    delete m_mcp; // its pending calls end now, while there is a window they can call back
    m_mcp = nullptr;
}

// macOS lists each serial device twice, as cu.X (call-out) and tty.X (dial-in), with the same
// USB ids. The tty.X twin would make one meter count as two.
static bool isDialInTwin(const QSerialPortInfo &p)
{
#ifdef Q_OS_MACOS
    return p.portName().startsWith(QLatin1String("tty."));
#else
    Q_UNUSED(p);
    return false;
#endif
}

void MainWindow::autoConnect()
{
    if (m_online || m_connecting || m_userClose || !m_autoReAct->isChecked()) {
        if (m_online || m_userClose || !m_autoReAct->isChecked())
            m_reTimer->stop();
        return;
    }
    // Check ZOYI USB ports first: if the user plugs the meter in over USB while a wireless
    // link is down, pick it up automatically (matching normal single-meter USB behavior).
    QStringList zoyi;
    for (const auto &p : QSerialPortInfo::availablePorts()) {
        if (!m_lastPort.isEmpty() && p.portName() == m_lastPort) {
            startConnect(m_lastPort);
            return;
        }
        if ((isZoyiPort(p) || isHantekPort(p)) && !isDialInTwin(p))
            zoyi << p.portName();
    }
    if (!zoyi.contains(m_autoTried))
        m_autoTried.clear(); // gone: try it again when it is back
    if (zoyi.size() == 1 && zoyi.first() != m_autoTried) {
        m_autoTried = zoyi.first();
        refreshPorts();
        const int idx = m_ports->findData(zoyi.first());
        if (idx >= 0)
            m_ports->setCurrentIndex(idx);
        startConnect(zoyi.first());
        return;
    }
    if (!m_lastPort.isEmpty() && ScpiClient::isNetworkTarget(m_lastPort)) {
        if (m_netReClock.isValid() && m_netReClock.elapsed() < 3000)
            return;
        m_netReClock.start();
        startConnect(m_lastPort);
        return;
    }
}

void MainWindow::refreshPorts()
{
    const QString keep = m_ports->currentData().toString();
    m_ports->clear();
    // ZOYI meters first; other ports only with Show all serial ports (or named on the command line).
    QList<QSerialPortInfo> ports;
    for (const auto &p : QSerialPortInfo::availablePorts())
        if (!isDialInTwin(p) || p.portName() == m_cliPort)
            ports << p;
    const auto zoyi = [](const QSerialPortInfo &p) {
        return isZoyiPort(p) || isHantekPort(p);
    };
    for (const auto &p : ports)
        if (zoyi(p)) {
            m_ports->addItem((isHantekPort(p) ? QStringLiteral("%1 - %2") : QStringLiteral("%1 - ZOYI %2"))
                                 .arg(p.portName(), p.description()),
                             p.portName());
            m_ports->setItemData(m_ports->count() - 1, true, Qt::UserRole + 1);
        }
    for (const auto &p : ports)
        if (!zoyi(p) && (m_allPortsAct->isChecked() || p.portName() == m_cliPort))
            m_ports->addItem(QStringLiteral("%1 - %2").arg(p.portName(), p.description()), p.portName());
    QStringList wireless = m_wirelessTargets;
    if (!m_cliPort.isEmpty() && ScpiClient::isNetworkTarget(m_cliPort) && !wireless.contains(m_cliPort))
        wireless.prepend(m_cliPort);
    for (const QString &w : wireless)
        if (ScpiClient::hasBluetoothSupport() || !ScpiClient::isBleTarget(w)) // a build without Bluetooth can't open it
            m_ports->addItem(ScpiClient::formatTargetLabel(w), w);
    if (m_ports->count() == 0)
        m_ports->addItem(m_allPortsAct->isChecked() ? tr("No serial ports") : tr("No meter found"), QString());
    m_ports->addItem(tr("Wireless..."), QString::fromLatin1(kWirelessItemData));
    const int idx = (keep.isEmpty() || keep == QLatin1String(kWirelessItemData)) ? -1 : m_ports->findData(keep);
    if (idx >= 0)
        m_ports->setCurrentIndex(idx);
}

void MainWindow::rememberWirelessTarget(const QString &target)
{
    const QString norm = ScpiClient::normalizeTarget(target);
    if (!ScpiClient::isNetworkTarget(norm))
        return;
    m_wirelessTargets.removeAll(norm);
    m_wirelessTargets.prepend(norm);
    while (m_wirelessTargets.size() > 6)
        m_wirelessTargets.removeLast();
    QSettings().setValue(QStringLiteral("link/wirelessTargets"), m_wirelessTargets);
}

void MainWindow::startConnect(const QString &target)
{
    if (target.isEmpty())
        return;
    if (ScpiClient::isNetworkTarget(target)) {
        m_connecting = true;
        m_connect->setText(tr("Cancel"));
        m_connect->setEnabled(true);
        m_connect->setProperty("cls", QStringLiteral("stop"));
        repolish(m_connect);
        m_ports->setEnabled(false);
        m_refresh->setEnabled(false);
        if (m_wirelessAct)
            m_wirelessAct->setEnabled(false);
        setChipState(QStringLiteral("wait"), tr("CONNECTING"));
        setLinkChip(QStringLiteral("#fbbf24"), ScpiClient::formatTargetLabel(target));
    }
    emit wantOpen(target);
}

void MainWindow::showWirelessDialog()
{
    if (m_online || m_connecting)
        return;
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Connect to OpenOSC Wireless Module"));
    auto *lay = new QVBoxLayout(&dlg);

    QString initScheme = QStringLiteral("ws");
    int initPort = 5026;
    if (!m_wirelessTargets.isEmpty()) {
        const QString &first = m_wirelessTargets.first();
        if (ScpiClient::isBleTarget(first)) {
#ifdef ZOYI_HAS_BLUETOOTH
            initScheme = QStringLiteral("ble");
#endif
        } else {
            const QUrl u(first);
            if (!u.scheme().isEmpty())
                initScheme = u.scheme().toLower();
            if (u.port() > 0)
                initPort = u.port();
        }
    }

    auto *topForm = new QFormLayout;
    auto *transportBox = new QComboBox(&dlg);
    transportBox->addItem(tr("WebSocket (port 5026, low-latency Wi-Fi)"), QStringLiteral("ws"));
    transportBox->addItem(tr("Raw TCP (port 5025, Wi-Fi / BLE bridge)"), QStringLiteral("tcp"));
#ifdef ZOYI_HAS_BLUETOOTH
    transportBox->addItem(tr("Bluetooth LE (direct, Nordic UART)"), QStringLiteral("ble"));
#endif
    const int initIdx = transportBox->findData(initScheme);
    transportBox->setCurrentIndex(initIdx >= 0 ? initIdx : 0);
    topForm->addRow(tr("Transport"), transportBox);
    lay->addLayout(topForm);

    auto *netPage = new QWidget(&dlg);
    auto *form = new QFormLayout(netPage);
    form->setContentsMargins(0, 0, 0, 0);

    auto *hostBox = new QComboBox(netPage);
    hostBox->setEditable(true);
    hostBox->setMinimumWidth(260);
    QStringList hosts;
    for (const QString &t : m_wirelessTargets) {
        if (ScpiClient::isBleTarget(t))
            continue;
        const QString h = QUrl(t).host();
        if (!h.isEmpty() && !hosts.contains(h))
            hosts << h;
    }
    for (const char *preset : {"openosc.local", "192.168.4.1", "127.0.0.1"}) {
        const QString h = QString::fromLatin1(preset);
        if (!hosts.contains(h))
            hosts << h;
    }
    hostBox->addItems(hosts);
    form->addRow(tr("Host / IP"), hostBox);

    auto *portSpin = new QSpinBox(netPage);
    portSpin->setRange(1, 65535);
    portSpin->setValue(initPort);
    form->addRow(tr("Port"), portSpin);
    lay->addWidget(netPage);

#ifdef ZOYI_HAS_BLUETOOTH
    auto *blePage = new QWidget(&dlg);
    auto *bleLay = new QVBoxLayout(blePage);
    bleLay->setContentsMargins(0, 0, 0, 0);

    auto *bleBar = new QHBoxLayout;
    auto *scanBtn = new QPushButton(tr("Scan"), blePage);
    auto *allBleBox = new QCheckBox(tr("Show all BLE devices"), blePage);
    auto *bleStatus = new QLabel(blePage);
    bleStatus->setProperty("cls", QStringLiteral("dim"));
    bleBar->addWidget(scanBtn);
#ifdef ZOYI_HAS_WINRT_BLE
    auto *btSettingsBtn = new QPushButton(tr("Bluetooth Settings..."), blePage);
    btSettingsBtn->setToolTip(tr("Open Windows Bluetooth settings to pair the meter using its 6-digit BLE PIN"));
    connect(btSettingsBtn, &QPushButton::clicked, &dlg, [] {
        QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:bluetooth")));
    });
    bleBar->addWidget(btSettingsBtn);
#endif
    bleBar->addWidget(allBleBox);
    bleBar->addStretch(1);
    bleBar->addWidget(bleStatus);
    bleLay->addLayout(bleBar);

    auto *bleList = new QListWidget(blePage);
    bleList->setMinimumHeight(130);
    bleLay->addWidget(bleList);
    lay->addWidget(blePage);

    auto *bleScan = new BleScanner(&dlg);
    QList<BleDevice> discovered;

    auto rebuildBleList = [this, bleList, allBleBox, &discovered]() {
        const QString prev = bleList->currentItem()
                                 ? bleList->currentItem()->data(Qt::UserRole).toString()
                                 : QString();
        bleList->clear();
        QStringList seenIds;
        for (const BleDevice &info : discovered) {
            const bool isOpenOsc = info.hasNus
                                   || info.name.contains(QLatin1String("OpenOSC"), Qt::CaseInsensitive);
            if (!allBleBox->isChecked() && !isOpenOsc)
                continue;
            if (info.id.isEmpty())
                continue;
            seenIds << info.id.toLower();
            const QString target = ScpiClient::makeBleTarget(info.id, info.name);
            QString label = info.name.isEmpty() ? info.id : QStringLiteral("%1  (%2)").arg(info.name, info.id);
            if (info.rssi < 0)
                label += QStringLiteral("  [%1 dBm]").arg(info.rssi);
            auto *item = new QListWidgetItem(label, bleList);
            item->setData(Qt::UserRole, target);
            if (target == prev)
                bleList->setCurrentItem(item);
        }
        for (const QString &t : m_wirelessTargets) {
            QString id, name;
            if (!ScpiClient::parseBleTarget(t, id, name) || seenIds.contains(id.toLower()))
                continue;
            const QString label = name.isEmpty()
                                      ? QStringLiteral("%1  (saved)").arg(id)
                                      : QStringLiteral("%1  (%2, saved)").arg(name, id);
            auto *item = new QListWidgetItem(label, bleList);
            item->setData(Qt::UserRole, t);
            if (t == prev)
                bleList->setCurrentItem(item);
        }
        if (!bleList->currentItem() && bleList->count() > 0)
            bleList->setCurrentRow(0);
    };

    auto startBleScan = [bleScan, scanBtn, bleStatus, &discovered, rebuildBleList]() {
        if (bleScan->isActive())
            bleScan->stop();
        discovered.clear();
        rebuildBleList();
        scanBtn->setEnabled(false);
        bleStatus->setText(tr("Scanning..."));
        bleScan->start(10000);
    };

    connect(scanBtn, &QPushButton::clicked, &dlg, startBleScan);
    connect(allBleBox, &QCheckBox::toggled, &dlg, rebuildBleList);
    connect(bleList, &QListWidget::itemDoubleClicked, &dlg, [&dlg](QListWidgetItem *) {
        dlg.accept();
    });
    connect(bleScan, &BleScanner::deviceFound, &dlg,
            [&discovered, rebuildBleList](const BleDevice &info) {
                if (info.id.isEmpty())
                    return;
                for (int i = 0; i < discovered.size(); ++i) {
                    if (discovered.at(i).id.compare(info.id, Qt::CaseInsensitive) == 0) {
                        // Merge: advertisement packet carries NUS UUID, scan response carries name.
                        if (!info.name.isEmpty())
                            discovered[i].name = info.name;
                        if (info.hasNus)
                            discovered[i].hasNus = true;
                        if (info.rssi < 0)
                            discovered[i].rssi = info.rssi;
                        rebuildBleList();
                        return;
                    }
                }
                discovered.append(info);
                rebuildBleList();
            });
    connect(bleScan, &BleScanner::finished, &dlg,
            [scanBtn, bleStatus, bleList]() {
                scanBtn->setEnabled(true);
                bleStatus->setText(bleList->count() > 0
                                       ? tr("%1 device(s) listed").arg(bleList->count())
                                       : tr("No OpenOSC BLE device found"));
            });
    connect(bleScan, &BleScanner::errorOccurred, &dlg,
            [scanBtn, bleStatus](const QString &err) {
                scanBtn->setEnabled(true);
                bleStatus->setText(err);
            });
#endif

    auto *note = new QLabel(&dlg);
    note->setWordWrap(true);
    note->setProperty("cls", QStringLiteral("dim"));
    lay->addWidget(note);

    auto syncModeUi = [&]() {
        const QString scheme = transportBox->currentData().toString();
        const bool isBle = scheme == QLatin1String("ble");
        netPage->setVisible(!isBle);
#ifdef ZOYI_HAS_BLUETOOTH
        blePage->setVisible(isBle);
        if (isBle) {
#ifdef ZOYI_HAS_WINRT_BLE
            note->setText(
                tr("Enable Bluetooth LE on the meter (Settings -> Wireless Module). "
                   "Before connecting for the first time on Windows, pair the meter in "
                   "Bluetooth Settings using the 6-digit BLE PIN shown on the meter."));
#else
            note->setText(
                tr("Enable Bluetooth LE on the meter (Settings -> Wireless Module). "
                   "When pairing for the first time, enter the 6-digit BLE PIN shown on the meter."));
#endif
            rebuildBleList();
            if (!bleScan->isActive() && discovered.isEmpty())
                startBleScan();
        } else {
            if (bleScan->isActive())
                bleScan->stop();
            note->setText(
                tr("Enable Wi-Fi SCPI on the meter (Settings -> Wireless Module). "
                   "WebSocket enables low-latency Wi-Fi in Station mode."));
        }
#else
        note->setText(
            tr("Enable Wi-Fi SCPI on the meter (Settings -> Wireless Module). "
               "WebSocket enables low-latency Wi-Fi in Station mode. "
               "For Bluetooth LE on this build, run OpenOSC's ble_scpi.py bridge and connect to 127.0.0.1:5025 (Raw TCP)."));
#endif
        if (scheme == QLatin1String("ws") && portSpin->value() == 5025)
            portSpin->setValue(5026);
        else if (scheme == QLatin1String("tcp") && portSpin->value() == 5026)
            portSpin->setValue(5025);
        dlg.adjustSize();
    };

    connect(transportBox, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg,
            [syncModeUi](int) { syncModeUi(); });

    auto *btns = new QHBoxLayout;
    if (!m_wirelessTargets.isEmpty()) {
        auto *clearBtn = new QPushButton(tr("Clear history"), &dlg);
        connect(clearBtn, &QPushButton::clicked, &dlg, [this, clearBtn] {
            m_wirelessTargets.clear();
            QSettings().remove(QStringLiteral("link/wirelessTargets"));
            refreshPorts();
            clearBtn->setEnabled(false);
        });
        btns->addWidget(clearBtn);
    }
    btns->addStretch(1);
    auto *cancelBtn = new QPushButton(tr("Cancel"), &dlg);
    auto *okBtn = new QPushButton(tr("Connect"), &dlg);
    okBtn->setProperty("cls", QStringLiteral("primary"));
    okBtn->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    btns->addWidget(cancelBtn);
    btns->addWidget(okBtn);
    lay->addLayout(btns);

    syncModeUi();

    const int res = dlg.exec();
#ifdef ZOYI_HAS_BLUETOOTH
    if (bleScan->isActive())
        bleScan->stop();
#endif
    if (res != QDialog::Accepted) {
        // Restore selection if the user clicked "Wireless..." in the combo box and cancelled.
        if (m_ports->currentData().toString() == QLatin1String(kWirelessItemData))
            m_ports->setCurrentIndex(0);
        return;
    }

    const QString scheme = transportBox->currentData().toString();
    QString target;
#ifdef ZOYI_HAS_BLUETOOTH
    if (scheme == QLatin1String("ble")) {
        if (!bleList->currentItem())
            return;
        target = bleList->currentItem()->data(Qt::UserRole).toString();
        if (target.isEmpty())
            return;
    } else
#endif
    {
        QString host = hostBox->currentText().trimmed();
        if (host.isEmpty())
            return;
        if (ScpiClient::isNetworkTarget(host)) {
            target = ScpiClient::normalizeTarget(host);
        } else {
            int port = portSpin->value();
            // If the user typed host:port directly, use that port instead of duplicating it.
            const int colon = host.lastIndexOf(QLatin1Char(':'));
            if (colon > 0 && colon + 1 < host.size() && host.indexOf(QLatin1Char(':')) == colon) {
                bool ok = false;
                const int parsed = host.mid(colon + 1).toInt(&ok);
                if (ok && parsed > 0 && parsed <= 65535) {
                    host = host.left(colon).trimmed();
                    port = parsed;
                }
            }
            if (host.isEmpty())
                return;
            const QString hostFmt = host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['))
                                        ? QStringLiteral("[%1]").arg(host)
                                        : host;
            target = scheme == QLatin1String("ws")
                         ? QStringLiteral("ws://%1:%2/scpi").arg(hostFmt).arg(port)
                         : QStringLiteral("tcp://%1:%2").arg(hostFmt).arg(port);
        }
    }
    rememberWirelessTarget(target);
    refreshPorts();
    const int idx = m_ports->findData(target);
    if (idx >= 0)
        m_ports->setCurrentIndex(idx);
    m_userClose = false;
    m_reTimer->stop();
    startConnect(target);
}

void MainWindow::toggleConnect()
{
    if (m_online) {
        m_userClose = true;
        m_reTimer->stop();
        if (!leaveParallel())
            emit wantClose();
        return;
    }
    if (m_connecting) {
        m_userClose = true;
        m_reTimer->stop();
        emit wantClose();
        return;
    }
    const QString port = m_ports->currentData().toString();
    if (port == QLatin1String(kWirelessItemData)) {
        showWirelessDialog();
        return;
    }
    if (port.isEmpty())
        return;
    m_userClose = false;
    m_reTimer->stop();
    startConnect(port);
}

void MainWindow::onOpened(const QString &port)
{
    m_online = true;
    m_connecting = false;
    if (port != m_lastPort)
        m_parOurs = false; // another meter: a parallel mode found there is not ours
    m_port = port;
    if (ScpiClient::isNetworkTarget(port)) {
        // If a name-only ble://<name> target resolved to ble://<addr>?name=<name>, replace the old name entry.
        QString bleId, bleName;
        if (ScpiClient::parseBleTarget(port, bleId, bleName) && !bleName.isEmpty())
            m_wirelessTargets.removeAll(ScpiClient::makeBleTarget(bleName));
        rememberWirelessTarget(port);
        refreshPorts();
        const int idx = m_ports->findData(port);
        if (idx >= 0)
            m_ports->setCurrentIndex(idx);
    }
    m_connect->setText(tr("Disconnect"));
    m_connect->setEnabled(true);
    m_connect->setProperty("cls", QStringLiteral("stop"));
    repolish(m_connect);
    m_ports->setEnabled(false);
    m_refresh->setEnabled(false);
    if (m_wirelessAct)
        m_wirelessAct->setEnabled(false);
    setChipState(QStringLiteral("ok"), tr("ONLINE"));
    setLinkChip(QStringLiteral("#4ade80"), ScpiClient::formatTargetLabel(port));
    m_shotAct->setEnabled(true);
    m_remoteAct->setEnabled(true);
    m_deviceAct->setEnabled(true);
    m_mode->setEnabled(true);
    m_lastPort = port;
    m_autoTried.clear();
    m_userClose = false;
    m_reTimer->stop();
    QSettings().setValue(QStringLiteral("link/port"), port);
    emit wantQuery(QStringLiteral("*IDN?"), ++m_cookie);
    emit wantRequest(2, QStringLiteral("SYST:REM?"), false);
    // 5: the mode picks the page and whether the scope pump runs. Firmware
    // with no SYST:MODE? (or a lost reply): scope after 2.5 s.
    m_meterMode.clear();
    emit wantRequest(3, QStringLiteral("SYST:MODE?"), false);
    m_parallel = m_parTried = m_parKnown = false; // m_parOurs survives a lost link
    m_parAsks = 1;
    m_parZeros = m_parTick = 0;
    m_dmm->setPrefixed(false);
    updateModeTip();
    emit wantRequest(6, QStringLiteral("SYST:PAR?"), false); // even with the option off: it may be on
    m_modeTimer->start(2500);
    // 4: what the firmware serves, in any mode (the pump probes it only in scope mode);
    // asked again every 3 s until it answers (a reply lost in the connect burst).
    m_capTries = 0;
    emit wantLatestRequest(4, QStringLiteral("SYST:CAP?"), false, QStringLiteral("cap"));
    m_capTimer->start();
    m_modePoll->setInterval(ScpiClient::isNetworkTarget(port) ? 5000 : 2000);
    m_modePoll->start();
}

void MainWindow::onClosed()
{
    m_online = false;
    m_connecting = false;
    m_idn.clear();
    m_capsModel.clear();
    m_dmm->resetRefused(); // the next meter may have them
    if (m_cal) {
        m_cal->setLink(false, QString());
        m_cal->setCalCaps({});
    }
    m_port.clear();
    m_modeTimer->stop();
    m_connect->setText(tr("Connect"));
    m_connect->setEnabled(true);
    m_connect->setProperty("cls", QStringLiteral("primary"));
    repolish(m_connect);
    m_ports->setEnabled(true);
    m_refresh->setEnabled(true);
    if (m_wirelessAct)
        m_wirelessAct->setEnabled(true);
    setChipState(QStringLiteral("stop"), tr("OFFLINE"));
    setLinkChip(QStringLiteral("#64748b"), tr("not connected"));
    m_remoteAct->setChecked(false);
    m_remoteOn = m_shotHold = false; // closing the port ends it
    m_remoteHold = 0;
    m_shotTimer->stop();
    const bool onScope = m_stack->currentIndex() == 0;
    for (QPushButton *b : {m_run, m_arm, m_center, m_force, m_autoscale}) {
        b->setEnabled(false);
        b->setVisible(onScope);
    }
    m_saveMenu->setEnabled(false);
    m_shotAct->setEnabled(false);
    m_remoteAct->setEnabled(false);
    m_deviceAct->setEnabled(false);
    m_mode->setEnabled(false);
    m_meterMode.clear();
    m_dmm->setActive(false);
    m_gen->setActive(false);
    m_capTimer->stop();
    m_modePoll->stop();
    m_modeSwitching = false;
    if (m_parTried && !m_parKnown)
        m_parOurs = true; // an unanswered ON (it can re-enumerate the meter): ours on the next link
    m_parallel = m_parTried = m_parKnown = m_leaving = false;
    m_modeWant.clear();
    m_dmm->setPrefixed(false);
    updateModeTip();
    m_analysis->reset();
    m_analysisAct->setEnabled(false);
    m_decoder->reset();
    m_menus->reset();
    m_menusAct->setEnabled(false);
    m_capsShown.clear();
    if (!m_userClose && m_autoReAct->isChecked())
        m_reTimer->start();
    if (m_quitting)
        QTimer::singleShot(0, this, &QWidget::close);
    m_controls->setOnline(false);
    m_horiz->setOnline(false);
    m_meas->setOnline(false);
    applySwap(false);
    applyBoard(DeviceCaps{});
    m_view->resetPan();
    m_view->setTrigger(1, 0.0, false);
    m_statLed->setText(QStringLiteral("<span style=\"color:#64748b\">&#9679;</span>"));
    m_statTrig->setText(tr("offline"));
    m_statAcq->clear();
    m_statCore->clear();
}

void MainWindow::applySwap(bool on)
{
    if (on == theme::channelsSwapped())
        return;
    theme::setChannelsSwapped(on);
    m_controls->relabelChannels();
    m_meas->relabel();
    m_view->channelsRelabeled(); // the strip follows through its own poll
    m_decoder->channelsRelabeled(); // CH1 and CH2 are the other inputs now
}

// One input (ZT702S): CH1 alone, no swap; CH2, X-Y, Bode and the other shapes greyed out with the reason.
void MainWindow::applyBoard(const DeviceCaps &caps)
{
    m_caps = caps;
    const int channels = m_channels = caps.channels;
    // The guide is written for the ZOYI models.
    m_calAct->setEnabled(caps.model.isEmpty() || caps.model.startsWith(QLatin1String("ZT")));
    m_remoteAct->setToolTip(caps.remote ? tr("The scope does not draw the traces on its own screen, which gives more frames "
                                             "a second, and locks its keys. On in scope mode only")
                                        : QString());
    updateRemote();
    updateModeTip();
    if (channels < 2)
        applySwap(false);
    m_controls->setCaps(caps);
    m_horiz->setCaps(caps);
    m_view->setCaps(caps);
    m_meas->setChannels(channels);
    m_view->setXyAllowed(channels > 1);
    m_gen->setGenerator(caps);
    m_decoder->setChannels(channels);
    m_analysis->setBodeReason(channels < 2 ? tr("Bode needs a sine generator and CH2: the ZT702S has neither") : QString());
}

void MainWindow::setStatusTele(double srat, int mdep, double coreHz, int known)
{
    QStringList acq;
    if ((known & (1 << DeviceState::YSrat)) && srat > 0.0) {
        const double a = srat;
        acq << (a >= 1e6   ? QStringLiteral("%1 MS/s").arg(a / 1e6, 0, 'f', 1)
                : a >= 1e3 ? QStringLiteral("%1 kS/s").arg(a / 1e3, 0, 'f', 1)
                           : QStringLiteral("%1 S/s").arg(a, 0, 'f', 0));
    }
    if ((known & (1 << DeviceState::YMdep)) && mdep > 0)
        acq << (mdep >= 1024 && mdep % 1024 == 0 ? QStringLiteral("%1K").arg(mdep / 1024)
                                                 : QString::number(mdep))
                   + tr(" pts");
    if ((known & (1 << DeviceState::YSrat)) && srat > 0.0)
        acq << fmt::seconds(1.0 / srat) + tr("/pt");
    m_statAcq->setText(acq.join(QStringLiteral(", ")));
    if (known & (1 << DeviceState::YPerf)) {
        // The ZT702S's AT32 runs at 240 MHz; the ZT703S/ZT706S need their 200 MHz profile.
        const bool ok = std::abs(coreHz - (m_capsModel == QLatin1String("ZT702S") ? 240e6 : 200e6)) <= 0.5;
        m_statCore->setText(QStringLiteral("core <b style=\"color:%1\">%2 MHz</b>")
                                .arg(ok ? QStringLiteral("#e2e8f0") : QStringLiteral("#f87171"))
                                .arg(coreHz / 1e6, 0, 'f', 0));
    } else {
        m_statCore->clear();
    }
}

void MainWindow::onAcqStatus(const QString &stat)
{
    if (!m_online)
        return;
    // TRIG:STAT? -> chip states. AUTO = Auto sweep running untriggered.
    m_acqRunning = !stat.startsWith(QLatin1String("STOP"));
    if (stat.startsWith(QLatin1String("TD")))
        setChipState(QStringLiteral("ok"), tr("TRIGGERED"));
    else if (stat.startsWith(QLatin1String("WAIT")))
        setChipState(QStringLiteral("wait"), tr("WAITING"));
    else if (stat.startsWith(QLatin1String("AUTO")))
        setChipState(QStringLiteral("wait"), tr("AUTO"));
    else if (stat.startsWith(QLatin1String("RUN")))
        setChipState(QStringLiteral("ok"), tr("RUNNING"));
    else if (stat.startsWith(QLatin1String("ROLL")))
        setChipState(QStringLiteral("ok"), tr("ROLL")); // Pump-made state
    else
        setChipState(QStringLiteral("stop"), tr("STOP"));
    // Status bar: LED green when triggered, amber waiting/auto, gray else.
    const QString led = stat.startsWith(QLatin1String("TD"))      ? QStringLiteral("#4ade80")
                        : stat.startsWith(QLatin1String("WAIT"))
                                || stat.startsWith(QLatin1String("AUTO"))
                            ? QStringLiteral("#fbbf24")
                            : QStringLiteral("#64748b");
    m_statLed->setText(QStringLiteral("<span style=\"color:%1\">&#9679;</span>").arg(led));
    m_statTrig->setText(QStringLiteral("<b>%1</b>").arg(m_chip->text()));
    const QString cls = m_acqRunning ? QStringLiteral("primary") : QStringLiteral("stop");
    const QString text = stat.startsWith(QLatin1String("WAIT")) ? tr("Armed")
                         : m_acqRunning                        ? tr("Run")
                                                               : tr("Stopped");
    if (m_run->text() != text || m_run->property("cls").toString() != cls) {
        m_run->setText(text);
        m_run->setProperty("cls", cls);
        repolish(m_run);
    }
}

void MainWindow::onFailed(const QString &what)
{
    m_connecting = false;
    if (!m_online) {
        m_connect->setText(tr("Connect"));
        m_connect->setEnabled(true);
        m_connect->setProperty("cls", QStringLiteral("primary"));
        repolish(m_connect);
        m_ports->setEnabled(true);
        m_refresh->setEnabled(true);
        if (m_wirelessAct)
            m_wirelessAct->setEnabled(true);
    }
    setChipState(QStringLiteral("wait"), tr("ERROR"));
    setLinkChip(QStringLiteral("#f87171"), tr("link error"));
    const QString w = what.toLower();
    const bool denied = w.contains(QLatin1String("denied"));
#ifdef Q_OS_WIN
    const bool busy = denied || w.contains(QLatin1String("busy")) || w.contains(QLatin1String("in use"));
#else
    // Unix: denied is the device node's permissions; Qt says "locking" when another program has it.
    const bool busy = w.contains(QLatin1String("busy")) || w.contains(QLatin1String("in use"))
                      || w.contains(QLatin1String("lock"));
    if (denied && !busy)
        statusBar()->showMessage(tr("No permission for the port: add your user to the dialout group (see README)"), 15000);
    else
#endif
        statusBar()->showMessage(busy ? tr("Port in use by another program") : what, 8000);
    if (!m_userClose && m_autoReAct->isChecked())
        m_reTimer->start();
}

void MainWindow::onPumpReply(int tag, const QString &text, const QByteArray &raw)
{
    if (tag == 1) {
        endShot(); // before the file dialog
        saveScreenshot(raw);
    } else if (tag == 2) {
        if (m_caps.remote)
            return; // the action is the choice there
        const QSignalBlocker block(m_remoteAct);
        m_remoteAct->setChecked(text.startsWith(QLatin1Char('1')));
    } else if (tag == 3) {
        const QString t = text.trimmed().toUpper();
        if (t.startsWith(QLatin1String("DMM")))
            setMeterMode(QStringLiteral("DMM"));
        else if (t.startsWith(QLatin1String("GEN")))
            setMeterMode(QStringLiteral("GEN"));
        else
            setMeterMode(QStringLiteral("SCOP"));
    } else if (tag == 5) {
        // The 2 s poll: only a clear answer moves the page (a NAN or a stray line does not).
        const QString t = text.trimmed().toUpper();
        if (t == QLatin1String("SCOP") || t == QLatin1String("DMM") || t == QLatin1String("GEN")) {
            setMeterMode(t);
            if (t == m_modeWant || (!m_modeWant.isEmpty() && m_modeWantClock.elapsed() > 10000)) // DMM power-on waits
                m_modeWant.clear();
            if (!m_modeSwitching && m_modeWant.isEmpty()) { // a switch that never reached the meter: show the real mode
                const QSignalBlocker b(m_mode);
                m_mode->setCurrentIndex(qMax(0, m_mode->findData(t)));
            }
        }
    } else if (tag == 6) {
        if (m_leaving)
            return; // a late reply must not send SYST:PAR ON again
        const QString t = text.trimmed();
        if (t == QLatin1String("1")) { // on (by us, or left on): follow it whatever the option says
            m_parKnown = true;
            if (!m_parallel)
                onTraffic(QStringLiteral(". parallel mode: mode changes keep the link"));
            m_parallel = true;
            m_parOurs = m_parOurs || m_parTried; // ours, on this link or a lost one (else found on)
            m_dmm->setPrefixed(true); // unprefixed DMM commands follow the session's profile only
            updateModeTip();
        } else if (t == QLatin1String("0")) {
            if (m_parallel) { // turned off elsewhere: a later ON is not ours
                m_parallel = m_parOurs = false;
                m_parKnown = true;
                m_dmm->setPrefixed(false);
                updateModeTip();
                onTraffic(QStringLiteral(". parallel mode off"));
                return;
            }
            if (m_parTried && ++m_parZeros < 3)
                return; // a reply to an ask sent before our ON; the poll asks again
            if (m_parTried || !m_parAct->isChecked()) {
                m_parKnown = true; // off, or our ON was refused
                m_parOurs = false;
                return;
            }
            // From the DMM profile the meter may re-enumerate: only with auto-reconnect to follow.
            // Mode not known yet: the 2 s poll asks again.
            if (m_meterMode.isEmpty())
                return;
            if (m_meterMode != QLatin1String("SCOP") && !m_autoReAct->isChecked()) {
                m_parKnown = true;
                m_parOurs = false;
                return;
            }
            m_parTried = true;
            m_parAsks = 1; // the poll retries the re-ask too
            m_parZeros = 0;
            emit wantSet(QStringLiteral("SYST:PAR ON"));
            emit wantRequest(6, QStringLiteral("SYST:PAR?"), false);
        } else if (!m_parKnown) {
            m_parKnown = true; // NAN: not served (the client drains its -113 itself)
        }
    } else if (tag == 4) {
        DeviceCaps caps;
        caps.parseCap(text);
        if (caps.cap) { // else the retry asks again; a stray line must not undo the pump's caps
            m_capTimer->stop();
            onCaps(caps);
        } else if (text.trimmed() == QLatin1String("NAN")) {
            m_capTimer->stop(); // not served: firmware without SYST:CAP? may still have SYST:CAL
            emit wantRequest(7, QStringLiteral("SYST:CAL:STAT?"), false);
        }
    } else if (tag == 7) {
        // "kind,state,result,percent,run...": the zero and gain starts are served.
        static const QRegularExpression kStat(QStringLiteral("^[A-Z]+,[A-Z]+,"));
        if (m_cal && kStat.match(text.trimmed()).hasMatch())
            m_cal->setCalCaps({QStringLiteral("ZERO"), QStringLiteral("GAIN")});
    } else if (tag >= DmmPanel::kTagFirst && tag <= DmmPanel::kTagLast) {
        m_dmm->onReply(tag, text);
    } else if (tag >= GenPanel::kTagFirst && tag <= GenPanel::kTagLast) {
        m_gen->onReply(tag, text);
    } else if ((tag >= AnalysisPanel::kTagFirst && tag <= AnalysisPanel::kTagLast)
               || (tag >= AnalysisPanel::kSetupFirst && tag <= AnalysisPanel::kSetupLast)) {
        m_analysis->onReply(tag, text, raw);
    } else if (tag >= MenuPanel::kTagFirst && tag <= MenuPanel::kTagLast) {
        m_menus->onReply(tag, text);
    } else if (tag >= CalWizard::kTagFirst && tag <= CalWizard::kTagLast) {
        m_cal->onReply(tag, text, raw);
    } else if (tag >= 60 && tag < 60 + m_infoVals.size()) {
        // ", " so the label can wrap the long comma lists (PERF, BOOT).
        QString t = text;
        t.replace(QLatin1Char(','), QLatin1String(", "));
        m_infoVals.at(tag - 60)->setText(t.isEmpty() ? QStringLiteral("--") : t);
        if (m_info)
            m_info->adjustSize(); // grow for the wrapped lines

    }
}

void MainWindow::onCaps(const DeviceCaps &caps)
{
    if (caps.cap)
        applyBoard(caps);
    m_analysis->setAvailable(caps.spec, caps.bode, caps.bodeCtl);
    const auto has = [&caps](const char *kind) { return caps.data.contains(QLatin1String(kind)); };
    m_menus->setAvailable(has("CONT"), has("MENU"), has("LOOKS"), m_channels);
    m_menusAct->setEnabled(has("CONT"));
    updateMenus();
    m_analysisAct->setEnabled(caps.spec || caps.bode);
    if (caps.cap)
        m_capsModel = caps.model;
    if (m_cal)
        m_cal->setCalCaps(caps.cal);
    if (caps.cap && caps.model + caps.fw != m_capsShown) {
        m_capsShown = caps.model + caps.fw;
        const QString firmware = m_idn.isEmpty() ? QStringLiteral("OpenOSC") : m_idn.section(QLatin1Char(','), 0, 0);
        statusBar()->showMessage(tr("%1, %2 %3").arg(caps.model, firmware, caps.fw), 6000);
    }
    updateAnalysis();
}

void MainWindow::updateAnalysis()
{
    if (m_cal)
        m_cal->setLink(m_online && m_meterMode == QLatin1String("SCOP"),
                       !m_capsModel.isEmpty()                        ? m_capsModel
                       : m_idn.contains(QLatin1String("ZT703S"))     ? QStringLiteral("ZT703S")
                       : m_idn.contains(QLatin1String("ZT706S"))     ? QStringLiteral("ZT706S")
                                                                     : QString());
    if (!m_analysis)
        return;
    m_analysis->setActive(m_online && m_meterMode == QLatin1String("SCOP") && m_analysisShown
                          && m_analysisAct->isEnabled());
}

void MainWindow::updateMenus()
{
    if (m_menus)
        m_menus->setActive(m_online && m_menusShown && m_menusAct->isEnabled());
}

void MainWindow::setMeterMode(const QString &mode)
{
    m_modeTimer->stop();
    if (!m_online || mode == m_meterMode)
        return;
    const bool scope = mode == QLatin1String("SCOP");
    if (!scope && !m_clean && m_stack->currentIndex() == 0)
        m_normalState = saveState();
    m_meterMode = mode;
    {
        const QSignalBlocker b(m_mode);
        m_mode->setCurrentIndex(qMax(0, m_mode->findData(mode)));
    }
    // Scope-only buttons are hidden on the DMM and GEN pages, not just
    // disabled: the QSS primary style made a disabled Run look live (test
    // pass 1, bug 3) and the bar ran out of room (bug 2).
    for (QPushButton *b : {m_run, m_arm, m_center, m_force, m_autoscale}) {
        b->setEnabled(scope);
        b->setVisible(scope);
    }
    m_saveMenu->setEnabled(scope);
    m_controls->setOnline(scope);
    m_horiz->setOnline(scope);
    m_leftDock->setVisible(scope);
    m_dmm->setActive(mode == QLatin1String("DMM"));
    m_gen->setActive(mode == QLatin1String("GEN"));
    m_stack->setCurrentIndex(scope ? 0 : mode == QLatin1String("DMM") ? 1 : 2);
    updateAnalysis();
    updateRemote();
    if (m_menus)
        m_menus->refresh(); // rows come and go with the mode
    if (scope) {
        m_view->resetPan(); // FramePump::start() resets m_viewShift to 0
        emit wantPumpStart();
    } else {
        emit wantPumpStop(); // the link may have stayed up: no scope traffic in DMM/GEN
        setChipState(QStringLiteral("ok"), mode == QLatin1String("DMM") ? tr("DMM") : tr("GEN"));
        m_statTrig->setText(QStringLiteral("<b>%1</b>").arg(m_chip->text()));
    }
}

void MainWindow::saveCsv(bool whole)
{
    if (whole ? !m_view->hasRecord() : !m_view->hasFrame()) {
        statusBar()->showMessage(whole ? tr("No whole record fetched yet") : tr("No frame yet"),
                                 6000);
        return;
    }
    const WaveFrame f = whole ? m_view->record() : m_view->frame(); // copy: frames keep coming
    // One time column when the channels share their sampling (always the
    // case for one SNAP lease), one per channel otherwise.
    QList<int> chans;
    for (int c = 0; c < 2; ++c)
        if (f.ch[c].valid && !f.ch[c].v.isEmpty())
            chans << c;
    if (chans.isEmpty()) {
        statusBar()->showMessage(tr("The frame holds no channel data"), 6000);
        return;
    }
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString def = QDir(dir).filePath(
        QStringLiteral("zoyi_%1_%2.csv")
            .arg(whole ? QStringLiteral("record") : QStringLiteral("frame"),
                 QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))));
    const QString path = QFileDialog::getSaveFileName(
        this, whole ? tr("Save whole record") : tr("Save shown frame"), def, tr("CSV (*.csv)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        statusBar()->showMessage(tr("Could not write %1").arg(path), 8000);
        return;
    }
    QTextStream out(&file);
    const ChannelFrame &a = f.ch[chans.first()];
    bool shared = true;
    for (int c : chans) {
        const ChannelFrame &b = f.ch[c];
        if (b.v.size() != a.v.size() || std::abs(b.xinc - a.xinc) > 1e-15
            || std::abs(b.xorig - a.xorig) > 1e-12)
            shared = false;
    }
    out << (m_idn.startsWith(QLatin1String("hantek")) ? "# Hantek " : "# ZOYI ") << (whole ? "whole record" : "shown frame") << ", "
        << QDateTime::currentDateTime().toString(Qt::ISODate) << ", timebase "
        << QString::number(f.scal, 'g', 6) << " s/div, seq " << f.seq << '\n';
    QStringList head;
    if (shared)
        head << QStringLiteral("time_s");
    for (int c : chans) {
        if (!shared)
            head << QStringLiteral("time%1_s").arg(c + 1);
        if (f.ch[c].isPeak())
            head << QStringLiteral("ch%1_min_V").arg(c + 1)
                 << QStringLiteral("ch%1_max_V").arg(c + 1);
        else
            head << QStringLiteral("ch%1_V").arg(c + 1);
    }
    out << head.join(QLatin1Char(',')) << '\n';
    int rows = 0;
    for (int c : chans)
        rows = qMax(rows, int(f.ch[c].v.size()));
    for (int i = 0; i < rows; ++i) {
        QStringList cells;
        if (shared)
            cells << QString::number(a.xorig + i * a.xinc, 'g', 12);
        for (int c : chans) {
            const ChannelFrame &ch = f.ch[c];
            const bool have = i < ch.v.size();
            if (!shared)
                cells << (have ? QString::number(ch.xorig + i * ch.xinc, 'g', 12) : QString());
            cells << (have ? QString::number(ch.v.at(i), 'g', 7) : QString());
            if (ch.isPeak())
                cells << (have ? QString::number(ch.vHi.at(i), 'g', 7) : QString());
        }
        out << cells.join(QLatin1Char(',')) << '\n';
    }
    out.flush(); // also the file's own buffer: a full disk shows here
    if (out.status() != QTextStream::Ok) {
        statusBar()->showMessage(tr("Could not write %1").arg(path), 8000);
        return;
    }
    statusBar()->showMessage(tr("Saved %1 rows to %2").arg(rows).arg(path), 8000);
}

void MainWindow::showDeviceInfo()
{
    static const char *const names[] = {"Identity (*IDN?)",
                                        "Performance (SYST:PERF?)",
                                        "Memory (SYST:MEM?)",
                                        "Boot timing (SYST:BOOT?)",
                                        "Stalls (SYST:STAL?)",
                                        "Core clock MHz (SYST:CLOC:MODE?)",
                                        "SCPI version (SYST:VERS?)",
                                        "Wireless link (SYST:WIRE:STAT?)"};
    static const char *const cmds[] = {"*IDN?",      "SYST:PERF?",      "SYST:MEM?", "SYST:BOOT?",
                                       "SYST:STAL?", "SYST:CLOC:MODE?", "SYST:VERS?",
                                       "SYST:WIRE:STAT?"};
    constexpr int n = int(sizeof cmds / sizeof *cmds);
    if (!m_info) {
        m_info = new QDialog(this);
        m_info->setWindowTitle(tr("Device"));
        auto *form = new QFormLayout(m_info);
        for (int i = 0; i < n; ++i) {
            auto *v = new QLabel(QStringLiteral("--"), m_info);
            v->setTextInteractionFlags(Qt::TextSelectableByMouse);
            v->setFont(theme::monoFont());
            v->setWordWrap(true);
            v->setMinimumWidth(420);
            form->addRow(tr(names[i]), v);
            m_infoVals << v;
        }
        auto *app = new QLabel(QLatin1String(ZOYI_GUI_VERSION), m_info);
        app->setFont(theme::monoFont());
        app->setTextInteractionFlags(Qt::TextSelectableByMouse);
        form->addRow(tr("zoyi_gui version"), app);
        auto *again = new QPushButton(tr("Refresh"), m_info);
        connect(again, &QPushButton::clicked, this, &MainWindow::showDeviceInfo);
        form->addRow(QString(), again);
        auto *note = new QLabel(tr("Fields: PERF = uptime ms, core Hz, captures, projections, "
                                   "flushes, cycles. MEM = valid, total, used, peak, free, "
                                   "largest free, fragmentation %. Backlight, power and file "
                                   "settings have no SCPI command yet."),
                                m_info);
        note->setWordWrap(true);
        note->setProperty("cls", QStringLiteral("dim"));
        form->addRow(note);
    }
    for (QLabel *l : m_infoVals)
        l->setText(QStringLiteral("..."));
    if (m_online)
        for (int i = 0; i < n; ++i)
            emit wantRequest(60 + i, QString::fromLatin1(cmds[i]), false);
    m_info->show();
    m_info->raise();
}

void MainWindow::saveScreenshot(const QByteArray &bmp)
{
    QImage img = QImage::fromData(bmp, "BMP");
    if (img.isNull()) {
        statusBar()->showMessage(tr("Screenshot failed: no image from the meter"), 8000);
        return;
    }
    QGuiApplication::clipboard()->setImage(img);
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    const QString def = QDir(dir).filePath(
        QStringLiteral("zoyi_%1.png")
            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))));
    const QString path = QFileDialog::getSaveFileName(this, tr("Save meter screenshot"), def,
                                                      tr("PNG image (*.png)"));
    if (path.isEmpty()) {
        statusBar()->showMessage(tr("Screenshot copied to the clipboard"), 5000);
        return;
    }
    if (img.save(path, "PNG"))
        statusBar()->showMessage(tr("Screenshot saved and copied: %1").arg(path), 8000);
    else
        statusBar()->showMessage(tr("Could not save %1").arg(path), 8000);
}

void MainWindow::onTraffic(const QString &line)
{
    QString color = QStringLiteral("#94a3b8"); // "->" sent
    if (line.startsWith(QLatin1String("<-")))
        color = QStringLiteral("#e2e8f0");
    else if (line.startsWith(QLatin1Char('!')))
        color = QStringLiteral("#f87171");
    else if (line.startsWith(QLatin1Char('.')))
        color = QStringLiteral("#64748b");
    m_console->appendHtml(QStringLiteral("<span style=\"color:%1\">[%2] %3</span>")
                              .arg(color,
                                   QTime::currentTime().toString(QStringLiteral("HH:mm:ss.zzz")),
                                   line.toHtmlEscaped()));
    if (m_verbose)
        std::fprintf(stderr, "%s\n", line.toLocal8Bit().constData());
}

void MainWindow::onResponse(qint64 cookie, const QString &cmd, const QString &answer)
{
    Q_UNUSED(cookie);
    if (cmd == QLatin1String("*IDN?")) {
        m_idn = answer.trimmed();
        // IDN: vendor,model,serial,version -> "COM28 - vendor version"
        const QStringList parts = answer.split(QLatin1Char(','));
        if (parts.size() >= 4 && !m_port.isEmpty())
            setLinkChip(QStringLiteral("#4ade80"),
                        QStringLiteral("%1 - %2 %3")
                            .arg(ScpiClient::formatTargetLabel(m_port),
                                 parts.at(0).trimmed(), parts.at(3).trimmed()));
        updateAnalysis(); // the guide's model, when SYST:CAP? is not served
    }
}

// Already visible in the console as "! SYST:ERR ...". A multimeter function or reading that the
// meter does not know (-113) is greyed out.
void MainWindow::onScpiError(const QString &err, const QString &cmd)
{
    if (err.startsWith(QLatin1String("-113,")))
        m_dmm->refuse(cmd);
}

void MainWindow::sendManual()
{
    const QString cmd = m_input->text().trimmed();
    if (cmd.isEmpty())
        return;
    m_input->clear();
    // A query has '?' after its header, before any argument (WAV:MEAS? REC); a set command's reply
    // would otherwise land on the next query.
    bool query = false;
    for (const QString &unit : cmd.split(QLatin1Char(';')))
        query = query || unit.trimmed().section(QRegularExpression(QStringLiteral("\\s")), 0, 0).endsWith(QLatin1Char('?'));
    if (query)
        emit wantQuery(cmd, ++m_cookie);
    else
        emit wantCommand(cmd, ++m_cookie);
}

void MainWindow::setChipState(const QString &cls, const QString &text)
{
    m_chip->setText(text);
    m_chip->setProperty("cls", cls);
    repolish(m_chip);
}

void MainWindow::setLinkChip(const QString &ledColor, const QString &text)
{
    m_link->setText(QStringLiteral("<span style=\"color:%1\">&#9679;</span>  %2")
                        .arg(ledColor, text.toHtmlEscaped()));
}

void MainWindow::startTiming()
{
    // Frames that reached the UI thread, and how late a 10 ms timer fires (event-loop lag:
    // painting or other UI work that holds the thread).
    struct State {
        QElapsedTimer clock, tick;
        int frames = 0, ticks = 0;
        qint64 lagSumUs = 0, lagMaxUs = 0;
    };
    auto st = std::make_shared<State>();
    st->clock.start();
    st->tick.start();
    connect(m_pump, &FramePump::frame, this, [st](const WaveFrame &) { ++st->frames; });
    auto *probe = new QTimer(this);
    probe->setTimerType(Qt::PreciseTimer);
    probe->setInterval(10);
    connect(probe, &QTimer::timeout, this, [st] {
        const qint64 lag = qMax<qint64>(0, st->tick.nsecsElapsed() / 1000 - 10000);
        st->tick.restart();
        ++st->ticks;
        st->lagSumUs += lag;
        st->lagMaxUs = qMax(st->lagMaxUs, lag);
    });
    probe->start();
    auto *report = new QTimer(this);
    report->setInterval(2000);
    connect(report, &QTimer::timeout, this, [st] {
        const double s = st->clock.nsecsElapsed() / 1e9;
        std::fprintf(stderr, "[timing] gui %.1f s: %.1f frames/s, event-loop lag avg %.1f ms max %.1f ms\n", s,
                     st->frames / s, st->ticks ? st->lagSumUs / 1e3 / st->ticks : 0.0, st->lagMaxUs / 1e3);
        st->clock.restart();
        st->frames = st->ticks = 0;
        st->lagSumUs = st->lagMaxUs = 0;
    });
    report->start();
}
