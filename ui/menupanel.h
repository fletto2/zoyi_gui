#pragma once

#include <QElapsedTimer>
#include <QStringList>
#include <QVector>
#include <QWidget>

class QComboBox;
class QFormLayout;
class QLabel;
class QScrollArea;
class QTimer;

// The meter's own menus over SCPI (SYST:CAP? DATA CONT / MENU / LOOKS): Display, the channels,
// acquisition, measurements, the DMM page, the layouts and the Scope colours, row by row, plus the
// Analyze actions. Each row is read with "<prefix>? NAME" and its choices with "<prefix>:OPT? NAME";
// a change is "<prefix> NAME,value", taken as the meter's keys take it. A row the meter doesn't show
// now (another mode, DMM function, trace style) answers NAN and is hidden.
class MenuPanel : public QWidget {
    Q_OBJECT
public:
    explicit MenuPanel(QWidget *parent = nullptr);

    static constexpr int kTagFirst = 230; // one outstanding read a tag
    static constexpr int kTagLast = 255;

    void setAvailable(bool cont, bool menu, bool looks, int channels = 2); // from SYST:CAP?
    void setActive(bool on);                             // connected and the dock shown
    void reset();                                        // link closed
    void onReply(int tag, const QString &text);
    void refresh(); // read every row of the shown menu again (a mode change)

signals:
    void wantRequest(int tag, const QString &cmd, bool raw, const QString &key); // FramePump::requestLatest
    void wantSet(const QString &cmd);                                             // FramePump::sendCommand

private:
    struct Menu {
        QString title, prefix; // prefix "DISP:CONT"; empty: Analyze actions (ANAL:ACT)
        QStringList rows;
        int needs; // 0 CONT, 1 MENU, 2 LOOKS
    };
    enum class Kind { Unknown, Choice, Number, Action, Info, Hidden };
    struct Row {
        QString name;
        Kind kind = Kind::Unknown;
        QStringList options;
        QStringList fresh; // options being re-read (shown once complete)
        int value = -1;
        QWidget *editor = nullptr;
        QLabel *label = nullptr;
    };
    struct Read { int row; bool options; int start; };
    struct Slot { int row = -1; bool options = false; int start = 0; QElapsedTimer sent; };

    void build();           // the shown menu's rows (empty, then read)
    void pump();            // send queued reads into free tags
    void readReply(int row, const QString &text);
    void optionsReply(int row, int start, const QString &text);
    void showRow(int row);
    void change(int row, const QString &value);
    QString command(const QString &name) const;

    QVector<Menu> m_menus;
    bool m_cont = false, m_menu = false, m_looks = false, m_active = false;
    int m_channels = 2; // one input (ZT702S): the Channel 2 menu greyed out
    int m_shown = -1;     // index into m_menus
    unsigned m_epoch = 0; // bumped on every rebuild: replies of an earlier menu are dropped
    QVector<Row> m_rows;
    QVector<Read> m_queue;
    Slot m_slots[kTagLast - kTagFirst + 1];
    unsigned m_slotEpoch[kTagLast - kTagFirst + 1] = {};
    QComboBox *m_pick = nullptr;
    QLabel *m_info = nullptr;
    QScrollArea *m_scroll = nullptr;
    QWidget *m_form = nullptr;
    QFormLayout *m_layout = nullptr;
    QTimer *m_again = nullptr; // a re-read shortly after a change (rows may come and go)
    class WheelGuard *m_wheel = nullptr;
};
