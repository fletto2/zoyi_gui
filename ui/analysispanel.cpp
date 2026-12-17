#include "analysispanel.h"
#include "wheelguard.h"
#include "theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QPushButton>
#include <QRegularExpression>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

const QColor kBg(0x0b, 0x11, 0x20), kGrid(0x1e, 0x29, 0x3b), kAxis(0x3b, 0x50, 0x6e),
    kText(0x94, 0xa3, 0xb8), kLabel(0xe2, 0xe8, 0xf0), kMarker(0xfb, 0x92, 0x3c);
const QColor kPhase(0xa7, 0x8b, 0xfa);

// 1, 2, 5 steps: "12.5k", "3M".
QString siText(double v)
{
    const double a = std::abs(v);
    if (a >= 1e6)
        return QString::number(v / 1e6, 'g', 4) + QLatin1Char('M');
    if (a >= 1e3)
        return QString::number(v / 1e3, 'g', 4) + QLatin1Char('k');
    return QString::number(v, 'g', 4);
}

double niceStep(double span, int ticks)
{
    const double raw = span / std::max(1, ticks);
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    for (double m : {1.0, 2.0, 5.0, 10.0})
        if (m * mag >= raw)
            return m * mag;
    return 10 * mag;
}

float leFloat(const char *p)
{
    quint32 u;
    std::memcpy(&u, p, 4);
    u = qFromLittleEndian(u);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

// "#<d><len><payload>" is stripped by the client: raw is the payload.
// Header line, then the binary part.
bool splitTable(const QByteArray &raw, QStringList &head, QByteArray &body)
{
    const int lf = raw.indexOf('\n');
    if (lf < 0)
        return false;
    head = QString::fromLatin1(raw.left(lf)).split(QLatin1Char(','));
    body = raw.mid(lf + 1);
    return true;
}

} // namespace

AnalysisPlot::AnalysisPlot(QWidget *parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setMinimumSize(320, 200);
}

void AnalysisPlot::setTraces(const QVector<Trace> &traces)
{
    m_traces = traces;
    m_x0 = qInf();
    m_x1 = -qInf();
    for (const auto &t : m_traces)
        for (double x : t.x)
            if (std::isfinite(x) && (!m_logX || x > 0)) {
                m_x0 = std::min(m_x0, x);
                m_x1 = std::max(m_x1, x);
            }
    if (!(m_x1 > m_x0)) {
        m_x0 = m_logX ? 1 : 0;
        m_x1 = m_logX ? 10 : 1;
    }
    update();
}

void AnalysisPlot::setLogX(bool on)
{
    m_logX = on;
    setTraces(m_traces);
}

void AnalysisPlot::setMarker(double x, const QString &text)
{
    m_markerX = x;
    m_markerText = text;
    update();
}

void AnalysisPlot::setEmptyText(const QString &text)
{
    m_empty = text;
    update();
}

double AnalysisPlot::toX(double v, const QRectF &r) const
{
    const double f = m_logX ? (std::log10(v) - std::log10(m_x0)) / (std::log10(m_x1) - std::log10(m_x0))
                            : (v - m_x0) / (m_x1 - m_x0);
    return r.left() + f * r.width();
}

double AnalysisPlot::fromX(double px, const QRectF &r) const
{
    const double f = (px - r.left()) / r.width();
    return m_logX ? std::pow(10.0, std::log10(m_x0) + f * (std::log10(m_x1) - std::log10(m_x0)))
                  : m_x0 + f * (m_x1 - m_x0);
}

