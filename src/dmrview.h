#pragma once
#include "dmr.h"

#include <QWidget>
#include <array>
#include <vector>

class QLabel;
class QPlainTextEdit;

// Live DMR activity: a summary (burst counts by type, colour codes seen) and a scrolling log of
// bursts. Source / talkgroup IDs arrive in a later stage, once the link-control decode is added.
class DmrView : public QWidget {
    Q_OBJECT
public:
    explicit DmrView(QWidget* parent = nullptr);

    void addBursts(const std::vector<dmr::Burst>& bursts);
    void clear();
    int burstCount() const { return m_total; }

private:
    void refresh();

    QLabel* m_summary = nullptr;
    QPlainTextEdit* m_log = nullptr;
    int m_total = 0;
    std::array<int, dmr::SYNC_COUNT> m_bySync{};
    std::array<int, 16> m_byColor{};  // colour code histogram
    bool m_dirty = true;
};
