#include "scpiclient.h"

#include <QCryptographicHash>
#include <QRandomGenerator>
#include <QSerialPortInfo>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cstdio>

namespace {

constexpr quint16 kDefaultTcpPort = 5025;
constexpr quint16 kDefaultWsPort = 5026;
constexpr int kWsMaxClientFrame = 1024; // ESP32-C3 ScpiWebSocket input buffer
constexpr int kConnectTimeoutMs = 5000;
#ifdef ZOYI_HAS_BLUETOOTH
constexpr int kBleConnectTimeoutMs = 25000; // scan + connect + OS BLE PIN pairing + GATT discovery
constexpr int kBleDefaultChunk = 20;
#endif

bool isSlowQueryCmd(const QString &cmd)
{
    return cmd.startsWith(QLatin1String("WAV:FRAM"), Qt::CaseInsensitive)
           || cmd.startsWith(QLatin1String("WAV:VIEW"), Qt::CaseInsensitive)
           || cmd.startsWith(QLatin1String("WAV:ENV"), Qt::CaseInsensitive);
}

// Answered once the meter's running operation (Autoscale) ends.
constexpr int kOperationWaitMs = 120000;
bool isOperationWait(const QString &cmd)
{
    return cmd == QLatin1String("*OPC?");
}

} // namespace

// hantek2xx2-fw answers nothing while one of these sets runs.
int ScpiClient::setWaitMs(const QString &cmd)
{
    const auto is = [&cmd](const char *head) { return cmd.startsWith(QLatin1String(head), Qt::CaseInsensitive); };
    if (is("AUT") && !is("AUTO "))
        return 15000; // up to 4 s
    if (is("CAL"))
        return 120000; // CAL:ZERO: about 26 s with one channel on, longer with both
    if (is("CONF") || is("SYST:MODE"))
        return 6000; // a multimeter function: up to 2 s
    if (is("SYST:KEY ") && cmd.contains(QLatin1Char(','))) // the reply comes when the key is released
        return qBound(0, cmd.section(QLatin1Char(','), 1).trimmed().toInt(), 10000) + 3000;
    return 0;
}

bool ScpiClient::isBleTarget(const QString &target)
{
    return target.startsWith(QLatin1String("ble://"), Qt::CaseInsensitive);
}

bool ScpiClient::hasBluetoothSupport()
{
#ifdef ZOYI_HAS_BLUETOOTH
    return true;
#else
    return false;
#endif
}

bool ScpiClient::isNetworkTarget(const QString &target)
{
    return target.startsWith(QLatin1String("tcp://"), Qt::CaseInsensitive)
           || target.startsWith(QLatin1String("ws://"), Qt::CaseInsensitive)
           || isBleTarget(target);
}

QString ScpiClient::makeBleTarget(const QString &id, const QString &name)
{
    const QString cleanId = id.trimmed();
    if (cleanId.isEmpty())
        return QString();
    const QString cleanName = name.trimmed();
    if (cleanName.isEmpty() || cleanName.compare(cleanId, Qt::CaseInsensitive) == 0)
        return QStringLiteral("ble://%1").arg(cleanId);
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("name"), cleanName);
    return QStringLiteral("ble://%1?%2").arg(cleanId, q.toString(QUrl::FullyEncoded));
}

bool ScpiClient::parseBleTarget(const QString &target, QString &id, QString &name)
{
    if (!isBleTarget(target))
        return false;
    const QString rest = target.mid(6); // after "ble://"
    const int qpos = rest.indexOf(QLatin1Char('?'));
    id = (qpos >= 0 ? rest.left(qpos) : rest).trimmed();
    name.clear();
    if (qpos >= 0) {
        const QUrlQuery q(rest.mid(qpos + 1));
        name = q.queryItemValue(QStringLiteral("name"), QUrl::FullyDecoded).trimmed();
    }
    return !id.isEmpty();
}

QString ScpiClient::normalizeTarget(const QString &raw)
{
    const QString s = raw.trimmed();
    if (s.isEmpty())
        return s;
    if (isBleTarget(s)) {
        QString id, name;
        if (parseBleTarget(s, id, name))
            return makeBleTarget(id, name);
        return s;
    }
    if (isNetworkTarget(s)) {
        const QUrl u(s);
        const QString scheme = u.scheme().toLower();
        const QString host = u.host();
        if (host.isEmpty())
            return s;
        const QString hostFmt = host.contains(QLatin1Char(':'))
                                    ? QStringLiteral("[%1]").arg(host)
                                    : host;
        if (scheme == QLatin1String("ws")) {
            const int port = u.port(kDefaultWsPort);
            QString path = u.path();
            if (path.isEmpty() || path == QLatin1String("/"))
                path = QStringLiteral("/scpi");
            return QStringLiteral("ws://%1:%2%3").arg(hostFmt).arg(port).arg(path);
        }
        const int port = u.port(kDefaultTcpPort);
        return QStringLiteral("tcp://%1:%2").arg(hostFmt).arg(port);
    }
    // Shorthand "<host>:<port>" on the command line (never a Unix path or bare COM port).
    if (!s.startsWith(QLatin1Char('/')) && !s.contains(QLatin1String("://"))) {
        const int colon = s.lastIndexOf(QLatin1Char(':'));
        if (colon > 0 && colon + 1 < s.size()) {
            bool ok = false;
            const int port = s.mid(colon + 1).toInt(&ok);
            if (ok && port > 0 && port <= 65535) {
                QString host = s.left(colon);
                if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')))
                    host = host.mid(1, host.size() - 2);
                if (!host.isEmpty()) {
                    const QString hostFmt = host.contains(QLatin1Char(':'))
                                                ? QStringLiteral("[%1]").arg(host)
                                                : host;
                    if (port == kDefaultWsPort)
                        return QStringLiteral("ws://%1:%2/scpi").arg(hostFmt).arg(port);
                    return QStringLiteral("tcp://%1:%2").arg(hostFmt).arg(port);
                }
            }
        }
    }
    return s;
}

QString ScpiClient::formatTargetLabel(const QString &target)
{
    QString bleId, bleName;
    if (parseBleTarget(target, bleId, bleName))
        return QStringLiteral("Wireless (BLE) - %1").arg(bleName.isEmpty() ? bleId : bleName);
    Transport transport = Transport::Serial;
    QString host;
    quint16 port = 0;
    QString path;
    if (!parseNetworkTarget(target, transport, host, port, path))
        return target;
    const QString hostFmt = host.contains(QLatin1Char(':'))
                                ? QStringLiteral("[%1]").arg(host)
                                : host;
    return QStringLiteral("Wireless (%1) - %2:%3")
        .arg(transport == Transport::WebSocket ? QStringLiteral("WS") : QStringLiteral("TCP"),
             hostFmt)
        .arg(port);
}

bool ScpiClient::parseNetworkTarget(const QString &target, Transport &transport,
                                    QString &host, quint16 &port, QString &path)
{
    if (!isNetworkTarget(target) || isBleTarget(target))
        return false;
    const QUrl u(target);
    const QString scheme = u.scheme().toLower();
    host = u.host();
    if (host.isEmpty())
        return false;
    if (scheme == QLatin1String("ws")) {
        const int p = u.port(kDefaultWsPort);
        if (p <= 0 || p > 65535)
            return false;
        transport = Transport::WebSocket;
        port = quint16(p);
        path = u.path();
        if (path.isEmpty() || path == QLatin1String("/"))
            path = QStringLiteral("/scpi");
        return true;
    }
    if (scheme == QLatin1String("tcp")) {
        const int p = u.port(kDefaultTcpPort);
        if (p <= 0 || p > 65535)
            return false;
        transport = Transport::Tcp;
        port = quint16(p);
        path.clear();
        return true;
    }
    return false;
}

