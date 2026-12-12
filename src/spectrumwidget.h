#pragma once
#include <QVector>
#include <QWidget>

// Live power-vs-frequency trace with dB grid, frequency axis, optional averaging and max hold.
class SpectrumWidget : public QWidget {
    Q_OBJECT
public:
    explicit SpectrumWidget(QWidget* parent = nullptr);

    void setLevels(float minDb, float maxDb);
    void setAveraging(bool on) { m_avgOn = on; update(); }
    void setMaxHold(bool on) { m_holdOn = on; m_hold = displayRow(); update(); }
    void clearMaxHold() { m_hold = displayRow(); update(); }
    void addRow(double startHz, double binHz, const QVector<float>& db);
    void clear();
    void setMarker(double hz, double bandwidthHz);  // tuned-signal overlay; NaN hz hides it

    QSize sizeHint() const override { return {900, 260}; }

signals:
    void hovered(double hz, float db);  // NaN when the cursor leaves the plot
    void doubleClicked(double hz);

protected:
    void paintEvent(QPaintEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    QRect plotRect() const;
    const QVector<float>& displayRow() const { return m_avgOn ? m_avg : m_live; }
    float yForDb(const QRect& pr, float db) const;

    double m_startHz = 0, m_binHz = 1;
    QVector<float> m_live, m_avg, m_hold;
    float m_minDb = -110.f, m_maxDb = -10.f;
    bool m_avgOn = true, m_holdOn = false;
    int m_hoverX = -1, m_hoverY = -1;
    double m_markerHz = 0, m_markerBw = 0;
    bool m_markerOn = false;
};
