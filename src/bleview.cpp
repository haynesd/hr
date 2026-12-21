#include "bleview.h"

#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include <cmath>

BleView::BleView(QWidget* parent) : QWidget(parent)
{
    m_table = new QTableWidget(0, 7);
    m_table->setHorizontalHeaderLabels(
        {tr("Address"), tr("Name"), tr("Maker / type"), tr("RSSI"), tr("Packets"), tr("Last seen"), tr("Last PDU")});
    m_table->verticalHeader()->hide();
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSortingEnabled(true);
    m_table->sortByColumn(Rssi, Qt::DescendingOrder);
    // Not ResizeToContents: that re-measures every row on each cell change, which stalls the GUI
    // with hundreds of devices. Columns are sized in refresh() when new devices appear instead.
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    m_table->horizontalHeader()->setStretchLastSection(true);

    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    m_log = new QPlainTextEdit;
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(int(kLogLines));
    m_log->setFont(mono);
    m_log->setLineWrapMode(QPlainTextEdit::NoWrap);

    auto* tabs = new QTabWidget;
    tabs->addTab(m_table, tr("Devices"));
    tabs->addTab(m_log, tr("Packets"));

    m_summary = new QLabel;
    m_summary->setStyleSheet("color: #8b95a5;");
    auto* clearBtn = new QPushButton(tr("Clear"));
    connect(clearBtn, &QPushButton::clicked, this, &BleView::clear);
    auto* top = new QHBoxLayout;
    top->addWidget(m_summary, 1);
    top->addWidget(clearBtn);

    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(4, 4, 4, 4);
    v->addLayout(top);
    v->addWidget(tabs, 1);

    connect(&m_refresh, &QTimer::timeout, this, &BleView::refresh);
    m_refresh.start(500);
    refresh();
}

void BleView::clear()
{
    m_table->setRowCount(0);
    m_devices.clear();
    m_log->clear();
    m_packets = 0;
    refresh();
}

QString BleView::logLine(const ble::Packet& p, const ble::AdvInfo& info) const
{
    QString line = QStringLiteral("%1  ch%2 %3 dBFS  %4")
                       .arg(QDateTime::currentDateTime().toString("HH:mm:ss.zzz"))
                       .arg(p.channel)
                       .arg(p.rssiDb, 4, 'f', 0)
                       .arg(QString::fromLatin1(ble::pduTypeName(p.type())), -15);
    if (info.hasAddress)
        line += QStringLiteral("  %1 %2").arg(QString::fromStdString(ble::addressString(info.address)),
                                              info.randomAddress ? "rnd" : "pub");
    if (info.hasTarget)
        line += QStringLiteral(" -> %1").arg(QString::fromStdString(ble::addressString(info.target)));
    if (!info.name.empty())
        line += QStringLiteral("  \"%1\"").arg(QString::fromUtf8(info.name.data(), int(info.name.size())));
    const std::string kind = ble::describe(info);
    if (!kind.empty())
        line += QStringLiteral("  [%1]").arg(QString::fromStdString(kind));
    QByteArray hex = QByteArray(reinterpret_cast<const char*>(p.payload()), int(p.payloadSize())).toHex(' ');
    line += QStringLiteral("  | %1").arg(QString::fromLatin1(hex));
    return line;
}

void BleView::addPackets(const std::vector<ble::Packet>& packets)
{
    const QDateTime now = QDateTime::currentDateTime();
    // The log keeps 2000 lines, so in a big batch only the newest are worth formatting.
    const size_t logFrom = packets.size() > kLogLines ? packets.size() - kLogLines : 0;
    QStringList lines;
    const bool sorting = m_table->isSortingEnabled();
    m_table->setSortingEnabled(false);  // rows stay put while inserting; refresh() re-sorts
    for (size_t i = 0; i < packets.size(); ++i) {
        const ble::Packet& p = packets[i];
        ++m_packets;
        const ble::AdvInfo info = ble::parse(p);
        if (i >= logFrom)
            lines << logLine(p, info);
        if (!info.hasAddress)
            continue;  // e.g. extended advertising pointers; the address is on another channel

        const QString key = QString::fromStdString(ble::addressString(info.address));
        Device& d = m_devices[key];
        if (!d.cells[0]) {
            m_newDevices = true;
            const int row = m_table->rowCount();
            m_table->insertRow(row);
            for (int c = 0; c < 7; ++c) {
                d.cells[c] = new QTableWidgetItem;
                m_table->setItem(row, c, d.cells[c]);
            }
            d.cells[Address]->setText(key + (info.randomAddress ? tr("  (random)") : tr("  (public)")));
            d.cells[Address]->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            d.rssi = p.rssiDb;
        }
        if (!info.name.empty())
            d.name = QString::fromUtf8(info.name.data(), int(info.name.size()));
        const std::string kind = ble::describe(info);
        if (!kind.empty())
            d.kind = QString::fromStdString(kind);
        d.rssi += 0.3f * (p.rssiDb - d.rssi);
        ++d.packets;
        d.lastSeen = now;
        d.lastType = QString::fromLatin1(ble::pduTypeName(p.type()));
        d.lastPdu = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char*>(p.payload()), int(p.payloadSize())).toHex(' '));
        d.dirty = true;
    }
    m_table->setSortingEnabled(sorting);
    if (!lines.isEmpty())
        m_log->appendPlainText(lines.join(QLatin1Char('\n')));
}

void BleView::refresh()
{
    const bool sorting = m_table->isSortingEnabled();
    m_table->setSortingEnabled(false);  // update in place, then re-sort once
    for (Device& d : m_devices) {
        if (!d.dirty)
            continue;
        d.dirty = false;
        d.cells[Name]->setText(d.name);
        d.cells[Kind]->setText(d.kind);
        d.cells[Rssi]->setData(Qt::DisplayRole, int(std::lround(d.rssi)));
        d.cells[Packets]->setData(Qt::DisplayRole, d.packets);
        d.cells[LastSeen]->setText(d.lastSeen.toString("HH:mm:ss"));
        d.cells[LastType]->setText(d.lastType);
        for (QTableWidgetItem* c : d.cells)
            c->setToolTip(tr("Last payload:\n%1").arg(d.lastPdu));
    }
    if (m_newDevices) {
        m_newDevices = false;
        m_table->resizeColumnsToContents();
    }
    m_table->setSortingEnabled(sorting);
    m_summary->setText(tr("%n device(s)", nullptr, int(m_devices.size())) + tr(" · %n packet(s) decoded", nullptr, m_packets));
}
