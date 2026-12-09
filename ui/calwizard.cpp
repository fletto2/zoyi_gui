#include "calwizard.h"
#include "theme.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace {
// The firmware's ranges at the input (acquisition/ranges.hpp), mV/div.
constexpr double kMv[] = {20, 40, 50, 100, 200, 500, 1000, 2000, 2500, 5000, 10000};
constexpr int kRanges = int(sizeof kMv / sizeof kMv[0]);
// True if a frame's V/div (probe ratio divided out) lies in range r's band: halfway, on a log scale, to its
// neighbours. The frame's value carries the meter's gain calibration (5 % off on a real ZT703S, #18).
bool inRange(double vdiv, int r)
{
    const double v = vdiv * 1000, m = kMv[r];
    const double below = r > 0 ? kMv[r - 1] : m * m / kMv[r + 1];
    const double above = r + 1 < kRanges ? kMv[r + 1] : m * m / kMv[r - 1];
    return v >= std::sqrt(below * m) && v < std::sqrt(m * above);
}

constexpr int kPos[] = {-3, 0, 3}; // zero check positions, divisions (meter: 20/80/140 of 160)
constexpr int kTagShot = CalWizard::kTagFirst, kTagIntl = CalWizard::kTagFirst + 1,
              kTagIntlState = CalWizard::kTagFirst + 2, kTagIntlCheck = CalWizard::kTagFirst + 3,
              kTagOutp = CalWizard::kTagFirst + 4, kTagCal = CalWizard::kTagFirst + 5;
constexpr int kTimeoutMs = 8000;

QString rangeText(double mvPerDiv)
{
    return mvPerDiv >= 1000 ? QStringLiteral("%1 V/div").arg(mvPerDiv / 1000.0, 0, 'g', 3)
                            : QStringLiteral("%1 mV/div").arg(mvPerDiv, 0, 'g', 3);
}
QString num(double v, int prec)
{
    return std::isfinite(v) ? QString::number(v, 'f', prec) : QStringLiteral("--");
}
} // namespace

CalWizard::CalWizard(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Scope calibration guide"));
    resize(860, 600);
    m_pages = new QStackedWidget(this);
    m_pages->addWidget(buildSetup());

    auto *run = new QWidget(m_pages);
    auto *h = new QHBoxLayout(run);
    m_list = new QListWidget(run);
    m_list->setMaximumWidth(280);
    m_list->setWordWrap(true);
    m_list->setSelectionMode(QAbstractItemView::NoSelection);
    h->addWidget(m_list);
    auto *right = new QVBoxLayout;
    m_title = new QLabel(run);
    QFont f = m_title->font();
    f.setBold(true);
    f.setPointSizeF(f.pointSizeF() * 1.25);
    m_title->setFont(f);
    m_text = new QLabel(run);
    m_text->setWordWrap(true);
    m_text->setTextFormat(Qt::RichText);
    m_text->setTextInteractionFlags(Qt::TextBrowserInteraction);
    m_text->setOpenExternalLinks(true);
    m_status = new QLabel(run);
    m_status->setWordWrap(true);
    m_progress = new QProgressBar(run);
    m_progress->setVisible(false);
    m_table = new QTableWidget(run);
    m_table->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->setVisible(false);
    m_screen = new QLabel(run);
    m_screen->setAlignment(Qt::AlignCenter);
    m_screen->setVisible(false);
    right->addWidget(m_title);
    right->addWidget(m_text);
    right->addWidget(m_screen, 1);
    right->addWidget(m_table, 1);
    right->addWidget(m_progress);
    right->addWidget(m_status);
    right->addStretch();
    auto *buttons = new QHBoxLayout;
    m_back = new QPushButton(tr("Back"), run);
    m_act = new QPushButton(tr("Measure"), run);
    m_next = new QPushButton(tr("Next"), run);
    buttons->addWidget(m_back);
    buttons->addStretch();
    buttons->addWidget(m_act);
    buttons->addWidget(m_next);
    right->addLayout(buttons);
    h->addLayout(right, 1);
    m_pages->addWidget(run);

    auto *lay = new QVBoxLayout(this);
    lay->addWidget(m_pages);
    setStyleSheet(QStringLiteral(
        "QCheckBox::indicator, QRadioButton::indicator { width: 13px; height: 13px; border: 1px solid #64748b;"
        " background: #0d1726; }"
        "QRadioButton::indicator { border-radius: 7px; }"
        "QCheckBox::indicator:checked, QRadioButton::indicator:checked { background: #38bdf8; border-color: #38bdf8; }"
        "QCheckBox::indicator:disabled, QRadioButton::indicator:disabled { border-color: #334155; }"));

    connect(m_back, &QPushButton::clicked, this, [this] {
        if (m_cal == Cal::Sent || m_cal == Cal::Base) { // "Cancel run"
            if (m_cal == Cal::Base) {
                stopRun();
                calEnd(tr("Not started."));
                offerStart();
            } else {
                sendAbort();
            }
            return;
        }
        if (!m_busy && !calBusy() && m_cur > 0)
            showStep(m_cur - 1);
    });
    connect(m_next, &QPushButton::clicked, this, [this] {
        if (m_busy || calBusy()) // the meter's run: wait for it, or Cancel run
            return;
        if (m_cur + 1 < m_steps.size())
            showStep(m_cur + 1);
        else
            close();
    });
    connect(m_act, &QPushButton::clicked, this, [this] {
        if (m_busy || m_cur < 0)
            return;
        if (m_steps[m_cur].run)
            m_steps[m_cur].run();
    });
    m_timer = new QTimer(this);
    m_timer->setInterval(250);
    connect(m_timer, &QTimer::timeout, this, &CalWizard::tick);
    m_timer->start();
    setLink(false, QString());
}

