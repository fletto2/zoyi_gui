#include "waveview.h"

#include "core/decode.h"

#include <vector>

#include "controldock.h" // fmt::seconds / fmt::volts
#include "theme.h"
#include "core/lanczos.h"

#include <QFontMetrics>
#include <QAction>
#include <QActionGroup>
#include <QColor>
#include <QDateTime>
#include <QFont>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QSettings>
#include <QResizeEvent>
#include <QWheelEvent>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <limits>

namespace {

// Draws src of img (device pixel ratio 1) with its top left at device pixel pos of the painter's
// deviceTransform (scale and translation only). A pixel copy: under a scaled transform Qt
// resamples the image even at 1:1, about 5 ms more for the plot at 4K and 150 %.
void drawDevicePixels(QPainter &p, QPoint pos, const QImage &img, const QRect &src)
{
    const QTransform dt = p.deviceTransform();
    if (dt.m11() <= 0.0 || dt.m22() <= 0.0)
        return;
    p.save();
    p.setWorldTransform(QTransform::fromScale(1.0 / dt.m11(), 1.0 / dt.m22()), true);
    p.drawImage(QPointF(pos.x() - dt.dx(), pos.y() - dt.dy()), img, src);
    p.restore();
}

// Plot margins: left CH1/CH2 markers, right trigger marker + voltage,
// top time scale + trigger T triangle.
constexpr int kLeft = 26, kRight = 58, kTop = 30, kBottom = 14;

QString fmtAxisTime(double t, double div)
{
    double factor = 1e-9;
    QString unit = QStringLiteral("ns");
    if (div >= 1.0 - 1e-9) {
        factor = 1.0;
        unit = QStringLiteral("s");
    } else if (div >= 1e-3 * (1.0 - 1e-6)) {
        factor = 1e-3;
        unit = QStringLiteral("ms");
    } else if (div >= 1e-6 * (1.0 - 1e-6)) {
        factor = 1e-6;
        unit = QString(QChar(0x00B5)) + QLatin1Char('s');
    }
    double val = t / factor;
    if (std::abs(val) < 1e-4)
        val = 0.0;
    const int dec = std::abs(val - std::round(val)) < 1e-3             ? 0
                    : std::abs(val * 10.0 - std::round(val * 10.0)) < 1e-3 ? 1
                                                                           : 2;
    return QStringLiteral("%1 %2").arg(QString::number(val, 'f', dec), unit);
}


// Phosphor time constant: the layer retains this fraction per 16.67 ms of
// WALL time (a 60 f/s CRT), independent of the frame rate the scope
// delivers.
constexpr double kRetainPerTick = 0.40;
constexpr double kTickMs = 1000.0 / 60.0;

// The traces as bands of device pixel columns, written straight into an image of the plot and
// drawn with one drawImage. Wide AA pens on a 1000+ point polyline cost about 210 ms a frame on
// the Mac (the stroker's round joins make a huge self-overlapping outline), and the outlines that
// replaced them still went through Qt's polygon rasterizer: 30-130 ms a frame for the bands of two
// channels at 4K, about 3700 device columns each (offscreen bench, 2026-12-16). Here a column costs
// only the pixels it covers.
//
// A band is the min/max device y of the trace in each column, drawn with a square brush: each
// column takes the extremes of its neighbours within reachL / reachR columns, then reaches hw
// above and below them. Its top and bottom pixels are covered in part, which antialiases the
// edges.
//
// Device pixels are those of the painter's deviceTransform(), which has the widget's place in
// its window: the image's pixels then land on the screen's own, a plain copy at any scale (at
// 150 % a child widget can sit half a device pixel off the grid of combinedTransform()).
class SpanLayer {
    // The mean of clamp(s, 0, 1) for s running straight from a to b.
    static double coverBelow(double a, double b)
    {
        const auto g = [](double s) { return s <= 0.0 ? 0.0 : s >= 1.0 ? s - 0.5 : 0.5 * s * s; };
        if (std::abs(b - a) < 1e-9)
            return qBound(0.0, a, 1.0);
        return (g(b) - g(a)) / (b - a);
    }

public:
    // img: kept between frames, all transparent outside a flush. origin: the device pixel of the
    // image's top left; size: the plot in device pixels. direct: img is the painter's own device,
    // of that size, with origin (0, 0): the bands are written in place and flush() draws nothing.
    SpanLayer(QImage &img, QPoint origin, QSize size, bool direct = false)
        : m_img(img), m_origin(origin), m_direct(direct)
    {
        if (!direct && (m_img.size() != size || m_img.format() != QImage::Format_ARGB32_Premultiplied)) {
            m_img = QImage(size, QImage::Format_ARGB32_Premultiplied);
            m_img.fill(Qt::transparent);
        }
        m_y0 = m_all0 = m_img.height();
        m_y1 = m_all1 = 0;
    }

    int width() const { return m_img.width(); }
    int height() const { return m_img.height(); }
    QPoint origin() const { return m_origin; }
    // Rows [y0, y1) written since construction (bands and touch()), for a direct layer's owner.
    int rowsFrom() const { return qMin(m_all0, m_y0); }
    int rowsTo() const { return qMax(m_all1, m_y1); }
    // Rows the painter drew into (direct): they count as written.
    void touch(int y0, int y1)
    {
        m_y0 = qMin(m_y0, qMax(0, y0));
        m_y1 = qMax(m_y1, qMin(m_img.height(), y1));
    }

    // lo/hi: per column, in device y from the image's top; empty where lo > hi. The brush
    // reaches reachL columns to the left and reachR to the right, hw above and below.
    void band(const QVector<double> &lo, const QVector<double> &hi, int reachL, int reachR, double hw,
              const QColor &color)
    {
        const int w = m_img.width(), h = m_img.height();
        if (w <= 0 || h <= 0)
            return;
        const QRgb pm = qPremultiply(color.rgba());
        const quint32 sa = qAlpha(pm), sr = qRed(pm), sg = qGreen(pm), sb = qBlue(pm);
        // The colour at a coverage of k/256, and source-over of it.
        const auto source = [&](quint32 k) {
            return (((sa * k) >> 8) << 24) | (((sr * k) >> 8) << 16) | (((sg * k) >> 8) << 8) | ((sb * k) >> 8);
        };
        const auto over = [](quint32 *px, quint32 src) {
            const quint32 d = *px, inv = 255 - (src >> 24);
            if (!d || !inv) {
                *px = src;
                return;
            }
            // Premultiplied: d * (1 - a) + src, two channels per multiply.
            const quint32 rb = (((d & 0xff00ffu) * inv) >> 8) & 0xff00ffu;
            const quint32 ag = ((((d >> 8) & 0xff00ffu) * inv) >> 8) & 0xff00ffu;
            *px = src + (rb | (ag << 8));
        };
        const quint32 full = source(256);
        uchar *const bits = m_img.bits(); // once: scanLine() checks for a detach on every call
        const qsizetype bpl = m_img.bytesPerLine();
        const auto at = [&](int y, int c) { return reinterpret_cast<quint32 *>(bits + y * bpl) + c; };
        // The band's top and bottom per column (top > bottom: empty).
        m_top.resize(w);
        m_bot.resize(w);
        for (int c = 0; c < w; ++c) {
            double l = std::numeric_limits<double>::infinity(), u = -l;
            for (int j = qMax(0, c - reachR); j <= qMin(w - 1, c + reachL); ++j) {
                if (lo[j] <= hi[j]) {
                    l = qMin(l, lo[j]);
                    u = qMax(u, hi[j]);
                }
            }
            m_top[c] = l - hw;
            m_bot[c] = u + hw;
        }
        const auto filled = [&](int c) { return c >= 0 && c < w && m_top[c] <= m_bot[c]; };
        for (int c = 0; c < w; ++c) {
            if (!filled(c))
                continue;
            // As the outline of a polygon through the column middles: in a column the top runs
            // straight from halfway to the left neighbour to halfway to the right one, and so
            // does the bottom. That smooths the steps from column to column.
            const double tl = filled(c - 1) ? 0.5 * (m_top[c - 1] + m_top[c]) : m_top[c];
            const double tr = filled(c + 1) ? 0.5 * (m_top[c] + m_top[c + 1]) : m_top[c];
            const double bl = filled(c - 1) ? 0.5 * (m_bot[c - 1] + m_bot[c]) : m_bot[c];
            const double br = filled(c + 1) ? 0.5 * (m_bot[c] + m_bot[c + 1]) : m_bot[c];
            const double tMin = qMin(tl, tr), tMax = qMax(tl, tr), bMin = qMin(bl, br), bMax = qMax(bl, br);
            if (bMax <= 0.0 || tMin >= h)
                continue;
            const int it = qMax(0, int(std::floor(tMin))), ib = qMin(h - 1, int(std::ceil(bMax)) - 1);
            if (ib < it)
                continue;
            m_y0 = qMin(m_y0, it);
            m_y1 = qMax(m_y1, ib + 1);
            // Rows fully inside both edges.
            const int fullFrom = int(std::ceil(tMax)), fullTo = int(std::floor(bMin)); // [fullFrom, fullTo)
            for (int y = it; y <= ib; ++y) {
                if (y >= fullFrom && y + 1 <= fullTo) {
                    over(at(y, c), full);
                    continue;
                }
                // Area of the row [y, y + 1) x [0, 1) below the top and above the bottom
                // (the top is above the bottom all across, so the two add up less the row).
                const double cov = coverBelow(y + 1 - tl, y + 1 - tr) + coverBelow(bl - y, br - y) - 1.0;
                const quint32 k = quint32(qBound(0.0, cov, 1.0) * 256.0 + 0.5);
                if (k)
                    over(at(y, c), k >= 256 ? full : source(k));
            }
        }
    }

    // Draws the rows written since the last flush, in device pixels, and clears them. Direct:
    // they are in place already.
    void flush(QPainter &p)
    {
        if (m_y1 <= m_y0)
            return;
        if (!m_direct) {
            drawDevicePixels(p, m_origin + QPoint(0, m_y0), m_img, QRect(0, m_y0, m_img.width(), m_y1 - m_y0));
            std::memset(m_img.bits() + m_y0 * m_img.bytesPerLine(), 0,
                        size_t(m_y1 - m_y0) * m_img.bytesPerLine());
        }
        m_all0 = qMin(m_all0, m_y0);
        m_all1 = qMax(m_all1, m_y1);
        m_y0 = m_img.height();
        m_y1 = 0;
    }

private:
    QImage &m_img;
    QPoint m_origin;
    bool m_direct = false;
    QVector<double> m_top, m_bot; // band(): the band's edges per column
    int m_y0 = 0, m_y1 = 0;       // rows written since the last flush
    int m_all0 = 0, m_all1 = 0;   // rows flushed since construction
};

} // namespace