void AnalysisPlot::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), kBg);
    p.setRenderHint(QPainter::Antialiasing, true);
    bool any = false;
    for (const auto &t : m_traces)
        any = any || !t.x.isEmpty();
    if (!any) {
        p.setPen(kText);
        p.drawText(rect(), Qt::AlignCenter | Qt::TextWordWrap, m_empty);
        return;
    }
    const bool right = std::any_of(m_traces.begin(), m_traces.end(), [](const Trace &t) { return t.rightAxis; });
    const QRectF r(56, 10, width() - 56 - (right ? 52 : 12), height() - 10 - 26);
    // Y ranges per axis, from the finite values.
    double y0[2] = {qInf(), qInf()}, y1[2] = {-qInf(), -qInf()};
    for (const auto &t : m_traces)
        for (double y : t.y)
            if (std::isfinite(y)) {
                y0[t.rightAxis] = std::min(y0[t.rightAxis], y);
                y1[t.rightAxis] = std::max(y1[t.rightAxis], y);
            }
    for (int a = 0; a < 2; ++a) {
        if (!std::isfinite(y0[a])) {
            y0[a] = -1;
            y1[a] = 1;
        }
        if (y1[a] - y0[a] < 1) {
            y0[a] -= .5;
            y1[a] += .5;
        }
        const double step = niceStep(y1[a] - y0[a], 6);
        y0[a] = std::floor(y0[a] / step) * step;
        y1[a] = std::ceil(y1[a] / step) * step;
    }
    const auto toY = [&](double v, int a) { return r.bottom() - (v - y0[a]) / (y1[a] - y0[a]) * r.height(); };
    // Grid and labels.
    p.setFont(font());
    const int lh = fontMetrics().height();
    for (int a = 0; a < (right ? 2 : 1); ++a) {
        const double step = niceStep(y1[a] - y0[a], 6);
        for (double v = y0[a]; v <= y1[a] + step / 2; v += step) {
            const double y = toY(v, a);
            if (a == 0) {
                p.setPen(QPen(kGrid, 1));
                p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
            }
            p.setPen(kText);
            const QRectF lr = a == 0 ? QRectF(0, y - lh / 2.0, r.left() - 4, lh) : QRectF(r.right() + 4, y - lh / 2.0, 48, lh);
            p.drawText(lr, (a == 0 ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter, QString::number(v, 'g', 4));
        }
    }
    QVector<double> ticks;
    if (m_logX) {
        for (double d = std::pow(10.0, std::floor(std::log10(m_x0))); d <= m_x1 * 1.0001; d *= 10)
            for (double m : {1.0, 2.0, 5.0})
                if (d * m >= m_x0 * 0.9999 && d * m <= m_x1 * 1.0001)
                    ticks << d * m;
    } else {
        const double step = niceStep(m_x1 - m_x0, 8);
        for (double v = std::ceil(m_x0 / step) * step; v <= m_x1 + step / 1000; v += step)
            ticks << v;
    }
    for (double v : ticks) {
        const double x = toX(v, r);
        p.setPen(QPen(kGrid, 1));
        p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
        p.setPen(kText);
        p.drawText(QRectF(x - 40, r.bottom() + 4, 80, lh), Qt::AlignHCenter | Qt::AlignTop, siText(v));
    }
    p.setPen(QPen(kAxis, 1));
    p.drawRect(r);
    // Traces, clipped; NaN breaks the line.
    p.save();
    p.setClipRect(r);
    for (const auto &t : m_traces) {
        QPainterPath path;
        bool pen = false;
        for (int i = 0; i < t.x.size() && i < t.y.size(); ++i) {
            if (!std::isfinite(t.y[i]) || (m_logX && t.x[i] <= 0)) {
                pen = false;
                continue;
            }
            const QPointF pt(toX(t.x[i], r), toY(t.y[i], t.rightAxis));
            if (pen)
                path.lineTo(pt);
            else
                path.moveTo(pt);
            pen = true;
        }
        // Cosmetic 1 px: Qt strokes an antialiased pen wider than one device pixel through
        // its general stroker, which on a spectrum's zigzag of 511 bins takes 0.6-3.5 s a paint
        // (1.3 px, or 1.0 px at 150-200 % scaling); 1 px takes 2-4 ms.
        QPen tracePen(t.color, 1.0);
        tracePen.setCosmetic(true);
        p.setPen(tracePen);
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }
    if (std::isfinite(m_markerX)) {
        const double x = toX(m_markerX, r);
        p.setPen(QPen(kMarker, 1, Qt::DashLine));
        p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
        p.setPen(kMarker);
        p.drawText(QRectF(x + 4, r.top() + 2, 200, lh), Qt::AlignLeft, m_markerText);
    }
    p.restore();
    // Hover: nearest point of each trace.
    if (m_hoverX >= r.left() && m_hoverX <= r.right()) {
        const double xv = fromX(m_hoverX, r);
        p.setPen(QPen(kAxis, 1));
        p.drawLine(QPointF(m_hoverX, r.top()), QPointF(m_hoverX, r.bottom()));
        QStringList lines;
        lines << siText(xv) + QStringLiteral("Hz");
        for (const auto &t : m_traces) {
            int best = -1;
            double bd = qInf();
            for (int i = 0; i < t.x.size(); ++i) {
                const double d = m_logX ? std::abs(std::log(std::max(t.x[i], 1e-30) / xv)) : std::abs(t.x[i] - xv);
                if (d < bd) {
                    bd = d;
                    best = i;
                }
            }
            if (best >= 0)
                lines << (std::isfinite(t.y[best]) ? QString::number(t.y[best], 'f', 2) : QStringLiteral("--"))
                             + QLatin1Char(' ') + t.unit;
        }
        const QString text = lines.join(QStringLiteral("   "));
        const int w = fontMetrics().horizontalAdvance(text) + 12;
        const QRectF box(std::min<double>(m_hoverX + 8, r.right() - w), r.top() + 4 + lh + 4, w, lh + 6);
        p.setPen(QColor(0x24, 0x34, 0x49));
        p.setBrush(QColor(0x0d, 0x17, 0x26, 230));
        p.drawRoundedRect(box, 4, 4);
        p.setPen(kLabel);
        p.drawText(box, Qt::AlignCenter, text);
    }
}

