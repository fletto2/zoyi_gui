#include "menupanel.h"
#include "theme.h"
#include "wheelguard.h"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

namespace {

constexpr int kBusyMs = 10000; // a read lost to a timeout or resync frees its tag after this

QStringList numbered(const QString &prefix, int count)
{
    QStringList out;
    for (int i = 1; i <= count; ++i)
        out << prefix + QString::number(i);
    return out;
}

// "FFTWINDOW" -> "Fftwindow": the SCPI name, readable; the meter's own label is not sent.
QString pretty(const QString &name)
{
    return name.left(1) + name.mid(1).toLower();
}

} // namespace

MenuPanel::MenuPanel(QWidget *parent)
    : QWidget(parent)
{
    const QStringList display = {
        QStringLiteral("VIEW"), QStringLiteral("TRACESTYLE"), QStringLiteral("GRID"), QStringLiteral("GRIDBRIGHTNESS"),
        QStringLiteral("SQUAREGRID"), QStringLiteral("PERSISTENCE"), QStringLiteral("AVERAGE"), QStringLiteral("PEAKHOLD"),
        QStringLiteral("GLOW"), QStringLiteral("ZOOM"), QStringLiteral("PAN"), QStringLiteral("CENTERTRIGGER"),
        QStringLiteral("VISIBLE1"), QStringLiteral("VISIBLE2"), QStringLiteral("INVERT1"), QStringLiteral("INVERT2"),
        QStringLiteral("GAIN1"), QStringLiteral("GAIN2"), QStringLiteral("POSITION1"), QStringLiteral("POSITION2"),
        QStringLiteral("REFERENCE1"), QStringLiteral("REFERENCE2"), QStringLiteral("CLEAR"), QStringLiteral("CURSORCHANNEL"),
        QStringLiteral("TIMECURSORS"), QStringLiteral("VOLTAGECURSORS"), QStringLiteral("CURSORAX"), QStringLiteral("CURSORBX"),
        QStringLiteral("CURSORAY"), QStringLiteral("CURSORBY"), QStringLiteral("MATH"), QStringLiteral("MATHCOUPLING"),
        QStringLiteral("REDUCTION"), QStringLiteral("INTERPOLATION"), QStringLiteral("FFTSOURCE"), QStringLiteral("FFTWINDOW"),
        QStringLiteral("FFTSCALE"), QStringLiteral("FFTDC"), QStringLiteral("FFTFULLRATE"), QStringLiteral("FFTAVERAGE"),
        QStringLiteral("COUNTERSOURCE"), QStringLiteral("COUNTERAVERAGE"), QStringLiteral("COUNTERPPM"),
        QStringLiteral("COUNTERESTIMATE"), QStringLiteral("COUNTERTIMED"), QStringLiteral("COUNTERDECIMALS")};
    const QStringList channel = {QStringLiteral("ENABLED"), QStringLiteral("COUPLING"), QStringLiteral("PROBE"),
                                 QStringLiteral("SCALE"), QStringLiteral("INVERT"), QStringLiteral("BRIGHTNESS"),
                                 QStringLiteral("DENSITY"), QStringLiteral("DENSITYCOLOR")};
    QStringList measurements = numbered(QStringLiteral("CH1M"), 4) + numbered(QStringLiteral("CH2M"), 4);
    measurements << QStringLiteral("BASIS") << QStringLiteral("SHORTWINDOW");
    const QStringList dmm = {
        QStringLiteral("RANGE"), QStringLiteral("DISPLAY"), QStringLiteral("COLORS"), QStringLiteral("DIGITS"),
        QStringLiteral("STATISTICS"), QStringLiteral("BARGRAPH"), QStringLiteral("BARUNIT"), QStringLiteral("RELATIVE"),
        QStringLiteral("RESETSTATISTICS"), QStringLiteral("LOGGING"), QStringLiteral("THERMOCOUPLE"), QStringLiteral("JUNCTION"),
        QStringLiteral("COLDJUNCTION"), QStringLiteral("TEMPUNIT"), QStringLiteral("SERIAL"), QStringLiteral("LOGSTART"),
        QStringLiteral("LOGMODE"), QStringLiteral("LOGINTERVAL"), QStringLiteral("LOGDURATION"), QStringLiteral("LOGTHRESHOLD"),
        QStringLiteral("LOGESTIMATE"), QStringLiteral("LOOKPRESET"), QStringLiteral("LOOKBASE"), QStringLiteral("LOOKELEMENT"),
        QStringLiteral("LOOKCOLOR"), QStringLiteral("LOOKRED"), QStringLiteral("LOOKGREEN"), QStringLiteral("LOOKBLUE"),
        QStringLiteral("LOOKFONT"), QStringLiteral("LOOKSTYLE"), QStringLiteral("LOOKRESETELEMENT"), QStringLiteral("LOOKRESETALL")};
    m_menus = {
        {tr("Display"), QStringLiteral("DISP:CONT"), display, 0},
        {tr("Channel 1"), QStringLiteral("CHAN1:CONT"), channel, 1},
        {tr("Channel 2"), QStringLiteral("CHAN2:CONT"), channel, 1},
        {tr("Acquisition"), QStringLiteral("ACQ:CONT"),
         {QStringLiteral("TIMEBASE"), QStringLiteral("MEMORY"), QStringLiteral("CAPTURED"), QStringLiteral("RATE"),
          QStringLiteral("ROLLING"), QStringLiteral("DEEPMEMORY")}, 1},
        {tr("Measurements"), QStringLiteral("MEAS:CONT"), measurements, 1},
        {tr("Analyze actions"), QString(),
         {QStringLiteral("CENTERCHANNELS"), QStringLiteral("RESETPAN"), QStringLiteral("TRIGGERMIDPOINT"),
          QStringLiteral("ARMSINGLE"), QStringLiteral("SAVECSV"), QStringLiteral("SAVERAW")}, 1},
        {tr("DMM (DMM mode)"), QStringLiteral("SYST:DMM:CONT"), dmm, 1},
        {tr("Scope layout"), QStringLiteral("ANAL:LAY"), numbered(QStringLiteral("POS"), 3), 2},
        {tr("Scope colors"), QStringLiteral("ANAL:COL"),
         {QStringLiteral("SCHEME"), QStringLiteral("ELEMENT"), QStringLiteral("COLOR"), QStringLiteral("RED"),
          QStringLiteral("GREEN"), QStringLiteral("BLUE"), QStringLiteral("RESETELEMENT"), QStringLiteral("RESETALL")}, 2},
        {tr("Generator layout"), QStringLiteral("SOUR:LAY"), numbered(QStringLiteral("POS"), 3), 2},
        {tr("DMM layout"), QStringLiteral("SYST:DMM:LAY"),
         numbered(QStringLiteral("DIGITAL"), 3) + numbered(QStringLiteral("ANALOG"), 4), 2},
    };

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(6, 6, 6, 6);
    auto *top = new QHBoxLayout;
    m_pick = new QComboBox(this);
    top->addWidget(m_pick, 1);
    auto *again = new QPushButton(tr("Refresh"), this);
    again->setToolTip(tr("Read the menu from the meter again"));
    top->addWidget(again);
    lay->addLayout(top);
    m_info = new QLabel(this);
    m_info->setWordWrap(true);
    lay->addWidget(m_info);
    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    lay->addWidget(m_scroll, 1);

    m_wheel = new WheelGuard(this);
    m_again = new QTimer(this);
    m_again->setSingleShot(true);
    m_again->setInterval(300);
    connect(m_again, &QTimer::timeout, this, &MenuPanel::refresh);
    connect(again, &QPushButton::clicked, this, &MenuPanel::refresh);
    connect(m_pick, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        m_shown = m_pick->currentData().toInt();
        build();
    });
    reset();
}

