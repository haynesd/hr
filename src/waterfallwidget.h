#pragma once
#include <QElapsedTimer>
#include <QImage>
#include <QVector>
#include <QWidget>
#include <array>
#include <vector>

// Scrolling RF waterfall: newest row at the top, one pixel row per received sweep.
// Keeps per-pixel dB history (not just colours) so changing the levels recolours the whole
// history instantly, and resizing the window rescales the history instead of discarding it.
class WaterfallWidget : public QWidget {
    Q_OBJECT
public:
    explicit WaterfallWidget(QWidget* parent = nullptr);

    void setLevels(float minDb, float maxDb);
    void addRow(double startHz, double binHz, const QVector<float>& db);
    void clear();
    QImage image() const { return m_image; }
    void setMarker(double hz, double bandwidthHz);  // tuned-signal overlay; NaN hz hides it

    QSize sizeHint() const override { return {900, 480}; }

signals:
    void hovered(double hz, float db, double secondsAgo);  // NaN hz when outside
    void doubleClicked(double hz);

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;

private:
    QRect plotRect() const;
    double hzAtX(int x) const;  // x relative to the plot's left edge
    void ensureBuffers();
    void colorizeRow(const float* src, int imageRow);
    void recolorAll();
    int ringIndex(int age) const { return (m_head + age) % m_h; }

    std::array<QRgb, 256> m_lut;
    float m_minDb = -110.f, m_maxDb = -10.f;

    int m_w = 0, m_h = 0;           // history size == plot size in pixels
    std::vector<float> m_hist;      // m_h rows x m_w columns, ring buffer
    std::vector<qint64> m_times;    // arrival time (ms) of each ring row
    int m_head = 0;                 // ring index of the newest row
    int m_rows = 0;                 // number of valid rows
    QImage m_image;                 // row 0 = newest

    double m_startHz = 0, m_binHz = 0;
    int m_bins = 0;
    double m_markerHz = 0, m_markerBw = 0;
    bool m_markerOn = false;
    QElapsedTimer m_clock;
};