WaveView::WaveView(QWidget *parent)
    : QWidget(parent)
    , m_render(this)
{
    setMouseTracking(true);
    setCursor(Qt::CrossCursor);
    // paintEvent fills every pixel: no background fill by Qt before it (a pass over 8 M pixels at 4K).
    setAttribute(Qt::WA_OpaquePaintEvent);

    // Trace rendering: sin(x)/x reconstruction by default (what the scope
    // itself shows), plain polyline as an option; phosphor-style intensity
    // fade on by default. All persisted.
    QSettings s;
    m_renderSinc = s.value(QStringLiteral("trace/sinc"), true).toBool();
    m_persist = s.value(QStringLiteral("trace/persist"), true).toBool();
    m_infinite = s.value(QStringLiteral("trace/infinite"), false).toBool();
    m_persistSecs = s.value(QStringLiteral("trace/persistSecs"), 0).toInt();
    if (m_persistSecs != 1 && m_persistSecs != 5)
        m_persistSecs = 0;
    m_avgN = qBound(1, s.value(QStringLiteral("trace/average"), 1).toInt(), 64);
    m_xy = s.value(QStringLiteral("trace/xy"), false).toBool();
    m_samples = qBound(0, s.value(QStringLiteral("trace/samples"), 0).toInt(), 3);
    setContextMenuPolicy(Qt::CustomContextMenu);
    connect(this, &QWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) {
        QMenu m(this);
        QAction *sinc = m.addAction(tr("Sinc interpolation (sin x/x)"));
        QAction *line = m.addAction(tr("Line"));
        m.addSeparator();
        QMenu *fade = m.addMenu(tr("Intensity fade (persistence)"));
        // How long: -1 off, 0 the quick fade of 0.1 s, 1 and 5 s, kForever.
        constexpr int kForever = 1000;
        const int fadeNow = !m_persist ? -1 : m_infinite ? kForever : m_persistSecs;
        QList<QAction *> fadeActs;
        auto *fgrp = new QActionGroup(&m);
        for (int secs : {-1, 0, 1, 5, kForever}) {
            QAction *a = fade->addAction(secs < 0           ? tr("Off")
                                         : secs == 0        ? tr("0.1 s") // kRetainPerTick: 0.4 % are left by then
                                         : secs == kForever ? tr("Infinite")
                                                            : tr("%1 s").arg(secs));
            a->setCheckable(true);
            a->setChecked(secs == fadeNow);
            a->setData(secs);
            fgrp->addAction(a);
            fadeActs << a;
        }
        fade->addSeparator();
        QAction *clr = fade->addAction(tr("Clear"));
        QMenu *avg = m.addMenu(tr("Average (PC)"));
        QList<QAction *> avgActs;
        auto *agrp = new QActionGroup(&m);
        for (int n : {1, 2, 4, 8, 16, 32, 64}) {
            QAction *a = avg->addAction(n == 1 ? tr("Off") : tr("%1 frames").arg(n));
            a->setCheckable(true);
            a->setChecked(n == m_avgN);
            a->setData(n);
            agrp->addAction(a);
            avgActs << a;
        }
        QMenu *smp = m.addMenu(tr("Samples"));
        static const char *const kMeterNames[3] = {QT_TR_NOOP("Peak"), QT_TR_NOOP("HD mean"),
                                                   QT_TR_NOOP("Auto (HD/Peak)")};
        QList<QAction *> smpActs;
        auto *sgrp = new QActionGroup(&m);
        for (int i = 0; i < 4; ++i) {
            const QString name = i == 0 ? (m_meterReduce >= 0 ? tr("Follow the meter (%1)").arg(tr(kMeterNames[m_meterReduce]))
                                                               : tr("Follow the meter"))
                                        : tr(kMeterNames[i - 1]);
            QAction *a = smp->addAction(name);
            a->setCheckable(true);
            a->setChecked(i == m_samples);
            a->setData(i);
            sgrp->addAction(a);
            smpActs << a;
        }
        smpActs[2]->setToolTip(tr("Dense traces: each pixel column at the mean of its samples"));
        smp->setToolTipsVisible(true);
        QAction *xy = m.addAction(tr("XY (%1 = X, %2 = Y)").arg(theme::channelName(0), theme::channelName(1)));
        m.addSeparator();
        QAction *clean = m.addAction(tr("Clean view (F11)"));
        sinc->setCheckable(true);
        line->setCheckable(true);
        xy->setCheckable(true);
        sinc->setChecked(m_renderSinc);
        line->setChecked(!m_renderSinc);
        xy->setChecked(m_xy);
        xy->setEnabled(m_xyAllowed);
        if (!m_xyAllowed)
            xy->setText(tr("XY: the ZT702S has one input"));
        auto *grp = new QActionGroup(&m);
        grp->addAction(sinc);
        grp->addAction(line);
        QAction *picked = m.exec(mapToGlobal(pos));
        if (!picked)
            return;
        QSettings s3;
        if (picked == clean) {
            emit cleanViewToggled();
            return;
        } else if (picked == clr) {
            if (!m_phosphor.isNull())
                m_phosphor.fill(Qt::transparent);
        } else if (fadeActs.contains(picked)) {
            const int secs = picked->data().toInt();
            m_persist = secs >= 0;
            m_infinite = secs == kForever;
            m_persistSecs = secs > 0 && !m_infinite ? secs : 0;
            s3.setValue(QStringLiteral("trace/persist"), m_persist);
            s3.setValue(QStringLiteral("trace/infinite"), m_infinite);
            s3.setValue(QStringLiteral("trace/persistSecs"), m_persistSecs);
            if (!m_persist && !m_phosphor.isNull())
                m_phosphor.fill(Qt::transparent);
        } else if (picked == xy) {
            m_xy = xy->isChecked();
            s3.setValue(QStringLiteral("trace/xy"), m_xy);
            if (!m_phosphor.isNull())
                m_phosphor.fill(Qt::transparent);
        } else if (smpActs.contains(picked)) {
            m_samples = picked->data().toInt();
            m_auto[0] = m_auto[1] = AutoMean{};
            s3.setValue(QStringLiteral("trace/samples"), m_samples);
        } else if (avgActs.contains(picked)) {
            m_avgN = picked->data().toInt();
            for (auto &a : m_avgAcc)
                a.clear();
            s3.setValue(QStringLiteral("trace/average"), m_avgN);
        } else {
            m_renderSinc = picked == sinc;
            QSettings s2;
            s2.setValue(QStringLiteral("trace/sinc"), m_renderSinc);
            emit renderSincChanged(m_renderSinc);
        }
        m_liveDirty = true;
        update();
    });

    // The render tick drives everything visible: phosphor decay, new-frame
    // draws and repaints, all at ~60 Hz wall clock.
    m_render.setInterval(16);
    connect(&m_render, &QTimer::timeout, this, &WaveView::onRenderTick);
    m_render.start();
    m_decayClock.start();
    m_statClock.start();
    m_emitClock.start();
}

void WaveView::setRecord(const WaveFrame &rec)
{
    m_rec = rec;
    m_haveRec = true;
    if (!rec.running) {
        // Deep record: the stopped view shows it from now on. The view
        // window stays where it was (clamped into the record).
        m_frame = rec;
        ++m_frameSeq;
        m_deep = true;
        m_devLock = false;
        if (!m_have) {
            m_have = true;
            viewToRecord();
        } else {
            clampView();
        }
        m_newFrame = true;
    }
    emit recordChanged();
}

// : exponential running average, weight 1/n, like a scope's average
// mode. The accumulator restarts when the sampling changes (count, xinc,
// xorig, timebase), so a knob turn shows at once. Where the record start wanders
// (m_originSlack) a frame is shifted by whole samples onto the accumulator's time grid.
void WaveView::averageFrame(WaveFrame &f)
{
    for (int c = 0; c < 2; ++c) {
        ChannelFrame &ch = f.ch[c];
        QVector<float> &acc = m_avgAcc[c];
        if (!ch.valid || ch.v.isEmpty() || ch.isPeak()) {
            acc.clear();
            continue;
        }
        double *key = m_avgKey[c];
        const bool same = acc.size() == ch.v.size() && key[0] == ch.xinc
                          && std::abs(key[1] - ch.xorig) <= ch.xinc * qMax(1.5, m_originSlack)
                          && key[2] == f.scal;
        if (!same) {
            acc = ch.v;
            key[0] = ch.xinc;
            key[1] = ch.xorig;
            key[2] = f.scal;
            continue;
        }
        const float k = 1.0f / float(m_avgN);
        float *a = acc.data();
        const float *v = ch.v.constData();
        const int n = int(acc.size());
        const int shift = m_originSlack > 0.0 ? qRound((ch.xorig - key[1]) / ch.xinc) : 0;
        if (shift != 0) {
            // Sample i of this frame is sample i + shift of the accumulator. What the accumulator
            // does not have yet is taken as it is.
            QVector<float> moved = ch.v;
            float *m = moved.data();
            for (int i = qMax(0, -shift); i < qMin(n, n - shift); ++i)
                m[i] = a[i + shift] + (v[i] - a[i + shift]) * k;
            acc = moved;
            key[1] += shift * ch.xinc; // the same grid: the rounding does not add up
        } else {
            for (int i = 0; i < n; ++i)
                a[i] += (v[i] - a[i]) * k;
        }
        if (m_originSlack > 0.0)
            ch.xorig = key[1];
        ch.v = acc;
    }
}

// : XY. CH1 drives X, CH2 drives Y, both in their own screen
// divisions ((v + offs) / vdiv), 8 divisions square in the grid center.
void WaveView::drawXY(QPainter &p, const Grid &g)
{
    const ChannelFrame &x = m_frame.ch[0], &y = m_frame.ch[1];
    if (!x.valid || !y.valid || x.v.isEmpty() || y.v.isEmpty() || x.vdiv <= 0.0
        || y.vdiv <= 0.0) {
        p.setPen(QColor(0x94, 0xa3, 0xb8));
        p.drawText(QRect(g.x, g.y, g.w, g.h), Qt::AlignCenter, tr("XY needs %1 and %2 on").arg(theme::channelName(0), theme::channelName(1)));
        return;
    }
    const double div = g.h / 8.0;
    const double cx = g.x + g.w / 2.0, cy = g.y + g.h / 2.0;
    const int n = qMin(x.v.size(), y.v.size());
    QPainterPath path;
    for (int i = 0; i < n; ++i) {
        const double px = cx + (x.v.at(i) + x.offs) / x.vdiv * div;
        const double py = cy - (y.v.at(i) + y.offs) / y.vdiv * div;
        if (i == 0)
            path.moveTo(px, py);
        else
            path.lineTo(px, py);
    }
    p.setClipRect(QRect(g.x, g.y, g.w, g.h));
    QColor c(0x4a, 0xde, 0x80);
    p.setPen(QPen(c, 1.2));
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);
    p.setClipping(false);
}

void WaveView::setMeterReduction(int r)
{
    if (r == m_meterReduce)
        return;
    m_meterReduce = r;
    if (m_samples == 0) {
        m_auto[0] = m_auto[1] = AutoMean{};
        m_liveDirty = true;
        update();
    }
}

int WaveView::reduction() const
{
    return m_samples ? m_samples - 1 : qMax(0, m_meterReduce);
}

bool WaveView::AutoMean::update(int noise, int band, int excursion, bool fresh)
{
    // Noise alone spans about two typical columns; a column reaching
    // further than that holds a pulse the mean would hide.
    const bool noiseOnly = band >= 2 * noise && excursion <= 2 * noise + 4;
    if (!decided) {
        decided = true;
        mean = noiseOnly;
        clean = 0;
    } else if (fresh && !noiseOnly) {
        mean = false;
        clean = 0;
    } else if (fresh && !mean && ++clean >= kCleanFrames) {
        mean = true;
    }
    return mean;
}

void WaveView::setFrame(const WaveFrame &f)
{
    // Stopped with the deep record: stopped frames still in flight carry a
    // window slice only, the deep record is better.
    if (m_deep && !f.running)
        return;
    if (f.running && (m_deep || (m_have && !m_frame.running)))
        m_runShift = 0.0; // RUN starts on the device screen (pump does the same)
    if (f.running) {
        m_deep = false;
        // The decoder's result is of the stopped record that is gone now.
        m_decode.reset();
        m_decodeMark1 = -1.0;
    }
    // Hold the last good frame while the pump settles a wheel step (a
    // short wait beats a blank or half trace). Guard: after
    // 2 s of unsettled frames take them anyway.
    if (!f.settled && m_have) {
        if (!m_holdClock.isValid())
            m_holdClock.start();
        if (m_holdClock.elapsed() < 2000)
            return;
    }
    m_holdClock.invalidate();
    WaveFrame use = f; // : PC-side running average of running frames
    if (m_avgN > 1 && f.running && !f.roll)
        averageFrame(use);
    if (f.roll && f.running && f.snapMs > 0) {
        // Smooth roll: the display delay must cover the time from one
        // SNAP until the next frame arrives, or the right edge runs dry.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (m_rollPrevSnap > 0) {
            const double need = double(now - m_rollPrevSnap) + 10.0;
            m_rollTarget = need > m_rollTarget ? need
                                               : m_rollTarget + 0.05 * (need - m_rollTarget);
            m_rollTarget = qBound(30.0, m_rollTarget, 380.0);
        } else {
            m_rollD = m_rollTarget;
        }
        m_rollPrevSnap = f.snapMs;
        histFeed(f);
    } else {
        m_rollPrevSnap = 0;
        m_rollShift = 0.0;
        m_hist = RollHist{};
    }
    m_frame = use;
    ++m_frameSeq;
    if (!m_have) {
        m_have = true;
        if (f.running)
            applyDeviceWindow();
        else
            viewToRecord();
    } else if (f.running && !m_devLock) {
        applyDeviceWindow();
    }
    m_newFrame = true; // the render tick draws it
}

WaveView::Grid WaveView::grid() const
{
    return {kLeft, kTop, width() - kLeft - kRight, height() - kTop - kBottom};
}

int WaveView::firstChannel() const
{
    for (int i = 0; i < 2; ++i)
        if (m_frame.ch[i].valid && m_frame.ch[i].count > 0)
            return i;
    return -1;
}

double WaveView::dataSpan() const
{
    const int c = firstChannel();
    if (c < 0)
        return 0.0;
    const int n = m_frame.ch[c].v.size();
    return n > 1 ? double(n - 1) * m_frame.ch[c].xinc : m_frame.ch[c].xinc;
}

double WaveView::dataStart() const
{
    const int c = firstChannel();
    if (c < 0)
        return 0.0;
    return m_frame.ch[c].xorig;
}