void MenuPanel::setAvailable(bool cont, bool menu, bool looks, int channels)
{
    if (cont == m_cont && menu == m_menu && looks == m_looks && channels == m_channels && m_pick->count())
        return;
    m_cont = cont;
    m_menu = menu;
    m_looks = looks;
    m_channels = channels;
    const int keep = m_shown;
    {
        const QSignalBlocker b(m_pick);
        m_pick->clear();
        for (int i = 0; i < m_menus.size(); ++i) {
            const int n = m_menus[i].needs;
            if (!((n == 0 && cont) || (n == 1 && menu) || (n == 2 && looks)))
                continue;
            m_pick->addItem(m_menus[i].title, i);
            if (channels < 2 && m_menus[i].prefix == QLatin1String("CHAN2:CONT"))
                theme::setItemUsable(m_pick, m_pick->count() - 1, false, tr("The ZT702S has one input"));
        }
        int at = m_pick->findData(keep);
        if (at >= 0 && channels < 2 && m_menus[keep].prefix == QLatin1String("CHAN2:CONT"))
            at = -1;
        m_pick->setCurrentIndex(at >= 0 ? at : 0);
    }
    m_shown = m_pick->count() ? m_pick->currentData().toInt() : -1;
    if (!m_pick->count())
        m_info->setText(tr("This firmware has no menu commands (SYST:CAP? DATA CONT)."));
    build();
}

void MenuPanel::setActive(bool on)
{
    if (on == m_active)
        return;
    m_active = on;
    if (on)
        refresh();
}

