#pragma once
#include "signalfinder.h"

#include <QWidget>
#include <vector>

class QLabel;
class QTableWidget;

// Lists the demodulable signals the SignalFinder is tracking in the sweep. Double-clicking a row
// asks to listen to that frequency (same path as double-clicking the waterfall).
class SignalListView : public QWidget {
    Q_OBJECT
public:
    explicit SignalListView(QWidget* parent = nullptr);

    void setSignals(const std::vector<SignalFinder::Signal>& sigs, double nowMs);

signals:
    void activated(double hz);  // a row was double-clicked

private:
    enum Column { Freq, Name, ModeCol, Level, Width, Seen, kColumns };
    QLabel* m_summary = nullptr;
    QTableWidget* m_table = nullptr;
};