void WaveView::applyDeviceWindow()
{
    // The device screen window: 10*scal wide, trigger at POS% (screen
    // center time == TIM:OFFS, measured on the meter).
    if (m_frame.scal > 0.0) {
        m_span = 10.0 * m_frame.scal;
        m_center = devCenter() + m_runShift;
        clampView();
    }
}

double WaveView::devCenter() const
{
    return (0.5 - m_frame.pos / 100.0) * m_span;
}

void WaveView::emitShift(bool final)
{
    if (final || !m_emitClock.isValid() || m_emitClock.elapsed() >= 80) {
        emit viewShiftRequested(m_runShift);
        m_emitClock.restart();
    }
    // A skipped move is covered by the next one or by the final emit on
    // release.
}

void WaveView::viewToRecord()
{
    // Test pass 3 bug (5): an app started while the meter is stopped fitted
    // the whole 64K record into the plot (and drew it at 4-5 f/s). Show the
    // meter's own screen window instead, as a Space-stop from a running app
    // does. The whole record stays reachable by zooming out.
    if (m_frame.scal > 0.0) {
        m_runShift = 0.0;
        applyDeviceWindow();
        return;
    }
    if (m_frame.recT1 > m_frame.recT0) {
        m_span = m_frame.recT1 - m_frame.recT0;
        m_center = (m_frame.recT0 + m_frame.recT1) / 2.0;
    } else {
        m_span = dataSpan();
        m_center = dataStart() + m_span / 2.0;
    }
    clampView();
}

void WaveView::clampView()
{
    if (m_span <= 0.0)
        return;
    if (m_have && !m_frame.running && m_frame.recT1 > m_frame.recT0) {
        // Stopped: free view inside the stored record.
        const double t0 = m_frame.recT0, t1 = m_frame.recT1;
        if (m_span > t1 - t0)
            m_span = t1 - t0;
        const double lo = t0 + m_span / 2.0, hi = t1 - m_span / 2.0;
        m_center = lo > hi ? (t0 + t1) / 2.0 : qBound(lo, m_center, hi);
    } else if (m_have && m_frame.running && m_frame.recT1 > m_frame.recT0) {
        // Running: the view may sit anywhere inside the record (pan).
        const double t0 = m_frame.recT0, t1 = m_frame.recT1;
        const double lo = t0 + m_span / 2.0, hi = t1 - m_span / 2.0;
        m_center = lo > hi ? (t0 + t1) / 2.0 : qBound(lo, m_center, hi);
    } else {
        // Running, record not known yet: the window contains the trigger.
        m_center = qBound(-m_span / 2.0, m_center, m_span / 2.0);
    }
}

QList<double> WaveView::spanLadder() const
{
    QList<double> out;
    for (const double scal : m_timebases)
        out << 10.0 * scal;
    return out;
}

void WaveView::setCaps(const DeviceCaps &caps)
{
    m_timebases = caps.timebases();
    // A trigger without a fixed sample: the record begins a few samples earlier or later each time,
    // within 16 each way. The traces are drawn by their time from the trigger: the ghosts stay right.
    m_originSlack = caps.trigFixed ? 33.0 : 0.0;
    m_offsSteps = caps.offsSteps;
}

bool WaveView::ensurePhosphor()
{
    const qreal dpr = devicePixelRatioF();
    if (width() <= 0 || height() <= 0)
        return false;
    const QSize phys(qRound(width() * dpr), qRound(height() * dpr));
    if (m_phosphor.isNull() || !qFuzzyCompare(double(m_phosDpr), double(dpr))
        || m_phosphor.size() != phys) {
        m_phosphor = QPixmap(phys);
        m_phosphor.setDevicePixelRatio(dpr);
        m_phosphor.fill(Qt::transparent);
        m_live = QPixmap(phys);
        m_live.setDevicePixelRatio(dpr);
        m_live.fill(Qt::transparent);
        m_phosDpr = dpr;
    }
    return true;
}

bool WaveView::phosKeyMatches() const
{
    if (m_span != m_phSpan || m_center != m_phCenter || m_renderSinc != m_phSinc)
        return false;
    for (int c = 0; c < 2; ++c) {
        const ChannelFrame &cf = m_frame.ch[c];
        const bool v = cf.valid && !cf.v.isEmpty() && cf.xinc > 0.0 && cf.yinc > 0.0;
        if (v != m_phValid[c])
            return false;
        if (v && (chanVdiv(c) != m_phVdiv[c] || chanOffs(c) != m_phOffs[c]))
            return false;
        // Keyed on the meter's time base (xorig - tshift): the per-frame
        // sub-sample trigger shift must not clear the ghosts.
        const double moved = std::abs(cf.xorig - cf.tshift - m_phXorig[c]);
        if (v && (cf.xinc != m_phXinc[c] || moved > m_originSlack * cf.xinc
                  || cf.yinc != m_phYinc[c] || cf.stride != m_phStride[c]))
            return false;
    }
    return true;
}

void WaveView::phosKeySave()
{
    m_phSpan = m_span;
    m_phCenter = m_center;
    m_phSinc = m_renderSinc;
    for (int c = 0; c < 2; ++c) {
        const ChannelFrame &cf = m_frame.ch[c];
        const bool v = cf.valid && !cf.v.isEmpty() && cf.xinc > 0.0 && cf.yinc > 0.0;
        m_phValid[c] = v;
        m_phXinc[c] = cf.xinc;
        m_phXorig[c] = cf.xorig - cf.tshift;
        m_phYinc[c] = cf.yinc;
        m_phStride[c] = cf.stride;
        m_phVdiv[c] = chanVdiv(c);
        m_phOffs[c] = chanOffs(c);
    }
}

double WaveView::chanVdiv(int c) const
{
    const ChannelFrame &cf = m_frame.ch[c];
    return cf.vdiv > 0.0 ? cf.vdiv : cf.yinc * kCodesPerDiv;
}

double WaveView::chanOffs(int c) const
{
    if (m_tagDrag == c || m_tagHeld[c])
        return m_tagOffs[c];
    return m_frame.ch[c].offs;
}

bool WaveView::channelMap(int c, double &vdiv, double &offs) const
{
    if (!m_have || c < 0 || c > 1 || !m_frame.ch[c].valid)
        return false;
    vdiv = chanVdiv(c);
    offs = chanOffs(c);
    return vdiv > 0.0;
}

double WaveView::tagY(int c, const Grid &g) const
{
    const double vdiv = chanVdiv(c);
    const double cy = g.y + g.h / 2.0;
    const double y = vdiv > 0.0 ? cy - (chanOffs(c) / vdiv) * (g.h / 8.0) : cy;
    return qBound(double(g.y), y, double(g.y + g.h));
}

int WaveView::tagAt(const QPoint &pos) const
{
    const Grid g = grid();
    if (pos.x() < 0 || pos.x() > g.x + 2)
        return -1;
    // CH2 is drawn last (on top), so it wins a tie.
    for (int c = 1; c >= 0; --c) {
        if (m_frame.ch[c].valid && std::abs(pos.y() - tagY(c, g)) <= 10.0)
            return c;
    }
    return -1;
}

void WaveView::setTrigger(int source, double level, bool known)
{
    m_trigSrc = qBound(1, source, 2);
    m_trigLevel = level;
    m_trigKnown = known && std::isfinite(level);
    update();
}

double WaveView::trigLevel() const
{
    return m_trigDrag || m_trigHeld ? m_trigPrev : m_trigLevel;
}

bool WaveView::trigY(const Grid &g, double &y) const
{
    const int c = m_trigSrc - 1;
    const double vdiv = chanVdiv(c);
    if (!m_trigKnown || !m_frame.ch[c].valid || vdiv <= 0.0)
        return false;
    // Screen divisions of a voltage = (v + offs) / vdiv (ChannelFrame).
    y = g.y + g.h / 2.0 - ((trigLevel() + chanOffs(c)) / vdiv) * (g.h / 8.0);
    return true;
}

bool WaveView::trigTagAt(const QPoint &pos) const
{
    const Grid g = grid();
    double y = 0.0;
    if (pos.x() < g.x + g.w - 2 || pos.x() > width() || !trigY(g, y))
        return false;
    const double ty = qBound(double(g.y), y, double(g.y + g.h));
    return pos.y() >= ty - 10.0 && pos.y() <= ty + 20.0;
}

bool WaveView::fadeGhosts()
{
    if (!m_ghostsLeft) {
        m_decayClock.restart(); // nothing to fade: the next ghost starts from now
        return false;
    }
    // About 30 steps for 1 s, 50 for 5 s. QPainter rounds to the nearest of 255, so a slow fade
    // stops half way and leaves the ghosts there for good; rounded down, every step takes at least 1
    // off, and the fade goes on until the last ghost is gone.
    const qint64 el = m_decayClock.elapsed();
    if (el < (m_persistSecs == 1 ? 30 : 95))
        return false;
    m_decayClock.restart();
    // A few % are left after the whole time, and the rounding takes those. The real time is
    // used: the 16 ms tick seldom ends a step on time.
    const double left = m_persistSecs == 1 ? 0.02 : 0.035;
    const quint64 keep = quint64(256.0 * std::pow(left, double(el) / (1000.0 * m_persistSecs)));
    QImage img = m_phosphor.toImage();
    if (img.format() != QImage::Format_ARGB32_Premultiplied)
        img = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    m_phosphor = QPixmap(); // not shared: no copy
    // Four pixels at a time, two channels of each in one multiply: a 4K layer takes about 3 ms when
    // it is mostly empty (empty blocks are skipped) and 7 ms when it is full. Padding at the row
    // ends, if any, fades too, which does no harm.
    constexpr quint64 kLo = 0x00ff00ff00ff00ffULL;
    auto fade2 = [keep](quint64 v) {
        return ((((v >> 8) & kLo) * keep) & ~kLo) | ((((v & kLo) * keep) >> 8) & kLo);
    };
    uchar *d = img.bits();
    const qsizetype n = img.sizeInBytes();
    quint64 any = 0;
    qsizetype i = 0;
    for (; i + 16 <= n; i += 16) {
        quint64 a, b;
        std::memcpy(&a, d + i, 8);
        std::memcpy(&b, d + i + 8, 8);
        if (!(a | b))
            continue;
        a = fade2(a);
        b = fade2(b);
        std::memcpy(d + i, &a, 8);
        std::memcpy(d + i + 8, &b, 8);
        any |= a | b;
    }
    for (; i + 4 <= n; i += 4) {
        quint32 p;
        std::memcpy(&p, d + i, 4);
        p = quint32(fade2(p));
        std::memcpy(d + i, &p, 4);
        any |= p;
    }
    m_ghostsLeft = any != 0;
    m_phosphor = QPixmap::fromImage(std::move(img));
    return true;
}

void WaveView::onRenderTick()
{
    if (m_devLock && m_devLockSince.elapsed() > 1500)
        m_devLock = false; // device window takes over again
    bool repaint = false; // Repaint only when something changed
    if (m_trigHeld && (m_trigLock.elapsed() > 1500
                       || std::abs(m_trigLevel - m_trigPrev)
                              < chanVdiv(m_trigSrc - 1) / 40.0)) {
        m_trigHeld = false; // the meter's level caught up (or gave up)
        repaint = true;
    }
    for (int c = 0; c < 2; ++c) {
        // Ground tag preview ends once a frame shows the dragged offset.
        if (!m_tagHeld[c])
            continue;
        const double vdiv = chanVdiv(c);
        if (m_tagLock[c].elapsed() > 1500
            || (vdiv > 0.0 && std::abs(m_frame.ch[c].offs - m_tagOffs[c]) < vdiv / 40.0)) {
            m_tagHeld[c] = false;
            m_liveDirty = true;
        }
    }

    // Decay first (a fresh trace keeps its full brightness for one tick).
    if (m_have && m_persist && m_infinite) {
        m_decayClock.restart(); // : infinite persistence, no decay
    } else if (m_have && m_persist && m_persistSecs && !m_phosphor.isNull()) {
        repaint = fadeGhosts() || repaint; // until the last ghost is gone
    } else if (m_have && m_persist && !m_phosphor.isNull()) {
        const qint64 dt = m_decayClock.restart();
        if (dt > 1000) {
            m_phosphor.fill(Qt::transparent); // long stall: no stale ghosts
        } else if (dt > 0) {
            const double retain = std::pow(kRetainPerTick, double(dt) / kTickMs);
            const int alpha = qRound(255.0 * (1.0 - retain));
            if (alpha > 0) {
                QPainter pp(&m_phosphor);
                pp.setCompositionMode(QPainter::CompositionMode_DestinationOut);
                pp.fillRect(rect(), QColor(0, 0, 0, alpha));
            }
        }
    } else {
        m_decayClock.restart(); // keep the clock fresh while not decaying
    }

    if (rollActive()) {
        // Slew the delay (a step would jerk the trace), faster up than down.
        const double d = m_rollTarget - m_rollD;
        m_rollD += qBound(-0.5, d, 2.0);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        m_rollShift = (double(now - m_frame.snapMs) - m_rollD) / 1000.0;
        m_liveDirty = true; // redraw every tick at the new shift
    }
    if (m_newFrame || m_liveDirty) {
        const bool fresh = m_newFrame;
        m_newFrame = false;
        m_liveDirty = false;
        renderLive(fresh);
        if (fresh)
            m_lastFresh.restart();
        repaint = true;
    }
    // The ghosts keep fading for a while after the last new frame (40% per
    // tick, gone to the eye in about 300 ms; the 1 s and 5 s fades ask for
    // their repaints themselves). A slow keepalive repaint
    // covers any overlay change that did not ask for a repaint itself.
    if (m_persist && m_lastFresh.isValid() && m_lastFresh.elapsed() < 400)
        repaint = true;
    if (!m_lastUpdate.isValid() || m_lastUpdate.elapsed() >= 250)
        repaint = true;
    if (repaint) {
        m_lastUpdate.restart();
        update();
    }
}

