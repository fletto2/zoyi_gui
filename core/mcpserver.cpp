#include "core/mcpserver.h"

#include "core/scpiclient.h"
#include "core/version.h"

#include <QBuffer>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaObject>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <cmath>
#include <memory>

namespace {

// Same order as the meter's DMM function index (SYST:DMM:RES? field 1) and the DMM page.
struct DmmFunction {
    const char *name, *label, *conf, *unit;
};
constexpr DmmFunction kDmm[] = {
    {"dc_volts", "V DC", "CONF:VOLT:DC", "V"},
    {"ac_volts", "V AC", "CONF:VOLT:AC", "V"},
    {"resistance", "Ohm", "CONF:RES", "Ohm"},
    {"continuity", "Continuity", "CONF:CONT", "Ohm"},
    {"diode", "Diode", "CONF:DIOD", "V"},
    {"capacitance", "Capacitance", "CONF:CAP", "F"},
    {"dc_amps", "A DC", "CONF:CURR:DC", "A"},
    {"ac_amps", "A AC", "CONF:CURR:AC", "A"},
    {"dc_millivolts", "mV DC", "CONF:MVOL:DC", "V"},
    {"ac_millivolts", "mV AC", "CONF:MVOL:AC", "V"},
    {"dc_milliamps", "mA DC", "CONF:MCUR:DC", "A"},
    {"ac_milliamps", "mA AC", "CONF:MCUR:AC", "A"},
    {"temperature", "Temperature", "CONF:TEMP", "degC"},
};
constexpr int kDmmCount = int(sizeof kDmm / sizeof *kDmm);
// DataStatus order (OpenOSC include/openosc/data/status.hpp).
const char *const kHealth[] = {"ok", "no_data", "busy", "bad_argument", "unsupported",
                               "bad_packet", "overload", "stale", "io_error", "timeout",
                               "overflow", "hardware_error", "uncalibrated", "no_space", "no_reading"};
constexpr int kHealthCount = int(sizeof kHealth / sizeof *kHealth);

const char *measUnit(meas::Kind k)
{
    switch (k) {
    case meas::Freq: case meas::Fc: return "Hz";
    case meas::Period: return "s";
    case meas::Duty: return "%";
    case meas::Pulses: return "";
    default: return "V";
    }
}

// OpenOSC's Header::matches: each node any length from its uppercase short form to its long
// form, case-insensitive. nodes > 0: only the first nodes of `actual` (a prefix match).
bool headerIs(const QString &actual, const char *pattern, int nodes = 0)
{
    QStringList a = actual.split(QLatin1Char(':'), Qt::KeepEmptyParts);
    while (!a.isEmpty() && a.first().isEmpty())
        a.removeFirst(); // a leading ':'
    const QStringList p = QString::fromLatin1(pattern).split(QLatin1Char(':'));
    if (nodes > 0 && a.size() > p.size())
        a = a.mid(0, p.size());
    if (a.size() != p.size())
        return false;
    for (int i = 0; i < p.size(); ++i) {
        const QString &n = p.at(i), &h = a.at(i);
        int minimum = 0;
        for (int k = 0; k < n.size(); ++k)
            if (!n.at(k).isLower())
                minimum = k + 1;
        if (h.size() < minimum || h.size() > n.size() || n.left(h.size()).compare(h, Qt::CaseInsensitive))
            return false;
    }
    return true;
}

// The command's header without a trailing '?'.
QString headerOf(const QString &cmd, bool *query)
{
    QString h = cmd.trimmed().section(QRegularExpression(QStringLiteral("\\s")), 0, 0);
    *query = h.endsWith(QLatin1Char('?'));
    if (*query)
        h.chop(1);
    return h;
}

// Replies that are IEEE 488.2 blocks: read as text they would desync the link.
bool blockQuery(const QString &cmd)
{
    static const char *const kBlocks[] = {"DISPlay:DATA", "HCOPy:DATA", "SOURce:ARBitrary:DATA",
                                          "WAVeform:DATA", "WAVeform:SPECtrum", "WAVeform:FRAMe",
                                          "WAVeform:ENVelope", "WAVeform:VIEW", "BODE:DATA",
                                          "MMEMory:DATA", "DECode:DATA"};
    bool query = false;
    const QString h = headerOf(cmd, &query);
    for (const char *b : kBlocks)
        if (headerIs(h, b))
            return true;
    return false;
}

// Commands the generic tools refuse: firmware install, Recovery, the link-level state the window
// owns (mode, parallel session) and the waveform window the scope view sets.
QString refused(const QString &cmd)
{
    for (const QChar c : cmd)
        if (c.unicode() < 0x20 || c.unicode() >= 0x7f || c == QLatin1Char(';'))
            return QStringLiteral("Send exactly one command: printable ASCII, no ';' or control characters.");
    bool query = false;
    const QString h = headerOf(cmd, &query);
    if (headerIs(h, "SYSTem:RECovery", 1) || headerIs(h, "MMEMory:UPLoad", 1))
        return QStringLiteral("Firmware install and Recovery are not available over MCP.");
    if (query)
        return QString();
    if (headerIs(h, "SYSTem:MODE"))
        return QStringLiteral("Use the set_mode tool to change the meter mode.");
    if (headerIs(h, "SYSTem:PARallel"))
        return QStringLiteral("The parallel session is managed by the app (More > Keep the link on mode changes).");
    if (headerIs(h, "SYSTem:KEY")) {
        const QString key = cmd.trimmed().section(QRegularExpression(QStringLiteral("\\s")), 1).section(QLatin1Char(','), 0, 0).trimmed().toUpper();
        if (key == QLatin1String("MODE") || key == QLatin1String("REL"))
            return QStringLiteral("SYST:KEY MODE and REL are refused (use set_mode; REL held can power the meter off).");
    }
    for (const char *w : {"WAVeform:SOURce", "WAVeform:STARt", "WAVeform:STOP", "WAVeform:POINts",
                          "WAVeform:MODE", "WAVeform:FORMat"})
        if (headerIs(h, w, 1))
            return QStringLiteral("The app's scope view owns the waveform transfer settings.");
    return QString();
}

QJsonObject textResult(const QString &text, bool error = false)
{
    QJsonObject r{{QStringLiteral("content"),
                   QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                          {QStringLiteral("text"), text}}}}};
    if (error)
        r.insert(QStringLiteral("isError"), true);
    return r;
}