namespace {
constexpr qint64 kMaxBlock = 4000000; // the longest definite-length block taken
// The most that waits for its end: one whole block, '#', its digits and the LF.
constexpr qint64 kMaxRx = kMaxBlock + 64;
} // namespace

ScpiClient::ScpiClient(QObject *parent)
    : QObject(parent)
    , m_port(this)
    , m_sock(this)
    , m_connectTimer(this)
    , m_timer(this)
    , m_dtrTimer(this)
    , m_resyncTimer(this) // parented: it must follow moveToThread
    , m_aliveTimer(this)
    , m_timingTimer(this)
{
    connect(&m_port, &QSerialPort::readyRead, this, &ScpiClient::onReadyRead);
    connect(&m_port, &QSerialPort::bytesWritten, this, &ScpiClient::onBytesWritten);
    connect(&m_port, &QSerialPort::errorOccurred, this, &ScpiClient::onError);

    connect(&m_sock, &QTcpSocket::connected, this, &ScpiClient::onSockConnected);
    connect(&m_sock, &QTcpSocket::disconnected, this, &ScpiClient::onSockDisconnected);
    connect(&m_sock, &QTcpSocket::readyRead, this, &ScpiClient::onSockReadyRead);
    connect(&m_sock, &QTcpSocket::bytesWritten, this, &ScpiClient::onBytesWritten);
    connect(&m_sock, &QAbstractSocket::errorOccurred, this, &ScpiClient::onSockError);

    m_connectTimer.setSingleShot(true);
    connect(&m_connectTimer, &QTimer::timeout, this, &ScpiClient::onConnectTimeout);

    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &ScpiClient::onTimeout);

    m_dtrTimer.setSingleShot(true);
    connect(&m_dtrTimer, &QTimer::timeout, this, &ScpiClient::afterDtr);

    m_aliveTimer.setInterval(2000);
    connect(&m_aliveTimer, &QTimer::timeout, this, &ScpiClient::checkAlive);
    m_aliveTimer.start();
    m_resyncTimer.setSingleShot(true);
    connect(&m_resyncTimer, &QTimer::timeout, this, [this] {
        if (!m_resync || !isTransportOpen())
            return;
        // Gone from the port list, silent past the longest firmware wait, or 5 probes
        // answered without the marker. Silent probes don't count: FRAM?/ENV? in RUN hold the
        // reply (and the probes behind it) for up to 251 s.
        const bool answered = m_lastRx.elapsed() < m_resyncTimer.interval();
        if (writesFailing()) {
            linkLost(tr("writes keep failing"));
            return;
        }
        if (!portListed() || m_lastRx.elapsed() > silentLimitMs() || (answered && ++m_resyncSilent >= 5)) {
            linkLost(tr("no answer from the meter"));
            return;
        }
        // Unanswered: the probe waits behind a held reply. Don't pile more behind it; one
        // every 30 s in case it was lost.
        if (!answered && m_probeClock.isValid() && m_probeClock.elapsed() < 30000) {
            m_resyncTimer.start(3000);
            return;
        }
        emit traffic(QStringLiteral("! resync: no marker, probing again"));
        sendResyncProbe();
    });
}

ScpiClient::~ScpiClient()
{
    closeTransport();
}

bool ScpiClient::isTransportOpen() const
{
    if (m_transport == Transport::Serial)
        return m_port.isOpen();
    if (m_transport == Transport::Ble) {
#ifdef ZOYI_HAS_BLUETOOTH
        return m_bleReady && m_ble && m_ble->isOpen();
#else
        return false;
#endif
    }
    if (m_transport == Transport::WebSocket)
        return m_sock.state() == QAbstractSocket::ConnectedState && m_wsReady;
    return m_sock.state() == QAbstractSocket::ConnectedState;
}

bool ScpiClient::isConnecting() const
{
    if (m_transport == Transport::Serial)
        return false;
    return m_netConnecting;
}

bool ScpiClient::hasSlowQueryInFlight() const
{
    for (const Task &t : m_inflight)
        if (isSlowQueryCmd(t.cmd) || isOperationWait(t.cmd))
            return true;
    return false;
}

int ScpiClient::silentLimitMs() const
{
    if (m_transport == Transport::Serial)
        return kSilentMs;
    // WebSocket sends keepalive PING frames every 5 s of silence; ESP32-C3 answers PONG
    // independently of any held STM32 WAV:FRAM?/WAV:VIEW?/WAV:ENV?, so 15 s of silence always
    // means the Wi-Fi link is gone. Raw TCP and BLE have no PING, so keep the 260 s limit while
    // a slow waveform query may legitimately be waiting for a trigger.
    if (m_transport == Transport::WebSocket)
        return kWirelessSilentMs;
    if (m_transport == Transport::Ble)
        return (hasSlowQueryInFlight() || (m_resync && m_resyncSlow)) ? kSilentMs : kBleSilentMs;
    return (hasSlowQueryInFlight() || (m_resync && m_resyncSlow)) ? kSilentMs : kWirelessSilentMs;
}

int ScpiClient::taskTimeoutMs(const Task &t) const
{
    if (t.waitMs > 0)
        return t.waitMs;
    if (isOperationWait(t.cmd))
        return kOperationWaitMs;
    if (isSlowQueryCmd(t.cmd))
        return m_timeoutMs + m_recordWaitMs;
    return m_timeoutMs;
}

QString ScpiClient::transportError() const
{
    if (m_transport == Transport::Serial)
        return m_port.errorString();
    if (m_transport == Transport::Ble) {
#ifdef ZOYI_HAS_BLUETOOTH
        return m_bleLastErr.isEmpty() ? QStringLiteral("BLE disconnected") : m_bleLastErr;
#else
        return QStringLiteral("Bluetooth LE not supported");
#endif
    }
    return m_sock.errorString();
}

qint64 ScpiClient::transportBytesToWrite() const
{
    if (m_transport == Transport::Serial)
        return m_port.bytesToWrite();
    if (m_transport == Transport::Ble) {
#ifdef ZOYI_HAS_BLUETOOTH
        return m_bleTxBuf.size() + (m_bleWriteBusy ? 1 : 0);
#else
        return 0;
#endif
    }
    return m_sock.bytesToWrite();
}

void ScpiClient::closeTransport()
{
    m_connectTimer.stop();
    m_netConnecting = false;
    if (m_port.isOpen())
        m_port.close();
    if (m_sock.state() != QAbstractSocket::UnconnectedState) {
        if (m_transport == Transport::WebSocket && m_wsReady
            && m_sock.state() == QAbstractSocket::ConnectedState) {
            const QByteArray code("\x03\xe8", 2); // 1000 Normal Closure
            m_sock.write(makeWsFrame(0x08, code));
            m_sock.flush();
        }
        m_sock.abort();
    }
    m_wsReady = false;
    m_wsRx.clear();
    m_wsAccept.clear();
#ifdef ZOYI_HAS_BLUETOOTH
    m_bleReady = false;
    m_bleWriteBusy = false;
    m_bleTxBuf.clear();
    m_bleChunkSize = kBleDefaultChunk;
    if (m_ble) {
        m_ble->disconnect(this);
        m_ble->disconnectLink();
        m_ble->deleteLater();
        m_ble = nullptr;
    }
#endif
}