void WaveView::renderLive(bool fresh)
{
    if (!m_persist) {
        // No ghosts: paintEvent draws the traces from m_traceImg, of the plot only. Two layers
        // of the widget's size cost two clears and two blends a frame (about 10 ms at 4K).
        m_phosphor = QPixmap();
        m_live = QPixmap();
        m_spanImg = QImage();
        m_ghostsLeft = false;
        m_traceDirty = true;
        return;
    }
    m_traceImg = QImage();
    if (!ensurePhosphor())
        return;
    // The live layer still shows the previous frame drawn with the saved
    // mapping. On a fresh frame with the same mapping it becomes a ghost.
    const bool same = phosKeyMatches();
    if (!m_persist || !same || rollActive()) {
        // Mapping changed / fade off. Roll: the trace moves every tick, a
        // ghost would stand still and smear, so no ghosts.
        m_phosphor.fill(Qt::transparent);
    } else if (fresh) {
        QPainter pp(&m_phosphor);
        pp.drawPixmap(0, 0, m_live);
        m_ghostsLeft = true;
    }
    phosKeySave();
    m_live.fill(Qt::transparent);
    if (firstChannel() < 0)
        return; // channels off: nothing live, ghosts already cleared above
    QElapsedTimer drawClock;
    drawClock.start();
    QPainter lp(&m_live);
    lp.setRenderHint(QPainter::Antialiasing, true);
    if (m_xy && m_xyAllowed)
        drawXY(lp, grid());
    else
        drawTraces(lp, grid());
    lp.end();
    m_lastDrawMs = drawClock.nsecsElapsed() / 1e6;
}

void WaveView::drawTraces(QPainter &p, const Grid &g)
{
    if (g.w <= 0 || g.h <= 0 || m_span <= 0.0)
        return;
    const int cy = g.y + g.h / 2;
    const double t0 = m_center - m_span / 2.0, t1 = m_center + m_span / 2.0;

    // Three render paths:
    //  - sparse RAW samples (stride 1) + sinc mode: Lanczos-windowed
    //    sin(x)/x reconstruction, one point per pixel column, evaluated
    //    ONLY between the first and last real sample. Beyond the data the
    //    truncated kernel decays toward 0, which drew a fake line back to
    //    0 at the right edge.
    //  - dense samples (< 0.8 px apart, raw or decimated): per-pixel-column
    //    min/max envelope, so peaks never vanish - regardless of sinc mode.
    //  - sparse decimated (stride > 1) or Line mode: plain polyline. Peak-picking
    //    decimation is firmware work (batch 11 item 2).
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setClipRect(QRect(g.x, g.y, g.w, g.h));
    const double rollShift = rollActive() ? m_rollShift : 0.0;
    // The plot in device pixels: the bands are drawn there (SpanLayer). The painter maps a
    // logical point to dev.map(); only scale and translation (the device pixel ratio, the
    // widget's place in its window). Drawn into the trace cache (paintEvent), the bands go
    // straight into it.
    const QTransform dev = p.deviceTransform();
    const double dpr = dev.m11() > 0.0 ? dev.m11() : 1.0;
    const QPointF devTl = dev.map(QPointF(g.x, g.y)), devBr = dev.map(QPointF(g.x + g.w, g.y + g.h));
    const QPoint devOrigin(int(std::floor(devTl.x())), int(std::floor(devTl.y())));
    const QSize devSize(qMax(0, int(std::ceil(devBr.x())) - devOrigin.x()),
                        qMax(0, int(std::ceil(devBr.y())) - devOrigin.y()));
    const bool direct = p.device() == &m_traceImg && devOrigin.isNull() && m_traceImg.size() == devSize;
    SpanLayer spans(direct ? m_traceImg : m_spanImg, devOrigin, devSize, direct);
    const int devW = spans.width();
    // Logical -> the layer's device x / y.
    const auto toDevX = [&](double x) { return dev.m11() * x + dev.dx() - devOrigin.x(); };
    const auto toDevY = [&](double y) { return dev.m22() * y + dev.dy() - devOrigin.y(); };
    QVector<double> colLo(devW), colHi(devW);
    for (int c = 0; c < 2; ++c) {
        // A copy (the sample vector is shared, not copied) so the roll
        // shift can move xorig for this draw only.
        ChannelFrame cf = m_frame.ch[c];
        if (!cf.valid || cf.v.isEmpty() || cf.xinc <= 0.0 || cf.yinc <= 0.0)
            continue;
        cf.xorig -= rollShift;
        const double vdiv = chanVdiv(c);
        const double off = chanOffs(c); // screen divs = (v + off) / vdiv
        const int n = cf.v.size();
        const double pxPerSample = (cf.xinc / m_span) * g.w;
        const int i0 = qMax(0, int(std::ceil((t0 - cf.xorig) / cf.xinc)));
        const int i1 = qMin(n - 1, int(std::floor((t1 - cf.xorig) / cf.xinc)));
        // The line path takes one sample past each screen edge, so the
        // segment into the edge is drawn (clipped), and a zoom between two
        // samples still shows the line. j0..j1 is that wider range.
        const int j0 = qMax(0, int(std::floor((t0 - cf.xorig) / cf.xinc)));
        const int j1 = qMin(n - 1, int(std::ceil((t1 - cf.xorig) / cf.xinc)));
        if (j1 < j0)
            continue;

        QPolygonF poly;
        // Envelope columns as separate lines, drawn with drawLines() and no
        // antialiasing. As one QPainterPath with wide AA pens it took 1.6 s
        // per frame at about 1400 columns (test run 6 "traces" readout).
        QVector<QLineF> envelope;
        // Per column (or per bucket where buckets are wider than a pixel),
        // volts: for Samples HD mean / Auto. PEAK buckets count at their
        // midpoint: the meter sends no bucket mean.
        struct ColStat { double x, lo, hi, sum; int n; double first, last; };
        QVector<ColStat> cols;
        auto addStat = [&cols](double x, double lo, double hi, double mid) {
            if (!cols.isEmpty() && cols.last().x == x) {
                ColStat &s = cols.last();
                s.lo = qMin(s.lo, lo);
                s.hi = qMax(s.hi, hi);
                s.sum += mid;
                ++s.n;
                s.last = mid;
            } else {
                cols.append({x, lo, hi, mid, 1, mid, mid});
            }
        };
        if (cf.isPeak()) {
            // 0.18.0 WAV:POIN:MODE PEAK: each bucket carries exact [min, max]
            // volts over its stride window. Draw directly as a per-pixel-column
            // envelope so narrow pulses and high-freq carriers never alias away.
            if (pxPerSample < 1.0) {
                int col = -1;
                double yMin = 0.0, yMax = 0.0;
                double prevMin = 0.0, prevMax = 0.0;
                bool havePrev = false;
                auto seal = [&](int colIdx) {
                    if (havePrev) {
                        if (prevMax < yMin)
                            yMin = prevMax;
                        else if (prevMin > yMax)
                            yMax = prevMin;
                    }
                    const double x = g.x + colIdx + 0.5;
                    envelope.append(QLineF(x, yMin, x, yMax));
                    prevMin = yMin;
                    prevMax = yMax;
                    havePrev = true;
                };
                for (int i = i0; i <= i1; ++i) {
                    const double x = g.x + g.w * (cf.xorig + double(i) * cf.xinc - t0)
                                             / m_span;
                    const int px = int(std::floor(x - g.x));
                    if (px < 0)
                        continue;
                    if (px > g.w)
                        break;
                    // Screen y is inverted: vHi (max V) -> smaller y (top).
                    const double yTop = cy - ((cf.vHi[i] + off) / vdiv) * (g.h / 8.0);
                    const double yBot = cy - ((cf.v[i] + off) / vdiv) * (g.h / 8.0);
                    addStat(px + 0.5, cf.v[i], cf.vHi[i], 0.5 * (cf.v[i] + cf.vHi[i]));
                    if (px != col) {
                        if (col >= 0)
                            seal(col);
                        col = px;
                        yMin = yTop;
                        yMax = yBot;
                    } else {
                        yMin = qMin(yMin, yTop);
                        yMax = qMax(yMax, yBot);
                    }
                }
                if (col >= 0)
                    seal(col);
            } else {
                // Wide window with >= 1 px per bucket: interpolate upper/lower
                // envelope linearly across columns so the band stays continuous.
                for (int i = j0; i <= j1; ++i)
                    addStat(g.w * (cf.xorig + double(i) * cf.xinc - t0) / m_span, cf.v[i], cf.vHi[i],
                            0.5 * (cf.v[i] + cf.vHi[i]));
                for (int i = j0; i < j1; ++i) {
                    const double xa = g.w * (cf.xorig + double(i) * cf.xinc - t0) / m_span;
                    const double xb = g.w * (cf.xorig + double(i + 1) * cf.xinc - t0) / m_span;
                    const double ta = cy - ((cf.vHi[i] + off) / vdiv) * (g.h / 8.0);
                    const double ba = cy - ((cf.v[i] + off) / vdiv) * (g.h / 8.0);
                    const double tb = cy - ((cf.vHi[i + 1] + off) / vdiv) * (g.h / 8.0);
                    const double bb = cy - ((cf.v[i + 1] + off) / vdiv) * (g.h / 8.0);
                    const int c0 = qMax(0, int(std::floor(xa)));
                    const int c1 = qMin(g.w, int(std::ceil(xb)));
                    const double dx = xb - xa;
                    for (int px = c0; px <= c1; ++px) {
                        const double u = dx > 1e-9 ? qBound(0.0, (double(px) - xa) / dx, 1.0) : 0.0;
                        const double yTop = ta + (tb - ta) * u;
                        const double yBot = ba + (bb - ba) * u;
                        envelope.append(QLineF(g.x + px + 0.5, yTop, g.x + px + 0.5, yBot));
                    }
                }
            }
        } else if (cf.stride == 1 && m_renderSinc && pxPerSample >= 0.8) {
            // Reconstruct y(t) = sum v[i]*lanczos((t-t_i)/xinc) for pixel
            // columns whose t lies inside the sampled interval.
            const double u0 = (t0 - cf.xorig) / cf.xinc;
            const double du = (t1 - t0) / cf.xinc / g.w; // u per pixel
            for (int px = 0; px <= g.w; ++px) {
                const double u = u0 + du * px;
                if (u < 0.0)
                    continue; // before the first sample
                if (u > n - 1)
                    break;   // past the last sample: no extrapolation
                // Same curve the pump aligns the trigger crossing on.
                const double y = lanczosCurve(cf.v, u);
                poly.append(QPointF(g.x + px, cy - ((y + off) / vdiv) * (g.h / 8.0)));
            }
        } else if (pxPerSample < 0.8) {
            // Any dense data, decimated too: a polyline of thousands of
            // overlapping segments with wide antialiased pens cost the GUI
            // thread so much that render fell to 0.2 f/s at wide zoom (test
            // run, 3576 pts/ch). Columns cap the work at the plot width.
            // Min/max envelope: one vertical segment per pixel column. Each
            // column starts from the previous column's last sample, so
            // neighbors overlap and the trace stays continuous. Without it,
            // at 1-2 samples per column the segments did not touch and a
            // sine fell apart into dashes.
            int col = -1;
            double yMin = 0.0, yMax = 0.0, yLast = 0.0;
            bool haveLast = false;
            auto seal = [&](int colIdx) {
                const double x = g.x + colIdx + 0.5;
                envelope.append(QLineF(x, yMin, x, yMax));
            };
            for (int i = i0; i <= i1; ++i) {
                const double x = g.x + g.w * (cf.xorig + double(i) * cf.xinc - t0)
                                         / m_span;
                const int px = int(std::floor(x - g.x));
                if (px < 0)
                    continue;
                if (px > g.w)
                    break;
                const double y = cy - ((cf.v[i] + off) / vdiv) * (g.h / 8.0);
                addStat(px + 0.5, cf.v[i], cf.v[i], cf.v[i]);
                if (px != col) {
                    if (col >= 0)
                        seal(col);
                    col = px;
                    yMin = yMax = haveLast ? yLast : y;
                }
                yMin = qMin(yMin, y);
                yMax = qMax(yMax, y);
                yLast = y;
                haveLast = true;
            }
            if (col >= 0)
                seal(col);
        } else {
            poly.reserve(j1 - j0 + 1);
            for (int i = j0; i <= j1; ++i) {
                const double t = cf.xorig + double(i) * cf.xinc;
                const double x = g.x + g.w * (t - t0) / m_span;
                const double y = cy - ((cf.v[i] + off) / vdiv) * (g.h / 8.0);
                poly.append(QPointF(x, y));
            }
        }

        // Samples HD mean, or Auto on a noise-only frame: the column means
        // as a line instead of the min/max band. Roll keeps its band.
        const int red = reduction();
        bool useMean = red == 1 && !cols.isEmpty();
        if (red == 2 && cols.size() >= 2 && !m_frame.roll) {
            const double key[2] = {m_span, vdiv};
            if (m_autoKey[c][0] != key[0] || m_autoKey[c][1] != key[1]) {
                m_auto[c] = AutoMean{}; // a new scale decides afresh
                m_autoKey[c][0] = key[0];
                m_autoKey[c][1] = key[1];
            }
            // In ADC codes, as the meter judges them.
            QVector<int> spans;
            spans.reserve(cols.size());
            double lo = cols[0].lo, hi = cols[0].hi;
            int excursion = 0;
            for (const ColStat &s : std::as_const(cols)) {
                spans.append(int(std::lround((s.hi - s.lo) / cf.yinc)));
                lo = qMin(lo, s.lo);
                hi = qMax(hi, s.hi);
                excursion = qMax(excursion, int(std::lround((s.hi - s.lo - std::abs(s.last - s.first)) / cf.yinc)));
            }
            std::nth_element(spans.begin(), spans.begin() + spans.size() / 2, spans.end());
            const bool fresh = m_autoSeq[c] != m_frameSeq;
            m_autoSeq[c] = m_frameSeq;
            useMean = m_auto[c].update(spans[spans.size() / 2], int(std::lround((hi - lo) / cf.yinc)), excursion,
                                       fresh);
        }
        if (useMean) {
            envelope.clear();
            poly.clear();
            poly.reserve(cols.size());
            for (const ColStat &s : std::as_const(cols))
                poly.append(QPointF(g.x + s.x, cy - ((s.sum / s.n + off) / vdiv) * (g.h / 8.0)));
        }

        // Glow pass then crisp pass.
        QColor glowC = theme::channelColor(c);
        glowC.setAlpha(0x33);
        // A busy polyline (many tall segments) is slow to stroke with wide
        // AA pens: one draw took 1.8 s on a zoom-in at about 1 px per
        // sample (test run 9). Past a total vertical travel of 20 plot
        // heights, rasterize the line into per-column min/max instead
        // (exact for a piecewise linear trace) and fill columns below.
        if (poly.size() >= 2) {
            double travel = 0.0;
            for (int k = 1; k < poly.size(); ++k)
                travel += std::abs(poly[k].y() - poly[k - 1].y());
            if (travel > 20.0 * g.h) {
                const int cols = g.w + 1;
                QVector<double> lo(cols, 1e300), hi(cols, -1e300);
                for (int k = 1; k < poly.size(); ++k) {
                    QPointF a = poly[k - 1], b = poly[k];
                    if (a.x() > b.x())
                        std::swap(a, b);
                    const double xa = a.x() - g.x, xb = b.x() - g.x;
                    if (xb < 0.0 || xa > g.w)
                        continue;
                    const int c0 = qMax(0, int(std::floor(xa)));
                    const int c1 = qMin(g.w, int(std::floor(xb)));
                    const double dx = xb - xa;
                    for (int px = c0; px <= c1; ++px) {
                        double ya = a.y(), yb = b.y();
                        if (dx > 1e-9) {
                            const double l = qMax(xa, double(px));
                            const double r = qMin(xb, double(px + 1));
                            ya = a.y() + (b.y() - a.y()) * (l - xa) / dx;
                            yb = a.y() + (b.y() - a.y()) * (r - xa) / dx;
                        }
                        lo[px] = qMin(lo[px], qMin(ya, yb));
                        hi[px] = qMax(hi[px], qMax(ya, yb));
                    }
                }
                for (int px = 0; px < cols; ++px) {
                    if (hi[px] >= lo[px]) {
                        const double x = g.x + px + 0.5;
                        envelope.append(QLineF(x, lo[px], x, hi[px]));
                    }
                }
                poly.clear();
            }
        }
        if (poly.size() >= 2 && devW > 0) {
            // Bands, not wide pens (see SpanLayer): per device column the min/max y of the
            // piecewise linear line. Widths match the glow 3 px and crisp 1.6 px pens.
            colLo.fill(std::numeric_limits<double>::infinity());
            colHi.fill(-std::numeric_limits<double>::infinity());
            for (int k = 1; k < poly.size(); ++k) {
                double xa = toDevX(poly[k - 1].x()), xb = toDevX(poly[k].x());
                double ya = toDevY(poly[k - 1].y()), yb = toDevY(poly[k].y());
                if (xa > xb) {
                    std::swap(xa, xb);
                    std::swap(ya, yb);
                }
                if (xb < 0.0 || xa >= devW)
                    continue;
                const int c0 = qMax(0, int(std::floor(xa))), c1 = qMin(devW - 1, int(std::floor(xb)));
                const double dx = xb - xa;
                for (int col = c0; col <= c1; ++col) {
                    double y0 = ya, y1 = yb;
                    if (dx > 1e-9) {
                        const double l = qMax(xa, double(col)), r = qMin(xb, double(col + 1));
                        y0 = ya + (yb - ya) * (l - xa) / dx;
                        y1 = ya + (yb - ya) * (r - xa) / dx;
                    }
                    colLo[col] = qMin(colLo[col], qMin(y0, y1));
                    colHi[col] = qMax(colHi[col], qMax(y0, y1));
                }
            }
            const int rg = int(std::ceil(1.5 * dpr)), rc = int(std::ceil(0.8 * dpr));
            spans.band(colLo, colHi, rg, rg, 1.5 * dpr, glowC);
            spans.band(colLo, colHi, rc, rc, 0.8 * dpr, theme::channelColor(c));
        }
        if (!envelope.isEmpty() && devW > 0) {
            // One vertical segment per logical pixel column (x at its middle): it covers the
            // device columns of that pixel. Glow 3 px wide (1 px more on either side), then a
            // 2 px core (1 px columns read thin next to the 1.6 px line): 1 px more, split
            // between the sides where the device has the pixels for it. As bands (SpanLayer):
            // Qt's fills of these took 20-108 ms a frame (drawLines with wide pens, then
            // fillRect per column on macOS, then a polygon per run).
            colLo.fill(std::numeric_limits<double>::infinity());
            colHi.fill(-std::numeric_limits<double>::infinity());
            for (const QLineF &l : std::as_const(envelope)) {
                const double xi = std::floor(l.x1());
                const int c0 = qMax(0, int(std::floor(toDevX(xi))));
                const int c1 = qMin(devW - 1, qMax(c0, int(std::ceil(toDevX(xi + 1.0))) - 1));
                const double y0 = toDevY(qMin(l.y1(), l.y2())), y1 = toDevY(qMax(l.y1(), l.y2()));
                for (int col = c0; col <= c1; ++col) {
                    colLo[col] = qMin(colLo[col], y0);
                    colHi[col] = qMax(colHi[col], y1);
                }
            }
            const int rg = int(std::ceil(dpr)), rc = qMax(1, qRound(dpr));
            spans.band(colLo, colHi, rg, rg, 1.0 * dpr, glowC);
            spans.band(colLo, colHi, rc / 2, rc - rc / 2, 0.5 * dpr, theme::channelColor(c));
        }
        spans.flush(p); // under this channel's dots and the next channel
        // Real samples as dots once they are far enough apart to matter.
        if (cf.stride == 1 && pxPerSample >= 10.0) {
            if (direct)
                spans.touch(0, spans.height()); // the painter's own rows: all of them
            p.setPen(Qt::NoPen);
            p.setBrush(theme::channelColor(c));
            for (int i = i0; i <= i1; ++i) {
                const double t = cf.xorig + double(i) * cf.xinc;
                const double x = g.x + g.w * (t - t0) / m_span;
                const double y = cy - ((cf.v[i] + off) / vdiv) * (g.h / 8.0);
                p.drawEllipse(QPointF(x, y), 1.6, 1.6);
            }
        }
    }
    p.restore();
    if (direct) {
        m_traceY0 = spans.rowsFrom();
        m_traceY1 = spans.rowsTo();
    }
}

