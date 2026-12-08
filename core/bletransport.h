#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

#ifdef ZOYI_HAS_BLUETOOTH

struct BleDevice {
    QString id;    // MAC address (Windows/Linux) or CoreBluetooth UUID (macOS)
    QString name;  // advertised local name (e.g. OpenOSC-xxxxxx)
    int rssi = 0;
    bool hasNus = false;
};

// Cross-platform BLE scanner (WinRT COM on Windows, QtBluetooth on macOS/Linux).
class BleScanner : public QObject {
    Q_OBJECT
public:
    explicit BleScanner(QObject *parent = nullptr);
    ~BleScanner() override;

    void start(int timeoutMs = 10000);
    void stop();
    bool isActive() const;

signals:
    void deviceFound(const BleDevice &dev);
    void finished();
    void errorOccurred(const QString &msg);

private:
    struct Impl;
    Impl *d = nullptr;
};

// Cross-platform BLE Nordic UART Service (NUS) central link.
// RX (write with response): 6e400002-b5a3-f393-e0a9-e50e24dcca9e
// TX (notify):              6e400003-b5a3-f393-e0a9-e50e24dcca9e
class BleUartLink : public QObject {
    Q_OBJECT
public:
    explicit BleUartLink(QObject *parent = nullptr);
    ~BleUartLink() override;

    void connectTo(const QString &targetId, const QString &targetName = QString());
    void disconnectLink();
    bool isOpen() const;
    int chunkSize() const;
    QString resolvedId() const;
    QString resolvedName() const;
    void writeChunk(const QByteArray &chunk);

signals:
    void status(const QString &msg);
    void connected(int chunkSize);
    void disconnected();
    void dataReceived(const QByteArray &data);
    void chunkWritten(int bytes);
    void errorOccurred(const QString &msg);

private:
    struct Impl;
    Impl *d = nullptr;
};

#endif // ZOYI_HAS_BLUETOOTH
