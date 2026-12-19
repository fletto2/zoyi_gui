#include "dmmpanel.h"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFont>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

// dmm::Function order (include/openosc/measurement/dmm/function.hpp).
struct Fn {
    const char *label;
    const char *cmd;
    const char *unit;
};
constexpr Fn kFns[] = {
    {"V DC", "CONF:VOLT:DC", "V"},       {"V AC", "CONF:VOLT:AC", "V"},
    {"Ohm", "CONF:RES", "Ohm"},          {"Cont", "CONF:CONT", "Ohm"},
    {"Diode", "CONF:DIOD", "V"},         {"Cap", "CONF:CAP", "F"},
    {"A DC", "CONF:CURR:DC", "A"},       {"A AC", "CONF:CURR:AC", "A"},
    {"mV DC", "CONF:MVOL:DC", "V"},      {"mV AC", "CONF:MVOL:AC", "V"},
    {"mA DC", "CONF:MCUR:DC", "A"},      {"mA AC", "CONF:MCUR:AC", "A"},
    {"Temp", "CONF:TEMP", "C"},
};
constexpr int kFnCount = int(sizeof kFns / sizeof *kFns);

// DataStatus order (include/openosc/data/status.hpp).
const char *const kHealth[] = {"OK", "NO DATA", "BUSY", "BAD ARG", "UNSUPPORTED",
                               "BAD PACKET", "OVERLOAD", "STALE", "IO ERROR"};

// "12.345 m" style: mantissa 1..999, 5 significant digits.
QString siText(double v, QString *prefix)
{
    struct P { double f; const char *p; };
    static const P ps[] = {{1e9, "G"}, {1e6, "M"}, {1e3, "k"}, {1.0, ""},
                           {1e-3, "m"}, {1e-6, "u"}, {1e-9, "n"}, {1e-12, "p"}};
    const double a = std::abs(v);
    const P *use = &ps[3];
    if (a > 0.0) {
        for (const P &p : ps)
            if (a >= p.f * 0.9999) {
                use = &p;
                break;
            }
        if (a < 1e-12)
            use = &ps[7];
    }
    const double m = v / use->f;
    const double am = std::abs(m);
    const int dec = am >= 100.0 ? 2 : am >= 10.0 ? 3 : 4;
    *prefix = QString::fromLatin1(use->p);
    return QString::number(m, 'f', dec);
}

} // namespace

