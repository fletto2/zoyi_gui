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
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStackedWidget>
#include <QTableView>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <vector>

#include "core/decoders.h"
#include "theme.h"

// ---- table model ----

// The events of one result, all of them or those the search and the
// errors-only switch keep. The filter lives here, as a list of event indices
// rebuilt in one pass and shown with one model reset: a proxy model moves its
// rows in runs, which took seconds on 150K events for every key typed.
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
        rebuild();
        endResetModel();
    }
    void setFilter(const QString &text, bool errorsOnly)
    {
        beginResetModel();
        m_text = text.trimmed();
        m_errors = errorsOnly;
        rebuild();
        endResetModel();
    }
    const dec::Result *result() const { return m_r.get(); }
    bool filtered() const { return m_errors || !m_text.isEmpty(); }
    // The event shown in a row (-1: none), and the row of an event (-1: filtered out).
    int eventAt(int row) const
    {
        if (!m_r || row < 0 || row >= rowCount())
            return -1;
        return filtered() ? m_rows[size_t(row)] : row;
    }
    int rowOf(int event) const
    {
        if (!m_r || event < 0 || event >= int(m_r->events.size()))
            return -1;
        if (!filtered())
            return event;
        const auto it = std::lower_bound(m_rows.begin(), m_rows.end(), event);
        return it != m_rows.end() && *it == event ? int(it - m_rows.begin()) : -1;
    }

    int rowCount(const QModelIndex &parent = {}) const override
    {
        if (parent.isValid() || !m_r)
            return 0;
        return filtered() ? int(m_rows.size()) : int(m_r->events.size());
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
        const int at = index.isValid() ? eventAt(index.row()) : -1;
        if (at < 0)
            return {};
        const dec::Event &e = m_r->events[size_t(at)];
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
        case CIndex: return at + 1; // the event's own number, whatever the filter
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
    // Text search over Type, Data and Flags; errors only: the events the
    // status line counts as errors (dec::ErrorFlags, shown in the error colour).
    void rebuild()
    {
        m_rows.clear();
        if (!m_r || !filtered())
            return;
        const auto &ev = m_r->events;
        for (size_t i = 0; i < ev.size(); ++i) {
            const dec::Event &e = ev[i];
            if (m_errors && !(e.flags & dec::ErrorFlags))
                continue;
            if (!m_text.isEmpty()) {
                const dec::Text t = m_r->textOf(e);
                const QString hay =
                    QString::fromStdString(t.type + " " + t.data + " " + dec::flagText(e.flags));
                if (!hay.contains(m_text, Qt::CaseInsensitive))
                    continue;
            }
            m_rows.push_back(int(i));
        }
    }

    std::shared_ptr<const dec::Result> m_r;
    std::vector<int> m_rows; // event indices, ascending; used when filtered()
    QString m_text;
    bool m_errors = false;
    double m_scale = 1e3;
    QString m_unit = QStringLiteral("ms");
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

QString pointsText(int n)
{
    return n >= 1024 && n % 1024 == 0 ? QStringLiteral("%1K").arg(n / 1024) : QString::number(n);
}
} // namespace