void AnalysisPlot::mouseMoveEvent(QMouseEvent *e)
{
    m_hoverX = int(e->pos().x());
    update();
}

void AnalysisPlot::leaveEvent(QEvent *)
{
    m_hoverX = -1;
    update();
}

AnalysisPanel::AnalysisPanel(QWidget *parent)
    : QWidget(parent)
{
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(4, 4, 4, 4);
    m_tabs = new QTabWidget(this);
    lay->addWidget(m_tabs);

    auto *fftPage = new QWidget(m_tabs);
    auto *fl = new QVBoxLayout(fftPage);
    fl->setContentsMargins(0, 4, 0, 0);
    auto *frow = new QHBoxLayout;
    m_fftInfo = new QLabel(fftPage);
    m_fftInfo->setTextFormat(Qt::RichText);
    frow->addWidget(m_fftInfo, 1);
    m_fftLog = new QCheckBox(tr("Log f"), fftPage);
    m_fftLog->setToolTip(tr("Logarithmic frequency axis"));
    frow->addWidget(m_fftLog);
    fl->addLayout(frow);
    m_fft = new AnalysisPlot(fftPage);
    m_fft->setEmptyText(tr("Open the FFT view on the meter:\nAnalyze > Display > FFT"));
    fl->addWidget(m_fft, 1);
    connect(m_fftLog, &QCheckBox::toggled, m_fft, &AnalysisPlot::setLogX);
    m_tabs->addTab(fftPage, tr("FFT"));

    auto *bodePage = new QWidget(m_tabs);
    auto *bl = new QVBoxLayout(bodePage);
    bl->setContentsMargins(0, 4, 0, 0);
    m_bodeInfo = new QLabel(bodePage);
    m_bodeInfo->setTextFormat(Qt::RichText);
    bl->addWidget(m_bodeInfo);
    m_ctl = new QWidget(bodePage);
    auto *cl = new QGridLayout(m_ctl);
    cl->setContentsMargins(0, 2, 0, 2);
    const auto button = [this](const QString &text, const QString &tip, const char *action) {
        auto *b = new QPushButton(text, m_ctl);
        b->setToolTip(tip);
        connect(b, &QPushButton::clicked, this, [this, action] { bodeAction(action); });
        return b;
    };
    m_open = button(tr("Open"), tr("Open Analyze > Bode on the meter (Scope in RUN, both channels on)"), "OPEN");
    m_run = button(tr("Run"), tr("Start a sweep with this setup"), "RUN");
    m_stop = button(tr("Stop"), tr("Stop the sweep; the generator and the capture are restored"), "STOP");
    m_close = button(tr("Close"), tr("Close the Bode panel on the meter"), "EXIT");
    auto *brow = new QHBoxLayout;
    for (auto *b : {m_open, m_run, m_stop, m_close})
        brow->addWidget(b);
    brow->addStretch(1);
    cl->addLayout(brow, 0, 0, 1, 4);
    cl->setColumnStretch(1, 1);
    cl->setColumnStretch(3, 1);
    static const char *const kNames[kSetupRows] = {"START", "STOP", "DENSITY", "SETTLE", "AVERAGES", "DRIVE"};
    const QString labels[kSetupRows] = {tr("Start"), tr("Stop"), tr("Points/dec"), tr("Settle"), tr("Averages"), tr("Drive")};
    auto *wheel = new WheelGuard(this);
    for (int i = 0; i < kSetupRows; ++i) {
        auto *l = new QLabel(labels[i], m_ctl);
        m_setup[i] = new QComboBox(m_ctl);
        m_setup[i]->setEnabled(false);
        m_setup[i]->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        const int col = (i % 2) * 2;
        cl->addWidget(l, 1 + i / 2, col);
        cl->addWidget(m_setup[i], 1 + i / 2, col + 1);
        wheel->guard(m_setup[i]);
        connect(m_setup[i], qOverload<int>(&QComboBox::activated), this, [this, i](int index) {
            if (!m_active || !m_control) { // not sent: the meter's value again
                const QSignalBlocker b(m_setup[i]);
                if (m_values[i] >= 0 && m_values[i] < m_setup[i]->count())
                    m_setup[i]->setCurrentIndex(m_values[i]);
                return;
            }
            emit wantSet(QStringLiteral("BODE:CONT %1,%2").arg(QLatin1String(kNames[i])).arg(index));
            loadSetup(); // a drive changes the frequencies on offer
        });
    }
    m_setupInfo = new QLabel(m_ctl);
    m_setupInfo->setWordWrap(true);
    cl->addWidget(m_setupInfo, 4, 0, 1, 4);
    m_ctl->setVisible(false);
    bl->addWidget(m_ctl);
    m_gain = new AnalysisPlot(bodePage);
    m_gain->setLogX(true);
    m_gain->setEmptyText(tr("No Bode sweep since the meter started.\n"
                            "Run one on the meter: Analyze > Bode (CH1 on the generator, CH2 on the output)."));
    bl->addWidget(m_gain, 1);
    m_tabs->addTab(bodePage, tr("Bode"));

    m_timer = new QTimer(this);
    m_timer->setInterval(250);
    connect(m_timer, &QTimer::timeout, this, &AnalysisPanel::tick);
    connect(m_tabs, &QTabWidget::currentChanged, this, [this](int index) {
        if (!m_tabSync)
            m_userTab = index;
        tick();
    });
    setAvailable(false, false);
    m_known = false;
    m_fftInfo->setText(tr("Not connected"));
    m_bodeInfo->setText(tr("Not connected"));
}