QWidget *CalWizard::buildSetup()
{
    auto *w = new QWidget(this);
    auto *v = new QVBoxLayout(w);
    auto *intro = new QLabel(tr(
        "<p>The meter runs each calibration from its own menu, <b>Settings &gt; Device &gt; Scope calibration</b> "
        "(<a href=\"https://github.com/bve/OpenOSC/wiki/Calibration\">wiki</a>). This guide tells you what to "
        "connect and what to select, and measures the result before and after with its own captures.</p>"
        "<p>Let the meter warm up for a few minutes first. While a check runs, the app changes the scope "
        "settings; they are restored when you close this window.</p>"), w);
    intro->setWordWrap(true);
    intro->setOpenExternalLinks(true);
    v->addWidget(intro);
    m_linkInfo = new QLabel(w);
    v->addWidget(m_linkInfo);

    auto *zero = new QGroupBox(w);
    auto *zl = new QVBoxLayout(zero);
    m_doZero = new QCheckBox(tr("Zero, both channels"), zero);
    m_doZero->setChecked(true);
    m_hwZero = new QRadioButton(tr("Hardware zero (PWM): inputs grounded, recommended"), zero);
    m_swZero = new QRadioButton(tr("Software zero: inputs disconnected, for a small drift"), zero);
    m_hwZero->setChecked(true);
    zl->addWidget(m_doZero);
    zl->addWidget(m_hwZero);
    zl->addWidget(m_swZero);
    v->addWidget(zero);

    auto *gain = new QGroupBox(w);
    auto *gl = new QFormLayout(gain);
    m_doGain = new QCheckBox(tr("Gain of one range against a known DC voltage"), gain);
    gl->addRow(m_doGain);
    m_gainCh = new QComboBox(gain);
    m_gainCh->addItems({QStringLiteral("CH1"), QStringLiteral("CH2")});
    gl->addRow(tr("Channel"), m_gainCh);
    m_gainProbe = new QDoubleSpinBox(gain);
    m_gainProbe->setRange(1, 1000);
    m_gainProbe->setDecimals(0);
    m_gainProbe->setValue(1);
    gl->addRow(tr("Probe ratio"), m_gainProbe);
    m_gainRange = new QComboBox(gain);
    gl->addRow(tr("V/div"), m_gainRange);
    m_gainRef = new QDoubleSpinBox(gain);
    m_gainRef->setRange(-400, 400);
    m_gainRef->setDecimals(3);
    m_gainRef->setValue(3.3);
    m_gainRef->setSuffix(QStringLiteral(" V"));
    gl->addRow(tr("Reference at the tip"), m_gainRef);
    m_span = new QLabel(gain);
    gl->addRow(tr("Expected span"), m_span);
    v->addWidget(gain);

    auto *match = new QGroupBox(w);
    auto *ml = new QFormLayout(match);
    m_doMatch = new QCheckBox(tr("Match CH2 to CH1 on the 1 kHz calibration output"), match);
    ml->addRow(m_doMatch);
    m_matchProbe = new QDoubleSpinBox(match);
    m_matchProbe->setRange(1, 1000);
    m_matchProbe->setDecimals(0);
    m_matchProbe->setValue(10);
    ml->addRow(tr("Probe ratio, both"), m_matchProbe);
    m_matchRange = new QComboBox(match);
    ml->addRow(tr("V/div"), m_matchRange);
    v->addWidget(match);

    m_doIntl = new QCheckBox(tr("Interleave offset of CH1 (ZT703S, Interleave CH1 option)"), w);
    v->addWidget(m_doIntl);
    v->addStretch();
    auto *b = new QHBoxLayout;
    b->addStretch();
    m_start = new QPushButton(tr("Start"), w);
    b->addWidget(m_start);
    v->addLayout(b);

    auto fillRanges = [](QComboBox *box, double probe, int keep) {
        box->clear();
        for (int i = 0; i < kRanges; ++i)
            box->addItem(rangeText(kMv[i] * probe), i);
        box->setCurrentIndex(keep);
    };
    fillRanges(m_gainRange, 1, 6);
    fillRanges(m_matchRange, 10, 3);
    connect(m_gainProbe, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, fillRanges](double p) {
        fillRanges(m_gainRange, p, m_gainRange->currentIndex());
        updateSpan();
    });
    connect(m_matchProbe, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this, fillRanges](double p) { fillRanges(m_matchRange, p, m_matchRange->currentIndex()); });
    connect(m_gainRange, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { updateSpan(); });
    connect(m_gainRef, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this] { updateSpan(); });
    connect(m_doGain, &QCheckBox::toggled, this, [this] { updateSpan(); });
    connect(m_start, &QPushButton::clicked, this, &CalWizard::begin);
    updateSpan();
    return w;
}

// The meter's Gain page refuses a span outside 40..110 codes.
void CalWizard::updateSpan()
{
    const int r = qMax(0, m_gainRange->currentIndex());
    const double codes = std::abs(m_gainRef->value()) / m_gainProbe->value() / (kMv[r] / 1000.0) * kCodesPerDiv;
    const bool ok = codes >= 40 && codes <= 110;
    m_span->setText(tr("%1 codes (%2)").arg(codes, 0, 'f', 0).arg(ok ? tr("OK") : tr("needs 40 to 110: pick another V/div")));
    if (m_start)
        m_start->setEnabled(m_scope && (!m_doGain->isChecked() || ok));
}

void CalWizard::setCalCaps(const QStringList &cal)
{
    m_calCaps = cal;
}

void CalWizard::setLink(bool scope, const QString &model)
{
    const bool back = scope && !m_scope;
    m_scope = scope;
    if (back && calBusy()) {
        emit wantPumpPause(true); // the app restarts its fetching on a new link
        m_calState.clear();       // the next STAT? redraws the step's text and button
    }
    m_model = model;
    if (!scope) { // the next link's state may differ
        m_stateKnown = false;
        m_tscal = 0;
    }
    const bool is703 = m_model == QLatin1String("ZT703S");
    m_doIntl->setEnabled(is703);
    if (!is703)
        m_doIntl->setChecked(false);
    m_oneCh = m_model == QLatin1String("ZT702S");
    m_doMatch->parentWidget()->setEnabled(!m_oneCh);
    m_doMatch->parentWidget()->setToolTip(m_oneCh ? tr("The ZT702S has one input") : QString());
    theme::setItemUsable(m_gainCh, 1, !m_oneCh, tr("The ZT702S has one input"));
    if (m_oneCh) {
        m_doMatch->setChecked(false);
        m_gainCh->setCurrentIndex(0);
    }
    m_linkInfo->setText(scope ? tr("Meter: %1, scope mode.").arg(m_model.isEmpty() ? tr("connected") : m_model)
                              : tr("<b>Connect the meter and switch it to Scope.</b>"));
    updateSpan();
    if (!scope && m_busy)
        fail(tr("The link to the scope was lost."));
    if (!scope && m_cal == Cal::Sent) // still followed once the link is back
        m_status->setText(tr("<b>The link was lost: waiting for it to follow the meter's run.</b>"));
    if (scope && m_abortPending)
        sendAbort();
}

void CalWizard::begin()
{
    if (m_cal == Cal::Abort) {
        m_linkInfo->setText(tr("<b>The meter is still cancelling the last run: wait a moment.</b>"));
        return;
    }
    if (!m_scope || !m_stateKnown || m_tscal <= 0) {
        m_linkInfo->setText(tr("<b>Waiting for the first capture from the meter.</b>"));
        return;
    }
    take();
    for (auto &z : m_zero)
        z.clear();
    std::fill(std::begin(m_gainErr), std::end(m_gainErr), qQNaN());
    std::fill(std::begin(m_gainGnd), std::end(m_gainGnd), qQNaN());
    std::fill(std::begin(m_matchDiff), std::end(m_matchDiff), qQNaN());
    std::fill(std::begin(m_intl), std::end(m_intl), qQNaN());
    buildSteps();
    m_pages->setCurrentIndex(1);
    showStep(0);
}

void CalWizard::take()
{
    m_saved = m_state;
    m_savedT = m_tscal;
    m_savedSweep = m_state.trig.sweep;
    m_savedRun = m_running;
    m_savedIntl.clear();
    m_savedOutp.clear();
    m_taken = true;
    m_restored = false;
    m_restoring.invalidate();
    emit wantRequest(kTagIntl, QStringLiteral("ACQ:INT?"), false);
    emit wantRequest(kTagOutp, QStringLiteral("OUTP?"), false);
}

