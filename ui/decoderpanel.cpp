#include "decoderpanel.h"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStackedWidget>
#include <QTableView>
#include <QTextStream>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "core/decoders.h"
#include "theme.h"

// ---- table model ----

class DecodeModel : public QAbstractTableModel {
public:
    enum Col { CIndex, CTime, CDur, CType, CData, CFlags, ColCount };
    using QAbstractTableModel::QAbstractTableModel;

    void setResult(std::shared_ptr<const dec::Result> r)
    {
        beginResetModel();
        m_r = std::move(r);
        // One unit for the whole time column, from the record's span.
        m_scale = 1e3;
        m_unit = QStringLiteral("ms");
        if (m_r && !m_r->events.empty()) {
            const double span = std::fabs(m_r->timeOf(m_r->events.back().end)) +
                                std::fabs(m_r->timeOf(m_r->events.front().start));
            if (span < 2e-3) {
                m_scale = 1e6;
                m_unit = QStringLiteral("us");
            } else if (span >= 2.0) {
                m_scale = 1.0;
                m_unit = QStringLiteral("s");
            }
        }
        endResetModel();
    }
    const dec::Result *result() const { return m_r.get(); }

    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() || !m_r ? 0 : int(m_r->events.size());
    }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : ColCount; }

    QVariant headerData(int section, Qt::Orientation o, int role) const override
    {
        if (o != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case CIndex: return QStringLiteral("#");
        case CTime: return QStringLiteral("Time (%1)").arg(m_unit);
        case CDur: return QStringLiteral("Length");
        case CType: return QStringLiteral("Type");
        case CData: return QStringLiteral("Data");
        case CFlags: return QStringLiteral("Flags");
        }
        return {};
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!m_r || !index.isValid() || index.row() >= int(m_r->events.size()))
            return {};
        const dec::Event &e = m_r->events[size_t(index.row())];
        if (role == Qt::ForegroundRole) {
            if (e.flags & dec::ErrorFlags)
                return theme::errorColor();
            if (e.flags & (dec::Partial | dec::Ambiguous | dec::Note | dec::NotChecked))
                return theme::warnColor();
            return {};
        }
        if (role == Qt::TextAlignmentRole)
            return index.column() <= CDur ? QVariant(Qt::AlignRight | Qt::AlignVCenter) : QVariant();
        if (role != Qt::DisplayRole && role != Qt::UserRole)
            return {};
        switch (index.column()) {
        case CIndex: return index.row() + 1;
        case CTime: return QString::number(m_r->timeOf(e.start) * m_scale, 'f', m_scale == 1.0 ? 6 : 3);
        case CDur: return duration(double(e.end - e.start) * m_r->dt);
        case CType: return QString::fromStdString(m_r->textOf(e).type);
        case CData: return QString::fromStdString(m_r->textOf(e).data);
        case CFlags: return QString::fromStdString(dec::flagText(e.flags));
        }
        return {};
    }

    static QString duration(double s)
    {
        const double a = std::fabs(s);
        if (a >= 1.0)
            return QString::number(s, 'f', 3) + QStringLiteral(" s");
        if (a >= 1e-3)
            return QString::number(s * 1e3, 'f', 3) + QStringLiteral(" ms");
        if (a >= 1e-6)
            return QString::number(s * 1e6, 'f', 2) + QStringLiteral(" us");
        return QString::number(s * 1e9, 'f', 0) + QStringLiteral(" ns");
    }

private:
    std::shared_ptr<const dec::Result> m_r;
    double m_scale = 1e3;
    QString m_unit = QStringLiteral("ms");
};

// Text search over Type, Data and Flags, and an errors-only switch.
class DecodeFilter : public QSortFilterProxyModel {
public:
    using QSortFilterProxyModel::QSortFilterProxyModel;
    void setText(const QString &t)
    {
        refilter([&] { m_text = t.trimmed(); });
    }
    void setErrorsOnly(bool on)
    {
        refilter([&] { m_errors = on; });
    }
    bool active() const { return m_errors || !m_text.isEmpty(); }

protected:
    bool filterAcceptsRow(int row, const QModelIndex &) const override
    {
        const auto *m = static_cast<const DecodeModel *>(sourceModel());
        const dec::Result *r = m ? m->result() : nullptr;
        if (!r || row >= int(r->events.size()))
            return false;
        const dec::Event &e = r->events[size_t(row)];
        if (m_errors && !(e.flags & (dec::ErrorFlags | dec::Partial)))
            return false;
        if (m_text.isEmpty())
            return true;
        const dec::Text t = r->textOf(e);
        const QString hay = QString::fromStdString(t.type + " " + t.data + " " + dec::flagText(e.flags));
        return hay.contains(m_text, Qt::CaseInsensitive);
    }

private:
    template <class F> void refilter(F change)
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
        change();
        endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
        change();
        invalidateFilter();
#endif
    }
    QString m_text;
    bool m_errors = false;
};