void WaveView::paintTraces(QPainter &p, const Grid &g)
{
    // The cache covers the plot in the device pixels of this painter (its deviceTransform has
    // the widget's place in the window), so the copy below is pixel for pixel at any scale.
    const QTransform dt = p.deviceTransform();
    const QPointF tl = dt.map(QPointF(g.x, g.y)), br = dt.map(QPointF(g.x + g.w, g.y + g.h));
    const QPoint o(int(std::floor(tl.x())), int(std::floor(tl.y())));
    const QSize size(int(std::ceil(br.x())) - o.x(), int(std::ceil(br.y())) - o.y());
    if (size.width() <= 0 || size.height() <= 0 || dt.m11() <= 0.0 || dt.m22() <= 0.0)
        return;
    const QTransform toCache(dt.m11(), 0.0, 0.0, dt.m22(), dt.dx() - o.x(), dt.dy() - o.y());
    if (m_traceImg.size() != size) {
        m_traceImg = QImage(size, QImage::Format_ARGB32_Premultiplied);
        m_traceImg.fill(Qt::transparent);
        m_traceY0 = m_traceY1 = 0;
        m_traceDirty = true;
    }
    if (m_traceDirty || m_traceXf != toCache) {
        QElapsedTimer drawClock;
        drawClock.start();
        if (m_traceY1 > m_traceY0)
            std::memset(m_traceImg.bits() + m_traceY0 * m_traceImg.bytesPerLine(), 0,
                        size_t(m_traceY1 - m_traceY0) * m_traceImg.bytesPerLine());
        // All rows, unless drawTraces writes the bands in place and says which (it does when
        // the cache is its painter's device at the origin; see SpanLayer).
        m_traceY0 = 0;
        m_traceY1 = size.height();
        // At the device's pixel ratio (drawTraces reads it from the device), shifted onto the
        // device's pixel grid.
        m_traceImg.setDevicePixelRatio(dt.m11());
        QPainter cp(&m_traceImg);
        cp.setWorldTransform(QTransform::fromTranslate(toCache.dx() / dt.m11(), toCache.dy() / dt.m22()));
        drawTraces(cp, g);
        cp.end();
        m_traceImg.setDevicePixelRatio(1.0);
        m_traceXf = toCache;
        m_traceDirty = false;
        m_lastDrawMs = drawClock.nsecsElapsed() / 1e6;
    }
    if (m_traceY1 <= m_traceY0)
        return;
    drawDevicePixels(p, o + QPoint(0, m_traceY0), m_traceImg,
                     QRect(0, m_traceY0, size.width(), m_traceY1 - m_traceY0));
}

