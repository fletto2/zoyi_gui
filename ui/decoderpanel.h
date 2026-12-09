#pragma once

#include <QWidget>
#include <memory>

#include "core/devicestate.h"
#include "core/framepump.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTableView;
class QTimer;

namespace dec {
struct Result;
}
class DecodeModel;

// Protocol decoder on the PC. Decodes the meter's whole raw record (the deep
// fetch FramePump sends when the scope is stopped: WAV:DATA? with WAV:POIN 0,
// one point per sample) with the decoders in core/decode_*.cpp, so there is no
// limit on the number of events: a capture holds as many as its record does.
// ACQ:MDEP sets the record depth (up to 512K points on one channel).
//
// Each protocol names its lines (RX; SCL and SDA; ...). A line is CH1, CH2 or
// CH1 - CH2 (named as everywhere else: theme::channelName, so they follow the
// channel swap), digitized at a threshold (Auto: half way between the
// record's low and high levels, dec::levels) with hysteresis, optionally
// inverted.
//
// A result belongs to the stopped record it was decoded from and to nothing
// else: it is dropped when another record arrives undecoded, when a decode
// cannot run, and when the scope runs again. The panel decodes only while it
// is on screen (its dock open and not tabbed away), and only then is its
// result on the waveform.
class DecoderPanel : public QWidget {
    Q_OBJECT
public:
    explicit DecoderPanel(QWidget *parent = nullptr);
    ~DecoderPanel() override;

    void setRecord(const WaveFrame &rec); // FramePump::record
    void setState(const DeviceState &s);  // FramePump::stateChanged (record depth, channels)
    void reset();                         // link closed
    void channelsRelabeled();             // theme::setChannelsSwapped: CH1 and CH2 changed inputs
    void setChannels(int n);              // SYST:CAP? CHAN=: one input (ZT702S) greys out CH2 and the two-line protocols

signals:
    void wantSet(const QString &cmd);                       // FramePump::sendCommand
    void showSpan(double t0, double t1);                    // WaveView::showSpan
    void decoded(std::shared_ptr<const dec::Result> result, int channel); // WaveView::setDecode

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    enum Proto {
        PUart, PRs232, PRs485, PI2c, PSpi, PCan, PLin, PDmx, PModbus, POneWire, PMdio, PWs2812, PIr,
        ProtoCount
    };
    enum Source { SCh1, SCh2, SDiff };
    int m_channels = 2;
    struct LineRow {
        QLabel *name = nullptr;
        QComboBox *source = nullptr;
        QCheckBox *autoThr = nullptr;
        QDoubleSpinBox *thr = nullptr;
        QCheckBox *invert = nullptr;
    };
    static constexpr int kMaxLines = 2;

    void buildPages();
    void protocolChanged();
    void decodeNow();
    void clearResult();   // no result: empty table, nothing on the waveform
    void optionsChanged(); // an option of the protocol or of a line was edited
    void applyFilter();
    void showRow(const QModelIndex &row); // zoom the waveform to a table row
    template <class W> void watch(W *w);  // an option widget: its edits end in optionsChanged()
    bool usableRecord(QString *why) const;
    // A rate box's number; false (with *why) when it is not a number above 0.
    bool rateOf(const QComboBox *box, const QString &what, double &out, QString *why) const;
    // Volts of one source in the held record; false (with *why) when missing.
    bool sourceVolts(int source, std::vector<float> &out, QString *why) const;
    void exportCsv();
    void updateDepth();
    void updateStatus(const QString &text);

    WaveFrame m_rec;
    bool m_haveRec = false;
    DeviceState m_state;
    std::shared_ptr<dec::Result> m_result; // of m_rec, or null
    int m_resultCh = 0;                    // the input of its first line (the strip's colour)
    bool m_quietSelect = false;            // the selection is being restored: no zoom
    QTimer *m_optionTimer = nullptr, *m_searchTimer = nullptr, *m_depthTimer = nullptr;
    int m_depthWant = 0; // ACQ:MDEP sent from the box, its read-back still due

    QComboBox *m_proto = nullptr;
    QStackedWidget *m_pages = nullptr;
    QWidget *m_pageOf[ProtoCount] = {};
    LineRow m_lines[kMaxLines];
    // UART / RS-232 / RS-485
    QComboBox *m_baud = nullptr, *m_parity = nullptr, *m_stop = nullptr, *m_order = nullptr;
    QSpinBox *m_dataBits = nullptr;
    // SPI
    QComboBox *m_spiMode = nullptr, *m_spiOrder = nullptr;
    QSpinBox *m_spiBits = nullptr;
    QDoubleSpinBox *m_spiGap = nullptr;
    // CAN / CAN FD
    QComboBox *m_canRate = nullptr, *m_canDataRate = nullptr;
    QDoubleSpinBox *m_canSp = nullptr, *m_canDataSp = nullptr;
    // LIN
    QComboBox *m_linBaud = nullptr, *m_linChecksum = nullptr;
    // DMX512
    QCheckBox *m_dmxTiming = nullptr;
    // Modbus RTU
    QComboBox *m_mbBaud = nullptr, *m_mbParity = nullptr, *m_mbStop = nullptr;
    QDoubleSpinBox *m_mbTol = nullptr;
    // WS2812
    QComboBox *m_wsTiming = nullptr;
    // MDIO
    QSpinBox *m_mdioWindow = nullptr;

    QComboBox *m_depth = nullptr;
    QCheckBox *m_auto = nullptr;
    QPushButton *m_decode = nullptr, *m_export = nullptr;
    QLabel *m_status = nullptr, *m_notes = nullptr;
    QLineEdit *m_search = nullptr;
    QCheckBox *m_errorsOnly = nullptr;
    QTableView *m_table = nullptr;
    DecodeModel *m_model = nullptr;
};