// ---- panel ----

namespace {
const char *const kProtoNames[] = {"UART", "RS-232", "RS-485", "I2C", "SPI", "CAN", "LIN", "DMX512", "Modbus RTU", "1-Wire", "MDIO", "WS2812", "IR"};

struct LineDefault {
    const char *name;
    int source;   // 0 CH1, 1 CH2, 2 CH1 - CH2
    bool autoThr; // else thr
    double thr;
    bool invert;
};
struct ProtoDefault {
    int lines;
    LineDefault line[2];
};
// RS-232: mark (idle, logic 1) is the negative voltage: inverted at 0 V.
// RS-485: Data+ on CH1, Data- on CH2, a receiver's 0 V decision.
// CAN: a transceiver's RXD (recessive high); for CANH on CH1 and CANL on
// CH2 pick CH1 - CH2, a threshold of about 0.9 V, and Invert.
// LIN: the bus wire (auto threshold: about VBAT/2) or a transceiver's RXD.
// DMX512 and Modbus RTU: an RS-485 pair, as RS-485 (or CH1 on a receiver's RO).
const ProtoDefault kDefaults[] = {
    {1, {{"RX", 0, true, 1.65, false}, {}}},
    {1, {{"RX", 0, false, 0.0, true}, {}}},
    {1, {{"A-B", 2, false, 0.0, false}, {}}},
    {2, {{"SCL", 0, true, 1.65, false}, {"SDA", 1, true, 1.65, false}}},
    {2, {{"CLK", 0, true, 1.65, false}, {"DATA", 1, true, 1.65, false}}},
    {1, {{"RXD", 0, true, 1.65, false}, {}}},
    {1, {{"LIN", 0, true, 6.0, false}, {}}},
    {1, {{"A-B", 2, false, 0.0, false}, {}}},
    {1, {{"A-B", 2, false, 0.0, false}, {}}},
    {1, {{"DQ", 0, true, 1.65, false}, {}}},
    {2, {{"MDC", 0, true, 1.65, false}, {"MDIO", 1, true, 1.65, false}}},
    {1, {{"DIN", 0, true, 2.5, false}, {}}},
    {1, {{"OUT", 0, true, 1.65, false}, {}}},
};

// Low and high levels of a record: the 2nd and 98th percentiles of up to 64K
// evenly spread points (spikes and ringing do not move them).
void levels(const std::vector<float> &v, float &lo, float &hi)
{
    std::vector<float> s;
    const size_t step = std::max<size_t>(1, v.size() / 65536);
    s.reserve(v.size() / step + 1);
    for (size_t i = 0; i < v.size(); i += step)
        s.push_back(v[i]);
    if (s.empty()) {
        lo = hi = 0.0f;
        return;
    }
    const size_t a = s.size() * 2 / 100, b = s.size() * 98 / 100;
    std::nth_element(s.begin(), s.begin() + a, s.end());
    lo = s[a];
    std::nth_element(s.begin(), s.begin() + std::min(b, s.size() - 1), s.end());
    hi = s[std::min(b, s.size() - 1)];
}

QString pointsText(int n)
{
    return n >= 1024 && n % 1024 == 0 ? QStringLiteral("%1K").arg(n / 1024) : QString::number(n);
}
} // namespace

