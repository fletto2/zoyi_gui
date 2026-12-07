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

namespace dec {
struct Result;
}
class DecodeModel;
class DecodeFilter;

// Protocol decoder on the PC. Decodes the meter's whole raw record (the deep
// fetch FramePump sends when the scope is stopped: WAV:DATA? with WAV:POIN 0,
// one point per sample) with the decoders in core/decode_*.cpp, so there is no
// limit on the number of events: a capture holds as many as its record does.
// ACQ:MDEP sets the record depth (up to 512K points on one channel).
//
// Each protocol names its lines (RX; SCL and SDA; ...). A line is CH1, CH2 or
// CH1 - CH2, digitized at a threshold (Auto: half way between the record's
// low and high levels) with hysteresis, optionally inverted.
class DecoderPanel : public QWidget {
    Q_OBJECT
public:
    explicit DecoderPanel(QWidget *parent = nullptr);
    ~DecoderPanel() override;

    void setRecord(const WaveFrame &rec); // FramePump::record
    void setState(const DeviceState &s);  // FramePump::stateChanged (record depth, channels)
    void reset();                         // link closed

signals:
    void wantSet(const QString &cmd);                       // FramePump::sendCommand
    void showSpan(double t0, double t1);                    // WaveView::showSpan
    void decoded(std::shared_ptr<const dec::Result> result, int channel); // WaveView::setDecode

private:
    enum Proto {
        PUart, PRs232, PRs485, PI2c, PSpi, PCan, PLin, PDmx, PModbus, POneWire, PMdio, PWs2812, PIr,
        ProtoCount
    };
    enum Source { SCh1, SCh2, SDiff };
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
    bool usableRecord(QString *why) const;
    // Volts of one source in the held record; false (with *why) when missing.
    bool sourceVolts(int source, std::vector<float> &out, QString *why) const;
    void exportCsv();
    void selectionChanged();
    void updateDepth();
    void updateStatus(const QString &text);

    WaveFrame m_rec;
    bool m_haveRec = false;
    DeviceState m_state;
    std::shared_ptr<dec::Result> m_result;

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
    DecodeFilter *m_filter = nullptr;
};
