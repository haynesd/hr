#include "waterfallwidget.h"
#include "plotutil.h"

#include <QMouseEvent>
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

namespace {
const QColor kBg(14, 17, 22), kLabel(170, 178, 190);

QPoint eventPos(QMouseEvent* e)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return e->position().toPoint();
#else
    return e->pos();
#endif
}
} // namespace

WaterfallWidget::WaterfallWidget(QWidget* parent) : QWidget(parent), m_lut(plot::turboLut())
{
    setMouseTracking(true);
    setMinimumHeight(120);
    setAttribute(Qt::WA_OpaquePaintEvent);
    m_clock.start();
}

QRect WaterfallWidget::plotRect() const
{
    return QRect(plot::kLeftMargin, 0, std::max(0, width() - plot::kLeftMargin - plot::kRightMargin), height());
}

void WaterfallWidget::setLevels(float minDb, float maxDb)
{
    m_minDb = minDb;
    m_maxDb = std::max(maxDb, minDb + 1.f);
    recolorAll();
    update();
}

void WaterfallWidget::clear()
{
    m_rows = 0;
    m_head = 0;
    if (!m_image.isNull())
        m_image.fill(Qt::black);
    update();
}

void WaterfallWidget::resizeEvent(QResizeEvent*)
{
    ensureBuffers();
}

void WaterfallWidget::ensureBuffers()
{
    const QRect pr = plotRect();
    const int nw = pr.width(), nh = pr.height();
    if (nw == m_w && nh == m_h)
        return;
    if (nw <= 0 || nh <= 0) {
        m_w = m_h = m_rows = m_head = 0;
        m_hist.clear();
        m_times.clear();
        m_image = QImage();
        return;
    }

    // Carry the existing history over, rescaled horizontally (max-hold when shrinking).
    std::vector<float> hist(size_t(nw) * size_t(nh), m_minDb);
    std::vector<qint64> times(size_t(nh), 0);
    const int keep = std::min(m_rows, nh);
    for (int age = 0; age < keep; ++age) {
        const int src = ringIndex(age);
        plot::resampleMax(&m_hist[size_t(src) * size_t(m_w)], m_w, &hist[size_t(age) * size_t(nw)], nw);
        times[size_t(age)] = m_times[size_t(src)];
    }
    m_hist.swap(hist);
    m_times.swap(times);
    m_w = nw;
    m_h = nh;
    m_head = 0;
    m_rows = keep;
    m_image = QImage(nw, nh, QImage::Format_RGB32);
    recolorAll();
}

void WaterfallWidget::colorizeRow(const float* src, int imageRow)
{
    auto* line = reinterpret_cast<QRgb*>(m_image.scanLine(imageRow));
    const float scale = 255.f / (m_maxDb - m_minDb);
    for (int x = 0; x < m_w; ++x) {
        const int c = std::clamp(int((src[x] - m_minDb) * scale), 0, 255);
        line[x] = m_lut[size_t(c)];
    }
}

void WaterfallWidget::recolorAll()
{
    if (m_image.isNull())
        return;
    for (int age = 0; age < m_h; ++age) {
        if (age < m_rows)
            colorizeRow(&m_hist[size_t(ringIndex(age)) * size_t(m_w)], age);
        else
            std::memset(m_image.scanLine(age), 0, size_t(m_image.bytesPerLine()));
    }
}

void WaterfallWidget::addRow(double startHz, double binHz, const QVector<float>& db)
{
    if (db.isEmpty())
        return;
    if (startHz != m_startHz || binHz != m_binHz || db.size() != m_bins) {
        m_startHz = startHz;
        m_binHz = binHz;
        m_bins = db.size();
        clear();  // new frequency grid: old history no longer lines up
    }
    ensureBuffers();
    if (m_w <= 0 || m_h <= 0)
        return;

    m_head = (m_head - 1 + m_h) % m_h;
    float* dst = &m_hist[size_t(m_head) * size_t(m_w)];
    plot::resampleMax(db.constData(), db.size(), dst, m_w);
    m_times[size_t(m_head)] = m_clock.elapsed();
    m_rows = std::min(m_rows + 1, m_h);

    // Scroll the image down one row and paint the new row on top.
    if (m_h > 1)
        std::memmove(m_image.scanLine(1), m_image.scanLine(0), size_t(m_image.bytesPerLine()) * size_t(m_h - 1));
    colorizeRow(dst, 0);
    update();
}

void WaterfallWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), kBg);
    const QRect pr = plotRect();
    if (!m_image.isNull())
        p.drawImage(pr.topLeft(), m_image);

    if (m_markerOn && m_bins > 0 && m_w > 0) {
        const double f0 = m_startHz - m_binHz / 2, span = m_bins * m_binHz;
        const double xl = pr.left() + (m_markerHz - m_markerBw / 2 - f0) / span * pr.width();
        const double xr = pr.left() + (m_markerHz + m_markerBw / 2 - f0) / span * pr.width();
        const double xc = pr.left() + (m_markerHz - f0) / span * pr.width();
        p.fillRect(QRectF(xl, pr.top(), std::max(1.0, xr - xl), pr.height()), QColor(255, 255, 255, 38));
        p.setPen(QPen(QColor(255, 80, 80, 220), 1));
        p.drawLine(QPointF(xc, pr.top()), QPointF(xc, pr.bottom()));
    }

    if (m_rows < 2)
        return;

    // Time ticks in the left margin, spaced at a "nice" interval of at least ~45 px.
    const qint64 now = m_clock.elapsed();
    const double spanS = (now - m_times[size_t(ringIndex(m_rows - 1))]) / 1000.0;
    if (spanS <= 0)
        return;
    const double rowsPerS = m_rows / spanS;
    static const double steps[] = {0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800, 3600};
    double stepS = steps[std::size(steps) - 1];
    for (double s : steps)
        if (s * rowsPerS >= 45) { stepS = s; break; }

    QFont small = font();
    small.setPointSizeF(8.5);
    p.setFont(small);
    int lastBucket = 0;
    for (int age = 0; age < m_rows; ++age) {
        const double t = (now - m_times[size_t(ringIndex(age))]) / 1000.0;
        const int bucket = int(t / stepS);
        if (bucket > lastBucket) {
            lastBucket = bucket;
            const int y = pr.top() + age;
            p.setPen(QColor(255, 255, 255, 60));
            p.drawLine(pr.left() - 5, y, pr.left() - 1, y);
            p.setPen(kLabel);
            const double label = bucket * stepS;
            const QString txt = label >= 60 ? QString("-%1m").arg(label / 60, 0, 'g', 3)
                                            : QString("-%1s").arg(label, 0, 'g', 3);
            p.drawText(QRect(0, y - 8, pr.left() - 8, 16), Qt::AlignRight | Qt::AlignVCenter, txt);
        }
    }
}

void WaterfallWidget::mouseMoveEvent(QMouseEvent* e)
{
    const QPoint pos = eventPos(e);
    const QRect pr = plotRect();
    const int age = pos.y() - pr.top();
    if (m_bins > 0 && pr.contains(pos) && age < m_rows) {
        const int x = pos.x() - pr.left();
        const double hz = hzAtX(x);
        const float db = m_hist[size_t(ringIndex(age)) * size_t(m_w) + size_t(x)];
        const double ago = (m_clock.elapsed() - m_times[size_t(ringIndex(age))]) / 1000.0;
        emit hovered(hz, db, ago);
    } else {
        emit hovered(std::numeric_limits<double>::quiet_NaN(), 0.f, 0.0);
    }
}

double WaterfallWidget::hzAtX(int x) const
{
    return m_startHz - m_binHz / 2 + (x + 0.5) * m_bins * m_binHz / std::max(1, m_w);
}

void WaterfallWidget::mouseDoubleClickEvent(QMouseEvent* e)
{
    const QPoint pos = eventPos(e);
    const QRect pr = plotRect();
    if (m_bins > 0 && m_w > 0 && pr.contains(pos))
        emit doubleClicked(hzAtX(pos.x() - pr.left()));
}

void WaterfallWidget::setMarker(double hz, double bandwidthHz)
{
    m_markerOn = !std::isnan(hz);
    m_markerHz = hz;
    m_markerBw = bandwidthHz;
    update();
}

void WaterfallWidget::leaveEvent(QEvent*)
{
    emit hovered(std::numeric_limits<double>::quiet_NaN(), 0.f, 0.0);
}