DecoderPanel::DecoderPanel(QWidget *parent) : QWidget(parent)
{
    static_assert(ProtoCount == sizeof kDefaults / sizeof kDefaults[0], "kDefaults follows Proto");
    static_assert(ProtoCount == sizeof kProtoNames / sizeof kProtoNames[0], "kProtoNames follows Proto");
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    auto *top = new QFormLayout;
    top->setLabelAlignment(Qt::AlignRight);
    m_proto = new QComboBox;
    for (const char *n : kProtoNames)
        m_proto->addItem(QString::fromLatin1(n));
    top->addRow(tr("Protocol"), m_proto);

    for (auto &row : m_lines) {
        auto *w = new QWidget;
        auto *h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        row.source = new QComboBox;
        row.source->addItems({QStringLiteral("CH1"), QStringLiteral("CH2"), QStringLiteral("CH1 - CH2")});
        row.autoThr = new QCheckBox(tr("Auto"));
        row.autoThr->setToolTip(tr("Threshold half way between the record's low and high levels"));
        row.thr = new QDoubleSpinBox;
        row.thr->setRange(-400.0, 400.0);
        row.thr->setDecimals(3);
        row.thr->setSingleStep(0.1);
        row.thr->setSuffix(QStringLiteral(" V"));
        row.invert = new QCheckBox(tr("Invert"));
        row.invert->setToolTip(tr("Idle-low line: swap the logic levels"));
        h->addWidget(row.source);
        h->addWidget(row.autoThr);
        h->addWidget(row.thr, 1);
        h->addWidget(row.invert);
        row.name = new QLabel;
        top->addRow(row.name, w);
        connect(row.autoThr, &QCheckBox::toggled, row.thr, [t = row.thr](bool on) { t->setEnabled(!on); });
    }
    root->addLayout(top);

    m_pages = new QStackedWidget;
    buildPages();
    root->addWidget(m_pages);

    auto *capture = new QHBoxLayout;
    m_depth = new QComboBox;
    m_depth->setToolTip(tr("Record points per channel (ACQ:MDEP). Deeper records hold more events; "
                           "two channels share 512K points"));
    for (int n : {32768, 65536, 131072, 262144, 524288})
        m_depth->addItem(pointsText(n), n);
    capture->addWidget(new QLabel(tr("Record")));
    capture->addWidget(m_depth);
    m_auto = new QCheckBox(tr("Decode each capture"));
    m_auto->setChecked(true);
    m_auto->setToolTip(tr("Decode every full record the meter holds after Stop or Single"));
    capture->addWidget(m_auto, 1);
    m_decode = new QPushButton(tr("Decode"));
    capture->addWidget(m_decode);
    root->addLayout(capture);

    m_status = new QLabel(tr("Stop or Single the scope to decode its whole record."));
    m_status->setWordWrap(true);
    root->addWidget(m_status);
    m_notes = new QLabel;
    m_notes->setWordWrap(true);
    m_notes->setStyleSheet(QStringLiteral("color: %1;").arg(theme::warnColor().name()));
    m_notes->hide();
    root->addWidget(m_notes);

    auto *find = new QHBoxLayout;
    m_search = new QLineEdit;
    m_search->setPlaceholderText(tr("Search type, data, flags"));
    m_search->setClearButtonEnabled(true);
    m_errorsOnly = new QCheckBox(tr("Errors only"));
    m_export = new QPushButton(tr("Export CSV..."));
    m_export->setEnabled(false);
    find->addWidget(m_search, 1);
    find->addWidget(m_errorsOnly);
    find->addWidget(m_export);
    root->addLayout(find);

    m_model = new DecodeModel(this);
    m_filter = new DecodeFilter(this);
    m_filter->setSourceModel(m_model);
    m_table = new QTableView;
    m_table->setModel(m_filter);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setWordWrap(false);
    m_table->verticalHeader()->hide();
    m_table->verticalHeader()->setDefaultSectionSize(20);
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->horizontalHeader()->setSectionResizeMode(DecodeModel::CData, QHeaderView::Stretch);
    m_table->setFont(QFont(theme::monoFamily(), 10));
    root->addWidget(m_table, 1);

    connect(m_proto, qOverload<int>(&QComboBox::currentIndexChanged), this, &DecoderPanel::protocolChanged);
    connect(m_decode, &QPushButton::clicked, this, &DecoderPanel::decodeNow);
    connect(m_export, &QPushButton::clicked, this, &DecoderPanel::exportCsv);
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString &t) { m_filter->setText(t); });
    connect(m_errorsOnly, &QCheckBox::toggled, this, [this](bool on) { m_filter->setErrorsOnly(on); });
    connect(m_table->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            &DecoderPanel::selectionChanged);
    connect(m_depth, qOverload<int>(&QComboBox::activated), this, [this](int i) {
        emit wantSet(QStringLiteral("ACQ:MDEP %1").arg(m_depth->itemData(i).toInt()));
    });
    protocolChanged();
    updateDepth();
}

DecoderPanel::~DecoderPanel() = default;