void MenuPanel::reset()
{
    m_active = false;
    m_cont = m_menu = m_looks = false;
    m_queue.clear();
    for (auto &s : m_slots)
        s.row = -1;
    {
        const QSignalBlocker b(m_pick);
        m_pick->clear();
    }
    m_shown = -1;
    m_rows.clear();
    ++m_epoch;
    delete m_form;
    m_form = nullptr;
    m_info->setText(tr("Not connected"));
}

QString MenuPanel::command(const QString &name) const
{
    return m_menus[m_shown].prefix + QLatin1Char(' ') + name;
}

void MenuPanel::build()
{
    ++m_epoch;
    m_queue.clear();
    m_rows.clear();
    delete m_form;
    m_form = new QWidget;
    m_layout = new QFormLayout(m_form);
    m_layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_scroll->setWidget(m_form);
    if (m_shown < 0)
        return;
    const Menu &menu = m_menus[m_shown];
    for (const QString &name : menu.rows) {
        Row r;
        r.name = name;
        r.label = new QLabel(pretty(name), m_form);
        r.label->setToolTip(menu.prefix.isEmpty() ? QStringLiteral("ANAL:ACT ") + name : menu.prefix + QLatin1Char(' ') + name);
        m_rows << r;
    }
    if (menu.prefix.isEmpty()) { // ANAL:ACT: buttons, nothing to read
        for (int i = 0; i < m_rows.size(); ++i) {
            auto *b = new QPushButton(pretty(m_rows[i].name), m_form);
            const QString name = m_rows[i].name;
            connect(b, &QPushButton::clicked, this, [this, name] { emit wantSet(QStringLiteral("ANAL:ACT ") + name); });
            m_rows[i].kind = Kind::Action;
            m_rows[i].editor = b;
            m_layout->addRow(m_rows[i].label, b);
        }
        m_info->setText(tr("The Analyze menu's actions (Scope mode). Saved captures go to CAPTURES on the meter."));
        return;
    }
    for (int i = 0; i < m_rows.size(); ++i)
        m_layout->addRow(m_rows[i].label, new QLabel(QStringLiteral("..."), m_form));
    m_info->setText(tr("Reading from the meter..."));
    refresh();
}

void MenuPanel::refresh()
{
    if (!m_active || m_shown < 0 || m_menus[m_shown].prefix.isEmpty())
        return;
    m_queue.clear();
    for (int i = 0; i < m_rows.size(); ++i)
        m_queue.push_back({i, false, 0});
    pump();
}

void MenuPanel::pump()
{
    if (!m_active)
        return;
    const QString prefix = m_menus.value(m_shown).prefix;
    for (int t = 0; t <= kTagLast - kTagFirst && !m_queue.isEmpty(); ++t) {
        Slot &s = m_slots[t];
        if (s.row >= 0 && s.sent.elapsed() < kBusyMs)
            continue;
        const Read r = m_queue.takeFirst();
        if (r.row >= m_rows.size())
            continue;
        s.row = r.row;
        s.options = r.options;
        s.start = r.start;
        s.sent.start();
        m_slotEpoch[t] = m_epoch;
        const QString name = m_rows[r.row].name;
        const QString cmd = r.options ? QStringLiteral("%1:OPT? %2,%3").arg(prefix, name).arg(r.start)
                                      : QStringLiteral("%1? %2").arg(prefix, name);
        emit wantRequest(kTagFirst + t, cmd, false, QStringLiteral("menu:%1").arg(t));
    }
}

void MenuPanel::onReply(int tag, const QString &text)
{
    const int t = tag - kTagFirst;
    if (t < 0 || t > kTagLast - kTagFirst)
        return;
    Slot &s = m_slots[t];
    const int row = s.row;
    const bool options = s.options;
    const int start = s.start;
    s.row = -1;
    if (row >= 0 && m_slotEpoch[t] == m_epoch && row < m_rows.size()) {
        if (options)
            optionsReply(row, start, text.trimmed());
        else
            readReply(row, text.trimmed());
    }
    pump();
}

// "index,\"name\"" a choice, an integer a number, ACTION an action, "\"text\"" information, NAN not shown now.
void MenuPanel::readReply(int row, const QString &t)
{
    Row &r = m_rows[row];
    if (t == QLatin1String("NAN") || t.isEmpty()) {
        r.kind = Kind::Hidden;
    } else if (t == QLatin1String("ACTION")) {
        r.kind = Kind::Action;
    } else if (t.startsWith(QLatin1Char('"'))) {
        r.kind = Kind::Info;
        r.options = QStringList(t.mid(1, t.size() - 2));
    } else if (t.contains(QLatin1Char(','))) {
        const bool known = r.kind == Kind::Choice && !r.options.isEmpty();
        r.kind = Kind::Choice;
        r.value = t.left(t.indexOf(QLatin1Char(','))).toInt();
        m_queue.push_back({row, true, 0}); // names can change at the same count (SCALE with PROBE)
        if (!known)
            return; // shown once its choices are in
    } else {
        r.kind = Kind::Number;
        r.value = t.toInt();
    }
    showRow(row);
}