QJsonObject jsonResult(const QJsonObject &value)
{
    return textResult(QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Indented)));
}

QJsonValue number(double v)
{
    return std::isfinite(v) ? QJsonValue(v) : QJsonValue(QJsonValue::Null);
}

QJsonObject rpcResult(const QJsonValue &id, const QJsonObject &result)
{
    return {{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id},
            {QStringLiteral("result"), result}};
}

QJsonObject rpcError(const QJsonValue &id, int code, const QString &message)
{
    return {{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id},
            {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), code},
                                                  {QStringLiteral("message"), message}}}};
}

QJsonObject schema(const QJsonObject &properties = {}, const QStringList &required = {})
{
    QJsonObject s{{QStringLiteral("type"), QStringLiteral("object")},
                  {QStringLiteral("properties"), properties}};
    if (!required.isEmpty())
        s.insert(QStringLiteral("required"), QJsonArray::fromStringList(required));
    return s;
}

QJsonObject tool(const char *name, const char *title, const QString &description,
                 const QJsonObject &input, bool readOnly)
{
    return {{QStringLiteral("name"), QLatin1String(name)},
            {QStringLiteral("title"), QLatin1String(title)},
            {QStringLiteral("description"), description},
            {QStringLiteral("inputSchema"), input},
            {QStringLiteral("annotations"), QJsonObject{{QStringLiteral("readOnlyHint"), readOnly}}}};
}

// Host and Origin must name this machine (DNS rebinding, browser pages).
bool localName(QString host)
{
    host = host.trimmed().toLower();
    if (host.startsWith(QLatin1String("http://")))
        host = host.mid(7);
    else if (host.startsWith(QLatin1String("https://")))
        host = host.mid(8);
    if (host.startsWith(QLatin1Char('['))) {
        const int end = host.indexOf(QLatin1Char(']'));
        return end > 0 && host.mid(1, end - 1) == QLatin1String("::1");
    }
    host = host.section(QLatin1Char(':'), 0, 0);
    return host == QLatin1String("127.0.0.1") || host == QLatin1String("localhost");
}

QByteArray reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 431: return "Request Header Fields Too Large";
    default: return "Error";
    }
}

constexpr int kMaxHeader = 16 * 1024;
constexpr int kMaxBody = 1024 * 1024;
constexpr int kMaxBuffered = kMaxHeader + 4 + kMaxBody; // one whole request waiting
constexpr int kMaxBatch = 64; // messages in one batch: each tool call takes a timer and queue entries
constexpr int kMaxBlock = 512 * 1024; // binary replies returned as base64
constexpr int kMaxLogS = 45;          // dmm_log: under the common 60 s client request timeout

} // namespace

McpServer::McpServer(McpHost *host, ScpiClient *client, QObject *parent)
    : QObject(parent), m_host(host), m_client(client)
{
}

McpServer::~McpServer()
{
    stop();
}

bool McpServer::start(quint16 port, QString *why)
{
    stop();
    for (const QHostAddress &address : {QHostAddress(QHostAddress::LocalHost),
                                        QHostAddress(QHostAddress::LocalHostIPv6)}) {
        auto *server = new QTcpServer(this);
        if (!server->listen(address, port)) {
            // ::1 may be missing (IPv6 off): 127.0.0.1 alone is enough.
            if (m_servers.isEmpty() && why)
                *why = server->errorString();
            delete server;
            if (m_servers.isEmpty())
                return false;
            continue;
        }
        connect(server, &QTcpServer::newConnection, this, &McpServer::onConnection);
        m_servers.append(server);
    }
    m_port = port;
    m_session = QByteArray::number(QRandomGenerator::global()->generate64(), 16);
    return true;
}

void McpServer::stop()
{
    ++m_gen; // running tool chains end at their next step
    for (QTcpServer *s : m_servers)
        s->close();
    qDeleteAll(m_servers);
    m_servers.clear();
    const auto sockets = m_conns.keys();
    m_conns.clear();
    for (QTcpSocket *s : sockets) {
        s->disconnect(this);
        s->abort();
        s->deleteLater();
    }
    onLinkDown(); // pending tool calls finish with an error
}

bool McpServer::running() const
{
    return !m_servers.isEmpty();
}

QString McpServer::url() const
{
    return QStringLiteral("http://127.0.0.1:%1/mcp").arg(m_port);
}

void McpServer::onConnection()
{
    auto *server = qobject_cast<QTcpServer *>(sender());
    while (server && server->hasPendingConnections()) {
        QTcpSocket *socket = server->nextPendingConnection();
        socket->setParent(this);
        m_conns.insert(socket, Conn());
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] { onReadable(socket); });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
            m_conns.remove(socket);
            socket->deleteLater();
        });
    }
}

void McpServer::onReadable(QTcpSocket *socket)
{
    auto it = m_conns.find(socket);
    if (it == m_conns.end())
        return;
    it->buffer += socket->readAll();
    processBuffer(socket);
    // What still waits is at most one whole request. A client that keeps sending behind an
    // unanswered one (or after a refusal) is dropped: the buffer never grows without bound.
    it = m_conns.find(socket);
    if (it == m_conns.end() || it->buffer.size() <= kMaxBuffered)
        return;
    m_conns.erase(it);
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
    emit log(QStringLiteral("! MCP: dropped a client with more than %1 bytes waiting").arg(kMaxBuffered));
}