void DecoderPanel::buildPages()
{
    // UART, RS-232 and RS-485 share one page: the same character format.
    auto *uart = new QWidget;
    auto *f = new QFormLayout(uart);
    f->setContentsMargins(0, 0, 0, 0);
    f->setLabelAlignment(Qt::AlignRight);
    m_baud = new QComboBox;
    m_baud->setEditable(true);
    for (int b : {1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 250000, 460800, 921600, 1000000})
        m_baud->addItem(QString::number(b));
    m_baud->setCurrentText(QStringLiteral("115200"));
    f->addRow(tr("Baud"), m_baud);
    m_dataBits = new QSpinBox;
    m_dataBits->setRange(5, 9);
    m_dataBits->setValue(8);
    f->addRow(tr("Data bits"), m_dataBits);
    m_parity = new QComboBox;
    m_parity->addItems({tr("None"), tr("Even"), tr("Odd"), tr("Mark"), tr("Space")});
    f->addRow(tr("Parity"), m_parity);
    m_stop = new QComboBox;
    m_stop->addItems({QStringLiteral("1"), QStringLiteral("1.5"), QStringLiteral("2")});
    f->addRow(tr("Stop bits"), m_stop);
    m_order = new QComboBox;
    m_order->addItems({tr("LSB first"), tr("MSB first")});
    f->addRow(tr("Bit order"), m_order);
    m_pages->addWidget(uart);
    m_pageOf[PUart] = m_pageOf[PRs232] = m_pageOf[PRs485] = uart;

    auto *i2c = new QLabel(tr("START, address with R/W, data with ACK/NACK, STOP. "
                              "Clocks before the first START are skipped."));
    i2c->setWordWrap(true);
    m_pages->addWidget(i2c);
    m_pageOf[PI2c] = i2c;

    auto *spi = new QWidget;
    auto *g = new QFormLayout(spi);
    g->setContentsMargins(0, 0, 0, 0);
    g->setLabelAlignment(Qt::AlignRight);
    m_spiMode = new QComboBox;
    m_spiMode->addItems({tr("0 (CPOL 0, CPHA 0)"), tr("1 (CPOL 0, CPHA 1)"), tr("2 (CPOL 1, CPHA 0)"),
                         tr("3 (CPOL 1, CPHA 1)")});
    g->addRow(tr("Mode"), m_spiMode);
    m_spiBits = new QSpinBox;
    m_spiBits->setRange(4, 32);
    m_spiBits->setValue(8);
    g->addRow(tr("Bits a word"), m_spiBits);
    m_spiOrder = new QComboBox;
    m_spiOrder->addItems({tr("MSB first"), tr("LSB first")});
    g->addRow(tr("Bit order"), m_spiOrder);
    m_spiGap = new QDoubleSpinBox;
    m_spiGap->setRange(0.001, 100000.0);
    m_spiGap->setDecimals(3);
    m_spiGap->setValue(10.0);
    m_spiGap->setSuffix(QStringLiteral(" us"));
    m_spiGap->setToolTip(tr("No chip select channel: a clock pause this long starts a new word"));
    g->addRow(tr("Word gap"), m_spiGap);
    m_pages->addWidget(spi);
    m_pageOf[PSpi] = spi;

    auto *can = new QWidget;
    auto *cl = new QFormLayout(can);
    cl->setContentsMargins(0, 0, 0, 0);
    cl->setLabelAlignment(Qt::AlignRight);
    auto rateBox = [](std::initializer_list<int> rates, int def) {
        auto *b = new QComboBox;
        b->setEditable(true);
        for (int r : rates)
            b->addItem(QString::number(r));
        b->setCurrentText(QString::number(def));
        return b;
    };
    auto spBox = [](double def) {
        auto *s = new QDoubleSpinBox;
        s->setRange(50.0, 95.0);
        s->setDecimals(1);
        s->setValue(def);
        s->setSuffix(QStringLiteral(" %"));
        s->setToolTip(tr("Enter the bus's real sample point: far off, CAN FD data phases misread"));
        return s;
    };
    m_canRate = rateBox({10000, 20000, 50000, 83333, 100000, 125000, 250000, 500000, 800000, 1000000},
                        500000);
    cl->addRow(tr("Bit rate"), m_canRate);
    m_canSp = spBox(87.5);
    cl->addRow(tr("Sample point"), m_canSp);
    m_canDataRate = rateBox({1000000, 2000000, 4000000, 5000000, 8000000}, 2000000);
    m_canDataRate->setToolTip(tr("CAN FD data phase, used after a BRS bit"));
    cl->addRow(tr("FD data rate"), m_canDataRate);
    m_canDataSp = spBox(75.0);
    cl->addRow(tr("FD sample point"), m_canDataSp);
    m_pages->addWidget(can);
    m_pageOf[PCan] = can;

    auto *lin = new QWidget;
    auto *l = new QFormLayout(lin);
    l->setContentsMargins(0, 0, 0, 0);
    l->setLabelAlignment(Qt::AlignRight);
    m_linBaud = new QComboBox;
    m_linBaud->setEditable(true);
    for (int b : {2400, 9600, 10417, 19200, 20000})
        m_linBaud->addItem(QString::number(b));
    m_linBaud->setCurrentText(QStringLiteral("19200"));
    m_linBaud->setToolTip(tr("Each frame is read at the rate measured from its own sync byte"));
    l->addRow(tr("Baud"), m_linBaud);
    m_linChecksum = new QComboBox;
    m_linChecksum->addItems({tr("Auto"), tr("Classic (LIN 1.x)"), tr("Enhanced (LIN 2.x)")});
    l->addRow(tr("Checksum"), m_linChecksum);
    m_pages->addWidget(lin);
    m_pageOf[PLin] = lin;

    auto *dmx = new QWidget;
    auto *dl = new QFormLayout(dmx);
    dl->setContentsMargins(0, 0, 0, 0);
    m_dmxTiming = new QCheckBox(tr("Flag a break under 88 us or a mark after break under 8 us"));
    m_dmxTiming->setChecked(true);
    dl->addRow(m_dmxTiming);
    m_pages->addWidget(dmx);
    m_pageOf[PDmx] = dmx;

    auto *mb = new QWidget;
    auto *ml = new QFormLayout(mb);
    ml->setContentsMargins(0, 0, 0, 0);
    ml->setLabelAlignment(Qt::AlignRight);
    m_mbBaud = new QComboBox;
    m_mbBaud->setEditable(true);
    for (int b : {1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200})
        m_mbBaud->addItem(QString::number(b));
    m_mbBaud->setCurrentText(QStringLiteral("19200"));
    ml->addRow(tr("Baud"), m_mbBaud);
    m_mbParity = new QComboBox;
    m_mbParity->addItems({tr("None"), tr("Even"), tr("Odd"), tr("Mark"), tr("Space")});
    m_mbParity->setCurrentIndex(1); // the specification's default
    ml->addRow(tr("Parity"), m_mbParity);
    m_mbStop = new QComboBox;
    m_mbStop->addItems({QStringLiteral("1"), QStringLiteral("1.5"), QStringLiteral("2")});
    m_mbStop->setToolTip(tr("No parity: the specification asks for 2 stop bits"));
    ml->addRow(tr("Stop bits"), m_mbStop);
    m_pages->addWidget(mb);
    m_pageOf[PModbus] = mb;

    auto *ow = new QLabel(tr("Reset, presence, ROM command and data bytes per transaction, "
                             "ROM CRC checked. Needs 133 kS/s or more."));
    ow->setWordWrap(true);
    m_pages->addWidget(ow);
    m_pageOf[POneWire] = ow;

    auto *md = new QWidget;
    auto *mdl = new QFormLayout(md);
    mdl->setContentsMargins(0, 0, 0, 0);
    mdl->setLabelAlignment(Qt::AlignRight);
    m_mdioWindow = new QSpinBox;
    m_mdioWindow->setRange(0, 1000);
    m_mdioWindow->setSuffix(tr(" samples"));
    m_mdioWindow->setToolTip(tr("MDIO edges this close to an MDC rising edge mark the bit Ambiguous"));
    mdl->addRow(tr("Latch window"), m_mdioWindow);
    m_pages->addWidget(md);
    m_pageOf[PMdio] = md;

    auto *ws = new QLabel(tr("One event per LED (G R B as sent), numbered from each reset "
                             "(50 us low). Needs 12.5 MS/s or more."));
    ws->setWordWrap(true);
    m_pages->addWidget(ws);
    m_pageOf[PWs2812] = ws;

    auto *ir = new QLabel(tr("NEC (with repeats) and RC-5, told apart by their timing. "
                             "Probe a receiver module's output (idle high); invert an idle-low "
                             "line."));
    ir->setWordWrap(true);
    m_pages->addWidget(ir);
    m_pageOf[PIr] = ir;
}