QByteArray ScpiClient::makeWsFrame(quint8 opcode, const QByteArray &payload)
{
    QByteArray out;
    const quint64 len = quint64(payload.size());
    out.reserve(int(len) + 14);
    out.append(char(0x80 | (opcode & 0x0F))); // FIN=1
    if (len < 126) {
        out.append(char(0x80 | len)); // MASK=1
    } else if (len <= 65535) {
        out.append(char(0x80 | 126));
        out.append(char((len >> 8) & 0xFF));
        out.append(char(len & 0xFF));
    } else {
        out.append(char(0x80 | 127));
        for (int shift = 56; shift >= 0; shift -= 8)
            out.append(char((len >> shift) & 0xFF));
    }
    const quint32 maskVal = QRandomGenerator::global()->generate();
    const char mask[4] = {
        char((maskVal >> 24) & 0xFF),
        char((maskVal >> 16) & 0xFF),
        char((maskVal >> 8) & 0xFF),
        char(maskVal & 0xFF)
    };
    out.append(mask, 4);
    for (int i = 0; i < payload.size(); ++i)
        out.append(char(payload.at(i) ^ mask[i & 3]));
    return out;
}

qint64 ScpiClient::writeWire(const QByteArray &bytes)
{
    if (m_transport == Transport::Serial)
        return m_port.write(bytes);
    if (m_transport == Transport::Ble) {
#ifdef ZOYI_HAS_BLUETOOTH
        if (!m_bleReady || !m_ble || !m_ble->isOpen()) {
            m_bleLastErr = QStringLiteral("BLE link not ready");
            return -1;
        }
        if (bytes.isEmpty())
            return 0;
        m_bleTxBuf += bytes;
        drainBleTx();
        return bytes.size();
#else
        return -1;
#endif
    }
    if (m_transport == Transport::Tcp)
        return m_sock.write(bytes);
    // WebSocket: keep each client frame <= 1024 bytes (ESP32-C3 input buffer).
    QByteArray framed;
    framed.reserve(bytes.size() + 16);
    for (int pos = 0; pos < bytes.size(); pos += kWsMaxClientFrame) {
        const QByteArray chunk = bytes.mid(pos, kWsMaxClientFrame);
        framed += makeWsFrame(0x02, chunk); // Binary frame
    }
    if (framed.isEmpty())
        return 0;
    return m_sock.write(framed);
}

void ScpiClient::openPort(const QString &name)
{
    m_setWaitMs = 0;
    const QString target = normalizeTarget(name);
    if (isTransportOpen() || isConnecting()) {
        if (m_target == target)
            return;
        closePort();
    }
    m_target = target;
    // Tasks posted while the link was closed belong to the old one.
    ++m_openGen;
    m_errorClock.invalidate();
    m_errorBurst = 0;
    m_writeFails = 0;
    m_lastRx.start();
    m_queue.clear();
    m_pumpQ.clear();
    m_inflight.clear();
    m_rx.clear();
    m_wsRx.clear();
    m_wsAccept.clear();
    m_wsReady = false;
    m_resyncSlow = false;
    m_recordWaitMs = 0;
    m_wsPingClock.invalidate();
    m_wireQueued = 0;
    m_wireDone = 0;

    QString bleId;
    QString bleName;
    if (parseBleTarget(target, bleId, bleName)) {
#ifdef ZOYI_HAS_BLUETOOTH
        m_transport = Transport::Ble;
        m_bleLastErr.clear();
        m_bleReady = false;
        m_bleWriteBusy = false;
        m_bleTxBuf.clear();
        m_bleChunkSize = kBleDefaultChunk;
        m_timeoutMs = 5000;
        m_depth = 1; // BLE GATT writes are serialized; keep 1 request in flight
        m_netConnecting = true;
        m_connectTimer.start(kBleConnectTimeoutMs);
        m_ble = new BleUartLink(this);
        connect(m_ble, &BleUartLink::status, this, [this](const QString &msg) {
            emit traffic(QStringLiteral(". ") + msg);
        });
        connect(m_ble, &BleUartLink::connected, this, &ScpiClient::onBleConnected);
        connect(m_ble, &BleUartLink::disconnected, this, &ScpiClient::onBleDisconnected);
        connect(m_ble, &BleUartLink::dataReceived, this, &ScpiClient::onBleDataReceived);
        connect(m_ble, &BleUartLink::chunkWritten, this, &ScpiClient::onBleChunkWritten);
        connect(m_ble, &BleUartLink::errorOccurred, this, &ScpiClient::onBleError);
        m_ble->connectTo(bleId, bleName);
#else
        emit traffic(QStringLiteral("! Bluetooth LE is not supported in this build"));
        emit failed(tr("Bluetooth LE is not supported in this build"));
#endif
        return;
    }

    Transport transport = Transport::Serial;
    QString host;
    quint16 port = 0;
    QString path;
    if (parseNetworkTarget(target, transport, host, port, path)) {
        m_transport = transport;
        m_netHost = host;
        m_netPort = port;
        m_wsPath = path;
        m_timeoutMs = 4000;
        m_depth = 4; // safe for ESP32-C3's 2048 B inbound queue; avoids serial round-trip stalls
        m_netConnecting = true;
        emit traffic(QStringLiteral(". connecting %1").arg(target));
        m_connectTimer.start(kConnectTimeoutMs);
        m_sock.connectToHost(host, port);
        return;
    }

    m_transport = Transport::Serial;
    m_timeoutMs = 1500;
    m_depth = 8;
    m_port.setPortName(target);
    m_port.setBaudRate(QSerialPort::Baud115200);
    m_port.setDataBits(QSerialPort::Data8);
    m_port.setParity(QSerialPort::NoParity);
    m_port.setStopBits(QSerialPort::OneStop);
    m_port.setFlowControl(QSerialPort::NoFlowControl);
    if (!m_port.open(QSerialPort::ReadWrite)) {
        emit traffic(QStringLiteral("! open %1 failed: %2")
                         .arg(target, m_port.errorString()));
        emit failed(tr("open %1: %2").arg(target, m_port.errorString()));
        return;
    }
    // CDC link: tell the device the host is present, let it settle, then
    // drop anything it sent in the meantime.
    m_port.setDataTerminalReady(true);
    m_dtrTimer.start(200);
}

void ScpiClient::onSockConnected()
{
    if ((m_transport != Transport::Tcp && m_transport != Transport::WebSocket) || !m_netConnecting)
        return;
    m_sock.setSocketOption(QAbstractSocket::LowDelayOption, 1);
    m_sock.setSocketOption(QAbstractSocket::KeepAliveOption, 1);
    if (m_transport == Transport::WebSocket) {
        sendWsHandshake();
        return;
    }
    m_netConnecting = false;
    m_connectTimer.stop();
    m_lastRx.start();
    m_wireQueued = 0;
    m_wireDone = 0;
    emit traffic(QStringLiteral(". link up %1 (raw TCP)").arg(m_target));
    emit opened(m_target);
    pump();
}