DecoderPanel::DecoderPanel(QWidget *parent) : QWidget(parent)
{
    static_assert(ProtoCount == sizeof kDefaults / sizeof kDefaults[0], "kDefaults follows Proto");
    static_assert(ProtoCount == sizeof kProtoNames / sizeof kProtoNames[0], "kProtoNames follows Proto");
    // Settings in a column on the left, the table beside it: stacked, the
    // settings alone filled a bottom dock and the table had no room.
    auto *outer = new QHBoxLayout(this);
    outer->setContentsMargins(6, 6, 6, 6);
    outer->setSpacing(8);
    auto *side = new QWidget;
    auto *root = new QVBoxLayout(side);
    root->setContentsMargins(0, 0, 4, 0);
    root->setSpacing(6);
    auto *right = new QVBoxLayout;
    right->setSpacing(6);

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
        // Display names: which input each one is follows the channel swap (sourceVolts()).
        const QString n1 = theme::channelName(theme::physicalChannel(0));
        const QString n2 = theme::channelName(theme::physicalChannel(1));
        row.source->addItems({n1, n2, QStringLiteral("%1 - %2").arg(n1, n2)});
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
    m_depth->setToolTip(tr("Record points per channel (ACQ:MDEP). Deeper records hold more events. "
                           "One channel: 64K to 512K; two channels: 32K to 256K each"));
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
    right->addWidget(m_status);
    m_notes = new QLabel;
    m_notes->setWordWrap(true);
    m_notes->setStyleSheet(QStringLiteral("color: %1;").arg(theme::warnColor().name()));
    m_notes->hide();
    right->addWidget(m_notes);
    root->addStretch(1);

    auto *find = new QHBoxLayout;
    m_search = new QLineEdit;
    m_search->setPlaceholderText(tr("Search type, data, flags"));
    m_search->setClearButtonEnabled(true);
    m_errorsOnly = new QCheckBox(tr("Errors only"));
    m_errorsOnly->setToolTip(tr("Only the events the status line counts as errors"));
    m_export = new QPushButton(tr("Export CSV..."));
    m_export->setEnabled(false);
    find->addWidget(m_search, 1);
    find->addWidget(m_errorsOnly);
    find->addWidget(m_export);
    right->addLayout(find);

    m_model = new DecodeModel(this);
    m_table = new QTableView;
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setWordWrap(false);
    m_table->verticalHeader()->hide();
    m_table->verticalHeader()->setDefaultSectionSize(20);
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->horizontalHeader()->setSectionResizeMode(DecodeModel::CData, QHeaderView::Stretch);
    m_table->setFont(QFont(theme::monoFamily(), 10));
    right->addWidget(m_table, 1);
    auto *scroll = new QScrollArea;
    scroll->setWidget(side);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFixedWidth(420);
    outer->addWidget(scroll);
    outer->addLayout(right, 1);

    connect(m_proto, qOverload<int>(&QComboBox::currentIndexChanged), this, &DecoderPanel::protocolChanged);
    connect(m_decode, &QPushButton::clicked, this, &DecoderPanel::decodeNow);
    connect(m_export, &QPushButton::clicked, this, &DecoderPanel::exportCsv);
    // The search filters once the typing pauses; an edited option decodes
    // the held record again the same way.
    m_searchTimer = new QTimer(this);
    m_searchTimer->setSingleShot(true);
    m_searchTimer->setInterval(150);
    connect(m_searchTimer, &QTimer::timeout, this, &DecoderPanel::applyFilter);
    connect(m_search, &QLineEdit::textChanged, m_searchTimer, qOverload<>(&QTimer::start));
    connect(m_errorsOnly, &QCheckBox::toggled, this, &DecoderPanel::applyFilter);
    m_depthTimer = new QTimer(this);
    m_depthTimer->setSingleShot(true);
    m_depthTimer->setInterval(3000);
    connect(m_depthTimer, &QTimer::timeout, this, [this] {
        m_depthWant = 0;
        updateDepth();
    });
    m_optionTimer = new QTimer(this);
    m_optionTimer->setSingleShot(true);
    m_optionTimer->setInterval(250);
    connect(m_optionTimer, &QTimer::timeout, this, &DecoderPanel::optionsChanged);
    for (auto &row : m_lines) {
        watch(row.source);
        watch(row.autoThr);
        watch(row.thr);
        watch(row.invert);
    }
    for (QComboBox *b : {m_baud, m_parity, m_stop, m_order, m_spiMode, m_spiOrder, m_canRate, m_canDataRate,
                         m_linBaud, m_linChecksum, m_mbBaud, m_mbParity, m_mbStop, m_wsTiming})
        watch(b);
    for (QSpinBox *b : {m_dataBits, m_spiBits, m_mdioWindow})
        watch(b);
    for (QDoubleSpinBox *b : {m_spiGap, m_canSp, m_canDataSp, m_mbTol})
        watch(b);
    watch(m_dmxTiming);
    connect(m_auto, &QCheckBox::toggled, this, [this](bool on) {
        if (on && m_haveRec && !m_result && isVisible())
            decodeNow(); // a record was waiting for the Decode button
    });
    // A row zooms the waveform to its event when it becomes the current row
    // (keys too) and on every click, also on the row that already is: the
    // way back to an event after panning away from it.
    connect(m_table->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &row) { showRow(row); });
    connect(m_table, &QTableView::clicked, this, &DecoderPanel::showRow);
    connect(m_depth, qOverload<int>(&QComboBox::activated), this, [this](int i) {
        // Shown until the meter's ACQ:MDEP? agrees or the wait runs out: then the box shows the meter's depth.
        m_depthWant = m_depth->itemData(i).toInt();
        m_depthTimer->start();
        emit wantSet(QStringLiteral("ACQ:MDEP %1").arg(m_depthWant));
    });
    protocolChanged();
    updateDepth();
}