void McpServer::processBuffer(QTcpSocket *socket)
{
    auto it = m_conns.find(socket);
    if (it == m_conns.end() || it->busy)
        return;
    if (socket->state() != QAbstractSocket::ConnectedState)
        return; // closing after a refusal: what is left in the buffer gets no second answer
    QByteArray &buf = it->buffer;
    const int headerEnd = buf.indexOf("\r\n\r\n");
    // Too long with its end in the buffer as well as without it.
    // (+ 3: a header of exactly the limit whose last three end bytes are still to come.)
    if (headerEnd > kMaxHeader || (headerEnd < 0 && buf.size() > kMaxHeader + 3)) {
        it->closeAfter = true;
        respond(socket, 431, QByteArray(), "text/plain");
        return;
    }
    if (headerEnd < 0)
        return;
    const QList<QByteArray> lines = buf.left(headerEnd).split('\n');
    const QList<QByteArray> request = lines.value(0).trimmed().split(' ');
    QHash<QByteArray, QByteArray> headers;
    for (int i = 1; i < lines.size(); ++i) {
        const int colon = lines.at(i).indexOf(':');
        if (colon > 0)
            headers.insert(lines.at(i).left(colon).trimmed().toLower(), lines.at(i).mid(colon + 1).trimmed());
    }
    bool okLength = true;
    const qint64 length = headers.value("content-length", "0").toLongLong(&okLength);
    if (!okLength || length < 0 || length > kMaxBody) {
        it->closeAfter = true;
        respond(socket, 413, QByteArray(), "text/plain");
        return;
    }
    if (buf.size() < headerEnd + 4 + length)
        return; // the rest of the body is still coming
    const QByteArray body = buf.mid(headerEnd + 4, int(length));
    buf.remove(0, headerEnd + 4 + int(length));

    const QByteArray method = request.value(0), version = request.value(2);
    const QByteArray path = request.value(1).split('?').value(0);
    it->closeAfter = version == "HTTP/1.0" || headers.value("connection").toLower() == "close";
    it->busy = true;
    if ((headers.contains("host") && !localName(QString::fromLatin1(headers.value("host"))))
        || (headers.contains("origin") && !localName(QString::fromLatin1(headers.value("origin"))))) {
        emit log(QStringLiteral("! MCP: refused a request from %1")
                     .arg(QString::fromLatin1(headers.value("origin", headers.value("host")))));
        respond(socket, 403, QByteArray(), "text/plain");
        return;
    }
    if (path != "/mcp" && path != "/") {
        respond(socket, 404, QByteArray(), "text/plain");
        return;
    }
    if (method != "POST") {
        // No server-to-client stream and no session teardown: JSON responses only.
        respond(socket, 405, QByteArray(), "text/plain", {"Allow: POST"});
        return;
    }
    handleBody(socket, body);
}

void McpServer::respond(QTcpSocket *socket, int status, const QByteArray &body, const QByteArray &type,
                        const QList<QByteArray> &extra)
{
    auto it = m_conns.find(socket);
    if (it == m_conns.end())
        return; // the client went away meanwhile
    QByteArray out = "HTTP/1.1 " + QByteArray::number(status) + ' ' + reason(status) + "\r\n";
    if (!body.isEmpty())
        out += "Content-Type: " + type + "\r\n";
    out += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    for (const QByteArray &h : extra)
        out += h + "\r\n";
    out += it->closeAfter ? "Connection: close\r\n\r\n" : "Connection: keep-alive\r\n\r\n";
    out += body;
    socket->write(out);
    it->busy = false;
    if (it->closeAfter) {
        socket->disconnectFromHost();
        return;
    }
    QPointer<QTcpSocket> guard(socket);
    QTimer::singleShot(0, this, [this, guard] {
        if (guard)
            processBuffer(guard);
    });
}

void McpServer::handleBody(QTcpSocket *socket, const QByteArray &body)
{
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &error);
    if (error.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray())) {
        respond(socket, 400, QJsonDocument(rpcError(QJsonValue::Null, -32700, QStringLiteral("Parse error")))
                                 .toJson(QJsonDocument::Compact));
        return;
    }
    QPointer<QTcpSocket> guard(socket);
    QList<QByteArray> extra{"Mcp-Session-Id: " + m_session};
    if (doc.isObject()) {
        handleMessage(doc.object(), [this, guard, extra](const QJsonValue &response) {
            if (!guard)
                return;
            if (response.isUndefined())
                respond(guard, 202, QByteArray(), "text/plain", extra);
            else
                respond(guard, 200, QJsonDocument(response.toObject()).toJson(QJsonDocument::Compact),
                        "application/json", extra);
        });
        return;
    }
    // A batch (protocol 2025-03-26): answered once every message is.
    const QJsonArray batch = doc.array();
    if (batch.isEmpty()) {
        respond(socket, 400, QJsonDocument(rpcError(QJsonValue::Null, -32600, QStringLiteral("Empty batch")))
                                 .toJson(QJsonDocument::Compact));
        return;
    }
    if (batch.size() > kMaxBatch) {
        respond(socket, 400, QJsonDocument(rpcError(QJsonValue::Null, -32600, QStringLiteral("Batch too large")))
                                 .toJson(QJsonDocument::Compact));
        return;
    }
    auto results = std::make_shared<QVector<QJsonValue>>(batch.size());
    auto left = std::make_shared<int>(batch.size());
    for (int i = 0; i < batch.size(); ++i) {
        handleMessage(batch.at(i).toObject(), [this, guard, extra, results, left, i](const QJsonValue &response) {
            (*results)[i] = response;
            if (--*left || !guard)
                return;
            QJsonArray out;
            for (const QJsonValue &r : *results)
                if (!r.isUndefined())
                    out.append(r);
            if (out.isEmpty())
                respond(guard, 202, QByteArray(), "text/plain", extra);
            else
                respond(guard, 200, QJsonDocument(out).toJson(QJsonDocument::Compact), "application/json", extra);
        });
    }
}