void CalWizard::buildSteps()
{
    m_steps.clear();
    auto add = [this](const QString &title, const QString &text, Action a, std::function<void()> run = {}) {
        Step s;
        s.title = title;
        s.text = text;
        s.action = a;
        s.run = std::move(run);
        m_steps.push_back(s);
    };
    const QString path = tr("On the meter: <b>Settings &gt; Device &gt; Scope calibration &gt; %1</b>. ");
    const QString cancel = tr("<p>F4, MENU or MODE cancel it; a cancelled or failed run keeps the previous "
                              "correction.</p>");
    if (m_doZero->isChecked()) {
        const bool hw = m_hwZero->isChecked();
        const QString prep = hw ? tr("Connect <b>both inputs to ground</b>: each probe tip to its ground clip, or a "
                                     "shorted BNC.")
                                : tr("<b>Disconnect both inputs</b>.");
        const QString what = tr("<p>The app measures the zero of both channels on all 11 ranges at three positions "
                                "(about 40 s). Each value is the error in ADC codes; one division is 26.7 codes.</p>");
        add(tr("Zero: check before"), QStringLiteral("<p>%1</p>%2").arg(prep, what), Action::Measure,
            [this] { zeroSweep(false); });
        add(hw ? tr("Zero: Hardware zero on the meter") : tr("Zero: Software zero on the meter"),
            QStringLiteral("<p>%1%2</p><p>%3</p>%4")
                .arg(path.arg(hw ? tr("Hardware zero (PWM)") : tr("Software zero")),
                     hw ? tr("Confirm <b>GROUND BOTH SCOPE INPUTS?</b>.") : tr("Confirm <b>DISCONNECT SCOPE INPUTS?</b>."),
                     hw ? tr("Keep both inputs grounded while the progress panel runs (about 15 s). When the meter "
                             "is back on the scope screen, select Next.")
                        : tr("Leave the inputs disconnected until the meter is done, then select Next. If it says "
                             "<i>Hardware zero in force</i>, run Use factory zero first."),
                     cancel),
            Action::Meter);
        m_steps.last().cal = QStringLiteral("ZERO");
        m_steps.last().calCmd = hw ? QStringLiteral("SYST:CAL:ZERO HARD") : QStringLiteral("SYST:CAL:ZERO SOFT");
        add(tr("Zero: check after"), QStringLiteral("<p>%1</p>%2").arg(prep, what), Action::Measure,
            [this] { zeroSweep(true); });
    }
    if (m_doGain->isChecked()) {
        const int c = m_gainCh->currentIndex() + 1, r = m_gainRange->currentIndex();
        const double probe = m_gainProbe->value(), ref = m_gainRef->value();
        const QString tip = tr("the CH%1 probe tip").arg(c);
        const QString range = rangeText(kMv[r] * probe);
        auto pair = [&](bool after) {
            const QString when = after ? tr("after") : tr("before");
            add(tr("Gain: ground (%1)").arg(when), tr("<p>Connect %1 to ground (probe x%2, %3).</p>")
                .arg(tip).arg(probe).arg(range), Action::Measure, [this, after] { gainPart(after, false); });
            add(tr("Gain: reference (%1)").arg(when), tr("<p>Connect %1 to the reference, <b>%2 V</b>. Measure it "
                "with a good multimeter if you can, and enter that value on the setup page next time.</p>")
                .arg(tip).arg(ref, 0, 'f', 3), Action::Measure, [this, after] { gainPart(after, true); });
        };
        pair(false);
        add(tr("Gain: on the meter"),
            tr("<p>%1Open <b>Gain</b> and set <b>Channel</b> CH%2, <b>V/div</b> %3, <b>Reference at tip</b> %4 V. "
               "The channel's probe must be x%5. The page should show <b>Expected span</b> close to %6 codes.</p>"
               "<p>Select <b>Start measurement</b>, confirm <b>GROUND THE CH%2 PROBE TIP?</b> with the tip grounded. "
               "When it asks for the reference, connect it and select <b>Reference applied</b>. Check the review "
               "and select <b>Save</b>.</p>%7")
                .arg(path.arg(tr("Gain"))).arg(c).arg(range).arg(ref, 0, 'f', 3).arg(probe)
                .arg(std::abs(ref) / probe / (kMv[r] / 1000.0) * kCodesPerDiv, 0, 'f', 0).arg(cancel),
            Action::Meter);
        m_steps.last().cal = QStringLiteral("GAIN");
        m_steps.last().calCmd = QStringLiteral("SYST:CAL:GAIN %1,%2,%3").arg(c).arg(kMv[r] / 1000.0).arg(ref, 0, 'f', 4);
        pair(true);
    }
    if (m_doMatch->isChecked()) {
        const double probe = m_matchProbe->value();
        const QString range = rangeText(kMv[m_matchRange->currentIndex()] * probe);
        const QString prep = tr("<p>Connect <b>both probes</b> (x%1, compensated) to the meter's 1 kHz calibration "
                                "output: the generator jack with the generator output off. The app turns the output "
                                "off and sets both channels to %2.</p>").arg(probe).arg(range);
        add(tr("Match: check before"), prep, Action::Measure, [this] { matchCheck(false); });
        add(tr("Match: on the meter"),
            tr("<p>%1Open <b>Gain</b>, set <b>Channel</b> CH2 and <b>V/div</b> %2, then <b>Match to other channel "
               "&gt; Measure</b>. With equal probes, select <b>Swap probes</b> when offered and swap them, then "
               "swap them back before the check after. Select <b>Save</b>.</p>%3")
                .arg(path.arg(tr("Gain")), range, cancel),
            Action::Meter);
        add(tr("Match: check after"), prep, Action::Measure, [this] { matchCheck(true); });
    }
    if (m_doIntl->isChecked()) {
        const QString prep = tr("<p>Connect <b>CH1 to ground</b>. The app turns Interleave CH1 on, CH2 off and "
                                "sets 25 ns/div. The value is the DC step between the two ADCs in codes.</p>");
        add(tr("Interleave: check before"), prep, Action::Measure, [this] { interleaveCheck(false); });
        add(tr("Interleave: on the meter"),
            tr("<p>Leave the app's settings as they are (CH1 alone, Interleave CH1 on, Auto, RUN). %1"
               "Select <b>Interleave offset</b> and confirm <b>GROUND CH1?</b>. After 4 captures the row shows "
               "the result, for example <i>+9.8 codes</i>. Then select Next.</p>"
               "<p>The value is per performance profile: repeat for the others you use.</p>")
                .arg(path.arg(tr("Interleave offset"))),
            Action::Meter);
        m_steps.last().cal = QStringLiteral("INT");
        m_steps.last().calCmd = QStringLiteral("SYST:CAL:INT");
        add(tr("Interleave: check after"), prep, Action::Measure, [this] { interleaveCheck(true); });
    }
    add(tr("Summary"), QString(), Action::None);
    m_list->clear();
    for (const auto &s : m_steps)
        m_list->addItem(s.title);
}