void ScpiClient::sendWsHandshake()
{
    QByteArray rawKey(16, Qt::Uninitialized);
    for (int i = 0; i < 4; ++i) {
        const quint32 r = QRandomGenerator::global()->generate();
        rawKey[i * 4 + 0] = char((r >> 24) & 0xFF);
        rawKey[i * 4 + 1] = char((r >> 16) & 0xFF);
        rawKey[i * 4 + 2] = char((r >> 8) & 0xFF);
        rawKey[i * 4 + 3] = char(r & 0xFF);
    }
    const QByteArray key = rawKey.toBase64();
    m_wsAccept = QCryptographicHash::hash(
                     key + QByteArrayLiteral("258EAFA5-E914-47DA-95CA-C5AB0DC85B11"),
                     QCryptographicHash::Sha1)
                     .toBase64();
    const QString hostHdr = m_netHost.contains(QLatin1Char(':'))
                                ? QStringLiteral("[%1]:%2").arg(m_netHost).arg(m_netPort)
                                : QStringLiteral("%1:%2").arg(m_netHost).arg(m_netPort);
    // Native client: omit Origin and Sec-WebSocket-Protocol (OpenOSC ScpiWebSocket).
    const QByteArray req = QStringLiteral(
                               "GET %1 HTTP/1.1\r\n"
                               "Host: %2\r\n"
                               "Upgrade: websocket\r\n"
                               "Connection: Upgrade\r\n"
                               "Sec-WebSocket-Key: %3\r\n"
                               "Sec-WebSocket-Version: 13\r\n"
                               "\r\n")
                               .arg(m_wsPath, hostHdr, QString::fromLatin1(key))
                               .toLatin1();
    const qint64 written = m_sock.write(req);
    if (written < 0) {
        const QString err = m_sock.errorString();
        m_losing = true;
        closeTransport();
        m_losing = false;
        emit traffic(QStringLiteral("! WebSocket handshake write failed: %1").arg(err));
        emit failed(tr("connect %1: %2").arg(m_target, err));
    } else {
        m_wireQueued += written;
    }
}

void ScpiClient::handleWsHandshake()
{
    const int end = m_wsRx.indexOf("\r\n\r\n");
    if (end < 0) {
        if (m_wsRx.size() > 8192) {
            m_losing = true;
            closeTransport();
            m_losing = false;
            emit traffic(QStringLiteral("! WebSocket handshake too large"));
            emit failed(tr("connect %1: invalid WebSocket response").arg(m_target));
        }
        return;
    }
    const QByteArray head = m_wsRx.left(end);
    m_wsRx.remove(0, end + 4);
    const QList<QByteArray> lines = head.split('\n');
    const QString statusLine = lines.isEmpty() ? QString() : QString::fromLatin1(lines.first()).trimmed();
    const int statusCode = statusLine.section(QLatin1Char(' '), 1, 1).toInt();
    if (statusCode != 101) {
        m_losing = true;
        closeTransport();
        m_losing = false;
        const QString msg = statusCode == 409
                                ? tr("Another wireless SCPI client is connected (HTTP 409)")
                            : statusCode == 403
                                ? tr("WebSocket origin rejected (HTTP 403)")
                                : tr("WebSocket handshake failed (%1)").arg(statusLine);
        emit traffic(QStringLiteral("! %1").arg(msg));
        emit failed(msg);
        return;
    }
    QByteArray accept;
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        const int colon = line.indexOf(':');
        if (colon > 0 && line.left(colon).trimmed().toLower() == QByteArrayLiteral("sec-websocket-accept")) {
            accept = line.mid(colon + 1).trimmed();
            break;
        }
    }
    if (accept != m_wsAccept) {
        m_losing = true;
        closeTransport();
        m_losing = false;
        emit traffic(QStringLiteral("! WebSocket handshake: bad Sec-WebSocket-Accept"));
        emit failed(tr("connect %1: bad WebSocket accept key").arg(m_target));
        return;
    }
    m_wsReady = true;
    m_netConnecting = false;
    m_connectTimer.stop();
    m_lastRx.start();
    emit traffic(QStringLiteral(". link up %1 (WebSocket)").arg(m_target));
    emit opened(m_target);
    if (!m_wsRx.isEmpty() && drainWsFrames())
        processRx(true);
    pump();
}

bool ScpiClient::drainWsFrames()
{
    bool gotData = false;
    while (m_wsRx.size() >= 2) {
        const quint8 b0 = quint8(m_wsRx.at(0));
        const quint8 b1 = quint8(m_wsRx.at(1));
        const quint8 op = b0 & 0x0F;
        const bool masked = (b1 & 0x80) != 0;
        quint64 len = b1 & 0x7F;
        int hdr = 2;
        if (len == 126) {
            if (m_wsRx.size() < 4)
                break;
            len = (quint64(quint8(m_wsRx.at(2))) << 8) | quint8(m_wsRx.at(3));
            hdr = 4;
        } else if (len == 127) {
            if (m_wsRx.size() < 10)
                break;
            len = 0;
            for (int i = 0; i < 8; ++i)
                len = (len << 8) | quint8(m_wsRx.at(2 + i));
            hdr = 10;
        }
        if (len > 16ULL * 1024ULL * 1024ULL) {
            linkLost(tr("WebSocket frame too large"));
            return false;
        }
        const int maskBytes = masked ? 4 : 0;
        if (qint64(m_wsRx.size()) < qint64(hdr) + maskBytes + qint64(len))
            break;
        QByteArray payload = m_wsRx.mid(hdr + maskBytes, int(len));
        if (masked) {
            const char *m = m_wsRx.constData() + hdr;
            for (int i = 0; i < payload.size(); ++i)
                payload[i] = char(payload.at(i) ^ m[i & 3]);
        }
        m_wsRx.remove(0, hdr + maskBytes + int(len));
        if (op == 0x0 || op == 0x1 || op == 0x2) {
            if (!payload.isEmpty()) {
                m_rx += payload;
                gotData = true;
            }
        } else if (op == 0x9) { // Ping -> Pong
            const QByteArray pong = makeWsFrame(0x0A, payload);
            const qint64 w = m_sock.write(pong);
            if (w > 0)
                m_wireQueued += w;
        } else if (op == 0x8) { // Close
            quint16 code = 0;
            if (payload.size() >= 2)
                code = quint16((quint16(quint8(payload.at(0))) << 8) | quint8(payload.at(1)));
            linkLost(code ? tr("WebSocket closed (%1)").arg(code) : tr("WebSocket closed by meter"));
            return false;
        }
    }
    return gotData;
}

void ScpiClient::onSockReadyRead()
{
    if (m_transport != Transport::Tcp && m_transport != Transport::WebSocket)
        return;
    const QByteArray in = m_sock.readAll();
    if (!in.isEmpty()) {
        m_lastRx.start();
        alive();
    }
    if (m_transport == Transport::WebSocket) {
        m_wsRx += in;
        if (!m_wsReady) {
            handleWsHandshake();
            return;
        }
        const bool gotData = drainWsFrames();
        if (!isTransportOpen())
            return;
        if (gotData)
            processRx(true);
        return;
    }
    m_rx += in;
    processRx(!in.isEmpty());
}

void ScpiClient::onSockDisconnected()
{
    if (m_losing || (m_transport != Transport::Tcp && m_transport != Transport::WebSocket))
        return;
    if (m_netConnecting) {
        m_losing = true;
        closeTransport();
        m_losing = false;
        emit traffic(QStringLiteral("! %1: connection closed during handshake").arg(m_target));
        emit failed(tr("connect %1: connection closed (another wireless client may be active)").arg(m_target));
        return;
    }
    linkLost(tr("remote closed the connection"));
}

void ScpiClient::onSockError(QAbstractSocket::SocketError error)
{
    Q_UNUSED(error);
    if (m_losing || (m_transport != Transport::Tcp && m_transport != Transport::WebSocket))
        return;
    const QString err = m_sock.errorString();
    if (m_netConnecting) {
        m_losing = true;
        closeTransport();
        m_losing = false;
        emit traffic(QStringLiteral("! connect %1 failed: %2").arg(m_target, err));
        emit failed(tr("connect %1: %2").arg(m_target, err));
        return;
    }
    if (isTransportOpen())
        linkLost(err);
}

void ScpiClient::onConnectTimeout()
{
    if (!m_netConnecting)
        return;
    m_losing = true;
    closeTransport();
    m_losing = false;
    emit traffic(QStringLiteral("! connect %1 timed out").arg(m_target));
    emit failed(tr("connect %1: timed out").arg(m_target));
}