void DecoderPanel::protocolChanged()
{
    const int p = m_proto->currentIndex();
    if (p < 0 || p >= ProtoCount)
        return;
    // A stack is as tall as its tallest page: let only the shown page
    // count, so a short page leaves no gap above the controls below it.
    for (int i = 0; i < m_pages->count(); ++i)
        m_pages->widget(i)->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Ignored);
    m_pageOf[p]->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    m_pages->setCurrentWidget(m_pageOf[p]);
    m_pages->adjustSize();
    const ProtoDefault &d = kDefaults[p];
    for (int i = 0; i < kMaxLines; ++i) {
        LineRow &row = m_lines[i];
        const bool on = i < d.lines;
        row.name->setVisible(on);
        row.source->parentWidget()->setVisible(on);
        if (!on)
            continue;
        row.name->setText(QString::fromLatin1(d.line[i].name));
        row.source->setCurrentIndex(d.line[i].source);
        row.autoThr->setChecked(d.line[i].autoThr);
        row.thr->setValue(d.line[i].thr);
        row.thr->setEnabled(!d.line[i].autoThr);
        row.invert->setChecked(d.line[i].invert);
    }
    if (p == PRs485 || p == PRs232) {
        // The usual formats on those buses; still editable.
        m_parity->setCurrentIndex(0);
    }
    // The last result belongs to the old protocol: decode the held record
    // again, or clear it.
    if (m_haveRec) {
        decodeNow();
    } else {
        m_result.reset();
        m_model->setResult(nullptr);
        m_export->setEnabled(false);
        m_notes->hide();
        emit decoded(nullptr, 0);
    }
}