void WaveView::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);
    QElapsedTimer paintClock;
    paintClock.start();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(rect(), QColor(0x0b, 0x11, 0x20));

    const Grid g = grid();
    const int cy = g.y + g.h / 2, cx = g.x + g.w / 2;

    // Grid: 10 x 8 divisions, center axes at full strength.
    for (int i = 0; i <= 10; ++i) {
        const double x = g.x + g.w * i / 10.0;
        QColor c(0x24, 0x34, 0x49, i == 5 ? 255 : 204);
        p.setPen(QPen(c, 1.0));
        p.drawLine(QPointF(x, g.y), QPointF(x, g.y + g.h));
    }
    for (int j = 0; j <= 8; ++j) {
        const double y = g.y + g.h * j / 8.0;
        QColor c(0x24, 0x34, 0x49, j == 4 ? 255 : 204);
        p.setPen(QPen(c, 1.0));
        p.drawLine(QPointF(g.x, y), QPointF(g.x + g.w, y));
    }
    // Center ticks.
    p.setPen(QPen(QColor(0x3b, 0x50, 0x6e), 1.0));
    for (int i = 0; i <= 50; ++i) {
        if (i % 5 == 0)
            continue;
        const double x = g.x + g.w * i / 50.0;
        p.drawLine(QPointF(x, cy - 3), QPointF(x, cy + 3));
    }
    for (int j = 0; j <= 40; ++j) {
        if (j % 5 == 0)
            continue;
        const double y = g.y + g.h * j / 40.0;
        p.drawLine(QPointF(cx - 3, y), QPointF(cx + 3, y));
    }

    if (!m_have || firstChannel() < 0) {
        p.setPen(QColor(0x64, 0x74, 0x8b));
        QFont f = p.font();
        f.setPixelSize(14);
        p.setFont(f);
        p.drawText(rect(), Qt::AlignCenter, tr("waiting for frames..."));
        m_lastPaintMs = double(paintClock.elapsed());
        return;
    }

    const double t0 = m_center - m_span / 2.0;

    // Traces come from the persistence layer (see class comment): crisp
    // antialiased curves with a 60-fps-wall-clock intensity ghost.
    // Everything else on screen is a non-accumulating overlay.
    if (m_persist) {
        if (!m_phosphor.isNull())
            p.drawPixmap(0, 0, m_phosphor);
        if (!m_live.isNull())
            p.drawPixmap(0, 0, m_live);
    } else if (m_xy && m_xyAllowed) {
        // No persistence, XY: drawn here (its message needs the widget's fonts).
        QElapsedTimer drawClock;
        drawClock.start();
        p.save();
        drawXY(p, g);
        p.restore();
        m_lastDrawMs = drawClock.nsecsElapsed() / 1e6;
    } else {
        paintTraces(p, g); // no persistence: no layers (see renderLive)
    }
    drawDecode(p, g);

    QFont tagFont(theme::monoFamily());
    tagFont.setPixelSize(10);
    tagFont.setBold(true);

    // Ground tags at each channel's 0 V (CHAN:OFFS), on the LEFT edge.
    for (int c = 0; c < 2; ++c) {
        if (!m_frame.ch[c].valid)
            continue;
        const double ty = tagY(c, g);
        QPolygonF tag;
        tag.append(QPointF(g.x, ty));
        tag.append(QPointF(g.x - 8, ty - 5));
        tag.append(QPointF(g.x - 8, ty + 5));
        p.setPen(Qt::NoPen);
        p.setBrush(theme::channelColor(c));
        p.drawPolygon(tag);
        p.setPen(theme::channelColor(c));
        p.setFont(tagFont);
        p.drawText(QRectF(0, ty - 7, g.x - 10, 14),
                   Qt::AlignVCenter | Qt::AlignRight, QString::number(theme::channelNumber(c)));
    }

    // Trigger level: faint dotted line across the grid
    // while on screen, plus orange arrow + "T" on the RIGHT edge with the
    // trigger voltage below it. Draggable: sets trigger level.
    double ly = 0.0;
    if (trigY(g, ly)) {
        if (ly >= g.y && ly <= g.y + g.h) {
            QPen lp(QColor(0xfb, 0x92, 0x3c, 102), 1.0);
            lp.setDashPattern({2.0, 5.0});
            p.setPen(lp);
            p.drawLine(QPointF(g.x, ly + 0.5), QPointF(g.x + g.w, ly + 0.5));
        }
        const double ty = qBound(double(g.y), ly, double(g.y + g.h));
        const QColor tc(0xfb, 0x92, 0x3c);
        QPolygonF tag;
        tag.append(QPointF(g.x + g.w, ty));
        tag.append(QPointF(g.x + g.w + 8, ty - 5));
        tag.append(QPointF(g.x + g.w + 8, ty + 5));
        p.setPen(Qt::NoPen);
        p.setBrush(tc);
        p.drawPolygon(tag);
        p.setPen(tc);
        p.setFont(tagFont);
        p.drawText(QRectF(g.x + g.w + 10, ty - 7, kRight - 12, 14),
                   Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("T"));
        QFont vFont(theme::monoFamily());
        vFont.setPixelSize(9);
        p.setFont(vFont);
        const double vy = qMin(ty + 6.0, double(height() - 12));
        p.drawText(QRectF(g.x + g.w + 4, vy, kRight - 6, 12),
                   Qt::AlignTop | Qt::AlignLeft, fmt::volts(trigLevel()));
    }

    // Top-axis time scale (Item D): Roll = -10*div .. 0 at right (fixed
    // while the trace slides); Normal = trigger-relative t, following zoom
    // and pan. Thins the labels when they would crowd (below).
    if (m_span > 0.0 && g.w > 0) {
        const double div = m_span / 10.0;
        const bool roll = rollActive();
        QFont axFont(theme::monoFamily());
        axFont.setPixelSize(10);
        p.setFont(axFont);
        const QFontMetrics fm(axFont);
        QString labels[11];
        for (int i = 0; i <= 10; ++i) {
            const double ti = roll ? -double(10 - i) * div : t0 + double(i) * div;
            labels[i] = fmtAxisTime(ti, div);
        }
        // Each label is centred on its division line; the two end ones are
        // pushed inside the plot. Thin to every 2nd, 5th or 10th division
        // until the centred labels are kGap apart. A pushed end label then
        // reaches towards its neighbour: only a label it would touch is left
        // out (its tick stays), so the rest of the axis keeps its labels.
        constexpr double kGap = 8.0;
        const double divPx = double(g.w) / 10.0;
        double tw[11], lxOf[11];
        for (int i = 0; i <= 10; ++i) {
            tw[i] = fm.horizontalAdvance(labels[i]);
            lxOf[i] = g.x + divPx * i - tw[i] / 2.0;
        }
        int step = 10;
        for (int s : {1, 2, 5}) {
            bool fits = true;
            for (int i = s; i <= 10 && fits; i += s)
                fits = lxOf[i] >= lxOf[i - s] + tw[i - s] + kGap;
            if (fits) {
                step = s;
                break;
            }
        }
        lxOf[0] = g.x;
        lxOf[10] = g.x + g.w - tw[10];
        for (int i = 0; i <= 10; i += step) {
            const double x = g.x + divPx * i;
            p.setPen(QPen(QColor(0x3b, 0x50, 0x6e), 1.0));
            p.drawLine(QPointF(x, g.y - 3), QPointF(x, g.y));
            const bool inner = i > 0 && i < 10;
            if (inner && (lxOf[i] < lxOf[0] + tw[0] + kGap || lxOf[i] + tw[i] + kGap > lxOf[10]))
                continue; // an end label is in its place
            p.setPen(QColor(0x94, 0xa3, 0xb8));
            p.drawText(QRectF(lxOf[i], 2, tw[i] + 2, 14), Qt::AlignLeft | Qt::AlignVCenter, labels[i]);
        }
    }

    // Trigger point (t=0): dotted line + top marker (hidden in roll mode).
    if (!rollActive()) {
        const double tf = (0.0 - t0) / m_span;
        if (tf >= -0.02 && tf <= 1.02) {
            const double tx = g.x + g.w * tf;
            QPen tp(QColor(0xfb, 0x92, 0x3c, 102), 1.0);
            tp.setDashPattern({2.0, 5.0});
            p.setPen(tp);
            p.drawLine(QPointF(tx, g.y), QPointF(tx, g.y + g.h));
            QPolygonF tri;
            tri.append(QPointF(tx, g.y - 2));
            tri.append(QPointF(tx - 6, g.y - 11));
            tri.append(QPointF(tx + 6, g.y - 11));
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0xfb, 0x92, 0x3c));
            p.drawPolygon(tri);
        }
    }

    drawCursors(p, g);

    // Crosshair with its t / V readout.
    if (m_mouseIn && !m_dragging && m_curDrag < 0 && m_mouse.x() >= g.x
        && m_mouse.x() <= g.x + g.w && m_mouse.y() >= g.y && m_mouse.y() <= g.y + g.h) {
        QPen cp(QColor(0x3b, 0x50, 0x6e), 1.0);
        cp.setDashPattern({2.0, 4.0});
        p.setPen(cp);
        p.drawLine(QPointF(m_mouse.x(), g.y), QPointF(m_mouse.x(), g.y + g.h));
        p.drawLine(QPointF(g.x, m_mouse.y()), QPointF(g.x + g.w, m_mouse.y()));
        drawReadout(p, g);
    }

    // Paint-time + f/s readout, emitted every 2 s.
    m_lastPaintMs = double(paintClock.elapsed());
    ++m_paints;
    if (m_statClock.elapsed() >= 2000) {
        emit renderStats(m_paints * 1000.0 / double(m_statClock.elapsed()),
                         m_lastPaintMs, m_lastDrawMs);
        m_paints = 0;
        m_statClock.restart();
    }
}

void WaveView::wheelEvent(QWheelEvent *event)
{
    const Grid g = grid();
    const double frac = g.w > 0 ? qBound(0.0, (event->position().x() - g.x) / g.w, 1.0)
                                : 0.5;
    wheelZoom(event, frac);
}

void WaveView::wheelZoom(QWheelEvent *event, double frac)
{
    event->accept();
    // A mouse notch is 120 angle units, one step. A Mac trackpad sends a
    // stream of small pixel deltas plus momentum events, and one step per
    // event zoomed far too fast. So: drop the
    // momentum tail, sum the travel, one step per threshold, and at most
    // one step per 150 ms (each running step is a TIM:SCAL round trip).
    if (event->phase() == Qt::ScrollMomentum)
        return;
    if (event->phase() == Qt::ScrollBegin)
        m_wheelAcc = 0.0;
    const bool pixels = !event->pixelDelta().isNull();
    double delta = pixels ? event->pixelDelta().y() : event->angleDelta().y();
    // macOS natural scrolling reports the content direction, so a swipe up
    // arrived as "wheel down" and zoomed out. Flip it
    // back to the finger direction: swipe up = wheel up = zoom in, as a
    // mouse wheel on Windows.
    if (event->inverted())
        delta = -delta;
    const double threshold = pixels ? 40.0 : 120.0;
    if (delta == 0.0)
        return;
    if ((delta > 0) != (m_wheelAcc > 0) && m_wheelAcc != 0.0)
        m_wheelAcc = 0.0; // direction change starts over
    m_wheelAcc += delta;
    if (std::abs(m_wheelAcc) < threshold)
        return;
    if (m_wheelStep.isValid() && m_wheelStep.elapsed() < 150) {
        m_wheelAcc = std::copysign(threshold, m_wheelAcc); // hold, do not pile up
        return;
    }
    const int dir = m_wheelAcc > 0 ? -1 : +1; // up = zoom in
    m_wheelAcc = 0.0;
    m_wheelStep.restart();
    zoomAt(dir, frac);
}

void WaveView::zoomStep(int dir)
{
    zoomAt(dir, 0.5);
}

void WaveView::histFeed(const WaveFrame &f)
{
    const double span = 10.0 * f.scal * kHistScreens;
    if (span <= 0.0)
        return;
    const int N = kHistBuckets;
    if (m_hist.n == 0 || std::abs(m_hist.bucketS * N - span) > 1e-9 * span) {
        // First roll frame or a new timebase: start over.
        const float nan = std::numeric_limits<float>::quiet_NaN();
        m_hist = RollHist{};
        m_hist.n = N;
        m_hist.bucketS = span / N;
        for (int c = 0; c < 2; ++c) {
            m_hist.lo[c].fill(nan, N);
            m_hist.hi[c].fill(nan, N);
        }
        m_histBase = f.snapMs;
    }
    const double bs = m_hist.bucketS;
    const double snapS = double(f.snapMs - m_histBase) / 1000.0;
    if (snapS > m_hist.headS) {
        // Scroll: drop the oldest buckets, open empty ones on the right.
        const double adv = std::ceil((snapS - m_hist.headS) / bs);
        const int k = adv >= N ? N : int(adv);
        const float nan = std::numeric_limits<float>::quiet_NaN();
        for (int c = 0; c < 2; ++c) {
            for (QVector<float> *vec : {&m_hist.lo[c], &m_hist.hi[c]}) {
                if (k < N)
                    std::move(vec->begin() + k, vec->end(), vec->begin());
                std::fill(vec->end() - k, vec->end(), nan);
            }
        }
        m_hist.headS += adv * bs;
    }
    // The frame replaces the buckets it covers (the newest data is the
    // authority there). Buckets older than its first sample keep their
    // values, so a record the meter restarted after a move leaves the old
    // trace in the strip. The newest sample (t = recT1) is at snapS.
    auto idxOf = [&](double a) {
        return N - 1 - int(std::floor((m_hist.headS - a) / bs));
    };
    for (int c = 0; c < 2; ++c) {
        const ChannelFrame &cf = f.ch[c];
        if (!cf.valid || cf.v.isEmpty() || cf.xinc <= 0.0)
            continue;
        const int n = cf.v.size();
        const double a0 = snapS - (f.recT1 - cf.xorig);
        const int j0 = qMax(0, idxOf(a0));
        const int j1 = qMin(N - 1, idxOf(a0 + double(n - 1) * cf.xinc));
        if (j1 < j0)
            continue;
        float *lo = m_hist.lo[c].data(), *hi = m_hist.hi[c].data();
        for (int j = j0; j <= j1; ++j)
            lo[j] = hi[j] = std::numeric_limits<float>::quiet_NaN();
        const bool peak = cf.isPeak();
        for (int i = 0; i < n; ++i) {
            const int j = idxOf(a0 + double(i) * cf.xinc);
            if (j < 0)
                continue;
            if (j >= N)
                break;
            const float vLo = cf.v[i];
            const float vHi = peak ? cf.vHi[i] : vLo;
            if (std::isnan(lo[j])) {
                lo[j] = vLo;
                hi[j] = vHi;
            } else {
                lo[j] = qMin(lo[j], vLo);
                hi[j] = qMax(hi[j], vHi);
            }
        }
    }
    ++m_hist.gen;
}