#ifdef ZOYI_HAS_BLUETOOTH
void ScpiClient::failBleConnect(const QString &msg)
{
    m_losing = true;
    closeTransport();
    m_losing = false;
    emit traffic(QStringLiteral("! %1: %2").arg(m_target, msg));
    emit failed(msg);
}

void ScpiClient::onBleConnected(int chunkSize)
{
    if (m_transport != Transport::Ble || !m_netConnecting)
        return;
    m_bleReady = true;
    m_netConnecting = false;
    m_connectTimer.stop();
    m_lastRx.start();
    m_wireQueued = 0;
    m_wireDone = 0;
    m_bleChunkSize = qMax(kBleDefaultChunk, chunkSize);
    if (m_ble && !m_ble->resolvedId().isEmpty()) {
        QString curId, curName;
        parseBleTarget(m_target, curId, curName);
        const QString name = !m_ble->resolvedName().isEmpty() ? m_ble->resolvedName()
                             : !curName.isEmpty() ? curName
                             : (curId.compare(m_ble->resolvedId(), Qt::CaseInsensitive) != 0 ? curId : QString());
        m_target = makeBleTarget(m_ble->resolvedId(), name);
    }
    emit traffic(QStringLiteral(". link up %1 (BLE, %2 B/chunk)").arg(m_target).arg(m_bleChunkSize));
    emit opened(m_target);
    pump();
}

void ScpiClient::drainBleTx()
{
    if (m_bleWriteBusy || m_bleTxBuf.isEmpty() || !m_bleReady || !m_ble || !m_ble->isOpen())
        return;
    const QByteArray chunk = m_bleTxBuf.left(m_bleChunkSize);
    m_bleTxBuf.remove(0, chunk.size());
    m_bleWriteBusy = true;
    m_ble->writeChunk(chunk);
}

void ScpiClient::onBleChunkWritten(int bytes)
{
    if (m_transport != Transport::Ble)
        return;
    m_bleWriteBusy = false;
    onBytesWritten(bytes);
    drainBleTx();
}

void ScpiClient::onBleDataReceived(const QByteArray &data)
{
    if (m_transport != Transport::Ble || !m_bleReady || data.isEmpty())
        return;
    m_lastRx.start();
    alive();
    m_rx += data;
    processRx(true);
}

void ScpiClient::onBleDisconnected()
{
    if (m_losing || m_transport != Transport::Ble)
        return;
    if (m_netConnecting) {
        failBleConnect(tr("BLE disconnected during setup (check pairing/PIN or another wireless client)"));
        return;
    }
    linkLost(tr("BLE connection closed by meter"));
}

void ScpiClient::onBleError(const QString &msg)
{
    if (m_losing || m_transport != Transport::Ble)
        return;
    m_bleLastErr = msg;
    if (m_netConnecting) {
        failBleConnect(msg);
        return;
    }
    if (isTransportOpen())
        linkLost(msg);
}
#endif

void ScpiClient::afterDtr()
{
    if (!m_port.isOpen())
        return;
    m_port.clear(QSerialPort::Input);
    emit traffic(QStringLiteral(". link up %1 115200 8N1 DTR").arg(m_port.portName()));
    emit opened(m_port.portName());
    pump();
}

void ScpiClient::closePort()
{
    if (m_losing)
        return;
    m_losing = true; // close() on a dead port can raise errors: onError must not re-enter
    const bool wasOpen = isTransportOpen() || isConnecting();
    m_timer.stop();
    m_dtrTimer.stop();
    m_connectTimer.stop();
    m_resyncTimer.stop();
    m_resync = false;
    m_resyncSlow = false;
    m_wsPingClock.invalidate();
    m_queue.clear();
    m_pumpQ.clear();
    m_inflight.clear();
    m_rx.clear();
    if (wasOpen) {
        closeTransport(); // no clear(): it errors on a dead port
        emit traffic(QStringLiteral(". link down"));
    }
    m_losing = m_closing = false;
    emit closed();
}

void ScpiClient::onError(QSerialPort::SerialPortError error)
{
    if (error == QSerialPort::NoError)
        return;
    if (!m_port.isOpen())
        return; // open() failures are reported by openPort() itself
    // A device that went away can report other errors instead of ResourceError: then it
    // is also gone from the port list. Errors on a listed port are logged, at most 3 a second.
    if (!m_errorClock.isValid() || m_errorClock.elapsed() > 1000) {
        m_errorClock.start();
        m_errorBurst = 0;
    }
    if (++m_errorBurst <= 3)
        emit traffic(QStringLiteral("! port error: %1").arg(m_port.errorString()));
    if (m_losing)
        return; // close() on a dead port reports errors too
    if (error == QSerialPort::WriteError) {
        writeFailed(); // write() itself rarely fails: the OS reports it here
        return;
    }
    // The port list is slow: read it on a burst's first error and on its 10th.
    if (error == QSerialPort::ResourceError
        || ((m_errorBurst == 1 || m_errorBurst == 10) && !portListed()))
        linkLost(m_port.errorString());
}

void ScpiClient::writeFailed()
{
    // A stale handle (Windows 7 after the meter re-enumerated) fails every write. 3 failures
    // over at least 5 s with no byte written or read between them close the link; the port
    // list (slow) is read on the first. Deferred: this runs inside write() and errorOccurred.
    if (++m_writeFails == 1)
        m_writeFailClock.start();
    m_probeClock.invalidate(); // in a resync, probe again on the next tick
    const bool gone = m_writeFails == 1 && !portListed();
    if (!gone && !writesFailing())
        return;
    QTimer::singleShot(0, this, [this, gen = m_openGen, gone] {
        if (gen == m_openGen && isTransportOpen() && (gone || writesFailing())) // not revived meanwhile
            linkLost(tr("writes keep failing"));
    });
}

bool ScpiClient::writesFailing() const
{
    return m_writeFails >= 3 && m_writeFailClock.elapsed() >= 5000;
}

void ScpiClient::alive()
{
    m_writeFails = 0; // bytes moved: the port works
}

bool ScpiClient::portListed() const
{
    if (m_transport == Transport::Ble) {
#ifdef ZOYI_HAS_BLUETOOTH
        return m_bleReady && m_ble && m_ble->isOpen();
#else
        return false;
#endif
    }
    if (m_transport != Transport::Serial)
        return m_sock.state() == QAbstractSocket::ConnectedState;
    for (const auto &p : QSerialPortInfo::availablePorts())
        if (p.portName() == m_port.portName())
            return true;
    return false;
}

void ScpiClient::dropPumpWork()
{
    // The pump lane, and the pump's tasks in the UI lane: cycle queries ((gen<<16)|...) and
    // quiet sets (cookie 0). The user's TIM:SCAL/OFFS (HORIZ lead sets), panel and console
    // sets, requests (bit 40) and the mode switch stay.
    m_pumpQ.clear();
    std::deque<Task> keep;
    for (Task &t : m_queue) {
        const bool cycle = t.cookie >= (qint64(1) << 16) && t.cookie < (qint64(1) << 40);
        const bool pumpSet = t.cookie == 0 && t.quiet && !t.closeAfter && !t.isErrCheck
                             && !(t.key == QLatin1String("HORIZ") && t.cmd.startsWith(QLatin1String("TIM:")));
        if (!cycle && !pumpSet)
            keep.push_back(std::move(t));
    }
    m_queue.swap(keep);
}