void CalWizard::showStep(int i)
{
    m_cur = i;
    const Step &s = m_steps[i];
    for (int k = 0; k < m_list->count(); ++k) {
        QFont f = m_list->item(k)->font();
        f.setBold(k == i);
        m_list->item(k)->setFont(f);
    }
    m_title->setText(s.title);
    const bool summary = i == m_steps.size() - 1;
    if (summary)
        restore(); // before the text: it says whether the settings went back
    const bool fromApp = s.action == Action::Meter && m_calCaps.contains(s.cal);
    m_text->setText(summary ? summaryHtml()
                    : fromApp ? s.text + tr("<p>Or select <b>Start on the meter</b>: the app starts it without the "
                                            "meter's confirmation, so prepare the inputs first.</p>")
                              : s.text);
    m_status->setText(s.result);
    m_progress->setVisible(false);
    m_table->setVisible(false);
    m_screen->setVisible(s.action == Action::Meter);
    if (s.action == Action::Meter) {
        m_screen->setText(tr("The meter's screen shows here."));
        m_shotSent.invalidate();
    }
    const bool onMeter = s.action == Action::Meter && m_calCaps.contains(s.cal);
    m_act->setVisible(s.action == Action::Measure || summary || onMeter);
    m_act->setText(summary ? tr("Save report...") : onMeter ? tr("Start on the meter") : tr("Measure"));
    m_act->setEnabled(true);
    if (onMeter && !calBusy())
        m_steps[i].run = [this] { startOnMeter(); };
    if (summary) {
        m_steps[i].run = [this] { saveReport(); };
    }
    m_next->setText(summary ? tr("Close") : tr("Next"));
    m_back->setEnabled(i > 0);
}

void CalWizard::finishStep(const QString &result)
{
    m_busy = false;
    m_progress->setVisible(false);
    if (m_cur >= 0) {
        m_steps[m_cur].result = result;
        m_list->item(m_cur)->setText(QStringLiteral("✓ ") + m_steps[m_cur].title);
    }
    m_status->setText(result);
}

void CalWizard::fail(const QString &why)
{
    m_busy = false;
    m_queue.clear();
    m_progress->setVisible(false);
    m_status->setText(QStringLiteral("<b>%1</b>").arg(why.toHtmlEscaped()));
}

// One stage per channel and pass: probe (rescales V/div), coupling, V/div, then the offset (the app
// clamps it to +-4 div of the V/div it knows). onState() calls it again until the frame matches.
bool CalWizard::apply(const Setup &s, bool hidden)
{
    bool all = true;
    auto send = [this](int c, int field, double v) {
        Sent &l = m_sent[c][field];
        if (l.at.isValid() && l.at.elapsed() < 1500 && std::abs(l.value - v) <= 1e-9 * std::max(1.0, std::abs(v)))
            return; // still on its way
        l.value = v;
        l.at.restart();
        emit wantChannel(c + 1, field, v);
    };
    for (int c = 0; c < 2; ++c) {
        const ChannelState &cs = m_state.ch[c];
        const Chan &w = s.ch[c];
        if (!w.on && !hidden) {
            if (cs.disp) {
                send(c, DeviceState::Disp, 0);
                all = false;
            }
            continue;
        }
        bool done = false;
        if (std::abs(cs.prob - w.prob) > 1e-6)
            send(c, DeviceState::Prob, w.prob);
        else if (cs.ac != w.ac)
            send(c, DeviceState::Coup, w.ac ? 1 : 0);
        else if (std::abs(cs.scal - w.scal) > 1e-3 * w.scal)
            send(c, DeviceState::Scal, w.scal);
        else if (std::abs(cs.offs - w.offs) > 1e-3 * w.scal)
            send(c, DeviceState::Offs, w.offs);
        else
            done = true;
        if (cs.disp != w.on && (w.on || done)) // a channel goes off once its values are back
            send(c, DeviceState::Disp, w.on ? 1 : 0);
        all = all && done && cs.disp == w.on;
    }
    if (std::abs(m_tscal - s.tscal) > 1e-3 * s.tscal) {
        all = false;
        if (!m_tsent.isValid() || m_tsent.elapsed() > 1500) {
            m_tsent.restart();
            emit wantTimeScale(s.tscal);
        }
    }
    return all;
}

void CalWizard::measure(const Setup &s, int frames, Done done)
{
    if (m_restored) { // measuring again after the summary: keep the first snapshot
        m_restored = false;
        m_restoreDeferred = false;
        m_restoring.invalidate();
    }
    emit wantTrigger(DeviceState::TSwe, 0); // Auto, RUN: every check needs fresh captures
    emit wantRunStop(true);
    m_busy = true;
    m_want = s;
    m_done = std::move(done);
    m_frames = frames;
    m_skip = 1; // the first matching frame may straddle the change
    m_miss = tr("no frame came from the meter");
    m_acc = Stats();
    m_intlActive = false;
    m_intlAsked.invalidate();
    m_intlOn.invalidate();
    apply(s);
    m_since.restart();
}

void CalWizard::measureNext()
{
    if (m_queue.isEmpty())
        return;
    auto f = m_queue.takeFirst();
    m_progress->setValue(m_progress->maximum() - m_queue.size() - 1);
    f();
}

void CalWizard::onState(const DeviceState &s)
{
    m_state = s;
    m_stateKnown = true;
    if (m_restoreDeferred && m_scope)
        restore();
    if (m_busy && m_done)
        apply(m_want); // the next stage, once the meter took the last one
    else if (restoreActive() && restoreStep())
        m_restoring.invalidate();
}

// The meter moves the trigger level with V/div and position: it goes back after them.
bool CalWizard::restoreStep()
{
    if (!apply(m_restore, true))
        return false;
    const double lev = m_saved.trig.level, scal = m_saved.ch[m_saved.trig.source == 2 ? 1 : 0].scal;
    if (!std::isfinite(lev) || std::abs(m_state.trig.level - lev) <= 0.025 * scal) // the meter rounds to a code (0.0375 div)
        return true;
    if (!m_levSent.isValid() || m_levSent.elapsed() > 1500) {
        m_levSent.restart();
        emit wantTrigger(DeviceState::TLev, lev);
    }
    return false;
}

bool CalWizard::restoreActive() const
{
    return m_restoreDeferred || (m_restoring.isValid() && m_restoring.elapsed() < 10000);
}

bool CalWizard::restoring() const
{
    return m_cal == Cal::Abort || restoreActive();
}

