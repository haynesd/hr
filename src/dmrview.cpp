#include "dmrview.h"

#include <QDateTime>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

DmrView::DmrView(QWidget* parent) : QWidget(parent)
{
    m_summary = new QLabel;
    m_summary->setWordWrap(true);

    m_log = new QPlainTextEdit;
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(2000);
    m_log->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_log->setLineWrapMode(QPlainTextEdit::NoWrap);

    auto* clearBtn = new QPushButton(tr("Clear"));
    connect(clearBtn, &QPushButton::clicked, this, &DmrView::clear);
    auto* top = new QHBoxLayout;
    top->addWidget(m_summary, 1);
    top->addWidget(clearBtn);

    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(4, 4, 4, 4);
    v->addLayout(top);
    v->addWidget(m_log, 1);
    refresh();
}

void DmrView::clear()
{
    m_total = 0;
    m_bySync.fill(0);
    m_byColor.fill(0);
    m_log->clear();
    refresh();
}

void DmrView::addBursts(const std::vector<dmr::Burst>& bursts)
{
    QStringList lines;
    const size_t from = bursts.size() > 200 ? bursts.size() - 200 : 0;  // the log keeps little history
    for (size_t i = 0; i < bursts.size(); ++i) {
        const dmr::Burst& b = bursts[i];
        ++m_total;
        if (b.sync >= 0 && b.sync < dmr::SYNC_COUNT) ++m_bySync[size_t(b.sync)];
        if (b.colorCode >= 0 && b.colorCode < 16) ++m_byColor[size_t(b.colorCode)];
        if (i >= from) {
            QString line = QStringLiteral("%1  %2  %3 dBFS  %4 Hz")
                               .arg(QDateTime::currentDateTime().toString("HH:mm:ss.zzz"))
                               .arg(QString::fromLatin1(dmr::syncName(b.sync)), -9)
                               .arg(b.levelDb, 5, 'f', 0)
                               .arg(b.freqErrorHz, 5, 'f', 0);
            if (b.isData) {
                if (b.colorCode >= 0)
                    line += QStringLiteral("  CC %1  %2").arg(b.colorCode).arg(QString::fromLatin1(dmr::dataTypeName(b.dataType)));
                else
                    line += QStringLiteral("  (FEC failed)");
            } else {
                line += QStringLiteral("  voice");
            }
            lines << line;
        }
    }
    m_dirty = true;
    if (!lines.isEmpty())
        m_log->appendPlainText(lines.join(QLatin1Char('\n')));
    refresh();
}

void DmrView::refresh()
{
    if (!m_dirty && m_total != 0)
        return;
    m_dirty = false;

    // Most common colour code, and whether more than one was seen (a classic misconfiguration).
    int topCc = -1, topCount = 0, distinct = 0;
    for (int c = 0; c < 16; ++c) {
        if (m_byColor[size_t(c)] > 0) ++distinct;
        if (m_byColor[size_t(c)] > topCount) { topCount = m_byColor[size_t(c)]; topCc = c; }
    }
    QString cc = topCc < 0 ? tr("—") : QString::number(topCc);
    if (distinct > 1) cc += tr(" (⚠ %n colour codes seen)", nullptr, distinct);

    m_summary->setText(tr("%1 bursts  ·  BS voice %2 / data %3  ·  MS voice %4 / data %5  ·  colour code %6")
                           .arg(m_total)
                           .arg(m_bySync[dmr::BS_VOICE])
                           .arg(m_bySync[dmr::BS_DATA])
                           .arg(m_bySync[dmr::MS_VOICE])
                           .arg(m_bySync[dmr::MS_DATA])
                           .arg(cc));
}
