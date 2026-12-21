#pragma once
#include "ble.h"

#include <QDateTime>
#include <QHash>
#include <QTimer>
#include <QWidget>
#include <vector>

class QLabel;
class QPlainTextEdit;
class QTableWidget;
class QTableWidgetItem;

// Bluetooth LE results: a table with one row per device heard, and a log of every packet.
class BleView : public QWidget {
    Q_OBJECT
public:
    explicit BleView(QWidget* parent = nullptr);

    void addPackets(const std::vector<ble::Packet>& packets);
    void clear();
    int packetCount() const { return m_packets; }

private:
    struct Device {
        QTableWidgetItem* cells[7] = {};
        QString name, kind, lastType;
        float rssi = -120.0f;
        int packets = 0;
        QDateTime lastSeen;
        QString lastPdu;
        bool dirty = true;
    };
    enum Column { Address, Name, Kind, Rssi, Packets, LastSeen, LastType };

    void refresh();
    QString logLine(const ble::Packet& p, const ble::AdvInfo& info) const;

    QTableWidget* m_table = nullptr;
    QPlainTextEdit* m_log = nullptr;
    QLabel* m_summary = nullptr;
    static constexpr size_t kLogLines = 2000;

    QHash<QString, Device> m_devices;
    int m_packets = 0;
    bool m_newDevices = false;  // resize columns on the next refresh
    QTimer m_refresh;
};