void McpServer::handleMessage(const QJsonObject &message, const Done &done)
{
    const QString method = message.value(QStringLiteral("method")).toString();
    if (method.isEmpty()) {
        done(QJsonValue(QJsonValue::Undefined)); // a response or junk: nothing to answer
        return;
    }
    if (!message.contains(QStringLiteral("id"))) {
        done(QJsonValue(QJsonValue::Undefined)); // a notification (initialized, cancelled, ...)
        return;
    }
    const QJsonValue id = message.value(QStringLiteral("id"));
    const QJsonObject params = message.value(QStringLiteral("params")).toObject();
    if (method == QLatin1String("initialize")) {
        static const QStringList versions{QStringLiteral("2025-06-18"), QStringLiteral("2025-03-26"),
                                          QStringLiteral("2024-11-05")};
        const QString asked = params.value(QStringLiteral("protocolVersion")).toString();
        emit log(QStringLiteral(". MCP: %1 connected")
                     .arg(params.value(QStringLiteral("clientInfo")).toObject()
                              .value(QStringLiteral("name")).toString(QStringLiteral("a client"))));
        done(rpcResult(id, {
            {QStringLiteral("protocolVersion"), versions.contains(asked) ? asked : versions.first()},
            {QStringLiteral("capabilities"),
             QJsonObject{{QStringLiteral("tools"), QJsonObject{{QStringLiteral("listChanged"), false}}}}},
            {QStringLiteral("serverInfo"),
             QJsonObject{{QStringLiteral("name"), QStringLiteral("zoyi_gui")},
                         {QStringLiteral("title"), QStringLiteral("Zoyi GUI")},
                         {QStringLiteral("version"), QStringLiteral(ZOYI_GUI_VERSION)}}},
            {QStringLiteral("instructions"),
             QStringLiteral("Controls a ZOYI ZT702S/ZT703S/ZT706S running OpenOSC through the Zoyi GUI app, which "
                            "holds the USB link. Call get_status first. The meter is in one mode at a time "
                            "(scope, dmm, generator): set_mode changes it. dmm_* tools need DMM mode, "
                            "scope_measurements needs scope mode. scpi_query and scpi_command reach any other "
                            "OpenOSC SCPI command.")},
        }));
    } else if (method == QLatin1String("ping")) {
        done(rpcResult(id, {}));
    } else if (method == QLatin1String("tools/list")) {
        done(rpcResult(id, toolList()));
    } else if (method == QLatin1String("tools/call")) {
        const QString name = params.value(QStringLiteral("name")).toString();
        bool known = false;
        for (const QJsonValue &t : toolList().value(QStringLiteral("tools")).toArray())
            known = known || t.toObject().value(QStringLiteral("name")).toString() == name;
        if (!known) {
            done(rpcError(id, -32602, QStringLiteral("Unknown tool: %1").arg(name)));
            return;
        }
        if (!name.startsWith(QLatin1String("scpi_"))) // those log their command
            emit log(QStringLiteral(". MCP: %1").arg(name));
        callTool(name, params.value(QStringLiteral("arguments")).toObject(),
                 [done, id](const QJsonObject &result) { done(rpcResult(id, result)); });
    } else {
        done(rpcError(id, -32601, QStringLiteral("Method not found: %1").arg(method)));
    }
}

QJsonObject McpServer::toolList() const
{
    QJsonArray functions;
    for (const DmmFunction &f : kDmm)
        functions.append(QLatin1String(f.name));
    const auto str = [](const QString &description) {
        return QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                           {QStringLiteral("description"), description}};
    };
    QJsonObject mode = str(QStringLiteral("scope, dmm or generator"));
    mode.insert(QStringLiteral("enum"), QJsonArray{QStringLiteral("scope"), QStringLiteral("dmm"),
                                                   QStringLiteral("generator")});
    QJsonObject function = str(QStringLiteral("The multimeter function"));
    function.insert(QStringLiteral("enum"), functions);
    const QJsonObject channel{{QStringLiteral("type"), QStringLiteral("integer")},
                              {QStringLiteral("enum"), QJsonArray{1, 2}},
                              {QStringLiteral("description"), QStringLiteral("1 or 2; both when omitted")}};
    const QJsonObject seconds{{QStringLiteral("type"), QStringLiteral("number")},
                              {QStringLiteral("minimum"), 1}, {QStringLiteral("maximum"), kMaxLogS},
                              {QStringLiteral("description"),
                               QStringLiteral("How long to log, 1 to %1 s (default 10)").arg(kMaxLogS)}};
    const QJsonObject interval{{QStringLiteral("type"), QStringLiteral("integer")},
                               {QStringLiteral("minimum"), 200}, {QStringLiteral("maximum"), 10000},
                               {QStringLiteral("description"),
                                QStringLiteral("Time between readings in ms, 200 to 10000 (default 500)")}};
    const QJsonObject command = str(QStringLiteral("One OpenOSC SCPI command"));
    return {{QStringLiteral("tools"), QJsonArray{
        tool("get_status", "Status",
             QStringLiteral("Link state, serial port, firmware identification and the meter's current mode."),
             schema(), true),
        tool("set_mode", "Set mode",
             QStringLiteral("Switch the meter to scope, dmm or generator mode and wait until it is there (for dmm, until its first reading). Without "
                            "the parallel session the meter restarts its USB link, which takes a few seconds."),
             schema({{QStringLiteral("mode"), mode}}, {QStringLiteral("mode")}), false),
        tool("dmm_read", "Read multimeter",
             QStringLiteral("The multimeter's current reading: function, value in SI units (null when there is "
                            "none, e.g. overload), unit, status, range, hold and relative. Needs DMM mode."),
             schema(), true),
        tool("dmm_set_function", "Set multimeter function",
             QStringLiteral("Select the multimeter function and wait for its first reading. Needs DMM mode. The "
                            "probes must be in the matching jacks (the meter does not check)."),
             schema({{QStringLiteral("function"), function}}, {QStringLiteral("function")}), false),
        tool("dmm_log", "Log multimeter readings",
             QStringLiteral("Record multimeter readings for a while and return them with their time, plus minimum, "
                            "maximum and mean. Only new readings are kept. Needs DMM mode."),
             schema({{QStringLiteral("seconds"), seconds}, {QStringLiteral("interval_ms"), interval}}), true),
        tool("scope_measurements", "Scope measurements",
             QStringLiteral("The measurements the app shows for the scope's screen window: frequency, period, "
                            "peak to peak, RMS, mean, min, max, duty cycle and more, in SI units. Needs scope mode "
                            "and a connected app window."),
             schema({{QStringLiteral("channel"), channel}}), true),
        tool("screenshot", "Screenshot",
             QStringLiteral("A PNG image of the meter's screen."), schema(), true),
        tool("scpi_query", "SCPI query",
             QStringLiteral("Send one SCPI query (ending in ?) and return the reply. Binary block replies "
                            "(DISP:DATA?, WAV:DATA?, ...) come back as base64. Firmware install and Recovery "
                            "are refused."),
             schema({{QStringLiteral("command"), command}}, {QStringLiteral("command")}), true),
        tool("scpi_command", "SCPI command",
             QStringLiteral("Send one SCPI set command (no reply) and return the meter's error queue entry "
                            "for it (0 = no error). Refused: firmware install, Recovery, SYST:MODE (use set_mode), "
                            "SYST:PAR and the waveform transfer settings WAV:SOUR/STAR/STOP/POIN/MODE/FORM, "
                            "which the app's scope view owns."),
             schema({{QStringLiteral("command"), command}}, {QStringLiteral("command")}), false),
    }}};
}