DecoderPanel::~DecoderPanel() = default;

template <class W> void DecoderPanel::watch(W *w)
{
    auto edited = [this] { m_optionTimer->start(); };
    if constexpr (std::is_same_v<W, QComboBox>)
        connect(w, &QComboBox::currentTextChanged, this, edited); // an editable box's typed text too
    else if constexpr (std::is_same_v<W, QCheckBox>)
        connect(w, &QCheckBox::toggled, this, edited);
    else
        connect(w, qOverload<decltype(w->value())>(&W::valueChanged), this, edited);
}

void DecoderPanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (event->spontaneous())
        return; // the window came back from the task bar: nothing changed
    if (m_result)
        emit decoded(m_result, m_resultCh);
    else if (m_haveRec && m_auto->isChecked())
        decodeNow(); // a record came while the panel was away
}

void DecoderPanel::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    if (!event->spontaneous())
        emit decoded(nullptr, 0); // off the waveform; the table keeps its result
}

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
    m_spiGap->setRange(0.0, 100000.0);
    m_spiGap->setDecimals(3);
    m_spiGap->setSpecialValueText(tr("Auto"));
    m_spiGap->setValue(0.0);
    m_spiGap->setSuffix(QStringLiteral(" us"));
    m_spiGap->setToolTip(tr("No chip select channel: a clock pause this long starts a new word. "
                            "Auto (0): 1.5 periods of the clock"));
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
    m_mbTol = new QDoubleSpinBox;
    m_mbTol->setRange(0.0, dec::modbus::ClockToleranceMax * 100.0);
    m_mbTol->setDecimals(1);
    m_mbTol->setSingleStep(0.5);
    m_mbTol->setValue(2.0);
    m_mbTol->setSuffix(QStringLiteral(" %"));
    m_mbTol->setToolTip(tr("Sender clock error allowed when timing the t1.5 and t3.5 silences "
                           "(the specification lets a receiver accept 2 %)"));
    ml->addRow(tr("Clock tolerance"), m_mbTol);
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

    auto *ws = new QWidget;
    auto *wl = new QFormLayout(ws);
    wl->setContentsMargins(0, 0, 0, 0);
    wl->setLabelAlignment(Qt::AlignRight);
    m_wsTiming = new QComboBox;
    m_wsTiming->addItems({tr("WS2812 / WS2812B (reset 50 us)"), tr("WS2812B-V5 (reset 280 us)")});
    wl->addRow(tr("Timing"), m_wsTiming);
    auto *wsInfo = new QLabel(tr("One event per LED (G R B as sent), numbered from each reset. "
                                 "Needs 12.5 MS/s or more."));
    wsInfo->setWordWrap(true);
    wl->addRow(wsInfo);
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
        row.source->setCurrentIndex(m_channels < 2 ? SCh1 : d.line[i].source); // one input: CH1 (a receiver's output)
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
    if (m_haveRec && isVisible())
        decodeNow();
    else
        clearResult();
    m_optionTimer->stop(); // the defaults set above are not edits
}

void DecoderPanel::optionsChanged()
{
    if (!m_haveRec || !isVisible())
        return; // decoded with the new options when a record comes or the panel shows
    if (m_auto->isChecked()) {
        decodeNow();
    } else if (m_result) {
        // Not this record decoded with these options any more.
        clearResult();
        updateStatus(tr("Options changed: press Decode."));
    }
}

void DecoderPanel::setChannels(int n)
{
    if (n == m_channels)
        return;
    m_channels = n;
    const bool two = n > 1;
    const QString why = tr("The ZT702S has one input");
    for (int p = 0; p < ProtoCount; ++p)
        theme::setItemUsable(m_proto, p, two || kDefaults[p].lines < 2, why);
    for (auto &row : m_lines) {
        theme::setItemUsable(row.source, SCh2, two, why);
        theme::setItemUsable(row.source, SDiff, two, why);
    }
    if (!two && kDefaults[m_proto->currentIndex()].lines > 1)
        m_proto->setCurrentIndex(PUart); // protocolChanged() follows
    else
        protocolChanged(); // the sources again, CH1 alone with one input
}