void ScpiClient::checkAlive()
{
    if (!isTransportOpen() || m_dtrTimer.isActive() || !m_lastRx.isValid())
        return;
    // Silent past the transport's limit: dead even when the OS keeps the handle/socket.
    if (m_lastRx.elapsed() > silentLimitMs()) {
        linkLost(tr("no answer from the meter"));
        return;
    }
    // WebSocket keepalive: probe an idle link so silent Wi-Fi loss is detected in ~15 s
    // even while the meter holds a slow WAV:FRAM? acquisition.
    if (m_transport == Transport::WebSocket && m_lastRx.elapsed() >= kWsPingMs
        && (!m_wsPingClock.isValid() || m_wsPingClock.elapsed() >= kWsPingMs)) {
        m_wsPingClock.start();
        const QByteArray ping = makeWsFrame(0x09, QByteArray());
        const qint64 w = m_sock.write(ping);
        if (w < 0)
            writeFailed();
        else
            m_wireQueued += w;
    }
}

void ScpiClient::leaveThenClose(const QString &cmd)
{
    if (!isTransportOpen())
        return;
    m_queue.clear(); // nothing queued (a SYST:PAR ON, pump work) goes out after it
    m_pumpQ.clear();
    m_closing = true;
    Task t;
    t.cmd = cmd;
    t.closeAfter = true; // written once the in-flight replies are in, so the meter parses it
    m_queue.push_back(std::move(t));
    const unsigned gen = m_openGen;
    QTimer::singleShot(3000, this, [this, gen] { // a held FRAM?: close anyway
        if (gen != m_openGen || !isTransportOpen())
            return;
        const bool queued = !m_queue.empty() && m_queue.front().closeAfter;
        const bool buffered = !m_inflight.empty() && m_inflight.back().closeAfter && transportBytesToWrite() > 0;
        if (queued || buffered)
            emit traffic(QStringLiteral("! meter busy: SYST:PAR OFF not sent"));
        closePort();
    });
    pump();
}

void ScpiClient::commandThenClose(const QString &cmd)
{
    if (!isTransportOpen())
        return;
    Task t;
    t.cmd = cmd;
    t.closeAfter = true; // finishSet closes instead of queueing SYST:ERR?
    m_queue.push_back(std::move(t));
    pump();
}

void ScpiClient::linkLost(const QString &why)
{
    // No m_port.clear(): on a dead port it errors again inside this error handler (crash).
    if (m_losing || !isTransportOpen())
        return;
    m_losing = true;
    m_timer.stop();
    m_dtrTimer.stop();
    m_connectTimer.stop();
    m_resyncTimer.stop();
    m_resync = false;
    m_resyncSlow = false;
    m_wsPingClock.invalidate();
    m_queue.clear();
    m_pumpQ.clear();
    m_inflight.clear();
    m_rx.clear();
    closeTransport();
    m_losing = m_closing = false;
    emit traffic(QStringLiteral("! link lost: %1").arg(why));
    emit failed(why);
    emit closed();
}

// UI lane: alone on the wire. In the pump lane a query the meter never
// answers (such as a typed "FOO BAR?") shifted every later reply by one.
void ScpiClient::command(const QString &cmd, qint64 cookie)
{
    submit(cmd, cookie, false, false, false, QString(), true);
}

void ScpiClient::query(const QString &cmd, qint64 cookie)
{
    submit(cmd, cookie, true, false, false, QString(), true);
}

void ScpiClient::submit(const QString &cmd, qint64 cookie, bool wantsReply,
                        bool isRaw, bool quiet, const QString &coalesceKey,
                        bool ahead)
{
    Task t;
    t.cmd = cmd;
    t.wantsReply = wantsReply;
    t.isRaw = isRaw;
    t.quiet = quiet;
    t.cookie = cookie;
    t.key = coalesceKey;
    if (ahead)
        m_queue.push_back(std::move(t));
    else
        m_pumpQ.push_back(std::move(t));
    if (m_timing)
        (ahead ? m_queue.back() : m_pumpQ.back()).queuedUs = m_clock.nsecsElapsed() / 1000;
    pump();
}

void ScpiClient::dropQueued(const QString &key)
{
    auto strip = [&key](std::deque<Task> &q) {
        std::deque<Task> keep;
        for (Task &t : q) {
            if (t.key == key)
                continue;
            keep.push_back(std::move(t));
        }
        q.swap(keep);
    };
    strip(m_queue);
    strip(m_pumpQ);
}

bool ScpiClient::writeTask(Task &t)
{
    if (!t.isErrCheck)
        m_errDrain = 0;
    if (!t.quiet)
        emit traffic(QStringLiteral("-> ") + t.cmd);
    const QByteArray bytes = (t.cmd + QLatin1Char('\n')).toUtf8();
    const qint64 written = writeWire(bytes);
    if (written < 0) {
        emit traffic(QStringLiteral("! write failed: %1").arg(transportError()));
        if (t.closeAfter) // a mode switch on a dead port: reconnect anyway
            QTimer::singleShot(0, this, [this, gen = m_openGen] {
                if (gen == m_openGen && isTransportOpen())
                    linkLost(tr("write failed"));
            });
        else
            writeFailed();
        return false;
    }
    m_wireQueued += written;
    t.writeEnd = m_wireQueued;
    if (m_timing)
        t.writtenUs = m_clock.nsecsElapsed() / 1000;
    if (!t.wantsReply) {
        m_setWaitMs = qMax(m_setWaitMs, setWaitMs(t.cmd));
    } else if (m_setWaitMs > 0) {
        t.waitMs = qMax(m_setWaitMs, taskTimeoutMs(t));
        m_setWaitMs = 0;
    }
    return true;
}

void ScpiClient::pump()
{
    if (!isTransportOpen() || m_dtrTimer.isActive() || m_resync)
        return; // closed, still settling after open, or resyncing
    if (m_closing) { // leaveThenClose: nothing but its OFF (error checks pushed ahead go)
        while (!m_queue.empty() && !m_queue.front().closeAfter)
            m_queue.pop_front();
        if (m_queue.empty())
            return;
    }

    // UI lane first (user commands never wait behind frame traffic): one
    // task, alone on the wire, once the in-flight pump replies are in.
    if (m_inflight.empty() && !m_queue.empty()) {
        Task t = std::move(m_queue.front());
        m_queue.pop_front();
        t.fromUi = true;
        m_rx.clear();
        if (!writeTask(t)) {
            if (!t.closeAfter)
                m_queue.push_front(std::move(t)); // retried, not lost
            if (isTransportOpen() && (!m_queue.empty() || !m_pumpQ.empty()))
                QTimer::singleShot(50, this, &ScpiClient::pump);
            return;
        }
        m_inflight.push_back(std::move(t));
        m_timer.start(taskTimeoutMs(m_inflight.front()));
        return;
    }

    // Pump lane: write ahead while no UI task waits.
    while (m_queue.empty() && !m_pumpQ.empty()) {
        if (!m_inflight.empty()
            && (m_inflight.front().fromUi || int(m_inflight.size()) >= m_depth))
            return;
        // Replies come in order anyway; firmware up to 0.23.10 drops input held back over 3 s.
        if (m_recordWaitMs > 4500 && hasSlowQueryInFlight())
            return;
        Task t = std::move(m_pumpQ.front());
        m_pumpQ.pop_front();
        const bool first = m_inflight.empty();
        if (first)
            m_rx.clear();
        if (!writeTask(t)) {
            m_pumpQ.push_front(std::move(t));
            if (isTransportOpen() && (!m_queue.empty() || !m_pumpQ.empty()))
                QTimer::singleShot(50, this, &ScpiClient::pump);
            return;
        }
        if (!t.wantsReply) {
            finishSet(t); // handed to the port: done (may queue a UI error check)
            continue;
        }
        m_inflight.push_back(std::move(t));
        if (first)
            m_timer.start(taskTimeoutMs(m_inflight.front()));
    }
    // A non-quiet pump set may have queued an error check with nothing in
    // flight: start it now.
    if (m_inflight.empty() && !m_queue.empty())
        pump();
}