void DecoderPanel::setRecord(const WaveFrame &rec)
{
    if (rec.running || !rec.full)
        return; // the overview while running: an envelope, not samples
    m_rec = rec;
    m_haveRec = true;
    QString why;
    if (!usableRecord(&why)) {
        updateStatus(why);
        return;
    }
    if (m_auto->isChecked())
        decodeNow();
    else
        updateStatus(tr("New record held: press Decode."));
}

void DecoderPanel::setState(const DeviceState &s)
{
    m_state = s;
    updateDepth();
}

void DecoderPanel::reset()
{
    m_haveRec = false;
    m_rec = WaveFrame{};
    m_result.reset();
    m_model->setResult(nullptr);
    m_export->setEnabled(false);
    m_notes->hide();
    updateStatus(tr("Stop or Single the scope to decode its whole record."));
    emit decoded(nullptr, 0);
}

void DecoderPanel::updateDepth()
{
    const int both = (m_state.ch[0].disp ? 1 : 0) + (m_state.ch[1].disp ? 1 : 0);
    const int max = both >= 2 ? 262144 : 524288;
    for (int i = 0; i < m_depth->count(); ++i) {
        // Disable what the meter would refuse with both channels on (-222).
        auto *model = qobject_cast<QStandardItemModel *>(m_depth->model());
        if (model)
            model->item(i)->setEnabled(m_depth->itemData(i).toInt() <= max);
    }
    const int mdep = m_state.tele.mdep;
    const int at = m_depth->findData(mdep);
    if (at >= 0)
        m_depth->setCurrentIndex(at);
}

bool DecoderPanel::usableRecord(QString *why) const
{
    if (!m_haveRec) {
        *why = tr("Stop or Single the scope to decode its whole record.");
        return false;
    }
    for (int c = 0; c < 2; ++c) {
        const ChannelFrame &cf = m_rec.ch[c];
        if (cf.valid && (cf.stride != 1 || cf.isPeak())) {
            *why = tr("The held record is decimated: decoding needs one point per sample.");
            return false;
        }
    }
    if (!m_rec.ch[0].valid && !m_rec.ch[1].valid) {
        *why = tr("The held record has no channel data.");
        return false;
    }
    return true;
}