void McpServer::callTool(const QString &name, const QJsonObject &args, const Result &result)
{
    const McpHost::Status st = m_host->mcpStatus();
    if (name.startsWith(QLatin1String("scpi_"))) {
        const QString cmd = args.value(QStringLiteral("command")).toString().trimmed();
        const bool asQuery = name == QLatin1String("scpi_query");
        bool query = false;
        headerOf(cmd, &query);
        QString no = refused(cmd);
        if (cmd.isEmpty())
            no = QStringLiteral("No command.");
        else if (no.isEmpty() && asQuery != query)
            no = asQuery ? QStringLiteral("A query has '?' after its header: use scpi_command for set commands.")
                         : QStringLiteral("This is a query: use scpi_query.");
        if (!no.isEmpty()) {
            result(textResult(no, true));
            return;
        }
    }
    const bool needsLink = name != QLatin1String("get_status");
    if (needsLink && !st.online) {
        result(textResult(QStringLiteral("The meter is not connected: connect it in the app first."), true));
        return;
    }
    if (name == QLatin1String("get_status")) {
        const QString mode = st.mode == QLatin1String("SCOP") ? QStringLiteral("scope")
                             : st.mode == QLatin1String("DMM") ? QStringLiteral("dmm")
                             : st.mode == QLatin1String("GEN") ? QStringLiteral("generator")
                                                               : QString();
        result(jsonResult({{QStringLiteral("connected"), st.online},
                           {QStringLiteral("port"), st.port},
                           {QStringLiteral("identification"), st.idn},
                           {QStringLiteral("mode"), mode.isEmpty() ? QJsonValue() : QJsonValue(mode)},
                           {QStringLiteral("parallel_session"), st.parallel},
                           {QStringLiteral("app_version"), QStringLiteral(ZOYI_GUI_VERSION)}}));
    } else if (name == QLatin1String("set_mode")) {
        const QString m = args.value(QStringLiteral("mode")).toString();
        const QString want = m == QLatin1String("scope") ? QStringLiteral("SCOP")
                             : m == QLatin1String("dmm") ? QStringLiteral("DMM")
                             : m == QLatin1String("generator") ? QStringLiteral("GEN")
                                                               : QString();
        if (want.isEmpty()) {
            result(textResult(QStringLiteral("mode must be scope, dmm or generator"), true));
            return;
        }
        if (st.mode == want) {
            result(textResult(QStringLiteral("The meter is already in %1 mode.").arg(m)));
            return;
        }
        if (!st.parallel && !st.reconnect) {
            result(textResult(QStringLiteral("Turn on More > Auto reconnect in the app first: without the parallel "
                                             "session the meter restarts its USB link on a mode change."), true));
            return;
        }
        QString why;
        if (!m_host->mcpSwitchMode(want, &why)) {
            result(textResult(why, true));
            return;
        }
        waitMode(want, 60, m_gen, result); // 30 s: the DMM's power-on and a USB restart
    } else if (name == QLatin1String("dmm_read")) {
        QString why;
        if (!dmmReachable(&why)) {
            result(textResult(why, true));
            return;
        }
        dmmRead([result](bool ok, const QJsonObject &reading, const QString &problem) {
            result(ok ? jsonResult(reading) : textResult(problem, true));
        });
    } else if (name == QLatin1String("dmm_set_function")) {
        QString why;
        if (!dmmReachable(&why)) {
            result(textResult(why, true));
            return;
        }
        const QString f = args.value(QStringLiteral("function")).toString();
        int index = -1;
        for (int i = 0; i < kDmmCount; ++i)
            if (f == QLatin1String(kDmm[i].name))
                index = i;
        if (index < 0) {
            result(textResult(QStringLiteral("Unknown function: %1").arg(f), true));
            return;
        }
        // With the parallel session, unprefixed DMM commands follow the session's profile only.
        const QString conf = (st.parallel ? QStringLiteral("DMM:") : QString()) + QLatin1String(kDmm[index].conf);
        scpiSet(conf, [this, result, index](bool ok, const QString &err, const QByteArray &) {
            if (!ok || !err.startsWith(QLatin1Char('0'))) {
                result(textResult(ok ? QStringLiteral("The meter refused it: %1").arg(err) : err, true));
                return;
            }
            // Wait for a reading of the new function (switching takes up to a few seconds).
            auto tries = std::make_shared<int>(40);
            auto poll = std::make_shared<std::function<void()>>();
            const quint32 gen = m_gen;
            *poll = [this, result, index, tries, poll, gen] {
                if (gen != m_gen) {
                    *poll = nullptr;
                    result(textResult(QStringLiteral("The MCP server stopped."), true));
                    return;
                }
                dmmRead([this, result, index, tries, poll](bool got, const QJsonObject &reading, const QString &problem) {
                    const bool there = got && reading.value(QStringLiteral("function")).toString()
                                                  == QLatin1String(kDmm[index].name);
                    const QString health = reading.value(QStringLiteral("status")).toString();
                    if (there && (health == QLatin1String("ok") || health == QLatin1String("overload"))) {
                        *poll = nullptr; // the closure owns itself: break the cycle
                        result(jsonResult(reading));
                    } else if (--*tries <= 0 || !got) {
                        *poll = nullptr;
                        result(textResult(got ? QStringLiteral("Selected, but no reading of it after 10 s.")
                                              : problem, true));
                    } else {
                        QTimer::singleShot(250, this, [poll] { if (*poll) (*poll)(); });
                    }
                });
            };
            (*poll)();
        });
    } else if (name == QLatin1String("dmm_log")) {
        QString why;
        if (!dmmReachable(&why)) {
            result(textResult(why, true));
            return;
        }
        const double seconds = qBound(1.0, args.value(QStringLiteral("seconds")).toDouble(10), double(kMaxLogS));
        const int interval = qBound(200, args.value(QStringLiteral("interval_ms")).toInt(500), 10000);
        auto log = std::make_shared<Log>();
        log->intervalMs = interval;
        log->durationMs = qint64(seconds * 1000);
        log->clock.start();
        log->gen = m_gen;
        dmmLog(log, result);
    } else if (name == QLatin1String("scope_measurements")) {
        const int only = args.value(QStringLiteral("channel")).toInt(0);
        QJsonObject out;
        for (int ch = 0; ch < 2; ++ch) {
            if (only && only != ch + 1)
                continue;
            meas::Result r;
            QString why;
            QJsonObject values;
            if (m_host->mcpMeasurements(ch, r, &why)) {
                for (int k = 0; k < meas::Count; ++k) {
                    const auto kind = meas::Kind(k);
                    if (kind == meas::Off || !r.has(kind))
                        continue;
                    QString mark;
                    values.insert(QLatin1String(meas::name(kind)),
                                  QJsonObject{{QStringLiteral("value"), number(r.v[k])},
                                              {QStringLiteral("unit"), QLatin1String(measUnit(kind))},
                                              {QStringLiteral("shown"), meas::text(r, kind, &mark)},
                                              {QStringLiteral("mark"), mark}});
                }
                if (r.clipLow || r.clipHigh)
                    values.insert(QStringLiteral("clipped"), true);
            } else {
                values.insert(QStringLiteral("unavailable"), why);
            }
            out.insert(QStringLiteral("CH%1").arg(ch + 1), values);
        }
        result(jsonResult(out));
    } else if (name == QLatin1String("screenshot")) {
        scpi(QStringLiteral("DISP:DATA?"), true, true, true, 15000,
             [result](bool ok, const QString &problem, const QByteArray &bmp) {
                 const QImage image = ok ? QImage::fromData(bmp, "BMP") : QImage();
                 if (image.isNull()) {
                     result(textResult(ok ? QStringLiteral("The meter sent no image.") : problem, true));
                     return;
                 }
                 QByteArray png;
                 QBuffer buffer(&png);
                 buffer.open(QIODevice::WriteOnly);
                 image.save(&buffer, "PNG");
                 result({{QStringLiteral("content"),
                          QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("image")},
                                                 {QStringLiteral("data"), QString::fromLatin1(png.toBase64())},
                                                 {QStringLiteral("mimeType"), QStringLiteral("image/png")}}}}});
             });
    } else if (name == QLatin1String("scpi_query") || name == QLatin1String("scpi_command")) {
        const QString cmd = args.value(QStringLiteral("command")).toString().trimmed();
        const bool asQuery = name == QLatin1String("scpi_query");
        emit log(QStringLiteral(". MCP %1: %2").arg(name, cmd));
        if (!asQuery) {
            scpiSet(cmd, [result](bool ok, const QString &err, const QByteArray &) {
                result(textResult(err, !ok || !err.startsWith(QLatin1Char('0'))));
            });
            return;
        }
        const bool block = blockQuery(cmd);
        // Not quiet: the client then leaves a NAN's error queued for the SYST:ERR? sent behind it.
        auto first = std::make_shared<std::tuple<bool, QString, QByteArray>>(false, QString(), QByteArray());
        scpi(cmd, true, block, false, block ? 15000 : 5000,
             [first](bool ok, const QString &text, const QByteArray &raw) { *first = {ok, text, raw}; },
             [result, block, first](bool errOk, const QString &err, const QByteArray &) {
                 const bool ok = std::get<0>(*first);
                 const QString text = std::get<1>(*first).trimmed();
                 const QByteArray raw = std::get<2>(*first);
                 const bool failed = errOk && !err.trimmed().startsWith(QLatin1Char('0'));
                 if (!ok)
                     result(textResult(text.isEmpty() ? err : text, true));
                 else if (block && raw.isEmpty())
                     result(textResult(QStringLiteral("NAN (%1)").arg(err.trimmed()), true));
                 else if (block && raw.size() > kMaxBlock)
                     result(textResult(QStringLiteral("A %1-byte block: too large to return (limit %2).")
                                           .arg(raw.size()).arg(kMaxBlock), true));
                 else if (block)
                     result(jsonResult({{QStringLiteral("bytes"), raw.size()},
                                        {QStringLiteral("base64"), QString::fromLatin1(raw.toBase64())}}));
                 else if (text == QLatin1String("NAN") || failed)
                     result(textResult(QStringLiteral("%1 (%2)").arg(text, err.trimmed()), true));
                 else
                     result(textResult(text));
             });
    }
}