void CalWizard::onFrame(const WaveFrame &f)
{
    m_tscal = f.scal;
    m_running = f.running;
    if (!m_busy || !m_done || m_since.elapsed() < 300)
        return;
    // The frame must show the requested settings; m_miss keeps the reason for the timeout message.
    if (!f.running)
        return void(m_miss = tr("the scope is stopped"));
    if (!f.settled)
        return void(m_miss = tr("the frames are not settled"));
    if (m_want.intl && !m_intlActive)
        return void(m_miss = tr("interleave is not active"));
    if (std::abs(f.scal - m_want.tscal) > 0.02 * m_want.tscal)
        return void(m_miss = tr("the timebase is %1 s/div, not %2").arg(f.scal).arg(m_want.tscal));
    for (int c = 0; c < 2; ++c) {
        const Chan &w = m_want.ch[c];
        if (!w.on)
            continue;
        const ChannelFrame &ch = f.ch[c];
        if (!ch.valid || ch.count <= 0)
            return void(m_miss = tr("CH%1 has no data").arg(c + 1));
        const int range = int(std::find_if(std::begin(kMv), std::end(kMv),
                                           [&](double mv) { return std::abs(mv * w.prob / 1000 - w.scal) < 1e-3 * w.scal; })
                              - std::begin(kMv));
        if (range == kRanges ? std::abs(ch.vdiv - w.scal) > 0.1 * w.scal : !inRange(ch.vdiv / w.prob, range))
            return void(m_miss = tr("CH%1 is at %2 V/div, not %3").arg(c + 1).arg(ch.vdiv).arg(w.scal));
        if (std::abs(ch.offs - w.offs) > 0.5 * w.scal)
            return void(m_miss = tr("CH%1's position is %2 V, not %3").arg(c + 1).arg(ch.offs).arg(w.offs));
        if (m_want.raw && c == 0 && ch.stride != 1)
            return void(m_miss = tr("CH1 frames are decimated"));
    }
    if (m_skip > 0) {
        --m_skip;
        return;
    }
    for (int c = 0; c < 2; ++c) {
        if (!m_want.ch[c].on)
            continue;
        const ChannelFrame &ch = f.ch[c];
        const bool peak = ch.isPeak();
        const int n = ch.v.size();
        double sum = 0, lo = 1e9, hi = -1e9;
        for (int i = 0; i < n; ++i) {
            const double v = peak ? 0.5 * (ch.v[i] + ch.vHi[i]) : ch.v[i];
            sum += v;
            lo = std::min(lo, peak ? double(ch.v[i]) : v);
            hi = std::max(hi, peak ? double(ch.vHi[i]) : v);
        }
        const double mean = sum / n;
        m_acc.sum[c] += mean;
        m_acc.sum2[c] += mean * mean;
        m_acc.yinc[c] = ch.yinc;
        m_acc.offs[c] = ch.offs;
        m_acc.lo[c] = std::min(m_acc.lo[c], lo);
        m_acc.hi[c] = std::max(m_acc.hi[c], hi);
        // Square wave: the flat parts, away from the edges.
        double t = 0, b = 0;
        int nt = 0, nb = 0;
        for (int i = 0; i < n; ++i) {
            const double v = peak ? 0.5 * (ch.v[i] + ch.vHi[i]) : ch.v[i];
            if (v > lo + 0.8 * (hi - lo)) { t += v; ++nt; }
            else if (v < lo + 0.2 * (hi - lo)) { b += v; ++nb; }
        }
        if (nt && nb) {
            m_acc.top[c] += t / nt;
            m_acc.bottom[c] += b / nb;
            ++m_acc.levels[c];
        }
        if (c == 0 && m_want.raw && ch.stride == 1 && f.baseInt > 0 && ch.yinc > 0) {
            // Parity of the record index, so even/odd keep their meaning across frames.
            const long long first = std::llround((ch.xorig - ch.tshift - f.recT0) / f.baseInt);
            double e = 0, o = 0;
            int ne = 0, no = 0;
            for (int i = 0; i < n; ++i) {
                if (((first + i) & 1) == 0) { e += ch.v[i]; ++ne; }
                else { o += ch.v[i]; ++no; }
            }
            if (ne && no) {
                m_acc.even += e / ne / ch.yinc;
                m_acc.odd += o / no / ch.yinc;
                ++m_acc.parityFrames;
            }
        }
    }
    if (++m_acc.n < m_frames)
        return;
    Done d = std::move(m_done);
    m_done = nullptr;
    m_busy = !m_queue.isEmpty();
    d(true, m_acc, QString());
}

void CalWizard::zeroSweep(bool after)
{
    auto &rows = m_zero[after ? 1 : 0];
    rows.clear();
    m_queue.clear();
    m_zeroFail.clear();
    for (int r = 0; r < kRanges; ++r)
        for (int p : kPos) {
            m_queue.push_back([this, r, p, after] {
                Setup s;
                const double vdiv = kMv[r] / 1000.0;
                for (auto &c : s.ch) {
                    c.on = true;
                    c.scal = vdiv;
                    c.offs = p * vdiv;
                    c.prob = 1;
                }
                s.ch[1].on = !m_oneCh;
                s.tscal = 1e-3;
                measure(s, 3, [this, r, p, vdiv, after](bool ok, const Stats &st, const QString &why) {
                    ZeroRow row;
                    row.vdiv = vdiv;
                    row.pos = p;
                    for (int c = 0; c < 2 && ok; ++c)
                        row.codes[c] = st.yinc[c] > 0 ? st.mean(c) / st.yinc[c] : qQNaN();
                    m_zero[after ? 1 : 0].push_back(row);
                    if (!ok) {
                        const QString at = tr("%1 at %2 div: %3").arg(rangeText(kMv[r])).arg(p).arg(why);
                        m_status->setText(at);
                        if (m_zeroFail.isEmpty())
                            m_zeroFail = at;
                    }
                    if (!m_queue.isEmpty())
                        return measureNext();
                    // Table: before and after side by side.
                    const auto &b = m_zero[0], &a = m_zero[1];
                    m_table->clear();
                    m_table->setColumnCount(6);
                    m_table->setHorizontalHeaderLabels({tr("V/div"), tr("Position"), tr("CH1 before"), tr("CH1 after"),
                                                        tr("CH2 before"), tr("CH2 after")});
                    const int n = std::max(b.size(), a.size());
                    m_table->setRowCount(n);
                    double worst[2][2] = {};
                    for (int k = 0; k < n; ++k) {
                        const ZeroRow &any = k < b.size() ? b[k] : a[k];
                        m_table->setItem(k, 0, new QTableWidgetItem(rangeText(any.vdiv * 1000)));
                        m_table->setItem(k, 1, new QTableWidgetItem(QStringLiteral("%1%2 div").arg(any.pos > 0 ? QStringLiteral("+") : QString()).arg(any.pos)));
                        for (int c = 0; c < 2; ++c)
                            for (int w = 0; w < 2; ++w) {
                                const auto &set = w ? a : b;
                                const double v = k < set.size() ? set[k].codes[c] : qQNaN();
                                m_table->setItem(k, 2 + 2 * c + w, new QTableWidgetItem(num(v, 2)));
                                if (std::isfinite(v))
                                    worst[w][c] = std::max(worst[w][c], std::abs(v));
                            }
                    }
                    m_table->resizeColumnsToContents();
                    m_table->setVisible(true);
                    const int w = after ? 1 : 0;
                    const auto &mine = after ? a : b;
                    const bool any = std::any_of(mine.begin(), mine.end(), [](const ZeroRow &z) {
                        return std::isfinite(z.codes[0]) || std::isfinite(z.codes[1]); });
                    if (!any)
                        return fail(tr("Nothing was measured. First failure: %1").arg(m_zeroFail));
                    QString result = m_oneCh ? tr("Largest zero error: CH1 %1 codes (%2).")
                                                   .arg(worst[w][0], 0, 'f', 2).arg(after ? tr("after") : tr("before"))
                                             : tr("Largest zero error: CH1 %1 codes, CH2 %2 codes (%3).")
                                                   .arg(worst[w][0], 0, 'f', 2).arg(worst[w][1], 0, 'f', 2)
                                                   .arg(after ? tr("after") : tr("before"));
                    if (!m_zeroFail.isEmpty()) // the failed rows show "--"
                        result += QLatin1Char(' ') + tr("Some rows failed, the first: %1").arg(m_zeroFail);
                    finishStep(result);
                });
            });
        }
    m_progress->setRange(0, m_queue.size());
    m_progress->setValue(0);
    m_progress->setVisible(true);
    m_status->setText(tr("Measuring..."));
    m_busy = true;
    measureNext();
}