// "total,count,\"name\",...": the next page asked for until all are in.
void MenuPanel::optionsReply(int row, int start, const QString &t)
{
    Row &r = m_rows[row];
    if (t == QLatin1String("NAN") || t.isEmpty()) {
        r.kind = Kind::Hidden;
        showRow(row);
        return;
    }
    if (start == 0)
        r.fresh.clear();
    else if (start != r.fresh.size())
        return; // an overlapping read's page
    const int total = t.left(t.indexOf(QLatin1Char(','))).toInt();
    static const QRegularExpression kQuoted(QStringLiteral("\"([^\"]*)\""));
    int got = 0;
    for (auto it = kQuoted.globalMatch(t); it.hasNext(); ++got)
        r.fresh << it.next().captured(1);
    if (got && r.fresh.size() < total) {
        m_queue.push_front({row, true, int(r.fresh.size())});
        return;
    }
    if (r.fresh.size() < total)
        return; // incomplete: the old list stays
    r.options = r.fresh;
    showRow(row);
}

void MenuPanel::showRow(int row)
{
    Row &r = m_rows[row];
    const int at = row; // the form row of this menu row
    QWidget *old = m_layout->itemAt(at, QFormLayout::FieldRole) ? m_layout->itemAt(at, QFormLayout::FieldRole)->widget() : nullptr;
    QWidget *editor = nullptr;
    switch (r.kind) {
    case Kind::Choice: {
        auto *box = qobject_cast<QComboBox *>(old);
        bool same = box && box->count() == r.options.size();
        for (int i = 0; same && i < r.options.size(); ++i)
            same = box->itemText(i) == r.options[i];
        if (!same) {
            box = new QComboBox(m_form);
            m_wheel->guard(box);
            box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            box->setMinimumContentsLength(8);
            box->addItems(r.options);
            connect(box, qOverload<int>(&QComboBox::activated), this, [this, row](int index) {
                change(row, QString::number(index));
            });
        }
        const QSignalBlocker b(box);
        box->setCurrentIndex(r.value);
        editor = box;
        break;
    }
    case Kind::Number: {
        auto *spin = qobject_cast<QSpinBox *>(old);
        if (!spin) {
            spin = new QSpinBox(m_form);
            m_wheel->guard(spin);
            spin->setRange(-1000000000, 1000000000);
            spin->setKeyboardTracking(false);
            connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, [this, row](int v) { change(row, QString::number(v)); });
        }
        const QSignalBlocker b(spin);
        if (!spin->hasFocus() || spin->cleanText() == QString::number(spin->value())) // not over uncommitted typing
            spin->setValue(r.value);
        editor = spin;
        break;
    }
    case Kind::Action: {
        auto *b = qobject_cast<QPushButton *>(old);
        if (!b) {
            b = new QPushButton(pretty(r.name), m_form);
            connect(b, &QPushButton::clicked, this, [this, row] { change(row, QString()); });
        }
        editor = b;
        break;
    }
    case Kind::Info: {
        auto *l = qobject_cast<QLabel *>(old);
        if (!l)
            l = new QLabel(m_form);
        l->setText(r.options.value(0));
        editor = l;
        break;
    }
    default:
        editor = old;
        break;
    }
    if (editor != old && editor) {
        m_layout->removeRow(at); // deletes the old field and its label
        r.label = new QLabel(pretty(r.name), m_form);
        r.label->setToolTip(command(r.name));
        m_layout->insertRow(at, r.label, editor);
        // the label of a row inserted again: other rows' labels are unchanged
    }
    r.editor = editor;
    const bool shown = r.kind != Kind::Hidden;
    if (r.label)
        r.label->setVisible(shown);
    if (r.editor)
        r.editor->setVisible(shown);
    int known = 0, hidden = 0;
    for (const Row &x : m_rows) {
        known += x.kind != Kind::Unknown;
        hidden += x.kind == Kind::Hidden;
    }
    if (known == m_rows.size())
        m_info->setText(hidden ? tr("%1 rows not shown now (another mode, function or style on the meter).").arg(hidden)
                               : tr("As on the meter; a change is taken as from its keys."));
}

void MenuPanel::change(int row, const QString &value)
{
    if (row >= m_rows.size())
        return;
    const QString name = m_rows[row].name;
    emit wantSet(value.isEmpty() ? command(name) : command(name) + QLatin1Char(',') + value);
    m_again->start(); // rows may come and go (a style, a colour source), a refusal shows the old value
}
