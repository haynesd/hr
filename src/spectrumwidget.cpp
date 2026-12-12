#include "spectrumwidget.h"
#include "plotutil.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <cmath>
#include <limits>
#include <vector>

namespace {
const QColor kBg(14, 17, 22), kPlotBg(8, 10, 14), kGrid(255, 255, 255, 28), kLabel(170, 178, 190);
const QColor kTrace(0, 214, 255), kHold(255, 170, 40), kPeak(255, 90, 90);

QPoint eventPos(QMouseEvent* e)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return e->position().toPoint();
#else
    return e->pos();
#endif
}
} // namespace

SpectrumWidget::SpectrumWidget(QWidget* parent) : QWidget(parent)
{
    setMouseTracking(true);
    setMinimumHeight(140);
    setAttribute(Qt::WA_OpaquePaintEvent);
}

void SpectrumWidget::setLevels(float minDb, float maxDb)
{
    m_minDb = minDb;
    m_maxDb = std::max(maxDb, minDb + 1.f);
    update();
}

void SpectrumWidget::clear()
{
    m_live.clear();
    m_avg.clear();
    m_hold.clear();
    update();
}

void SpectrumWidget::addRow(double startHz, double binHz, const QVector<float>& db)
{
    const bool gridChanged = startHz != m_startHz || binHz != m_binHz || db.size() != m_live.size();
    m_startHz = startHz;
    m_binHz = binHz;
    m_live = db;
    if (gridChanged) {
        m_avg = db;
        m_hold = db;
    } else {
        constexpr float alpha = 0.25f;  // exponential average in the dB domain
        for (int i = 0; i < db.size(); ++i) {
            m_avg[i] += alpha * (db[i] - m_avg[i]);
            m_hold[i] = std::max(m_hold[i], db[i]);
        }
    }
    update();
}

QRect SpectrumWidget::plotRect() const
{
    return QRect(plot::kLeftMargin, 8, width() - plot::kLeftMargin - plot::kRightMargin, height() - 8 - 22);
}

float SpectrumWidget::yForDb(const QRect& pr, float db) const
{
    return float(pr.top()) + (m_maxDb - db) / (m_maxDb - m_minDb) * float(pr.height());
}

void SpectrumWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), kBg);
    const QRect pr = plotRect();
    if (pr.width() < 10 || pr.height() < 10)
        return;
    p.fillRect(pr, kPlotBg);

    QFont small = font();
    small.setPointSizeF(8.5);
    p.setFont(small);
    const QFontMetrics fm(small);

    // dB grid
    const float range = m_maxDb - m_minDb;
    const double dbStep = plot::niceStep(range / std::max(2, pr.height() / 30));
    for (double db = std::ceil(m_minDb / dbStep) * dbStep; db <= m_maxDb + 1e-6; db += dbStep) {
        const int y = int(std::lround(yForDb(pr, float(db))));
        p.setPen(kGrid);
        p.drawLine(pr.left(), y, pr.right(), y);
        p.setPen(kLabel);
        p.drawText(QRect(0, y - 8, pr.left() - 6, 16), Qt::AlignRight | Qt::AlignVCenter,
                   QString::number(db, 'f', dbStep < 1 ? 1 : 0) + " dB");
    }

    const QVector<float>& row = displayRow();
    const int n = row.size();
    if (n == 0) {
        p.setPen(kLabel);
        p.drawText(pr, Qt::AlignCenter, tr("No data — press Start"));
        return;
    }

    // Frequency grid. Bin j spans [f0 + j*bin, f0 + (j+1)*bin).
    const double f0 = m_startHz - m_binHz / 2, span = n * m_binHz;
    const double fStep = plot::niceStep(span / std::max(2, pr.width() / 95));
    const int dec = plot::mhzDecimals(fStep);
    for (double f = std::ceil(f0 / fStep) * fStep; f <= f0 + span; f += fStep) {
        const int x = pr.left() + int(std::lround((f - f0) / span * pr.width()));
        p.setPen(kGrid);
        p.drawLine(x, pr.top(), x, pr.bottom());
        p.setPen(kLabel);
        p.drawText(QRect(x - 50, pr.bottom() + 4, 100, 16), Qt::AlignCenter, plot::formatMHz(f, dec));
    }
    p.drawText(QRect(pr.right() - 40, pr.bottom() + 4, 40, 16), Qt::AlignRight, "MHz");

    // Traces
    const int w = pr.width();
    std::vector<float> col(static_cast<size_t>(w));
    p.save();
    p.setClipRect(pr);
    p.setRenderHint(QPainter::Antialiasing, true);

    plot::resampleMax(row.constData(), n, col.data(), w);
    QPainterPath line;
    for (int x = 0; x < w; ++x) {
        const QPointF pt(pr.left() + x + 0.5, yForDb(pr, col[size_t(x)]));
        x == 0 ? line.moveTo(pt) : line.lineTo(pt);
    }
    QPainterPath fill = line;
    fill.lineTo(pr.right() + 0.5, pr.bottom() + 1);
    fill.lineTo(pr.left() + 0.5, pr.bottom() + 1);
    fill.closeSubpath();
    QLinearGradient grad(0, pr.top(), 0, pr.bottom());
    grad.setColorAt(0, QColor(0, 214, 255, 110));
    grad.setColorAt(1, QColor(0, 214, 255, 8));
    p.fillPath(fill, grad);
    p.setPen(QPen(kTrace, 1.2));
    p.drawPath(line);

    if (m_holdOn && m_hold.size() == n) {
        std::vector<float> hold(static_cast<size_t>(w));
        plot::resampleMax(m_hold.constData(), n, hold.data(), w);
        QPainterPath hp;
        for (int x = 0; x < w; ++x) {
            const QPointF pt(pr.left() + x + 0.5, yForDb(pr, hold[size_t(x)]));
            x == 0 ? hp.moveTo(pt) : hp.lineTo(pt);
        }
        p.setPen(QPen(kHold, 1.0));
        p.drawPath(hp);
    }
    if (m_markerOn) {
        const double xl = pr.left() + (m_markerHz - m_markerBw / 2 - f0) / span * w;
        const double xr = pr.left() + (m_markerHz + m_markerBw / 2 - f0) / span * w;
        const double xc = pr.left() + (m_markerHz - f0) / span * w;
        p.fillRect(QRectF(xl, pr.top(), std::max(1.0, xr - xl), pr.height()), QColor(255, 255, 255, 30));
        p.setPen(QPen(QColor(255, 80, 80, 220), 1));
        p.drawLine(QPointF(xc, pr.top()), QPointF(xc, pr.bottom()));
    }
    p.restore();

    // Peak marker
    const int peak = int(std::max_element(row.begin(), row.end()) - row.begin());
    const double peakHz = m_startHz + peak * m_binHz;
    const QPointF pk(pr.left() + (peak + 0.5) / n * w, yForDb(pr, row[peak]));
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(kPeak);
    p.setPen(Qt::NoPen);
    QPolygonF tri;
    tri << pk + QPointF(0, -2) << pk + QPointF(-5, -10) << pk + QPointF(5, -10);
    p.drawPolygon(tri);
    p.setPen(kPeak);
    const QString peakText = tr("Peak  %1 MHz  %2 dB").arg(plot::formatMHz(peakHz, plot::mhzDecimals(m_binHz) + 1))
                                 .arg(row[peak], 0, 'f', 1);
    p.drawText(QRect(pr.right() - 260, pr.top() + 4, 254, 16), Qt::AlignRight, peakText);

    // Hover cursor
    if (m_hoverX >= pr.left() && m_hoverX <= pr.right()) {
        const int x = m_hoverX - pr.left();
        const double hz = f0 + (x + 0.5) * span / w;
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(QPen(QColor(255, 255, 255, 110), 1, Qt::DashLine));
        p.drawLine(m_hoverX, pr.top(), m_hoverX, pr.bottom());
        const QString txt = QString("%1 MHz  %2 dB").arg(plot::formatMHz(hz, plot::mhzDecimals(m_binHz) + 1))
                                .arg(col[size_t(x)], 0, 'f', 1);
        const int tw = fm.horizontalAdvance(txt) + 10;
        int tx = m_hoverX + 8;
        if (tx + tw > pr.right()) tx = m_hoverX - 8 - tw;
        const QRect box(tx, pr.top() + 24, tw, 18);
        p.fillRect(box, QColor(0, 0, 0, 170));
        p.setPen(Qt::white);
        p.drawText(box, Qt::AlignCenter, txt);
    }
}

void SpectrumWidget::mouseMoveEvent(QMouseEvent* e)
{
    const QPoint pos = eventPos(e);
    m_hoverX = pos.x();
    m_hoverY = pos.y();
    const QRect pr = plotRect();
    const QVector<float>& row = displayRow();
    if (!row.isEmpty() && pr.contains(pos)) {
        const int n = row.size(), w = pr.width();
        const int x = pos.x() - pr.left();
        const double hz = m_startHz - m_binHz / 2 + (x + 0.5) * n * m_binHz / w;
        const int j0 = std::clamp(int(double(x) * n / w), 0, n - 1);
        const int j1 = std::clamp(int(std::ceil(double(x + 1) * n / w)) - 1, j0, n - 1);
        float v = row[j0];
        for (int j = j0 + 1; j <= j1; ++j) v = std::max(v, row[j]);
        emit hovered(hz, v);
    } else {
        emit hovered(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN());
    }
    update();
}

void SpectrumWidget::mouseDoubleClickEvent(QMouseEvent* e)
{
    const QPoint pos = eventPos(e);
    const QRect pr = plotRect();
    const int n = displayRow().size();
    if (n > 0 && pr.width() > 0 && pr.contains(pos))
        emit doubleClicked(m_startHz - m_binHz / 2 + (pos.x() - pr.left() + 0.5) * n * m_binHz / pr.width());
}

void SpectrumWidget::setMarker(double hz, double bandwidthHz)
{
    m_markerOn = !std::isnan(hz);
    m_markerHz = hz;
    m_markerBw = bandwidthHz;
    update();
}

void SpectrumWidget::leaveEvent(QEvent*)
{
    m_hoverX = m_hoverY = -1;
    emit hovered(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN());
    update();
}