void ScpiClient::onBytesWritten(qint64 bytes)
{
    m_wireDone += bytes;
    alive();
    if (!isTransportOpen() || m_inflight.empty())
        return;
    const Task &h = m_inflight.front();
    if (h.fromUi && !h.wantsReply && m_wireDone >= h.writeEnd)
        finishCurrent(); // UI set command: done once it is on the wire
}

void ScpiClient::onReadyRead()
{
    const QByteArray in = m_port.readAll();
    if (!in.isEmpty()) {
        m_lastRx.start();
        alive();
    }
    m_rx += in;
    processRx(!in.isEmpty());
}

void ScpiClient::processRx(bool gotBytes)
{
    if (m_resync) {
        if (scanResync()) {
            m_resync = false;
            m_resyncSlow = false;
            m_resyncTimer.stop();
            m_rx.clear();
            const qint64 w = writeWire(QByteArrayLiteral("*ESE 0\n"));
            if (w >= 0)
                m_wireQueued += w;
            emit traffic(QStringLiteral(". resync done, link clean"));
            emit resynced();
            pump();
        } else {
            boundRx();
        }
        return;
    }
    // Progress-based timeout: a long block that keeps arriving never times
    // out, only a silent link does.
    if (gotBytes && !m_inflight.empty() && m_timer.isActive())
        m_timer.start(taskTimeoutMs(m_inflight.front()));
    for (;;) {
        if (!m_inflight.empty() && m_inflight.front().isRaw) {
            if (!tryReadBlock()) {
                boundRx();
                return; // block header/body still arriving
            }
            continue;    // block consumed, the head moved on
        }
        // A block where a text line is due: the replies are shifted (a lost
        // or extra line upstream). Resync rather than split the block into
        // garbage lines for the tasks behind.
        if (!m_inflight.empty() && m_rx.size() >= 2 && m_rx.at(0) == '#'
            && m_rx.at(1) >= '1' && m_rx.at(1) <= '9') {
            desyncResync(m_inflight.front().cmd, "block for a text query");
            return;
        }
        const int nl = m_rx.indexOf('\n');
        if (nl < 0) {
            boundRx();
            return;
        }
        QByteArray raw = m_rx.left(nl);
        m_rx.remove(0, nl + 1);
        if (raw.endsWith('\r'))
            raw.chop(1);
        const QString line = QString::fromUtf8(raw).trimmed();
        if (line.isEmpty())
            continue;

        if (m_inflight.empty()) {
            emit traffic(QStringLiteral("<- ") + line + QStringLiteral("  (unsolicited)"));
            continue;
        }
        // A copy: a response slot may submit, drop or even close the link.
        const Task cur = m_inflight.front();
        if (cur.isErrCheck && !cur.drainFor.isEmpty()) {
            const int code = line.section(QLatin1Char(','), 0, 0).toInt();
            if (code != 0) {
                emit traffic(QStringLiteral(". %1 NAN, pump-side SYST:ERR %2")
                                 .arg(cur.drainFor, line));
                if (++m_errDrain < 8)
                    drainAfterQuietNan(cur.drainFor);
            }
            finishCurrent();
        } else if (cur.isErrCheck) {
            const int code = line.section(QLatin1Char(','), 0, 0).toInt();
            if (code != 0) {
                emit traffic(QStringLiteral("! SYST:ERR ") + line);
                emit scpiError(line, cur.errFor);
                if (++m_errDrain < 8) {
                    Task e;
                    e.cmd = QStringLiteral("SYST:ERR?");
                    e.wantsReply = true;
                    e.isErrCheck = true;
                    e.errFor = cur.errFor;
                    m_queue.push_front(std::move(e));
                }
            }
            finishCurrent();
        } else if (cur.wantsReply) {
            if (!cur.quiet)
                emit traffic(QStringLiteral("<- ") + line);
            emit response(cur.cookie, cur.cmd, line);
            if (cur.quiet && line == QLatin1String("NAN"))
                drainAfterQuietNan(cur.cmd);
            m_replyBytes = raw.size() + 1;
            finishCurrent();
        } else {
            emit traffic(QStringLiteral("<- ") + line + QStringLiteral("  (unexpected)"));
        }
    }
}

void ScpiClient::onTimeout()
{
    if (m_inflight.empty())
        return;
    const Task head = m_inflight.front();
    QString partial;
    if (!m_rx.isEmpty()) {
        partial = head.isRaw ? QStringLiteral("  (partial: %1 B)").arg(m_rx.size())
                             : QStringLiteral("  (partial: %1)")
                                   .arg(QString::fromUtf8(m_rx.trimmed()));
    }
    const int more = int(m_inflight.size()) - 1;
    emit traffic(QStringLiteral("! timeout %1 ms: %2%3%4")
                     .arg(taskTimeoutMs(head))
                     .arg(head.cmd, partial,
                          more > 0 ? QStringLiteral("  (%1 more in flight dropped)").arg(more)
                                   : QString()));
    // Replies behind a lost one cannot be matched any more: drop them all,
    // then resync so their late answers never pair with newer tasks.
    m_resyncSlow = hasSlowQueryInFlight();
    if (m_timing)
        timingDone(head, -1);
    m_inflight.clear();
    m_rx.clear();
    finishSet(head);
    startResync();
}

// More waiting than any reply holds, and no end of it: a meter in another mode or a noisy link
// that streams without LF. Dropped, so the buffer (and each scan of it for the LF) stays within
// kMaxRx instead of growing with the stream.
void ScpiClient::boundRx()
{
    if (m_rx.size() <= kMaxRx)
        return;
    emit traffic(QStringLiteral("! %1 bytes without a reply end: dropped").arg(m_rx.size()));
    if (m_resync || m_inflight.empty())
        m_rx.clear(); // nothing to fail: a resync keeps probing, unsolicited bytes just go
    else
        desyncResync(m_inflight.front().cmd, "no reply end");
}

void ScpiClient::desyncResync(const QString &cmd, const char *why)
{
    emit traffic(QStringLiteral("! desync on %1 (%2): %3 in flight dropped")
                     .arg(cmd, QLatin1String(why))
                     .arg(m_inflight.size()));
    m_timer.stop();
    m_resyncSlow = false;
    m_inflight.clear();
    m_rx.clear();
    startResync();
}

void ScpiClient::startResync()
{
    m_setWaitMs = 0;
    if (m_closing)
        return; // nothing after the leave's OFF: the port closes anyway
    m_resync = true;
    m_resyncSilent = 0;
    emit traffic(QStringLiteral(". resync: holding the queues until the link is clean"));
    sendResyncProbe();
}

void ScpiClient::sendResyncProbe()
{
    m_resyncTok = m_resyncTok >= 254 ? 171 : m_resyncTok + 1;
    m_resyncHits = 0;
    m_probeClock.start();
    const QByteArray probe = QStringLiteral("*ESE %1\n*ESE?\n*ESE?\n")
                                 .arg(m_resyncTok)
                                 .toLatin1();
    const qint64 written = writeWire(probe);
    if (written < 0) {
        emit traffic(QStringLiteral("! write failed: %1").arg(transportError()));
        writeFailed(); // also probes again next tick
    } else {
        m_wireQueued += written;
    }
    m_resyncTimer.start(3000);
}

bool ScpiClient::scanResync()
{
    const QByteArray tok = QByteArray::number(m_resyncTok);
    for (;;) {
        const int nl = m_rx.indexOf('\n');
        if (nl < 0)
            return false; // a partial line stays for the next read
        const QByteArray line = m_rx.left(nl).trimmed();
        m_rx.remove(0, nl + 1);
        if (line.isEmpty())
            continue;
        if (line == tok) {
            if (++m_resyncHits >= 2)
                return true;
        } else {
            m_resyncHits = 0;
        }
    }
}