bool WaveView::rollHistory(const RollHist *&h, double &dispRightS) const
{
    if (!rollActive() || m_hist.n == 0)
        return false;
    h = &m_hist;
    dispRightS = double(QDateTime::currentMSecsSinceEpoch() - m_histBase) / 1000.0
                 - m_rollD / 1000.0;
    return true;
}

bool WaveView::overviewBox(double &start, double &width, double &trig) const
{
    if (!m_have || m_span <= 0.0)
        return false;
    if (rollActive()) {
        // Roll: the strip holds kHistScreens screens, the plot is the
        // newest one, so the box sits snapped to the right.
        width = 1.0 / kHistScreens;
        start = 1.0 - width;
        trig = -1.0; // no trigger point in roll
        return true;
    }
    {
        // Running and stopped alike: the view in record time. The record
        // picture is fixed, only the box moves.
        const double recSpan = m_frame.recT1 - m_frame.recT0;
        if (recSpan <= 0.0)
            return false;
        width = qMin(1.0, m_span / recSpan);
        start = qBound(0.0, (m_center - m_span / 2.0 - m_frame.recT0) / recSpan, 1.0);
        trig = (0.0 - m_frame.recT0) / recSpan;
    }
    return true;
}

void WaveView::overviewMoveTo(double startFrac, bool final)
{
    if (!m_have || m_span <= 0.0 || rollActive())
        return; // roll: the box stays snapped to the right
    if (m_frame.running) {
        // Pan in the record; the trigger stays where it is.
        const double recSpan = m_frame.recT1 - m_frame.recT0;
        if (recSpan <= 0.0)
            return;
        m_center = m_frame.recT0 + startFrac * recSpan + m_span / 2.0;
        clampView();
        m_runShift = m_center - devCenter();
        emitShift(final);
    } else {
        const double recSpan = m_frame.recT1 - m_frame.recT0;
        if (recSpan <= 0.0)
            return;
        m_center = m_frame.recT0 + startFrac * recSpan + m_span / 2.0;
        clampView();
        if (!m_deep && (final || m_emitClock.elapsed() >= 80)) {
            emit viewWindowChanged(m_center, m_span);
            m_emitClock.restart();
        }
    }
    m_liveDirty = true;
    update();
}

void WaveView::centerTrigger()
{
    if (!m_have || m_span <= 0.0 || rollActive())
        return;
    m_center = 0.0;
    m_runShift = 0.0;
    clampView();
    m_liveDirty = true;
    if (m_frame.running) {
        m_devLock = true;
        m_devLockSince.restart();
        emit centerRequested();
    } else if (!m_deep) {
        emit viewWindowChanged(m_center, m_span);
    }
    update();
}

void WaveView::zoomAt(int dir, double frac)
{
    if (!m_have || m_span <= 0.0)
        return;
    const QList<double> ladder = spanLadder();
    if (ladder.size() < 2)
        return;
    // Nearest ladder step at/below the current span, then one step in/out.
    int idx = 0;
    for (int i = 0; i < ladder.size(); ++i) {
        if (ladder.at(i) <= m_span * (1.0 + 1e-9))
            idx = i;
    }
    idx = qBound(0, idx + dir, ladder.size() - 1);
    const double newSpan = ladder.at(idx);

    if (m_frame.running) {
        // Device timebase step: the meter keeps TRIG:POS (percent of
        // screen) across a SCAL change, not TIM:OFFS (test log
        // 2026-11-19), so the trigger stays at the same screen spot and
        // the center time scales with the span.
        m_span = newSpan;
        m_center = devCenter() + m_runShift; // the pan shift is kept
        clampView();
        m_devLock = true;
        m_devLockSince.restart();
        m_liveDirty = true; // view changed: ghosts clear in renderLive
        emit scaleChangeRequested(newSpan / 10.0);
    } else {
        // Stopped: zoom inside the stored record anchored at the cursor.
        // With the deep record it is all local; without it the pump
        // re-fetches the window with real samples (path).
        const double tAt = m_center - m_span / 2.0 + frac * m_span;
        m_center = tAt + (m_center - tAt) * (newSpan / m_span);
        m_span = newSpan;
        clampView();
        m_liveDirty = true;
        if (!m_deep)
            emit viewWindowChanged(m_center, m_span);
    }
    update();
}