void CalWizard::gainPart(bool after, bool reference)
{
    const int c = m_gainCh->currentIndex();
    const double probe = m_gainProbe->value(), ref = m_gainRef->value();
    const double vdiv = kMv[m_gainRange->currentIndex()] / 1000.0 * probe;
    Setup s;
    s.ch[c].on = true;
    s.ch[c].prob = probe;
    s.ch[c].scal = vdiv;
    s.ch[c].offs = (ref >= 0 ? -3 : 3) * vdiv; // ground and reference both on screen
    s.ch[1 - c].on = false;
    s.tscal = 1e-3;
    m_status->setText(tr("Measuring..."));
    measure(s, 6, [this, c, after, reference, ref](bool ok, const Stats &st, const QString &why) {
        if (!ok)
            return fail(why);
        const double mean = st.mean(c);
        const int w = after ? 1 : 0;
        if (!reference) {
            m_gainGnd[w] = mean;
            return finishStep(tr("Ground reads %1.").arg(mv(mean)));
        }
        if (!std::isfinite(m_gainGnd[w]))
            return fail(tr("Measure the ground first (the step before)."));
        if (std::abs(ref) < 1e-6)
            return fail(tr("The reference voltage is 0 V."));
        if (st.clipped(c))
            return fail(tr("The reference is at the edge of the ADC range: check the V/div."));
        const double read = mean - m_gainGnd[w];
        m_gainErr[w] = (read / ref - 1) * 100;
        finishStep(tr("Reads %1 V for %2 V: %3 % (%4).").arg(read, 0, 'f', 4).arg(ref, 0, 'f', 3)
                       .arg(m_gainErr[w], 0, 'f', 2).arg(after ? tr("after") : tr("before")));
    });
}

void CalWizard::matchCheck(bool after)
{
    const double probe = m_matchProbe->value();
    const double vdiv = kMv[m_matchRange->currentIndex()] / 1000.0 * probe;
    emit wantSet(QStringLiteral("OUTP OFF"));
    Setup s;
    for (auto &c : s.ch) {
        c.on = true;
        c.prob = probe;
        c.scal = vdiv;
        c.offs = 0;
    }
    s.tscal = 5e-4;
    m_status->setText(tr("Measuring..."));
    measure(s, 8, [this, after](bool ok, const Stats &st, const QString &why) {
        if (!ok)
            return fail(why);
        double amp[2];
        for (int c = 0; c < 2; ++c) {
            amp[c] = st.levels[c] ? (st.top[c] - st.bottom[c]) / st.levels[c] : 0;
            if (st.yinc[c] <= 0 || amp[c] / st.yinc[c] < 60)
                return fail(tr("CH%1 sees less than 60 codes: pick a smaller V/div or check the probes.").arg(c + 1));
            if (st.clipped(c))
                return fail(tr("CH%1 clips: pick a larger V/div.").arg(c + 1));
        }
        const int w = after ? 1 : 0;
        m_matchDiff[w] = (amp[1] / amp[0] - 1) * 100;
        finishStep(tr("Amplitude CH1 %1, CH2 %2: CH2 reads %3 % (%4).")
                       .arg(mv(amp[0]), mv(amp[1])).arg(m_matchDiff[w], 0, 'f', 2)
                       .arg(after ? tr("after") : tr("before")));
    });
}

void CalWizard::interleaveCheck(bool after)
{
    Setup s;
    s.ch[0] = Chan{true, 0.1, 0, 1};
    s.ch[1].on = false;
    s.tscal = 25e-9;
    s.raw = true;
    s.intl = true;
    m_status->setText(tr("Measuring..."));
    measure(s, 6, [this, after](bool ok, const Stats &st, const QString &why) {
        if (!ok)
            return fail(why + (m_intlActive ? QString() : tr(" (interleave did not come on: it needs CH1 alone, Auto, RUN, "
                                                             "no Roll and the generator off)")));
        if (!st.parityFrames)
            return fail(tr("No raw samples: the app fetched a decimated window."));
        const int w = after ? 1 : 0;
        m_intl[w] = (st.odd - st.even) / st.parityFrames;
        finishStep(tr("Odd minus even samples: %1 codes (%2).").arg(m_intl[w], 0, 'f', 2)
                       .arg(after ? tr("after") : tr("before")));
    });
}

void CalWizard::onReply(int tag, const QString &text, const QByteArray &raw)
{
    if (tag == kTagShot) {
        QImage img = QImage::fromData(raw);
        if (!img.isNull() && m_screen->isVisible())
            m_screen->setPixmap(QPixmap::fromImage(img).scaled(m_screen->size().boundedTo(img.size() * 2),
                                                                 Qt::KeepAspectRatio, Qt::SmoothTransformation));
    } else if (tag == kTagIntl) {
        const QString t = text.trimmed();
        if (t == QLatin1String("0") || t == QLatin1String("1") || t == QLatin1String("AUTO"))
            m_savedIntl = t;
    } else if (tag == kTagCal) {
        calStatus(text);
    } else if (tag == kTagOutp) {
        const QString t = text.trimmed();
        if (t == QLatin1String("0") || t == QLatin1String("1"))
            m_savedOutp = t;
    } else if (tag == kTagIntlCheck) {
        if (!m_restored || text.trimmed() == m_savedIntl || m_savedIntl.isEmpty() || ++m_intlTries > 4)
            return;
        setInterleave(m_savedIntl == QLatin1String("1") ? QStringLiteral("ON")
                      : m_savedIntl == QLatin1String("0") ? QStringLiteral("OFF") : m_savedIntl);
        QTimer::singleShot(2500, this, &CalWizard::checkIntl);
    } else if (tag == kTagIntlState) {
        const QStringList f = text.trimmed().split(QLatin1Char(','));
        if (f.size() != 2 || !m_busy || !m_want.intl)
            return;
        m_intlActive = f[0] == QLatin1String("1");
        const int blockers = f[1].toInt();
        if (!m_intlActive && (blockers & 128) && (!m_intlOn.isValid() || m_intlOn.elapsed() > 2500)) {
            m_intlOn.restart();
            setInterleave(QStringLiteral("ON"));
        }
        if (!m_intlActive)
            m_status->setText(tr("Waiting for interleave (ACQ:INT:STAT? blockers %1).").arg(blockers));
    }
}