// Trend of the primary reading over a chosen time window, autoscaled, newest on the right.
// Readings are kept for the longest window; columns with several readings draw their min..max.
class DmmTrend : public QWidget {
public:
    static constexpr qint64 kKeepMs = 24LL * 3600 * 1000;
    explicit DmmTrend(QWidget *parent) : QWidget(parent) { setMinimumHeight(140); }
    void push(double v)
    {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        m_t.append(now);
        m_v.append(v);
        if (now - m_t.first() > kKeepMs + 60000) { // prune in batches
            const int n = int(std::lower_bound(m_t.cbegin(), m_t.cend(), now - kKeepMs) - m_t.cbegin());
            m_t.remove(0, n);
            m_v.remove(0, n);
        }
        update();
    }
    void clear()
    {
        m_t.clear();
        m_v.clear();
        update();
    }
    void setWindowMs(qint64 ms)
    {
        m_windowMs = ms;
        update();
    }
    // Scale labels: value * factor + offset (temperature in deg F), without an SI prefix if plain.
    void setLabels(double factor, double offset, bool plain)
    {
        if (factor == m_factor && offset == m_offset && plain == m_plain)
            return;
        m_factor = factor;
        m_offset = offset;
        m_plain = plain;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.fillRect(rect(), QColor(QStringLiteral("#0d1726")));
        p.setPen(QColor(QStringLiteral("#1e293b")));
        for (int i = 1; i < 4; ++i)
            p.drawLine(0, height() * i / 4, width(), height() * i / 4);
        const qint64 end = QDateTime::currentMSecsSinceEpoch(), begin = end - m_windowMs;
        const int first = int(std::lower_bound(m_t.cbegin(), m_t.cend(), begin) - m_t.cbegin());
        const int n = m_t.size();
        const int w = std::max(1, width() - 1);
        p.setPen(QColor(QStringLiteral("#94a3b8")));
        p.drawText(QRect(0, 0, width() - 4, height() - 4), Qt::AlignRight | Qt::AlignBottom,
                   QStringLiteral("-%1 .. now").arg(spanText(m_windowMs)));
        double lo = std::numeric_limits<double>::infinity(), hi = -lo;
        for (int i = first; i < n; ++i) {
            const double v = m_v.at(i);
            if (std::isfinite(v)) {
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
        }
        if (!(hi >= lo))
            return;
        if (hi - lo < 1e-12) {
            hi += 0.5 * std::max(std::abs(hi), 1e-6);
            lo -= 0.5 * std::max(std::abs(lo), 1e-6);
        }
        const double pad = (hi - lo) * 0.08;
        lo -= pad;
        hi += pad;
        const auto xOf = [&](qint64 t) { return double(t - begin) * w / double(m_windowMs); };
        const auto yOf = [&](double v) { return (hi - v) / (hi - lo) * (height() - 1); };
        p.setRenderHint(QPainter::Antialiasing, true);
        const QColor ink(QStringLiteral("#facc15"));
        if (n - first > w) {
            // Dense: one min..max segment per column, joined to the next column.
            QVector<double> cmin(w + 1, std::numeric_limits<double>::infinity()), cmax(w + 1, -cmin.at(0));
            for (int i = first; i < n; ++i) {
                const double v = m_v.at(i);
                if (!std::isfinite(v))
                    continue;
                const int c = std::clamp(int(xOf(m_t.at(i))), 0, w);
                cmin[c] = std::min(cmin.at(c), v);
                cmax[c] = std::max(cmax.at(c), v);
            }
            p.setPen(QPen(ink, 1.0));
            int last = -2;
            for (int c = 0; c <= w; ++c) {
                if (!(cmax.at(c) >= cmin.at(c)))
                    continue;
                const double y0 = yOf(cmax.at(c)), y1 = yOf(cmin.at(c));
                if (last == c - 1)
                    p.drawLine(QPointF(last, yOf((cmin.at(last) + cmax.at(last)) / 2)),
                               QPointF(c, (y0 + y1) / 2));
                p.drawLine(QPointF(c, y0), QPointF(c, std::max(y1, y0 + 1)));
                last = c;
            }
        } else {
            // Sparse: a line through the readings, broken at gaps and at missing readings.
            const qint64 gapMs = std::max<qint64>(30000, 3 * m_windowMs / w);
            QPainterPath path;
            QVector<QPointF> alone; // a reading with no neighbour to join is drawn as a dot
            bool pen = false;
            for (int i = first; i < n; ++i) {
                const double v = m_v.at(i);
                if (!std::isfinite(v) || (i > first && m_t.at(i) - m_t.at(i - 1) > gapMs))
                    pen = false;
                if (!std::isfinite(v))
                    continue;
                const QPointF pt(xOf(m_t.at(i)), yOf(v));
                const bool joins = i + 1 < n && std::isfinite(m_v.at(i + 1)) && m_t.at(i + 1) - m_t.at(i) <= gapMs;
                if (pen)
                    path.lineTo(pt);
                else if (joins)
                    path.moveTo(pt);
                else
                    alone << pt;
                pen = true;
            }
            p.setPen(QPen(ink, 1.5));
            p.drawPath(path);
            p.setPen(Qt::NoPen);
            p.setBrush(ink);
            for (const QPointF &pt : alone)
                p.drawEllipse(pt, 2.0, 2.0);
            p.setBrush(Qt::NoBrush);
        }
        p.setPen(QColor(QStringLiteral("#94a3b8")));
        const auto label = [&](double v) {
            v = v * m_factor + m_offset;
            if (m_plain)
                return QString::number(v, 'f', 2);
            QString pre;
            const QString t = siText(v, &pre);
            return t + QLatin1Char(' ') + pre;
        };
        p.drawText(4, 14, label(hi));
        p.drawText(4, height() - 4, label(lo));
    }

private:
    static QString spanText(qint64 ms)
    {
        const qint64 s = ms / 1000;
        if (s < 60)
            return QStringLiteral("%1 s").arg(s);
        if (s < 3600)
            return s % 60 ? QStringLiteral("%1 min").arg(s / 60.0, 0, 'f', 1) : QStringLiteral("%1 min").arg(s / 60);
        return QStringLiteral("%1 h").arg(s / 3600);
    }
    QVector<qint64> m_t;
    QVector<double> m_v;
    qint64 m_windowMs = 5LL * 60 * 1000;
    double m_factor = 1.0, m_offset = 0.0;
    bool m_plain = false;
};

DmmPanel::DmmPanel(QWidget *parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("dmmPanel"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(24, 18, 24, 18);
    root->setSpacing(12);

    // Readout.
    auto *top = new QHBoxLayout;
    m_func = new QLabel(QStringLiteral("--"), this);
    m_func->setProperty("cls", QStringLiteral("cardTitle"));
    top->addWidget(m_func);
    top->addStretch(1);
    m_flags = new QLabel(this);
    m_flags->setTextFormat(Qt::RichText);
    top->addWidget(m_flags);
    root->addLayout(top);

    auto *big = new QHBoxLayout;
    big->addStretch(1);
    m_value = new QLabel(QStringLiteral("-----"), this);
    QFont f(QStringLiteral("Consolas"));
    f.setStyleHint(QFont::Monospace);
    f.setPixelSize(96);
    f.setBold(true);
    m_value->setFont(f);
    m_value->setStyleSheet(QStringLiteral("color:#facc15"));
    big->addWidget(m_value);
    m_unit = new QLabel(this);
    QFont fu = f;
    fu.setPixelSize(44);
    m_unit->setFont(fu);
    m_unit->setStyleSheet(QStringLiteral("color:#e2e8f0"));
    big->addWidget(m_unit, 0, Qt::AlignBottom);
    big->addStretch(1);
    root->addLayout(big);

    m_second = new QLabel(this);
    m_second->setAlignment(Qt::AlignCenter);
    QFont f2 = f;
    f2.setPixelSize(22);
    f2.setBold(false);
    m_second->setFont(f2);
    root->addWidget(m_second);

    // Function keys.
    auto *grid = new QGridLayout;
    grid->setSpacing(6);
    for (int i = 0; i < kFnCount; ++i) {
        auto *b = new QPushButton(QString::fromLatin1(kFns[i].label), this);
        b->setProperty("cls", QStringLiteral("seg"));
        b->setCheckable(true);
        b->setMinimumWidth(78);
        connect(b, &QPushButton::clicked, this, [this, i] {
            set(QString::fromLatin1(kFns[i].cmd));
            if (m_trend)
                m_trend->clear();
        });
        grid->addWidget(b, i / 7, i % 7);
        m_fnButtons << b;
    }
    root->addLayout(grid);

    // Range, hold, rel, secondary, temperature unit, stats, log.
    auto *row = new QHBoxLayout;
    row->setSpacing(8);
    m_auto = new QPushButton(tr("Auto"), this);
    m_auto->setProperty("cls", QStringLiteral("seg"));
    m_auto->setCheckable(true);
    m_auto->setToolTip(tr("Auto range. Picking a manual range turns it off"));
    connect(m_auto, &QPushButton::clicked, this,
            [this](bool on) { set(QStringLiteral("AUTO %1").arg(on ? 1 : 0)); });
    row->addWidget(m_auto);
    m_range = new QComboBox(this);
    m_range->setToolTip(tr("Manual measurement range"));
    m_range->setMinimumWidth(110);
    connect(m_range, QOverload<int>::of(&QComboBox::activated), this,
            [this](int idx) { set(QStringLiteral("RANG %1").arg(idx + 1)); });
    row->addWidget(m_range);
    m_hold = new QPushButton(tr("Hold"), this);
    m_rel = new QPushButton(tr("Rel"), this);
    m_freq = new QPushButton(tr("Hz"), this);
    for (QPushButton *b : {m_hold, m_rel, m_freq}) {
        b->setProperty("cls", QStringLiteral("seg"));
        b->setCheckable(true);
        row->addWidget(b);
    }
    m_hold->setToolTip(tr("Freeze the current reading"));
    m_rel->setToolTip(tr("Relative mode: zero on the current reading"));
    m_freq->setToolTip(tr("Show frequency as a secondary reading"));
    connect(m_hold, &QPushButton::clicked, this,
            [this](bool on) { set(QStringLiteral("SYST:DMM:HOLD %1").arg(on ? 1 : 0)); });
    connect(m_rel, &QPushButton::clicked, this,
            [this](bool on) { set(QStringLiteral("SYST:DMM:REL %1").arg(on ? 1 : 0)); });
    connect(m_freq, &QPushButton::clicked, this, [this](bool on) {
        set(on ? QStringLiteral("FUNC2 FREQ") : QStringLiteral("FUNC2 NONE"));
    });
    m_tunit = new QComboBox(this);
    m_tunit->addItems({QStringLiteral("deg C"), QStringLiteral("deg F")});
    m_tunit->setToolTip(tr("Temperature display unit"));
    connect(m_tunit, QOverload<int>::of(&QComboBox::activated), this, [this](int i) {
        set(QStringLiteral("SYST:DMM:TEMP:UNIT %1").arg(i ? QStringLiteral("F") : QStringLiteral("C")));
    });
    row->addWidget(m_tunit);
    row->addStretch(1);
    auto *reset = new QPushButton(tr("Reset stats"), this);
    connect(reset, &QPushButton::clicked, this,
            [this] { set(QStringLiteral("SYST:DMM:STAT:RES")); });
    row->addWidget(reset);
    m_log = new QPushButton(tr("Log to CSV"), this);
    m_log->setCheckable(true);
    m_log->setToolTip(tr("Write every new reading to a CSV file"));
    connect(m_log, &QPushButton::toggled, this, &DmmPanel::toggleLog);
    row->addWidget(m_log);
    root->addLayout(row);

    m_stats = new QLabel(QStringLiteral("--"), this);
    m_stats->setTextFormat(Qt::RichText);
    root->addWidget(m_stats);

    auto *trendRow = new QHBoxLayout;
    trendRow->addWidget(new QLabel(tr("Trend window"), this));
    auto *window = new QComboBox(this);
    window->setToolTip(tr("Time shown by the trend graph. Readings are kept for 24 h while the DMM panel is open"));
    for (const int sec : {60, 150, 300, 900, 1800, 3600, 3 * 3600, 6 * 3600, 12 * 3600, 24 * 3600})
        window->addItem(sec < 3600 ? (sec % 60 ? tr("%1 min").arg(sec / 60.0, 0, 'f', 1) : tr("%1 min").arg(sec / 60))
                                   : tr("%1 h").arg(sec / 3600),
                        sec);
    trendRow->addWidget(window);
    trendRow->addStretch(1);
    root->addLayout(trendRow);
    m_trend = new DmmTrend(this);
    root->addWidget(m_trend, 1);
    const int saved = QSettings().value(QStringLiteral("dmm/trendWindowS"), 300).toInt();
    window->setCurrentIndex(std::max(0, window->findData(saved)));
    m_trend->setWindowMs(qint64(window->currentData().toInt()) * 1000);
    connect(window, QOverload<int>::of(&QComboBox::activated), this, [this, window](int) {
        const int sec = window->currentData().toInt();
        QSettings().setValue(QStringLiteral("dmm/trendWindowS"), sec);
        m_trend->setWindowMs(qint64(sec) * 1000);
    });

    m_timer = new QTimer(this);
    m_timer->setInterval(250);
    connect(m_timer, &QTimer::timeout, this, &DmmPanel::poll);
}

void DmmPanel::setActive(bool on)
{
    m_active = on;
    setEnabled(on);
    if (on) {
        m_fn = -1;
        m_tick = 0;
        emit wantRequest(TUnit, QStringLiteral("SYST:DMM:TEMP:UNIT?"), false);
        poll();
        m_timer->start();
    } else {
        m_timer->stop();
        m_value->setText(QStringLiteral("-----"));
        m_unit->clear();
        m_second->clear();
        m_flags->clear();
        if (m_log->isChecked())
            m_log->setChecked(false);
    }
}

void DmmPanel::refuse(const QString &cmd)
{
    QString c = cmd.trimmed();
    if (c.startsWith(QLatin1String("DMM:"), Qt::CaseInsensitive))
        c = c.mid(4);
    const QString tip = tr("This meter does not have it");
    for (int i = 0; i < kFnCount; ++i)
        if (c.compare(QLatin1String(kFns[i].cmd), Qt::CaseInsensitive) == 0) {
            m_fnButtons.at(i)->setEnabled(false);
            m_fnButtons.at(i)->setToolTip(tip);
        }
    if (c.startsWith(QLatin1String("FUNC2 "), Qt::CaseInsensitive)) {
        m_freq->setChecked(false);
        m_freq->setEnabled(false);
        m_freq->setToolTip(tip);
    }
}

void DmmPanel::resetRefused()
{
    for (QPushButton *b : m_fnButtons) {
        b->setEnabled(true);
        b->setToolTip(QString());
    }
    m_freq->setEnabled(true);
    m_freq->setToolTip(tr("Show frequency as a secondary reading"));
}

void DmmPanel::poll()
{
    if (!m_active)
        return;
    emit wantRequest(TRes, QStringLiteral("SYST:DMM:RES?"), false);
    if ((m_tick++ & 3) == 0) {
        emit wantRequest(TStat, QStringLiteral("SYST:DMM:STAT?"), false);
        if (m_fn == 12) // the unit can change on the meter too
            emit wantRequest(TUnit, QStringLiteral("SYST:DMM:TEMP:UNIT?"), false);
    }
}

void DmmPanel::set(const QString &cmd)
{
    if (!m_active)
        return;
    emit wantSet(m_prefixed && !cmd.startsWith(QLatin1String("SYST:")) ? QStringLiteral("DMM:") + cmd : cmd);
    emit wantRequest(TRes, QStringLiteral("SYST:DMM:RES?"), false);
}

// The meter reports deg C whatever its display unit; a difference (REL) takes no offset.
double DmmPanel::shown(int fn, double v, bool difference) const
{
    return fn == 12 && m_tunit->currentIndex() ? v * 1.8 + (difference ? 0.0 : 32.0) : v;
}

QString DmmPanel::unitFor(int fn) const
{
    if (fn < 0 || fn >= kFnCount)
        return QString();
    if (fn == 12)
        return m_tunit->currentIndex() ? QStringLiteral("deg F") : QStringLiteral("deg C");
    return QString::fromLatin1(kFns[fn].unit);
}

void DmmPanel::onReply(int tag, const QString &text)
{
    if (!m_active)
        return;
    switch (tag) {
    case TRes:
        applyResult(text);
        break;
    case TStat:
        applyStats(text);
        break;
    case TRanges:
        applyRanges(text);
        break;
    case TUnit: {
        const QSignalBlocker b(m_tunit);
        m_tunit->setCurrentIndex(text.contains(QLatin1Char('F')) ? 1 : 0);
        m_tunit->setEnabled(!text.startsWith(QLatin1String("NAN"))); // no temperature function
        m_fnButtons.at(12)->setEnabled(m_tunit->isEnabled());
        break;
    }
    default:
        break;
    }
}

// SYST:DMM:RES? = fn,primary,health,secondary,qty2,rangeIdx,auto,hold,rel,seq,ts
void DmmPanel::applyResult(const QString &text)
{
    const QStringList p = text.split(QLatin1Char(','));
    if (p.size() < 10)
        return;
    bool ok = false;
    const int fn = p.at(0).toInt(&ok);
    if (!ok)
        return;
    if (fn != m_fn) {
        m_fn = fn;
        m_ranges.clear();
        m_range->clear();
        emit wantRequest(TRanges, QStringLiteral("SYST:DMM:RANG:LIST?"), false);
        if (m_trend)
            m_trend->clear();
    }
    for (int i = 0; i < m_fnButtons.size(); ++i)
        m_fnButtons.at(i)->setChecked(i == fn);
    m_func->setText(fn >= 0 && fn < kFnCount ? QString::fromLatin1(kFns[fn].label).toUpper()
                                             : tr("UNKNOWN FUNCTION"));

    const double raw = p.at(1).toDouble(&ok);
    const bool rel = p.at(8).toInt() != 0;
    const double v = shown(fn, raw, rel);
    m_trend->setLabels(shown(fn, 1.0, true), shown(fn, 0.0, rel), fn == 12);
    const int health = p.at(2).toInt();
    const QString unit = unitFor(fn);
    double logged = std::numeric_limits<double>::quiet_NaN();
    if (health == 6) {
        m_value->setText(QStringLiteral("OL"));
        m_unit->setText(unit);
    } else if (ok && std::isfinite(v)) {
        if (fn == 12) { // temperature: no SI prefix
            m_value->setText(QString::number(v, 'f', 1));
            m_unit->setText(unit);
        } else {
            QString pre;
            m_value->setText(siText(v, &pre));
            m_unit->setText(pre + unit);
        }
        logged = v;
    } else {
        m_value->setText(QStringLiteral("-----"));
        m_unit->setText(unit);
    }

    const double v2 = p.at(3).toDouble(&ok);
    if (ok && std::isfinite(v2) && p.at(4).toInt() == 5) {
        QString pre;
        m_second->setText(siText(v2, &pre) + QLatin1Char(' ') + pre + QStringLiteral("Hz"));
    } else {
        m_second->clear();
    }

    const int rIdx = p.at(5).toInt();
    const int autoR = p.at(6).toInt();
    const bool hold = p.at(7).toInt() != 0;
    {
        const QSignalBlocker b1(m_auto), b2(m_hold), b3(m_rel), b4(m_range);
        m_auto->setChecked(autoR == 1);
        m_hold->setChecked(hold);
        m_rel->setChecked(rel);
        if (rIdx >= 1 && rIdx <= m_range->count())
            m_range->setCurrentIndex(rIdx - 1);
    }
    {
        const QSignalBlocker b(m_freq);
        m_freq->setChecked(p.at(4).toInt() == 5);
    }
    QStringList flags;
    const QString chip = QStringLiteral("<span style=\"color:%1\"><b>%2</b></span>");
    if (autoR == 1)
        flags << chip.arg(QStringLiteral("#4ade80"), tr("AUTO"));
    else if (autoR == 0)
        flags << chip.arg(QStringLiteral("#fbbf24"), tr("MANUAL"));
    if (hold)
        flags << chip.arg(QStringLiteral("#f87171"), tr("HOLD"));
    if (rel)
        flags << chip.arg(QStringLiteral("#38bdf8"), tr("REL"));
    if (health != 0 && health != 6 && health >= 0 && health < 9)
        flags << chip.arg(QStringLiteral("#94a3b8"), QString::fromLatin1(kHealth[health]));
    else if (health == 14) // the chip shows no number
        flags << chip.arg(QStringLiteral("#94a3b8"), tr("NO READING"));
    m_flags->setText(flags.join(QStringLiteral("&nbsp;&nbsp;")));

    // Trend and log once per new meter reading (sequence).
    const unsigned long seq = p.at(9).toULong();
    if (seq != m_lastSeq) {
        m_lastSeq = seq;
        m_trend->push(std::isfinite(logged) ? raw : logged); // deg C: the labels convert
        if (m_logFile.isOpen()) {
            m_logOut << QDateTime::currentDateTime().toString(Qt::ISODateWithMs) << ','
                     << (fn >= 0 && fn < kFnCount ? kFns[fn].label : "?") << ','
                     << (health == 6 ? QStringLiteral("OL")
                         : std::isfinite(logged) ? QString::number(logged, 'g', 10)
                                                 : QString())
                     << ',' << unit << '\n';
            m_logOut.flush();
            if (m_logOut.status() != QTextStream::Ok) { // disk full, volume gone: never a silent gap
                const QString path = m_logFile.fileName();
                m_log->setChecked(false); // toggleLog closes the file
                emit notice(tr("DMM log stopped: could not write %1").arg(path));
            }
        }
    }
}

// SYST:DMM:STAT? = count,min,max,avg,qty,seq
void DmmPanel::applyStats(const QString &text)
{
    const QStringList p = text.split(QLatin1Char(','));
    if (p.size() < 4)
        return;
    const QString unit = unitFor(m_fn);
    auto val = [&](const QString &s) {
        bool ok = false;
        const double v = s.toDouble(&ok);
        if (!ok || !std::isfinite(v))
            return QStringLiteral("--");
        if (m_fn == 12)
            return QString::number(shown(m_fn, v, m_rel->isChecked()), 'f', 1) + QLatin1Char(' ') + unit;
        QString pre;
        return siText(v, &pre) + QLatin1Char(' ') + pre + unit;
    };
    const QString tag = QStringLiteral("<span style=\"color:#94a3b8\">%1</span> %2");
    m_stats->setText(QStringList{tag.arg(tr("n"), p.at(0)), tag.arg(tr("min"), val(p.at(1))),
                                 tag.arg(tr("max"), val(p.at(2))), tag.arg(tr("avg"), val(p.at(3)))}
                         .join(QStringLiteral("&nbsp;&nbsp;&nbsp;&nbsp;")));
}

// SYST:DMM:RANG:LIST? = count,max1,max2...
void DmmPanel::applyRanges(const QString &text)
{
    const QStringList p = text.split(QLatin1Char(','));
    const QSignalBlocker b(m_range);
    m_range->clear();
    m_ranges.clear();
    const QString unit = unitFor(m_fn);
    for (int i = 1; i < p.size(); ++i) {
        bool ok = false;
        const double v = p.at(i).toDouble(&ok);
        if (!ok)
            continue;
        m_ranges << v;
        QString pre;
        QString t = siText(v, &pre);
        while (t.contains(QLatin1Char('.')) && (t.endsWith(QLatin1Char('0')) || t.endsWith(QLatin1Char('.'))))
            t.chop(1);
        m_range->addItem(t + QLatin1Char(' ') + pre + unit);
    }
    m_range->setEnabled(m_range->count() > 0);
    m_auto->setEnabled(m_range->count() > 0); // NAN: the meter chooses the range by itself
}

void DmmPanel::toggleLog(bool on)
{
    if (!on) {
        if (m_logFile.isOpen()) {
            m_logOut.flush();
            m_logFile.close();
        }
        return;
    }
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString def = QDir(dir).filePath(
        QStringLiteral("zoyi_dmm_%1.csv")
            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))));
    const QString path =
        QFileDialog::getSaveFileName(this, tr("Log DMM readings"), def, tr("CSV (*.csv)"));
    if (path.isEmpty()) {
        const QSignalBlocker b(m_log);
        m_log->setChecked(false);
        return;
    }
    m_logFile.setFileName(path);
    if (!m_logFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
        const QSignalBlocker b(m_log);
        m_log->setChecked(false);
        emit notice(tr("Could not write %1").arg(path));
        return;
    }
    m_logOut.setDevice(&m_logFile);
    m_logOut.resetStatus(); // a failed earlier log must not stop this one
    m_logOut << "time,function,value,unit\n";
}