bool McpServer::dmmReachable(QString *why) const
{
    const McpHost::Status st = m_host->mcpStatus();
    if (st.mode == QLatin1String("DMM") || st.parallel)
        return true;
    *why = QStringLiteral("The meter is in %1 mode: call set_mode with dmm first.")
               .arg(st.mode == QLatin1String("GEN") ? QStringLiteral("generator")
                    : st.mode.isEmpty()             ? QStringLiteral("an unknown")
                                                    : QStringLiteral("scope"));
    return false;
}

void McpServer::waitMode(const QString &want, int triesLeft, quint32 gen, const Result &result)
{
    if (gen != m_gen) {
        result(textResult(QStringLiteral("The MCP server stopped."), true));
        return;
    }
    const McpHost::Status st = m_host->mcpStatus();
    if (st.online && st.mode == want) {
        if (want == QLatin1String("DMM")) {
            waitDmmReading(40, gen, result); // the DMM's first sample comes 1-2 s after the switch
            return;
        }
        result(textResult(QStringLiteral("The meter is in %1 mode.")
                              .arg(want == QLatin1String("SCOP") ? QStringLiteral("scope")
                                   : want == QLatin1String("DMM") ? QStringLiteral("dmm")
                                                                  : QStringLiteral("generator"))));
        return;
    }
    if (triesLeft <= 0) {
        result(textResult(st.online ? QStringLiteral("The meter did not report the new mode within 30 s.")
                                    : QStringLiteral("The USB link did not come back within 30 s."), true));
        return;
    }
    QTimer::singleShot(500, this, [this, want, triesLeft, gen, result] { waitMode(want, triesLeft - 1, gen, result); });
}