void AnalysisPanel::setBodeReason(const QString &why)
{
    m_tabs->setTabToolTip(1, why);
}

void AnalysisPanel::setAvailable(bool spec, bool bode, bool control)
{
    const bool wasControl = m_control;
    m_control = bode && control;
    m_ctl->setVisible(m_control);
    m_gain->setEmptyText(m_control ? tr("No Bode sweep since the meter started.\n"
                                        "Open, then Run (CH1 on the generator, CH2 on the output).")
                                   : tr("No Bode sweep since the meter started.\n"
                                        "Run one on the meter: Analyze > Bode (CH1 on the generator, CH2 on the output)."));
    if (m_control && !wasControl && m_active)
        loadSetup();
    const bool wasKnown = m_known, wasSpec = m_spec, wasBode = m_bode;
    m_known = true;
    m_spec = spec;
    m_bode = bode;
    m_tabSync = true;
    m_tabs->setTabEnabled(0, spec);
    m_tabs->setTabEnabled(1, bode);
    // Qt moves off a disabled tab: back to the user's choice whenever it is there.
    const int want = m_tabs->isTabEnabled(m_userTab) ? m_userTab : 1 - m_userTab;
    if (m_tabs->isTabEnabled(want))
        m_tabs->setCurrentIndex(want);
    m_tabSync = false;
    if (!spec)
        m_fftInfo->setText(tr("This firmware has no WAV:SPEC?"));
    else if (!wasKnown || !wasSpec)
        m_fftInfo->clear();
    if (!bode)
        m_bodeInfo->setText(tr("This firmware has no BODE:DATA?"));
    else if (!wasKnown || !wasBode)
        m_bodeInfo->clear();
}