void WaveView::mousePressEvent(QMouseEvent *event)
{
    const int tag = event->button() == Qt::LeftButton && m_have ? tagAt(event->pos()) : -1;
    if (tag >= 0) {
        // Ground tag drag: vertical position of that channel.
        m_tagOffs[tag] = chanOffs(tag);
        m_tagDrag = tag;
        m_tagDirty = false;
        m_emitClock.restart();
        setCursor(Qt::SizeVerCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_have && trigTagAt(event->pos())) {
        // Trigger level drag; ground tags win where they overlap.
        m_trigPrev = trigLevel();
        m_trigDrag = true;
        m_trigDirty = false;
        m_emitClock.restart();
        setCursor(Qt::SizeVerCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        const int cur = cursorAt(event->pos());
        if (cur >= 0) {
            m_curDrag = cur;
            setCursor(cur < 2 ? Qt::SizeHorCursor : Qt::SizeVerCursor);
            update();
            event->accept();
            return;
        }
    }
    if (event->button() == Qt::LeftButton && m_have && !rollActive()) {
        m_dragging = true;
        m_dragPos = event->pos();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
    }
}

void WaveView::mouseMoveEvent(QMouseEvent *event)
{
    m_mouse = event->pos();
    m_mouseIn = true;
    if (m_tagDrag >= 0) {
        const int c = m_tagDrag;
        const Grid g = grid();
        const double vdiv = chanVdiv(c);
        if (g.h > 0 && vdiv > 0.0) {
            const double cy = g.y + g.h / 2.0;
            double divs = (cy - event->pos().y()) / (g.h / 8.0);
            divs = qBound(-4.0, std::round(divs * m_offsSteps) / m_offsSteps, 4.0); // the meter's steps
            const double off = divs * vdiv;
            if (off != m_tagOffs[c]) {
                m_tagOffs[c] = off;
                m_tagDirty = true;
                m_liveDirty = true;
            }
            if (m_tagDirty && m_emitClock.elapsed() >= 80) {
                emit channelOffsetRequested(c + 1, m_tagOffs[c]);
                m_tagDirty = false;
                m_emitClock.restart();
            }
        }
        update();
        event->accept();
        return;
    }
    if (m_trigDrag) {
        const Grid g = grid();
        const int c = m_trigSrc - 1;
        const double vdiv = chanVdiv(c);
        if (g.h > 0 && vdiv > 0.0) {
            const double cy = g.y + g.h / 2.0;
            // Screen divisions, kept on the grid, in 1/25 div steps (the
            // dock's level arrows step vdiv/25).
            double divs = (cy - event->pos().y()) / (g.h / 8.0);
            divs = qBound(-4.0, std::round(divs * 25.0) / 25.0, 4.0);
            const double lev = divs * vdiv - chanOffs(c);
            if (lev != m_trigPrev) {
                m_trigPrev = lev;
                m_trigDirty = true;
            }
            if (m_trigDirty && m_emitClock.elapsed() >= 80) {
                emit triggerLevelRequested(m_trigPrev);
                m_trigDirty = false;
                m_emitClock.restart();
            }
        }
        update();
        event->accept();
        return;
    }
    if (m_curDrag >= 0) {
        const Grid g = grid();
        if (m_curDrag < 2 && g.w > 0 && m_span > 0.0) {
            const double x = qBound(double(g.x), double(event->pos().x()), double(g.x + g.w));
            m_curT[m_curDrag] = m_center - m_span / 2.0 + m_span * (x - g.x) / g.w;
        } else if (m_curDrag >= 2 && g.h > 0 && chanVdiv(m_curCh) > 0.0) {
            const double y = qBound(double(g.y), double(event->pos().y()), double(g.y + g.h));
            const double divs = (g.y + g.h / 2.0 - y) / (g.h / 8.0);
            m_curV[m_curDrag - 2] = divs * chanVdiv(m_curCh) - chanOffs(m_curCh);
        }
        emitCursors();
        update();
        event->accept();
        return;
    }
    if (!m_dragging) {
        const int cur = cursorAt(event->pos());
        setCursor(cur >= 0                                              ? (cur < 2 ? Qt::SizeHorCursor
                                                                                   : Qt::SizeVerCursor)
                  : tagAt(event->pos()) >= 0 || trigTagAt(event->pos()) ? Qt::SizeVerCursor
                                                                        : Qt::CrossCursor);
    }
    if (m_dragging && !rollActive()) {
        const Grid g = grid();
        const int dx = event->pos().x() - m_dragPos.x();
        if (g.w > 0 && dx != 0) {
            const double dt = -double(dx) * m_span / g.w; // window shift, s
            m_center += dt;
            clampView();
            if (m_frame.running) {
                // Pan through the record: no TIM:OFFS.
                m_runShift = m_center - devCenter();
                emitShift(false);
            } else if (!m_deep && m_emitClock.elapsed() >= 80) {
                emit viewWindowChanged(m_center, m_span);
                m_emitClock.restart();
            }
        }
        m_dragPos = event->pos();
        m_liveDirty = true; // the live trace follows the drag every tick
    }
    update();
    event->accept();
}

void WaveView::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_curDrag >= 0) {
        m_curDrag = -1;
        setCursor(Qt::CrossCursor);
        update();
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_tagDrag >= 0) {
        const int c = m_tagDrag;
        m_tagDrag = -1;
        // Always send the final position, then hold the preview until a
        // frame carries it (or 1.5 s pass), so the tag does not snap back.
        emit channelOffsetRequested(c + 1, m_tagOffs[c]);
        m_tagDirty = false;
        m_tagHeld[c] = true;
        m_tagLock[c].restart();
        setCursor(Qt::CrossCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_trigDrag) {
        m_trigDrag = false;
        emit triggerLevelRequested(m_trigPrev); // final position always
        m_trigDirty = false;
        m_trigHeld = true;
        m_trigLock.restart();
        setCursor(Qt::CrossCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_dragging) {
        m_dragging = false;
        setCursor(Qt::CrossCursor);
        // Flush any un-emitted remainder so the device lands where the
        // mouse did.
        if (m_have) {
            if (m_frame.running) {
                emitShift(true);
            } else if (!m_frame.running && !m_deep) {
                emit viewWindowChanged(m_center, m_span);
            }
        }
        event->accept();
    }
}

// --- Cursors + crosshair readout --------------------------------------

void WaveView::setCursorMode(int mode)
{
    const int added = mode & ~m_curMode;
    m_curMode = mode & 3;
    const double t0 = m_center - m_span / 2.0;
    if ((added & 1) && m_span > 0.0) {
        m_curT[0] = t0 + 0.3 * m_span;
        m_curT[1] = t0 + 0.7 * m_span;
    }
    if (added & 2) {
        const double vdiv = chanVdiv(m_curCh), offs = chanOffs(m_curCh);
        m_curV[0] = 2.0 * vdiv - offs;
        m_curV[1] = -2.0 * vdiv - offs;
    }
    m_curDrag = -1;
    emitCursors();
    update();
}

void WaveView::setCursorChannel(int ch)
{
    m_curCh = qBound(0, ch, 1);
    const int mode = m_curMode;
    m_curMode &= ~2;
    setCursorMode(mode); // re-places the level cursors on the new scale
}

void WaveView::emitCursors()
{
    emit cursorsChanged(m_curMode, m_curT[0], m_curT[1], m_curV[0], m_curV[1], m_curCh);
}

int WaveView::cursorAt(const QPoint &pos) const
{
    if (!m_curMode)
        return -1;
    const Grid g = grid();
    if (g.w <= 0 || g.h <= 0)
        return -1;
    if ((m_curMode & 1) && m_span > 0.0) {
        const double t0 = m_center - m_span / 2.0;
        for (int i = 0; i < 2; ++i)
            if (std::abs(g.x + g.w * (m_curT[i] - t0) / m_span - pos.x()) <= 5.0)
                return i;
    }
    const double vdiv = chanVdiv(m_curCh);
    if ((m_curMode & 2) && vdiv > 0.0) {
        const double cy = g.y + g.h / 2.0;
        for (int i = 0; i < 2; ++i) {
            const double y = cy - (m_curV[i] + chanOffs(m_curCh)) / vdiv * (g.h / 8.0);
            if (std::abs(y - pos.y()) <= 5.0)
                return 2 + i;
        }
    }
    return -1;
}

void WaveView::drawCursors(QPainter &p, const Grid &g)
{
    if (!m_curMode || g.w <= 0 || g.h <= 0)
        return;
    QFont f = p.font();
    f.setPixelSize(11);
    f.setBold(true);
    p.setFont(f);
    if ((m_curMode & 1) && m_span > 0.0) {
        const QColor c(0xa7, 0x8b, 0xfa);
        const double t0 = m_center - m_span / 2.0;
        for (int i = 0; i < 2; ++i) {
            const double x = g.x + g.w * (m_curT[i] - t0) / m_span;
            if (x < g.x - 1 || x > g.x + g.w + 1)
                continue;
            QPen pen(c, i == m_curDrag ? 1.6 : 1.0);
            pen.setDashPattern({6.0, 3.0});
            p.setPen(pen);
            p.drawLine(QPointF(x, g.y), QPointF(x, g.y + g.h));
            p.drawText(QPointF(x + 3, g.y + 12), i ? QStringLiteral("B") : QStringLiteral("A"));
        }
    }
    const double vdiv = chanVdiv(m_curCh);
    if ((m_curMode & 2) && vdiv > 0.0) {
        const QColor c(0x34, 0xd3, 0x99);
        const double cy = g.y + g.h / 2.0;
        for (int i = 0; i < 2; ++i) {
            const double y = cy - (m_curV[i] + chanOffs(m_curCh)) / vdiv * (g.h / 8.0);
            if (y < g.y - 1 || y > g.y + g.h + 1)
                continue;
            QPen pen(c, i == m_curDrag - 2 ? 1.6 : 1.0);
            pen.setDashPattern({6.0, 3.0});
            p.setPen(pen);
            p.drawLine(QPointF(g.x, y), QPointF(g.x + g.w, y));
            p.drawText(QPointF(g.x + g.w - 12, y - 3), i ? QStringLiteral("B") : QStringLiteral("A"));
        }
    }
}

void WaveView::drawReadout(QPainter &p, const Grid &g)
{
    if (m_span <= 0.0 || g.w <= 0 || g.h <= 0)
        return;
    const double t = m_center - m_span / 2.0 + m_span * (m_mouse.x() - g.x) / g.w;
    QStringList lines;
    lines << QStringLiteral("t %1").arg(fmt::seconds(t));
    const double cy = g.y + g.h / 2.0;
    const double divs = (cy - m_mouse.y()) / (g.h / 8.0);
    QList<QColor> colors{QColor(0xe2, 0xe8, 0xf0)};
    for (int d = 0; d < 2; ++d) {
        const int c = theme::physicalChannel(d);
        if (!m_have || !m_frame.ch[c].valid)
            continue;
        const double vdiv = chanVdiv(c);
        if (vdiv > 0.0) {
            lines << QStringLiteral("%1 %2").arg(theme::channelName(c), fmt::volts(divs * vdiv - chanOffs(c)));
            colors << theme::channelColor(c);
        }
    }
    QFont f = p.font();
    f.setPixelSize(11);
    f.setBold(false);
    p.setFont(f);
    const QFontMetrics fm(f);
    int w = 0;
    for (const QString &l : lines)
        w = qMax(w, fm.horizontalAdvance(l));
    const int lh = fm.height();
    QRectF box(m_mouse.x() + 12, m_mouse.y() + 12, w + 12, lh * lines.size() + 8);
    if (box.right() > g.x + g.w)
        box.moveRight(m_mouse.x() - 12);
    if (box.bottom() > g.y + g.h)
        box.moveBottom(m_mouse.y() - 12);
    p.setPen(QColor(0x24, 0x34, 0x49));
    p.setBrush(QColor(0x0d, 0x17, 0x26, 230));
    p.drawRoundedRect(box, 4, 4);
    for (int i = 0; i < lines.size(); ++i) {
        p.setPen(colors.value(i, colors.first()));
        p.drawText(QPointF(box.x() + 6, box.y() + 4 + fm.ascent() + i * lh), lines.at(i));
    }
}

void WaveView::resizeEvent(QResizeEvent *event)
{
    m_liveDirty = true;
    QWidget::resizeEvent(event);
}

void WaveView::leaveEvent(QEvent *event)
{
    m_mouseIn = false;
    update();
    QWidget::leaveEvent(event);
}

void WaveView::setDecode(std::shared_ptr<const dec::Result> result, int channel)
{
    // A result is of the stopped record on screen: none while the scope runs.
    if (result && (!m_have || m_frame.running))
        result.reset();
    m_decode = std::move(result);
    m_decodeCh = qBound(0, channel, 1);
    m_decodeMaxLen = 0.0;
    m_decodeTypLen = 0.0;
    m_decodeMark1 = -1.0;
    if (m_decode && !m_decode->events.empty()) {
        // The longest event, and the usual length of one with a value (the
        // median): a byte or a frame, not the one-sample marks around them
        // (an I2C START). With no such event, the median of them all.
        std::vector<int64_t> len, all;
        len.reserve(m_decode->events.size());
        for (const dec::Event &e : m_decode->events) {
            const int64_t n = e.end - e.start;
            m_decodeMaxLen = qMax(m_decodeMaxLen, double(n) * m_decode->dt);
            (e.bits > 0 ? len : all).push_back(n);
        }
        std::vector<int64_t> &use = len.empty() ? all : len;
        const auto mid = use.begin() + std::ptrdiff_t(use.size() / 2);
        std::nth_element(use.begin(), mid, use.end());
        m_decodeTypLen = double(*mid) * m_decode->dt;
    }
    update();
}

void WaveView::showSpan(double t0, double t1)
{
    if (!m_have || m_frame.running || t1 < t0)
        return;
    m_decodeMark0 = t0;
    m_decodeMark1 = t1;
    const double len = qMax(t1 - t0, 1e-12);
    // Keep the zoom when the event fits with room to spare, else zoom out to
    // it. Zoom in on an event far smaller than the view, but to no less than
    // a usual event would get: a one-sample mark (an I2C START) is shown
    // among the bytes around it, not as 40 samples of a flat line.
    if (m_span <= 0.0 || len > m_span * 0.8) {
        m_span = len * 4.0;
    } else if (len * 200.0 < m_span) {
        const double want = qMax(qMax(len, m_decodeTypLen) * 20.0, m_frame.baseInt * 40.0);
        if (want < m_span)
            m_span = want;
    }
    m_center = (t0 + t1) / 2.0;
    clampView();
    if (!m_deep)
        emit viewWindowChanged(m_center, m_span);
    m_liveDirty = true;
    update();
}

void WaveView::drawDecode(QPainter &p, const Grid &g)
{
    if (!m_decode || m_decode->events.empty() || m_span <= 0.0 || g.w <= 0)
        return;
    if (!m_have || m_frame.running)
        return; // events of a stopped record: not over live traces
    const dec::Result &r = *m_decode;
    const double t0 = m_center - m_span / 2.0, t1 = t0 + m_span;
    const double pxPerS = double(g.w) / m_span;
    const int laneH = 18;
    const double laneY = g.y + g.h - laneH - 2, y = laneY;
    // Events are in start order: from the first that can still be in view.
    const auto &ev = r.events;
    const double from = t0 - m_decodeMaxLen;
    size_t i = size_t(std::lower_bound(ev.begin(), ev.end(), from, [&](const dec::Event &e, double t) {
                          return r.timeOf(e.start) < t;
                      }) - ev.begin());
    QFont f(theme::monoFamily());
    f.setPixelSize(10);
    p.setFont(f);
    const QFontMetrics fm(f);
    const QColor base = theme::channelColor(m_decodeCh);
    int drawn = 0;
    // An event that spans the ones after it (a DMX packet over its slots) goes in a lane
    // of its own above the flags, so neither hides the other.
    const double ySpan = y - laneH - 16;
    double lastRightOf[2] = {-1e9, -1e9};
    // Marks: events with no value that are too short to box at any useful
    // zoom (an I2C START or STOP is one sample). Once the usual event is wide
    // enough to carry its label, a mark gets a small flag above the lane.
    const bool showFlags = m_decodeTypLen * pxPerS >= 14.0;
    const int flagH = 12;
    double lastFlagRight = -1e9;
    p.save();
    p.setClipRect(QRect(g.x, g.y, g.w, g.h));
    for (; i < ev.size(); ++i) {
        const dec::Event &e = ev[i];
        const double es = r.timeOf(e.start), ee = r.timeOf(e.end);
        if (es > t1)
            break;
        if (ee < t0)
            continue;
        const double x0 = g.x + (es - t0) * pxPerS, x1 = g.x + (ee - t0) * pxPerS;
        const QColor col = (e.flags & dec::ErrorFlags) ? theme::errorColor()
                           : (e.flags & (dec::Partial | dec::Ambiguous)) ? theme::warnColor()
                                                                        : base;
        const double w = qMax(1.0, x1 - x0);
        const bool spans = i + 1 < ev.size() && ev[i + 1].start >= e.start && ev[i + 1].start < e.end
                           && ev[i + 1].end <= e.end && ev[i + 1].end - ev[i + 1].start < e.end - e.start;
        double &lastRight = lastRightOf[spans];
        const double y = spans ? ySpan : laneY;
        if (w < 3.0) {
            // Too many to box: a tick, and at most one per pixel.
            if (x0 - lastRight < 1.0)
                continue;
            p.setPen(col);
            const QString mark = showFlags && e.bits == 0 ? QString::fromStdString(r.textOf(e).label) : QString();
            const double fw = fm.horizontalAdvance(mark) + 6.0;
            const double fx = x0 - fw / 2.0;
            if (!mark.isEmpty() && fx >= lastFlagRight + 1.0) {
                QColor fill = col;
                fill.setAlpha(46);
                p.setBrush(fill);
                const QRectF flag(fx, y - flagH - 1, fw, flagH);
                p.drawRoundedRect(flag, 2, 2);
                p.drawText(flag, Qt::AlignCenter, mark);
                p.drawLine(QPointF(x0, y - 1), QPointF(x0, y + laneH));
                lastFlagRight = fx + fw;
            } else {
                p.drawLine(QPointF(x0, y + 3), QPointF(x0, y + laneH - 3));
            }
            lastRight = x0;
            continue;
        }
        QColor fill = col;
        fill.setAlpha(46);
        p.setPen(QPen(col, 1.0));
        p.setBrush(fill);
        const QRectF box(x0, y, w, laneH);
        p.drawRoundedRect(box, 3, 3);
        const QString label = QString::fromStdString(r.textOf(e).label);
        if (w > 12 && !label.isEmpty()) {
            const QString shown = fm.elidedText(label, Qt::ElideRight, int(w) - 4);
            if (!shown.isEmpty() && shown != QStringLiteral("\u2026"))
                p.drawText(box.adjusted(2, 0, -2, 0), Qt::AlignCenter, shown);
        }
        lastRight = x1;
        if (++drawn > 4000)
            break; // the rest are hidden behind these at this zoom
    }
    // The event picked in the table.
    if (m_decodeMark1 >= m_decodeMark0 && m_decodeMark1 >= t0 && m_decodeMark0 <= t1) {
        const double x0 = g.x + (m_decodeMark0 - t0) * pxPerS, x1 = g.x + (m_decodeMark1 - t0) * pxPerS;
        QColor hl = base;
        hl.setAlpha(36);
        p.fillRect(QRectF(x0, g.y, qMax(2.0, x1 - x0), g.h - 2 * laneH - flagH - 8), hl);
    }
    p.restore();
}