void McpServer::waitDmmReading(int triesLeft, quint32 gen, const Result &result)
{
    if (gen != m_gen) {
        result(textResult(QStringLiteral("The MCP server stopped."), true));
        return;
    }
    dmmRead([this, triesLeft, gen, result](bool got, const QJsonObject &reading, const QString &) {
        if (got && reading.value(QStringLiteral("status")).toString() != QLatin1String("no_reading")) {
            result(textResult(QStringLiteral("The meter is in dmm mode.")));
        } else if (triesLeft <= 1) {
            result(textResult(QStringLiteral("The meter is in dmm mode, but it has no reading yet after 10 s.")));
        } else {
            QTimer::singleShot(250, this, [this, triesLeft, gen, result] { waitDmmReading(triesLeft - 1, gen, result); });
        }
    });
}

void McpServer::dmmRead(const std::function<void(bool, const QJsonObject &, const QString &)> &done)
{
    scpi(QStringLiteral("SYST:DMM:RES?"), true, false, true, 5000,
         [done](bool ok, const QString &text, const QByteArray &) {
             if (!ok) {
                 done(false, {}, text);
                 return;
             }
             // function,primary,health,secondary,secondary quantity,range,auto,hold,relative,sequence,time
             const QStringList p = text.trimmed().split(QLatin1Char(','));
             bool okFn = false;
             const int fn = p.value(0).toInt(&okFn);
             if (p.size() < 10 || !okFn) {
                 done(false, {}, QStringLiteral("Unexpected reply: %1").arg(text.trimmed()));
                 return;
             }
             const int health = p.value(2).toInt();
             const bool known = fn >= 0 && fn < kDmmCount;
             QJsonObject r{
                 {QStringLiteral("function"), known ? QJsonValue(QLatin1String(kDmm[fn].name)) : QJsonValue()},
                 {QStringLiteral("value"), number(p.value(1).toDouble())},
                 {QStringLiteral("unit"), known ? QLatin1String(kDmm[fn].unit) : QLatin1String("")},
                 {QStringLiteral("status"), health >= 0 && health < kHealthCount
                                                ? QLatin1String(kHealth[health]) : QLatin1String("unknown")},
                 {QStringLiteral("range"), p.value(5).toInt() ? QJsonValue(p.value(5).toInt()) : QJsonValue()},
                 {QStringLiteral("auto_range"), p.value(6).toInt() < 0 ? QJsonValue() : QJsonValue(p.value(6).toInt() == 1)},
                 {QStringLiteral("hold"), p.value(7).toInt() != 0},
                 {QStringLiteral("relative"), p.value(8).toInt() != 0},
                 {QStringLiteral("sequence"), p.value(9).toLongLong()},
             };
             if (p.value(4).toInt() == 5 && std::isfinite(p.value(3).toDouble()))
                 r.insert(QStringLiteral("frequency_hz"), p.value(3).toDouble());
             done(true, r, QString());
         });
}

void McpServer::dmmLog(const std::shared_ptr<Log> &log, const Result &result)
{
    const auto finish = [log, result](const QString &problem) {
        double lo = 0, hi = 0, sum = 0;
        int n = 0;
        QString unit, function;
        for (const QJsonValue &v : log->rows) {
            const QJsonObject o = v.toObject();
            unit = o.value(QStringLiteral("unit")).toString();
            function = o.value(QStringLiteral("function")).toString();
            const QJsonValue value = o.value(QStringLiteral("value"));
            if (!value.isDouble())
                continue;
            const double x = value.toDouble();
            lo = n ? qMin(lo, x) : x;
            hi = n ? qMax(hi, x) : x;
            sum += x;
            ++n;
        }
        QJsonObject out{{QStringLiteral("function"), function},
                        {QStringLiteral("unit"), unit},
                        {QStringLiteral("count"), log->rows.size()},
                        {QStringLiteral("readings"), log->rows}};
        if (n)
            out.insert(QStringLiteral("summary"), QJsonObject{{QStringLiteral("minimum"), lo},
                                                              {QStringLiteral("maximum"), hi},
                                                              {QStringLiteral("mean"), sum / n}});
        if (!problem.isEmpty())
            out.insert(QStringLiteral("stopped"), problem);
        result(jsonResult(out));
    };
    if (log->gen != m_gen) {
        finish(QStringLiteral("The MCP server stopped."));
        return;
    }
    dmmRead([this, log, finish, result](bool ok, const QJsonObject &r, const QString &problem) {
        if (!ok) {
            finish(problem);
            return;
        }
        const qint64 seq = r.value(QStringLiteral("sequence")).toVariant().toLongLong();
        if (seq != log->lastSeq) {
            log->lastSeq = seq;
            log->rows.append(QJsonObject{{QStringLiteral("t_s"), log->clock.elapsed() / 1000.0},
                                         {QStringLiteral("value"), r.value(QStringLiteral("value"))},
                                         {QStringLiteral("unit"), r.value(QStringLiteral("unit"))},
                                         {QStringLiteral("function"), r.value(QStringLiteral("function"))},
                                         {QStringLiteral("status"), r.value(QStringLiteral("status"))}});
        }
        // Reads on a fixed grid from the start, so round trips do not stretch the log.
        const qint64 next = (log->clock.elapsed() / log->intervalMs + 1) * log->intervalMs;
        if (next > log->durationMs) {
            finish(QString());
            return;
        }
        QTimer::singleShot(int(qMax<qint64>(0, next - log->clock.elapsed())), this,
                           [this, log, result] { dmmLog(log, result); });
    });
}