void CalWizard::tick()
{
    if ((m_cal == Cal::Sent || m_cal == Cal::Abort) && m_scope && (!m_calAsked.isValid() || m_calAsked.elapsed() > 700)) {
        m_calAsked.restart();
        emit wantRequest(kTagCal, QStringLiteral("SYST:CAL:STAT?"), false);
    }
    // No answer, or a step that never ends: past the meter's own limits (a gain waits up to 300 s).
    const bool user = m_calState == QLatin1String("WAIT") || m_calState == QLatin1String("REVIEW") ||
                      m_calState == QLatin1String("RETRY");
    if (m_cal == Cal::Sent && m_calStateAt.isValid() && m_calStateAt.elapsed() > (user ? 330000 : 120000)) {
        sendAbort();
        calEnd(tr("<b>No end from the meter: the app cancelled it. Check the meter's screen.</b>"));
        offerStart();
    } else if (m_cal == Cal::Base && m_calStart.elapsed() > 10000) {
        stopRun();
        calEnd(tr("<b>The meter did not answer SYST:CAL:STAT?.</b>"));
        offerStart();
    } else if (m_cal == Cal::Abort && m_calStart.elapsed() > 30000) {
        calIdle(); // give up waiting: restore anyway
        restore();
    }
    if (m_busy && m_done) {
        if (m_since.elapsed() > kTimeoutMs) {
            Done d = std::move(m_done);
            m_done = nullptr;
            m_busy = !m_queue.isEmpty();
            d(false, m_acc, tr("the meter did not take the settings within %1 s: %2").arg(kTimeoutMs / 1000).arg(m_miss));
        } else if (m_scope && m_stateKnown) {
            apply(m_want); // a set the app dropped (e.g. the timebase while stopped) goes again
        }
    } else if (restoreActive() && !m_restoreDeferred && m_scope && m_stateKnown && restoreStep()) {
        m_restoring.invalidate();
    }
    if (m_busy && m_want.intl && m_scope && (!m_intlAsked.isValid() || m_intlAsked.elapsed() > 700)) {
        m_intlAsked.restart();
        emit wantRequest(kTagIntlState, QStringLiteral("ACQ:INT:STAT?"), false);
    }
    if (!isVisible() || m_cur < 0 || m_pages->currentIndex() != 1 || m_steps[m_cur].action != Action::Meter || !m_scope)
        return;
    if (!m_shotSent.isValid() || m_shotSent.elapsed() > 2500) {
        m_shotSent.restart();
        emit wantRequest(kTagShot, QStringLiteral("DISP:DATA?"), true);
    }
}

void CalWizard::restore()
{
    if (m_cal == Cal::Base || m_cal == Cal::Sent) // closed during the meter's run
        stopRun();
    if (m_cal == Cal::Abort)
        return; // again once the meter is idle
    if (!m_taken || m_restored)
        return;
    m_queue.clear();
    m_busy = false;
    m_done = nullptr;
    m_progress->setVisible(false);
    if (!m_scope || !m_stateKnown) { // sent once the scope link is back
        m_restoreDeferred = true;
        return;
    }
    m_restoreDeferred = false;
    m_restored = true;
    if (m_savedOutp == QLatin1String("1"))
        emit wantSet(QStringLiteral("OUTP ON"));
    m_intlTries = 0;
    if (!m_savedIntl.isEmpty())
        QTimer::singleShot(1500, this, &CalWizard::checkIntl); // after the timebase: 25 ns/div needs interleave
    for (int c = 0; c < 2; ++c) {
        const ChannelState &o = m_saved.ch[c];
        m_restore.ch[c] = Chan{o.disp, o.scal, o.offs, o.prob, o.ac};
    }
    m_restore.tscal = m_savedT;
    m_restoring.restart();
    restoreStep();
    emit wantTrigger(DeviceState::TSwe, m_savedSweep);
    emit wantRunStop(m_savedRun);
}

void CalWizard::setInterleave(const QString &value)
{
    emit wantPumpPause(true);
    QTimer::singleShot(400, this, [this, value] {
        emit wantSet(QStringLiteral("WAV:SNAP")); // releases this session's leased record, which blocks ACQ:INT
        emit wantSet(QStringLiteral("ACQ:INT ") + value);
    });
    QTimer::singleShot(900, this, [this] { emit wantPumpPause(false); });
}

void CalWizard::startOnMeter()
{
    if (m_cur < 0 || calBusy() || !m_scope)
        return;
    const Step &st = m_steps[m_cur];
    m_calKind = st.cal == QLatin1String("ZERO") ? (st.calCmd.endsWith(QLatin1String("HARD")) ? QStringLiteral("HZERO")
                                                                                            : QStringLiteral("SZERO"))
                                                 : st.cal;
    m_cal = Cal::Base;
    ++m_calGen;
    m_calBase.clear();
    m_calState.clear();
    m_calSeen = false;
    m_calStart.restart();
    m_calStateAt.invalidate();
    m_act->setEnabled(false);
    m_back->setText(tr("Cancel run"));
    m_back->setEnabled(true);
    m_status->setText(tr("Starting on the meter..."));
    emit wantPumpPause(true); // a leased record blocks the meter's changes: paused until the run is over
    emit wantRequest(kTagCal, QStringLiteral("SYST:CAL:STAT?"), false); // the baseline
}

void CalWizard::calIdle()
{
    m_cal = Cal::None;
    m_calState.clear();
    emit wantPumpPause(false);
    m_back->setText(tr("Back"));
    m_back->setEnabled(m_cur > 0);
}

void CalWizard::calEnd(const QString &statusHtml)
{
    calIdle();
    m_status->setText(statusHtml);
}

void CalWizard::offerStart()
{
    if (m_cur < 0)
        return;
    m_act->setVisible(true);
    m_act->setEnabled(true);
    m_act->setText(tr("Start on the meter"));
    m_steps[m_cur].run = [this] { startOnMeter(); };
}

void CalWizard::sendAbort()
{
    m_abortPending = !m_scope;
    if (m_scope)
        emit wantSet(QStringLiteral("SYST:CAL:ABOR"));
}

void CalWizard::stopRun()
{
    if (m_cal == Cal::Base) {
        ++m_calGen; // its delayed start is dropped
        calIdle();
    } else if (m_cal == Cal::Sent) { // the restore waits for the meter to be idle
        m_cal = Cal::Abort;
        m_calStart.restart();
        sendAbort();
    }
}

void CalWizard::calButton(const QString &text, const QString &cmd)
{
    m_act->setText(text);
    m_act->setVisible(true);
    m_act->setEnabled(true);
    m_steps[m_cur].run = [this, cmd] {
        m_act->setEnabled(false); // until the state changes, or 3 s without a change
        m_calPress.restart();
        emit wantSet(cmd);
    };
}