void DecoderPanel::channelsRelabeled()
{
    // CH1 and CH2 now name the other inputs: a result read from the old ones is gone.
    if (m_haveRec && isVisible() && m_auto->isChecked()) {
        decodeNow();
    } else if (m_result) {
        clearResult();
        updateStatus(tr("Channels swapped: press Decode."));
    }
}

void DecoderPanel::clearResult()
{
    const bool had = bool(m_result);
    m_result.reset();
    m_resultCh = 0;
    if (had || m_model->result())
        m_model->setResult(nullptr);
    m_export->setEnabled(false);
    m_notes->hide();
    emit decoded(nullptr, 0);
}

// The same samples at the same times: a decode of one is the decode of the other.
static bool sameCapture(const WaveFrame &a, const WaveFrame &b)
{
    for (int c = 0; c < 2; ++c) {
        const ChannelFrame &x = a.ch[c], &y = b.ch[c];
        if (x.valid != y.valid)
            return false;
        if (x.valid && (x.stride != y.stride || x.xinc != y.xinc || x.xorig != y.xorig || x.v != y.v))
            return false;
    }
    return true;
}

void DecoderPanel::setRecord(const WaveFrame &rec)
{
    if (rec.running) {
        // The overview while running: the scope acquires again, and the
        // stopped record the result came from is gone from the meter and
        // from the waveform.
        if (m_haveRec) {
            m_haveRec = false;
            m_rec = WaveFrame{};
            clearResult();
            updateStatus(tr("Stop or Single the scope to decode its whole record."));
        }
        return;
    }
    if (!rec.full)
        return;
    // The pump fetches the held record again after a setting changes (V/div, offset, trigger
    // level): the same capture, so its result and its place in the table stay.
    const bool same = m_haveRec && sameCapture(m_rec, rec);
    m_rec = rec;
    m_haveRec = true;
    if (same)
        return;
    QString why;
    if (!usableRecord(&why)) {
        clearResult(); // the last result is of another record
        updateStatus(why);
        return;
    }
    if (m_auto->isChecked() && isVisible()) {
        decodeNow();
    } else {
        clearResult();
        updateStatus(tr("New record held: press Decode."));
    }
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
    clearResult();
    updateStatus(tr("Stop or Single the scope to decode its whole record."));
}

void DecoderPanel::updateDepth()
{
    const int both = (m_state.ch[0].disp ? 1 : 0) + (m_state.ch[1].disp ? 1 : 0);
    // The meter's budget is 64K to 512K points shared by the channels that are on: it
    // refuses more (-222) and rounds less up.
    const int min = both >= 2 ? 32768 : 65536, max = both >= 2 ? 262144 : 524288;
    for (int i = 0; i < m_depth->count(); ++i) {
        auto *model = qobject_cast<QStandardItemModel *>(m_depth->model());
        const int n = m_depth->itemData(i).toInt();
        if (model)
            model->item(i)->setEnabled(n >= min && n <= max);
    }
    const int mdep = m_state.tele.mdep;
    if (m_depthWant) {
        if (mdep != m_depthWant)
            return; // the read-back of the depth just picked is still due
        m_depthWant = 0;
        m_depthTimer->stop();
    }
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
    // The inputs the names CH1 and CH2 stand for (they swap with the meter's screen).
    const int c1 = theme::physicalChannel(0), c2 = theme::physicalChannel(1);
    if (source == SCh1 || source == SCh2) {
        const int c = source == SCh1 ? c1 : c2;
        if (!has(c)) {
            *why = tr("%1 is not in the held record: switch it on and capture again.").arg(theme::channelName(c));
            return false;
        }
        out.assign(m_rec.ch[c].v.cbegin(), m_rec.ch[c].v.cend());
        return true;
    }
    if (!has(0) || !has(1)) {
        *why = tr("%1 - %2 needs both channels in the held record.")
                   .arg(theme::channelName(c1), theme::channelName(c2));
        return false;
    }
    const auto &a = m_rec.ch[c1].v, &b = m_rec.ch[c2].v;
    const size_t n = size_t(std::min(a.size(), b.size()));
    out = dec::difference(a.constData(), b.constData(), n);
    return true;
}