void McpServer::scpi(const QString &cmd, bool wantsReply, bool raw, bool quiet, int timeoutMs,
                     const Reply &reply, const Reply &errReply)
{
    ScpiClient *client = m_client;
    if (!client) {
        if (reply)
            reply(false, QStringLiteral("The app's link is gone."), QByteArray());
        if (errReply)
            errReply(false, QStringLiteral("The app's link is gone."), QByteArray());
        return;
    }
    // Bits 8-15 = 0xEE: no FramePump step, and its gen bits never match: the pump ignores it.
    const auto cookieOf = [this] { return (qint64(2) << 40) | (qint64(++m_next & 0xffffff) << 16) | (0xEE << 8); };
    const qint64 cookie = cookieOf();
    const qint64 errCookie = errReply ? cookieOf() : 0;
    const QString key = QStringLiteral("mcp%1").arg(cookie);
    if (wantsReply)
        track(cookie, cmd, timeoutMs, key, errCookie, reply);
    if (errReply)
        track(errCookie, QStringLiteral("SYST:ERR?"), timeoutMs + 5000, key, 0, errReply);
    // The UI lane (ahead): before the frame pump's traffic, in order with the window's own commands.
    // A SYST:ERR? goes in the same call, right behind its command.
    QMetaObject::invokeMethod(client, [client, cmd, cookie, wantsReply, raw, quiet, errCookie, key] {
        client->submit(cmd, cookie, wantsReply, raw, quiet, key, true);
        if (errCookie)
            client->submit(QStringLiteral("SYST:ERR?"), errCookie, true, false, true, key, true);
    }, Qt::QueuedConnection);
    if (quiet && cmd != QLatin1String("SYST:DMM:RES?"))
        emit log(QStringLiteral("-> %1  (MCP)").arg(cmd)); // not the poll: dmm_log reads twice a second
    if (!wantsReply && reply)
        reply(true, QString(), QByteArray()); // queued: what follows goes after it
}

void McpServer::track(qint64 cookie, const QString &cmd, int timeoutMs, const QString &key, qint64 partner,
                      const Reply &reply)
{
    Pending p;
    p.reply = reply;
    p.partner = partner;
    p.timer = new QTimer(this);
    p.timer->setSingleShot(true);
    connect(p.timer, &QTimer::timeout, this, [this, cookie, cmd, key] {
        // Still queued: dropped. Already written: the meter may yet act on it.
        if (ScpiClient *client = m_client)
            QMetaObject::invokeMethod(client, [client, key] { client->dropQueued(key); }, Qt::QueuedConnection);
        const QString why = QStringLiteral("No reply to %1 (if it had already been sent, it may still take effect).").arg(cmd);
        const qint64 other = m_pending.value(cookie).partner; // as it is now, not as it was tracked
        fail(cookie, why);
        fail(other, why);
    });
    p.timer->start(timeoutMs);
    m_pending.insert(cookie, p);
}

void McpServer::fail(qint64 cookie, const QString &why)
{
    const auto it = m_pending.find(cookie);
    if (it == m_pending.end())
        return;
    const Reply r = it->reply;
    it->timer->deleteLater();
    m_pending.erase(it);
    r(false, why, QByteArray());
}

void McpServer::scpiSet(const QString &cmd, const Reply &reply)
{
    scpi(cmd, false, false, true, 5000, Reply(), [this, reply](bool ok, const QString &text, const QByteArray &raw) {
        if (ok && !text.trimmed().startsWith(QLatin1Char('0')))
            emit log(QStringLiteral("! MCP: %1").arg(text.trimmed()));
        reply(ok, text.trimmed(), raw);
    });
}

void McpServer::onResponse(qint64 cookie, const QString &cmd, const QString &answer)
{
    Q_UNUSED(cmd);
    const auto it = m_pending.find(cookie);
    if (it == m_pending.end())
        return;
    const Reply r = it->reply;
    it->timer->deleteLater();
    m_pending.erase(it);
    r(true, answer, QByteArray());
}

void McpServer::onRawResponse(qint64 cookie, const QString &cmd, const QByteArray &data)
{
    Q_UNUSED(cmd);
    const auto it = m_pending.find(cookie);
    if (it == m_pending.end())
        return;
    const Reply r = it->reply;
    it->timer->deleteLater();
    m_pending.erase(it);
    r(true, QString(), data);
}

void McpServer::onLinkDown()
{
    // Commands first, then their SYST:ERR? (a query's result is read in the latter).
    QList<qint64> order;
    for (auto it = m_pending.cbegin(); it != m_pending.cend(); ++it)
        if (it->partner)
            order.append(it.key());
    for (auto it = m_pending.cbegin(); it != m_pending.cend(); ++it)
        if (!it->partner)
            order.append(it.key());
    for (const qint64 c : order)
        fail(c, QStringLiteral("The USB link to the meter closed."));
}