void AnalysisPanel::reset()
{
    setActive(false);
    for (auto &r : m_req)
        r.tag = -1;
    m_known = false;
    for (auto &p : m_pageAt)
        p.clear();
    m_bodeHave.clear();
    m_bodeGen.clear();
    m_bodeBad = 0;
    m_specEmpty = 0;
    m_fft->setTraces({});
    m_fft->setMarker(qQNaN(), QString());
    m_gain->setTraces({});
    m_control = false;
    m_ctl->setVisible(false);
    for (int i = 0; i < kSetupRows; ++i) {
        m_setup[i]->clear();
        m_setup[i]->setEnabled(false);
        m_options[i].clear();
        m_values[i] = -1;
    }
    m_fftInfo->setText(tr("Not connected"));
    m_bodeInfo->setText(tr("Not connected"));
}

void AnalysisPanel::setActive(bool on)
{
    if (on == m_active)
        return;
    m_active = on;
    if (on) {
        // Replies lost while inactive must not hold the first poll; late ones still fail the tag check.
        for (auto &r : m_req)
            r.tag = -1;
        m_specEmpty = 0;
        m_tick = 0;
        m_timer->start();
        tick();
        if (m_control)
            loadSetup(); // as the meter's panel is now (NAN: closed)
    } else {
        m_timer->stop();
    }
}

void AnalysisPanel::send(Kind k, const QString &cmd, bool raw)
{
    auto &r = m_req[k];
    const int span = kRange[k][1] - kRange[k][0] + 1;
    r.tag = kRange[k][0] + r.next;
    r.next = (r.next + 1) % span;
    r.sent.start();
    static const char *const Keys[KindCount] = {"an:spec", "an:stat", "an:data"};
    emit wantRequest(r.tag, cmd, raw, QLatin1String(Keys[k]));
}

void AnalysisPanel::tick()
{
    if (!m_active)
        return;
    ++m_tick;
    if (m_tabs->currentIndex() == 0 && m_spec && !outstanding(KSpec))
        send(KSpec, QStringLiteral("WAV:SPEC?"), true);
    else if (m_tabs->currentIndex() == 1 && m_bode && !outstanding(KStat) && !outstanding(KData)
             && m_tick % 2 == 0)
        send(KStat, QStringLiteral("BODE:STAT?"), false);
}

void AnalysisPanel::bodeAction(const char *action)
{
    if (!m_active || !m_control)
        return;
    emit wantSet(QStringLiteral("BODE:ACT ") + QLatin1String(action));
    if (qstrcmp(action, "EXIT")) {
        loadSetup(); // after the action in the queue: the setup as it is now
    } else {
        for (auto *box : m_setup)
            box->setEnabled(false);
        m_setupInfo->setText(tr("Bode panel closed on the meter."));
    }
}

void AnalysisPanel::loadSetup()
{
    static const char *const kNames[kSetupRows] = {"START", "STOP", "DENSITY", "SETTLE", "AVERAGES", "DRIVE"};
    for (int i = 0; i < kSetupRows; ++i) {
        emit wantRequest(kSetupFirst + i, QStringLiteral("BODE:CONT:OPT? %1").arg(QLatin1String(kNames[i])), false,
                         QStringLiteral("an:bopt:%1").arg(i));
        emit wantRequest(kSetupFirst + 12 + i, QStringLiteral("BODE:CONT? %1").arg(QLatin1String(kNames[i])), false,
                         QStringLiteral("an:bval:%1").arg(i));
    }
}