bool DecoderPanel::rateOf(const QComboBox *box, const QString &what, double &out, QString *why) const
{
    bool ok = false;
    out = box->currentText().trimmed().toDouble(&ok);
    if (ok && std::isfinite(out) && out > 0.0)
        return true;
    *why = tr("%1 \"%2\" is not a number above 0.").arg(what, box->currentText());
    return false;
}

void DecoderPanel::decodeNow()
{
    m_optionTimer->stop(); // this decode takes the options as they are now
    // Any way out without a result leaves none: the last one is of another
    // record, protocol or set of options.
    QString why;
    auto fail = [&] {
        clearResult();
        updateStatus(why);
    };
    if (!usableRecord(&why)) {
        fail();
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
            fail();
            return;
        }
        float lo = 0.0f, hi = 0.0f;
        dec::levels(v.data(), v.size(), lo, hi);
        const float swing = hi - lo;
        float thr = float(row.thr->value());
        if (row.autoThr->isChecked()) {
            thr = (lo + hi) / 2.0f;
            const QSignalBlocker quiet(row.thr); // shown, not an edit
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
        if (!rateOf(m_baud, tr("Baud"), o.baud, &why)) {
            fail();
            return;
        }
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
        if (!rateOf(m_canRate, tr("Bit rate"), o.bitrate, &why) ||
            !rateOf(m_canDataRate, tr("FD data rate"), o.dataBitrate, &why)) {
            fail();
            return;
        }
        o.samplePoint = int(std::lround(m_canSp->value() * 10.0));
        o.dataSamplePoint = int(std::lround(m_canDataSp->value() * 10.0));
        dec::decodeCan(lines[0], dt, o, *r);
        break;
    }
    case PLin: {
        dec::LinOptions o;
        if (!rateOf(m_linBaud, tr("Baud"), o.baud, &why)) {
            fail();
            return;
        }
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
        if (!rateOf(m_mbBaud, tr("Baud"), o.baud, &why)) {
            fail();
            return;
        }
        o.parity = dec::Parity(m_mbParity->currentIndex());
        o.stopBits = m_mbStop->currentIndex() == 0 ? 1.0 : m_mbStop->currentIndex() == 1 ? 1.5 : 2.0;
        o.clockTolerance = m_mbTol->value() / 100.0;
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
    case PWs2812: {
        dec::Ws2812Options w;
        w.timing = m_wsTiming->currentIndex() == 1 ? dec::ws2812::Timing::Ws2812bV5 : dec::ws2812::Timing::Ws2812b;
        dec::decodeWs2812(lines[0], dt, w, *r);
        break;
    }
    case PIr:
        dec::decodeIr(lines[0], dt, *r);
        break;
    default:
        return;
    }
    r->t0 = m_rec.ch[ch0].xorig;
    m_result = r;
    // The strip takes the colour of the first line's input (CH1 for CH1 - CH2).
    m_resultCh = theme::physicalChannel(m_lines[0].source->currentIndex() == SCh2 ? 1 : 0);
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
    if (isVisible())
        emit decoded(r, m_resultCh);
}

void DecoderPanel::updateStatus(const QString &text) { m_status->setText(text); }

void DecoderPanel::showRow(const QModelIndex &row)
{
    if (m_quietSelect)
        return;
    const dec::Result *r = m_model->result();
    const int at = row.isValid() ? m_model->eventAt(row.row()) : -1;
    if (!r || at < 0)
        return;
    const dec::Event &e = r->events[size_t(at)];
    emit showSpan(r->timeOf(e.start), r->timeOf(e.end));
}

void DecoderPanel::applyFilter()
{
    m_searchTimer->stop();
    // The filter resets the model: put the current row back on its event
    // when the filter keeps it, without zooming the waveform again (typing
    // in the search box must not move the view).
    const int event = m_model->eventAt(m_table->currentIndex().row());
    m_model->setFilter(m_search->text(), m_errorsOnly->isChecked());
    const int row = m_model->rowOf(event);
    if (row >= 0) {
        m_quietSelect = true;
        m_table->setCurrentIndex(m_model->index(row, 0));
        m_quietSelect = false;
        m_table->scrollTo(m_model->index(row, 0), QAbstractItemView::PositionAtCenter);
    }
}

void DecoderPanel::exportCsv()
{
    // Held here: the dialog runs an event loop, and a new record or a closed link drops the panel's.
    const std::shared_ptr<const dec::Result> held = m_result;
    const dec::Result *r = held.get();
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