// kind,state,result,percent[,a,b,c]
void CalWizard::calStatus(const QString &answer)
{
    const QString t = answer.trimmed();
    const QStringList f = t.split(QLatin1Char(','));
    if (m_cal == Cal::Base) {
        m_calBase = f.size() >= 5 ? f[4] : QString(); // kind,state,result,percent,run[,a,b,c]
        const int gen = m_calGen;
        const QString cmd = m_cur >= 0 ? m_steps[m_cur].calCmd : QString();
        QTimer::singleShot(400, this, [this, gen, cmd] {
            if (m_cal != Cal::Base || gen != m_calGen || !m_scope || cmd.isEmpty())
                return; // closed, link lost or another run since
            emit wantSet(QStringLiteral("WAV:SNAP")); // releases this session's leased record
            emit wantSet(cmd);
            m_cal = Cal::Sent;
            m_calStart.restart();
            m_calStateAt.restart();
            m_calAsked.restart(); // the first poll after the start
        });
        return;
    }
    if (f.size() < 5)
        return; // tick()'s deadline covers replies that never parse
    const QString &kind = f[0], &state = f[1], &result = f[2];
    if (m_cal == Cal::Abort) {
        if (state == QLatin1String("IDLE")) {
            calIdle();
            restore();
        }
        return;
    }
    if (m_cal != Cal::Sent || m_cur < 0)
        return;
    if (!m_calSeen && f[4] == m_calBase) { // no run begun since the start
        if (m_calStart.elapsed() > 3000) {
            calEnd(tr("<b>The meter refused it.</b> It must show the scope screen with no menu open and USB "
                      "Remote off; a gain needs its span in range, the interleave CH1 alone with Interleave on. "
                      "The app's console shows the error."));
            offerStart();
        }
        return;
    }
    m_calSeen = true; // this run's (a later one would need another start)
    if (kind != m_calKind)
        return;
    if (state != m_calState) {
        m_calState = state;
        m_calStateAt.restart();
        if (state == QLatin1String("WAIT")) {
            calButton(tr("Reference applied"), QStringLiteral("SYST:CAL:GAIN:PROC"));
            m_status->setText(tr("Connect the reference to the tip, then select Reference applied."));
        } else if (state == QLatin1String("RETRY")) {
            calButton(tr("Retry ground"), QStringLiteral("SYST:CAL:GAIN:PROC"));
            m_status->setText(tr("The ground reading was refused: ground the tip and retry."));
        } else if (state == QLatin1String("REVIEW")) {
            calButton(tr("Save gain"), QStringLiteral("SYST:CAL:GAIN:SAVE"));
            m_status->setText(f.size() >= 8 ? tr("Proposed gain %1 (in force %2), span %3 codes. Save keeps it, "
                                                 "Cancel run drops it.").arg(f[5], f[6], f[7])
                                            : tr("Review the gain on the meter."));
        } else if (state == QLatin1String("RUN")) {
            m_act->setVisible(false);
        }
    } else if (!m_act->isEnabled() && m_act->isVisible() && m_calPress.isValid() && m_calPress.elapsed() > 3000) {
        m_act->setEnabled(true); // refused, or a retry that ended in the same step between two polls
    }
    if (state == QLatin1String("RUN")) {
        m_status->setText(kind == QLatin1String("INT") ? tr("Running on the meter...")
                                                       : tr("Running on the meter: %1 %.").arg(f[3]));
        return;
    }
    if (state != QLatin1String("IDLE"))
        return;
    const bool ok = result == QLatin1String("COMPLETE") || result == QLatin1String("MEASURED");
    QString extra;
    if (kind == QLatin1String("INT") && f.size() >= 8)
        extra = tr(" Offset %1 codes at %2 MHz.").arg(f[5], f[7]);
    else if (result == QLatin1String("SHADOWED"))
        extra = tr(" Hardware zero is in force: run Use factory zero on the meter first.");
    else if (result == QLatin1String("INPUT") || result == QLatin1String("NOTQUIET") || result == QLatin1String("CLIPPED"))
        extra = tr(" Check the inputs are as the step says.");
    const QString text = tr("The meter says %1.%2").arg(result.toLower(), extra);
    calEnd(ok ? text.toHtmlEscaped() : QStringLiteral("<b>%1</b>").arg(text.toHtmlEscaped()));
    m_act->setEnabled(true);
    if (ok) {
        m_act->setVisible(false);
        return finishStep(text + tr(" Select Next for the check after."));
    }
    offerStart(); // try again
}

void CalWizard::checkIntl()
{
    emit wantRequest(kTagIntlCheck, QStringLiteral("ACQ:INT?"), false);
}

QString CalWizard::summaryHtml() const
{
    const QString back = m_restoreDeferred ? tr("<p>The scope settings go back once the meter is in Scope mode "
                                                "again with the app connected.</p>")
                                           : tr("<p>The scope settings are back as they were.</p>");
    QString h = back + tr("<table cellpadding=4><tr><th align=left>Check</th><th>Before</th><th>After</th></tr>");
    auto row = [&h](const QString &name, const QString &b, const QString &a) {
        h += QStringLiteral("<tr><td>%1</td><td align=right>%2</td><td align=right>%3</td></tr>").arg(name, b, a);
    };
    if (!m_zero[0].isEmpty() || !m_zero[1].isEmpty())
        for (int c = 0; c < 2; ++c) {
            QString v[2];
            for (int w = 0; w < 2; ++w) {
                double worst = qQNaN(), sum = 0;
                int n = 0;
                for (const auto &r : m_zero[w])
                    if (std::isfinite(r.codes[c])) {
                        worst = std::isfinite(worst) ? std::max(worst, std::abs(r.codes[c])) : std::abs(r.codes[c]);
                        sum += std::abs(r.codes[c]);
                        ++n;
                    }
                v[w] = n ? tr("max %1, mean %2 codes").arg(worst, 0, 'f', 2).arg(sum / n, 0, 'f', 2) : QStringLiteral("--");
            }
            row(tr("Zero CH%1").arg(c + 1), v[0], v[1]);
        }
    if (std::isfinite(m_gainErr[0]) || std::isfinite(m_gainErr[1]))
        row(tr("Gain CH%1").arg(m_gainCh->currentIndex() + 1), num(m_gainErr[0], 2) + " %", num(m_gainErr[1], 2) + " %");
    if (std::isfinite(m_matchDiff[0]) || std::isfinite(m_matchDiff[1]))
        row(tr("CH2 vs CH1 amplitude"), num(m_matchDiff[0], 2) + " %", num(m_matchDiff[1], 2) + " %");
    if (std::isfinite(m_intl[0]) || std::isfinite(m_intl[1]))
        row(tr("Interleave step"), num(m_intl[0], 2) + tr(" codes"), num(m_intl[1], 2) + tr(" codes"));
    if (!h.contains(QLatin1String("<td>")))
        return back + tr("<p>No check was measured.</p>");
    return h + QStringLiteral("</table>");
}

void CalWizard::saveReport()
{
    const QString name = QFileDialog::getSaveFileName(
        this, tr("Save calibration report"),
        QStringLiteral("calibration-%1.txt").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmm"))),
        tr("Text (*.txt)"));
    if (name.isEmpty())
        return;
    const auto failed = [this, &name] {
        m_status->setText(QStringLiteral("<b>%1</b>").arg(tr("Could not write %1").arg(name).toHtmlEscaped()));
    };
    QFile f(name);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        failed();
        return;
    }
    QTextStream o(&f);
    o << "Scope calibration report, " << QDateTime::currentDateTime().toString(Qt::ISODate) << ", "
      << (m_model.isEmpty() ? QStringLiteral("meter") : m_model) << "\n\n";
    for (const auto &s : m_steps)
        if (!s.result.isEmpty())
            o << s.title << ": " << s.result << "\n";
    for (int w = 0; w < 2; ++w) {
        if (m_zero[w].isEmpty())
            continue;
        o << "\nZero " << (w ? "after" : "before") << " (codes): V/div,position,CH1,CH2\n";
        for (const auto &r : m_zero[w])
            o << r.vdiv << ',' << r.pos << ',' << num(r.codes[0], 3) << ',' << num(r.codes[1], 3) << "\n";
    }
    o.flush(); // also the file's own buffer: a full disk shows here
    if (o.status() != QTextStream::Ok)
        failed();
    else
        m_status->setText(tr("Report saved to %1").arg(name).toHtmlEscaped());
}

QString CalWizard::mv(double v)
{
    return std::abs(v) >= 1 ? QStringLiteral("%1 V").arg(v, 0, 'f', 4) : QStringLiteral("%1 mV").arg(v * 1000, 0, 'f', 2);
}

void CalWizard::closeEvent(QCloseEvent *e)
{
    restore();
    m_pages->setCurrentIndex(0);
    m_cur = -1;
    e->accept();
}

void CalWizard::reject()
{
    close();
}