void AnalysisPanel::setupReply(int tag, const QString &text)
{
    static const char *const kNames[kSetupRows] = {"START", "STOP", "DENSITY", "SETTLE", "AVERAGES", "DRIVE"};
    const int off = tag - kSetupFirst;
    const int row = off % kSetupRows;
    if (off >= 3 * kSetupRows)
        return;
    auto *box = m_setup[row];
    const QString t = text.trimmed();
    if (t == QLatin1String("NAN") || t.isEmpty()) { // the panel is closed on the meter (or refused)
        box->setEnabled(false);
        m_setupInfo->setText(tr("Open the Bode panel to change the setup (the meter refuses it in HOLD, "
                                "with a channel off or in interleave: see its screen)."));
        return;
    }
    if (off < 2 * kSetupRows) { // "total,count,\"name\",...": a first page starts the list, a later one only where it ends
        if (off < kSetupRows)
            m_options[row].clear();
        else if (m_pageAt[row].isEmpty() || m_pageAt[row].takeFirst() != m_options[row].size())
            return; // an overlapping load's page
        const int comma = t.indexOf(QLatin1Char(','));
        const int total = t.left(comma).toInt();
        static const QRegularExpression kQuoted(QStringLiteral("\"([^\"]*)\""));
        for (auto it = kQuoted.globalMatch(t); it.hasNext();)
            m_options[row] << it.next().captured(1);
        if (m_options[row].size() < total && t.count(QLatin1Char('"')) >= 2) {
            const int start = m_options[row].size();
            m_pageAt[row].push_back(start);
            emit wantRequest(kSetupFirst + kSetupRows + row,
                             QStringLiteral("BODE:CONT:OPT? %1,%2").arg(QLatin1String(kNames[row])).arg(start),
                             false, QStringLiteral("an:bnext:%1").arg(++m_pageSeq));
            return;
        }
        const QSignalBlocker block(box);
        box->clear();
        box->addItems(m_options[row]);
        if (m_values[row] >= 0 && m_values[row] < box->count())
            box->setCurrentIndex(m_values[row]);
        return;
    }
    const int index = t.left(t.indexOf(QLatin1Char(','))).toInt(); // "index,\"name\""
    const QSignalBlocker block(box);
    m_values[row] = index;
    if (index >= 0 && index < box->count())
        box->setCurrentIndex(index);
    box->setEnabled(true);
    m_setupInfo->setText(tr("Setup on the meter: changes are saved there as from its keys."));
}

void AnalysisPanel::onReply(int tag, const QString &text, const QByteArray &raw)
{
    if (tag >= kSetupFirst && tag <= kSetupLast) {
        setupReply(tag, text);
        return;
    }
    int k = 0;
    while (k < KindCount && !(tag >= kRange[k][0] && tag <= kRange[k][1]))
        ++k;
    if (k == KindCount || tag != m_req[k].tag)
        return; // an earlier copy's late reply
    m_req[k].tag = -1;
    if (k == KSpec) {
        showSpectrum(raw);
    } else if (k == KStat) {
        // "STATE,points,measured,sweep"
        const QStringList f = text.split(QLatin1Char(','));
        if (f.size() < 4) {
            m_bodeInfo->setText(tr("BODE:STAT? gave %1").arg(text.toHtmlEscaped()));
            return;
        }
        const QString key = f[3] + QLatin1Char(',') + f[2];
        QString line = tr("<b>%1</b> &nbsp; %2 of %3 points &nbsp; sweep %4")
                           .arg(f[0].toHtmlEscaped(), f[2].toHtmlEscaped(), f[1].toHtmlEscaped(), f[3].toHtmlEscaped());
        if (m_bodeBad && f[3] == m_bodeGen)
            line += tr(" &nbsp; %1 of the %2 shown invalid (gaps)").arg(m_bodeBad).arg(m_bodeShown);
        m_bodeInfo->setText(line);
        if (f[3] != QLatin1String("0") && key != m_bodeHave && m_active && !outstanding(KData))
            send(KData, QStringLiteral("BODE:DATA?"), true);
    } else {
        showBode(raw);
    }
}

