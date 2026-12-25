#include "signallistview.h"

#include "plotutil.h"

#include <QHeaderView>
#include <QLabel>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
QString modeName(dsp::Mode m)
{
    switch (m) {
    case dsp::Mode::WFM: return QObject::tr("Wide FM");
    case dsp::Mode::NFM: return QObject::tr("Narrow FM");
    case dsp::Mode::AM:  return QObject::tr("AM");
    }
    return {};
}

// A table item that sorts by a numeric value (in UserRole+1) but displays formatted text.
class NumericItem : public QTableWidgetItem {
public:
    using QTableWidgetItem::QTableWidgetItem;
    bool operator<(const QTableWidgetItem& o) const override
    {
        return data(Qt::UserRole + 1).toDouble() < o.data(Qt::UserRole + 1).toDouble();
    }
};

NumericItem* numItem(double sortValue, const QString& text)
{
    auto* it = new NumericItem(text);
    it->setData(Qt::UserRole + 1, sortValue);
    it->setFlags(it->flags() & ~Qt::ItemIsEditable);
    return it;
}
}  // namespace

SignalListView::SignalListView(QWidget* parent) : QWidget(parent)
{
    m_summary = new QLabel;
    m_summary->setStyleSheet("color: #8b95a5;");

    m_table = new QTableWidget(0, kColumns);
    m_table->setHorizontalHeaderLabels(
        {tr("Frequency"), tr("Signal"), tr("Mode"), tr("Level"), tr("Width"), tr("Seen")});
    m_table->verticalHeader()->hide();
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setSortingEnabled(true);
    m_table->sortByColumn(Freq, Qt::AscendingOrder);
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->setToolTip(tr("Double-click a signal to listen to it."));

    connect(m_table, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (auto* it = m_table->item(row, Freq))
            emit activated(it->data(Qt::UserRole).toDouble());
    });

    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(4, 4, 4, 4);
    v->addWidget(m_summary);
    v->addWidget(m_table, 1);
}

void SignalListView::setSignals(const std::vector<SignalFinder::Signal>& sigs, double nowMs)
{
    m_summary->setText(sigs.empty() ? tr("No demodulable signals found yet — sweep a band with signals.")
                                    : tr("%n signal(s) — double-click one to listen", nullptr, int(sigs.size())));

    // Remember which frequency was selected so it survives the rebuild.
    double selectedHz = -1;
    if (auto* sel = m_table->currentItem())
        if (auto* it = m_table->item(sel->row(), Freq))
            selectedHz = it->data(Qt::UserRole).toDouble();

    m_table->setSortingEnabled(false);
    m_table->setRowCount(int(sigs.size()));
    for (int r = 0; r < int(sigs.size()); ++r) {
        const SignalFinder::Signal& s = sigs[size_t(r)];
        const bool present = SignalFinder::isPresent(s, nowMs);

        auto* freq = new NumericItem(plot::formatMHz(s.centerHz, 4) + " MHz");
        freq->setData(Qt::UserRole + 1, s.centerHz);
        freq->setData(Qt::UserRole, s.centerHz);  // used on double-click
        freq->setFlags(freq->flags() & ~Qt::ItemIsEditable);

        auto* name = new QTableWidgetItem(QString::fromStdString(s.label));
        name->setFlags(name->flags() & ~Qt::ItemIsEditable);

        auto* mode = new QTableWidgetItem(modeName(s.mode));
        mode->setFlags(mode->flags() & ~Qt::ItemIsEditable);

        auto* level = new NumericItem(QStringLiteral("%1 dB").arg(s.levelDb, 0, 'f', 0));
        level->setData(Qt::UserRole + 1, s.levelDb);
        level->setFlags(level->flags() & ~Qt::ItemIsEditable);

        auto* width = numItem(s.bandwidthHz, QStringLiteral("%1 kHz").arg(s.bandwidthHz / 1e3, 0, 'f', 1));
        const double ageMs = nowMs - s.lastSeenMs;
        auto* seen = numItem(ageMs, present ? tr("now") : tr("%1 s ago").arg(ageMs / 1000.0, 0, 'f', 0));

        m_table->setItem(r, Freq, freq);
        m_table->setItem(r, Name, name);
        m_table->setItem(r, ModeCol, mode);
        m_table->setItem(r, Level, level);
        m_table->setItem(r, Width, width);
        m_table->setItem(r, Seen, seen);

        if (!present)  // fading: it stopped transmitting but hasn't dropped yet
            for (int c = 0; c < kColumns; ++c)
                m_table->item(r, c)->setForeground(QColor("#6b7280"));
    }
    m_table->setSortingEnabled(true);

    if (selectedHz >= 0)
        for (int r = 0; r < m_table->rowCount(); ++r)
            if (auto* it = m_table->item(r, Freq); it && std::abs(it->data(Qt::UserRole).toDouble() - selectedHz) < 1.0) {
                m_table->selectRow(r);
                break;
            }
}