bool DecoderPanel::sourceVolts(int source, std::vector<float> &out, QString *why) const
{
    auto has = [&](int c) { return m_rec.ch[c].valid && !m_rec.ch[c].v.isEmpty(); };
    if (source == SCh1 || source == SCh2) {
        const int c = source == SCh1 ? 0 : 1;
        if (!has(c)) {
            *why = tr("CH%1 is not in the held record: switch it on and capture again.").arg(c + 1);
            return false;
        }
        out.assign(m_rec.ch[c].v.cbegin(), m_rec.ch[c].v.cend());
        return true;
    }
    if (!has(0) || !has(1)) {
        *why = tr("CH1 - CH2 needs both channels in the held record.");
        return false;
    }
    const auto &a = m_rec.ch[0].v, &b = m_rec.ch[1].v;
    const size_t n = size_t(std::min(a.size(), b.size()));
    out = dec::difference(a.constData(), b.constData(), n);
    return true;
}

void DecoderPanel::decodeNow()
{
    QString why;
    if (!usableRecord(&why)) {
        updateStatus(why);
        return;
    }
    const int p = m_proto->currentIndex();
    const ProtoDefault &d = kDefaults[p];
    dec::Line lines[kMaxLines];
    QStringList thrText;
    int64_t samples = 0;
    for (int i = 0; i < d.lines; ++i) {
        const LineRow &row = m_lines[i];
        std::vector<float> v;
        if (!sourceVolts(row.source->currentIndex(), v, &why)) {
            updateStatus(why);
            return;
        }
        float lo = 0.0f, hi = 0.0f;
        levels(v, lo, hi);
        const float swing = hi - lo;
        float thr = float(row.thr->value());
        if (row.autoThr->isChecked()) {
            thr = (lo + hi) / 2.0f;
            row.thr->setValue(thr);
        }
        // Hysteresis: a tenth of the swing, at least 20 mV.
        const float hyst = std::max(0.02f, 0.1f * std::fabs(swing));
        lines[i] = dec::digitize(v.data(), v.size(), thr, hyst, row.invert->isChecked());
        samples = i == 0 ? lines[i].samples : std::min(samples, lines[i].samples);
        thrText << QStringLiteral("%1 %2 V").arg(row.name->text()).arg(double(thr), 0, 'f', 3);
        if (std::fabs(swing) < 0.1f)
            thrText << tr("(%1: under 0.1 V of swing)").arg(row.name->text());
    }
    const int ch0 = m_rec.ch[0].valid ? 0 : 1;
    const double dt = m_rec.ch[ch0].xinc;
    auto r = std::make_shared<dec::Result>();
    switch (p) {
    case PUart:
    case PRs232:
    case PRs485: {
        dec::UartOptions o;
        o.baud = m_baud->currentText().toDouble();
        o.dataBits = m_dataBits->value();
        o.parity = dec::Parity(m_parity->currentIndex());
        o.stopBits = m_stop->currentIndex() == 0 ? 1.0 : m_stop->currentIndex() == 1 ? 1.5 : 2.0;
        o.msbFirst = m_order->currentIndex() == 1;
        dec::decodeUart(lines[0], dt, o, *r);
        r->protocol = kProtoNames[p];
        break;
    }
    case PI2c:
        dec::decodeI2c(lines[0], lines[1], dt, *r);
        break;
    case PSpi: {
        dec::SpiOptions o;
        o.mode = m_spiMode->currentIndex();
        o.bits = m_spiBits->value();
        o.msbFirst = m_spiOrder->currentIndex() == 0;
        o.gap = m_spiGap->value() * 1e-6;
        dec::decodeSpi(lines[0], lines[1], dt, o, *r);
        break;
    }
    case PCan: {
        dec::CanOptions o;
        o.bitrate = m_canRate->currentText().toDouble();
        o.samplePoint = int(std::lround(m_canSp->value() * 10.0));
        o.dataBitrate = m_canDataRate->currentText().toDouble();
        o.dataSamplePoint = int(std::lround(m_canDataSp->value() * 10.0));
        dec::decodeCan(lines[0], dt, o, *r);
        break;
    }
    case PLin: {
        dec::LinOptions o;
        o.baud = m_linBaud->currentText().toDouble();
        o.checksum = m_linChecksum->currentIndex() == 1   ? dec::LinChecksum::Classic
                     : m_linChecksum->currentIndex() == 2 ? dec::LinChecksum::Enhanced
                                                          : dec::LinChecksum::Auto;
        dec::decodeLin(lines[0], dt, o, *r);
        break;
    }
    case PDmx: {
        dec::DmxOptions o;
        o.checkTiming = m_dmxTiming->isChecked();
        dec::decodeDmx(lines[0], dt, o, *r);
        break;
    }
    case PModbus: {
        dec::ModbusOptions o;
        o.baud = m_mbBaud->currentText().toDouble();
        o.parity = dec::Parity(m_mbParity->currentIndex());
        o.stopBits = m_mbStop->currentIndex() == 0 ? 1.0 : m_mbStop->currentIndex() == 1 ? 1.5 : 2.0;
        dec::decodeModbus(lines[0], dt, o, *r);
        break;
    }
    case POneWire:
        dec::decodeOneWire(lines[0], dt, *r);
        break;
    case PMdio: {
        dec::MdioOptions o;
        o.window = m_mdioWindow->value();
        dec::decodeMdio(lines[0], lines[1], dt, o, *r);
        break;
    }
    case PWs2812:
        dec::decodeWs2812(lines[0], dt, *r);
        break;
    case PIr:
        dec::decodeIr(lines[0], dt, *r);
        break;
    default:
        return;
    }
    r->t0 = m_rec.ch[ch0].xorig;
    m_result = r;
    m_model->setResult(r);
    m_export->setEnabled(!r->events.empty());
    int errors = 0;
    for (const auto &e : r->events)
        errors += (e.flags & dec::ErrorFlags) != 0;
    const double rate = dt > 0.0 ? 1.0 / dt : 0.0;
    updateStatus(tr("%1: %2 events, %3 with errors | %4 points at %5 | %6")
                     .arg(QString::fromStdString(r->protocol))
                     .arg(r->events.size())
                     .arg(errors)
                     .arg(pointsText(int(samples)))
                     .arg(rate >= 1e6 ? QStringLiteral("%1 MS/s").arg(rate / 1e6, 0, 'g', 4)
                                      : QStringLiteral("%1 kS/s").arg(rate / 1e3, 0, 'g', 4))
                     .arg(thrText.join(QStringLiteral(", "))));
    QStringList notes;
    for (const auto &n : r->notes) {
        QString t = QString::fromStdString(n);
        if (!t.isEmpty())
            t[0] = t[0].toUpper(); // decoders write notes as sentence fragments
        notes << t;
    }
    m_notes->setText(notes.join(QStringLiteral("\n")));
    m_notes->setVisible(!notes.isEmpty());
    const int src = m_lines[0].source->currentIndex();
    emit decoded(r, src == SCh2 ? 1 : 0);
}