void AnalysisPanel::showSpectrum(const QByteArray &raw)
{
    QStringList h;
    QByteArray body;
    // rev,CHANn,bins,binHz,peakHz,voltsPerCode,window,averaged
    if (raw.isEmpty() || !splitTable(raw, h, body) || h.size() < 8) {
        // NAN also while the meter's VIEW/MEAS workspace is busy (-200): clear only when it lasts.
        if (++m_specEmpty >= 3) {
            m_fft->setTraces({});
            m_fft->setMarker(qQNaN(), QString());
            m_fftInfo->setText(tr("No spectrum: the meter is not showing its FFT view"));
        }
        return;
    }
    m_specEmpty = 0;
    const int bins = h[2].toInt();
    const double binHz = h[3].toDouble(), vpc = h[5].toDouble();
    if (bins < 2 || bins > body.size() / 4 || !(binHz > 0)) {
        m_fftInfo->setText(tr("Spectrum block too short"));
        return;
    }
    const int ch = h[1].endsWith(QLatin1Char('2')) ? 1 : 0;
    AnalysisPlot::Trace t;
    t.color = theme::channelColor(ch);
    t.unit = vpc > 0 ? QStringLiteral("dBV") : QStringLiteral("dB codes");
    t.x.reserve(bins);
    t.y.reserve(bins);
    // Bins are sine peaks: rms = peak / sqrt 2. Bin 0 (the offset) is left out.
    for (int k = 1; k < bins; ++k) {
        const double a = leFloat(body.constData() + 4 * k) * (vpc > 0 ? vpc / std::sqrt(2.0) : 1.0);
        t.x << k * binHz;
        t.y << (a > 0 ? 20 * std::log10(a) : qQNaN());
    }
    // Clamp the floor so a few zero bins do not stretch the scale.
    double top = -qInf();
    for (double y : t.y)
        if (std::isfinite(y))
            top = std::max(top, y);
    for (double &y : t.y)
        if (std::isfinite(y))
            y = std::max(y, top - 100);
    m_fft->setTraces({t});
    const bool peak = h[4] != QLatin1String("NAN");
    const double peakHz = h[4].toDouble();
    m_fft->setMarker(peak ? peakHz : qQNaN(), peak ? QStringLiteral("Pk %1Hz").arg(siText(peakHz)) : QString());
    m_fftInfo->setText(tr("<b>%1</b> &nbsp; %2 &nbsp; %3 bins of %4Hz &nbsp; Pk %5 &nbsp; avg %6")
                           .arg(theme::channelName(ch), h[6].toHtmlEscaped(), QString::number(bins), siText(binHz),
                                peak ? siText(peakHz) + QStringLiteral("Hz") : QStringLiteral("--"), h[7].toHtmlEscaped()));
}

void AnalysisPanel::showBode(const QByteArray &raw)
{
    QStringList h;
    QByteArray body;
    if (raw.isEmpty() || !splitTable(raw, h, body) || h.size() < 4) {
        m_bodeHave.clear(); // ask again on the next state change
        m_bodeGen.clear();
        m_bodeBad = 0;
        return;
    }
    // 16 bytes a point: f Hz, gain dB, phase deg (float32), flags (uint32).
    constexpr quint32 Invalid = 0x3f7, WeakCh2 = 8;
    AnalysisPlot::Trace gain, phase;
    gain.color = theme::channelColor(1);
    gain.unit = QStringLiteral("dB");
    phase.color = kPhase;
    phase.unit = QStringLiteral("deg");
    phase.rightAxis = true;
    const int n = body.size() / 16;
    int bad = 0;
    // A sweep restarted mid-block pads it with zero rows: no frequency, left out.
    for (int i = 0; i < n; ++i) {
        const char *p = body.constData() + 16 * i;
        quint32 flags;
        std::memcpy(&flags, p + 12, 4);
        flags = qFromLittleEndian(flags);
        const double f = leFloat(p);
        if (!(f > 0))
            continue;
        const bool valid = !(flags & Invalid);
        bad += !valid;
        gain.x << f;
        gain.y << (valid ? double(leFloat(p + 4)) : qQNaN());
        phase.x << f;
        phase.y << (valid && !(flags & WeakCh2) ? double(leFloat(p + 8)) : qQNaN());
    }
    m_bodeHave = h[3] + QLatin1Char(',') + h[2];
    m_bodeGen = h[3];
    m_bodeBad = bad;
    m_bodeShown = int(gain.x.size());
    m_gain->setTraces({gain, phase});
}