// Consume one IEEE-488.2 definite-length block for the head raw task:
// '#' <d> <d decimal length digits> <length bytes> <LF>. Returns false
// while the block is still arriving (bytes kept in m_rx); on completion
// the task is finished and true is returned.
bool ScpiClient::tryReadBlock()
{
    const Task cur = m_inflight.front(); // a copy, see onReadyRead
    if (m_rx.isEmpty())
        return false;
    if (m_rx.at(0) != '#') {
        // A text answer instead of a block, such as NAN when a channel
        // switch released the lease mid-cycle.
        // Wait for its LF, consume exactly that line and hand the caller an
        // empty block, so the cycle goes on (empty = frame skipped) and the
        // tail of the line cannot leak into the next task.
        const int lf = m_rx.indexOf('\n');
        if (lf < 0)
            return false;
        const QString line = QString::fromUtf8(m_rx.left(lf)).trimmed();
        if (line != QLatin1String("NAN")) {
            // Only NAN is a real text answer to WAV:DATA?. Anything else is
            // the reply of another query: the stream is shifted.
            desyncResync(cur.cmd, "text for a block query");
            return false;
        }
        m_rx.remove(0, lf + 1);
        emit traffic(QStringLiteral(". %1 answered %2, no block").arg(cur.cmd, line));
        emit rawResponse(cur.cookie, cur.cmd, QByteArray());
        if (cur.quiet && line == QLatin1String("NAN"))
            drainAfterQuietNan(cur.cmd);
        finishCurrent();
        return true;
    }
    if (m_rx.size() < 2)
        return false;
    const int digits = m_rx.at(1) - '0';
    if (digits < 1 || digits > 9) {
        desyncResync(cur.cmd, "bad block digit count");
        return false;
    }
    if (m_rx.size() < 2 + digits)
        return false;
    bool ok = false;
    const qint64 len = m_rx.mid(2, digits).toLongLong(&ok);
    if (!ok || len < 0 || len > kMaxBlock) {
        desyncResync(cur.cmd, "bad block length");
        return false;
    }
    if (m_rx.size() < 2 + digits + len + 1)
        return false; // data (plus trailing LF) still in flight
    const QByteArray data = m_rx.mid(2 + digits, int(len));
    m_rx.remove(0, 2 + digits + int(len) + 1);
    if (!cur.quiet)
        emit traffic(QStringLiteral("<- #%1 bytes").arg(len));
    emit rawResponse(cur.cookie, cur.cmd, data);
    m_replyBytes = 2 + digits + len + 1;
    finishCurrent();
    return true;
}

void ScpiClient::drainAfterQuietNan(const QString &cmd)
{
    Task e;
    e.cmd = QStringLiteral("SYST:ERR?");
    e.wantsReply = true;
    e.isErrCheck = true;
    e.quiet = true;
    e.drainFor = cmd;
    m_queue.push_front(std::move(e));
}

void ScpiClient::finishSet(const Task &done)
{
    if (done.closeAfter) {
        // Written: the meter restarts its USB link. Close this link (not a newer one) so
        // Reconnect finds the new one even where the OS keeps the old port open.
        const unsigned gen = m_openGen;
        QTimer::singleShot(300, this, [this, gen] {
            if (gen == m_openGen && isTransportOpen())
                closePort();
        });
        return;
    }
    // Follow plain set commands with an error check, ahead of anything the
    // UI queued meanwhile, so a non-zero SYST:ERR? is attributable. Quiet
    // (pump) tasks opt out - they run several times per second.
    if (m_autoErrCheck && !done.quiet && !done.isErrCheck
        && !done.cmd.contains(QLatin1Char('?'))) {
        Task e;
        e.cmd = QStringLiteral("SYST:ERR?");
        e.wantsReply = true;
        e.isErrCheck = true;
        e.errFor = done.cmd;
        m_queue.push_front(std::move(e));
    }
}

void ScpiClient::finishCurrent()
{
    m_timer.stop();
    const qint64 bytes = m_replyBytes;
    m_replyBytes = 0;
    if (!m_inflight.empty()) {
        const Task done = std::move(m_inflight.front());
        m_inflight.pop_front();
        if (m_timing)
            timingDone(done, bytes);
        finishSet(done);
        if (!m_inflight.empty())
            m_timer.start(taskTimeoutMs(m_inflight.front())); // the next reply's own timeout
    }
    pump();
}

void ScpiClient::setTiming(bool on)
{
    m_timing = on;
    if (!on) {
        m_timingTimer.stop();
        return;
    }
    m_clock.start();
    m_periodUs = 0;
    m_timingTimer.setInterval(2000);
    connect(&m_timingTimer, &QTimer::timeout, this, &ScpiClient::timingReport, Qt::UniqueConnection);
    m_timingTimer.start();
}

void ScpiClient::timingDone(const Task &t, qint64 bytes)
{
    if (t.writtenUs < 0)
        return;
    const qint64 now = m_clock.nsecsElapsed() / 1000;
    // Pipelined replies come in order: a reply's own time starts when the one before it ended.
    const qint64 own = now - qMax(t.writtenUs, m_lastDoneUs);
    const qint64 wait = t.queuedUs >= 0 ? t.writtenUs - t.queuedUs : 0;
    m_lastDoneUs = now;
    QString name = t.cmd.section(QLatin1Char(' '), 0, 0).toUpper();
    if (t.isErrCheck)
        name = QStringLiteral("SYST:ERR?");
    TimingStat &st = m_stats[(t.fromUi ? QStringLiteral("ui   ") : QStringLiteral("pump ")) + name];
    ++st.n;
    if (bytes < 0) {
        ++st.timeouts;
        bytes = 0;
    }
    st.waitUs += wait;
    st.waitMaxUs = qMax(st.waitMaxUs, wait);
    st.ownUs += own;
    st.ownMaxUs = qMax(st.ownMaxUs, own);
    st.bytes += bytes;
}

void ScpiClient::timingReport()
{
    const qint64 now = m_clock.nsecsElapsed() / 1000;
    const qint64 span = qMax<qint64>(1, now - m_periodUs);
    m_periodUs = now;
    if (m_stats.empty())
        return;
    qint64 busy = 0, bytes = 0;
    for (const auto &kv : m_stats) {
        busy += kv.second.ownUs;
        bytes += kv.second.bytes;
    }
    std::fprintf(stderr,
                 "[timing] link %.1f s: busy %d%%, %.1f KB/s, depth %d, queued ui %d pump %d\n"
                 "[timing]   lane cmd                     n  wait avg/max ms  reply avg/max ms   KB/s\n",
                 span / 1e6, int(std::min<qint64>(100, 100 * busy / span)), bytes * 1e3 / span, m_depth,
                 int(m_queue.size()), int(m_pumpQ.size()));
    for (const auto &kv : m_stats) {
        const TimingStat &st = kv.second;
        std::fprintf(stderr, "[timing]   %-28s %4d  %7.1f %7.1f  %7.1f %7.1f  %6.1f%s\n",
                     kv.first.toLocal8Bit().constData(), st.n, st.waitUs / 1e3 / st.n, st.waitMaxUs / 1e3,
                     st.ownUs / 1e3 / st.n, st.ownMaxUs / 1e3, st.bytes * 1e3 / span,
                     st.timeouts ? QStringLiteral("  %1 timeout(s)").arg(st.timeouts).toLocal8Bit().constData()
                                 : "");
    }
    m_stats.clear();
}