void DecoderPanel::updateStatus(const QString &text) { m_status->setText(text); }

void DecoderPanel::selectionChanged()
{
    const QModelIndex at = m_filter->mapToSource(m_table->currentIndex());
    const dec::Result *r = m_model->result();
    if (!r || !at.isValid() || at.row() >= int(r->events.size()))
        return;
    const dec::Event &e = r->events[size_t(at.row())];
    emit showSpan(r->timeOf(e.start), r->timeOf(e.end));
}

void DecoderPanel::exportCsv()
{
    const dec::Result *r = m_model->result();
    if (!r)
        return;
    const QString path = QFileDialog::getSaveFileName(this, tr("Export decoded events"),
                                                      QStringLiteral("decode.csv"), tr("CSV (*.csv)"));
    if (path.isEmpty())
        return;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        updateStatus(tr("Cannot write %1").arg(path));
        return;
    }
    QTextStream out(&f);
    out << "# " << QString::fromStdString(r->protocol) << ", " << r->events.size() << " events, "
        << QString::number(1.0 / r->dt, 'g', 6) << " samples/s\n";
    out << "index,start_s,end_s,type,data,flags,value,aux,check,check_calc,payload\n";
    auto quote = [](QString s) { return QStringLiteral("\"%1\"").arg(s.replace(QLatin1Char('"'), QStringLiteral("\"\""))); };
    for (size_t i = 0; i < r->events.size(); ++i) {
        const dec::Event &e = r->events[i];
        const dec::Text t = r->textOf(e);
        out << (i + 1) << ',' << QString::number(r->timeOf(e.start), 'g', 12) << ','
            << QString::number(r->timeOf(e.end), 'g', 12) << ',' << quote(QString::fromStdString(t.type)) << ','
            << quote(QString::fromStdString(t.data)) << ',' << quote(QString::fromStdString(dec::flagText(e.flags)))
            << ',' << e.value << ',' << e.aux << ',' << e.check << ',' << e.checkCalc << ','
            << QString::fromStdString(dec::hexBytes(r->payload(e), e.count, e.count)) << '\n';
    }
    updateStatus(tr("Exported %1 events to %2").arg(r->events.size()).arg(path));
}
