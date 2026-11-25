// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#include "rangeslider.h"
#include "editortheme.h"
#include <QPainter>
#include <QPainterPath>
#include <QHelpEvent>
#include <QToolTip>
#include <QMouseEvent>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
RangeSlider::RangeSlider(QWidget* parent)
    : QWidget(parent)
{
    setMinimumHeight(40);
    setMouseTracking(true);
}

void RangeSlider::setFrameRange(int minimum, int maximum)
{
    maximum = std::max(minimum, maximum);
    const bool changed = minimum != m_minimum || maximum != m_maximum;
    m_minimum = minimum;
    m_maximum = maximum;
    if (changed)
        resetView();
    m_start = std::clamp(m_start, m_minimum, m_maximum);
    m_end = std::clamp(m_end, m_start, m_maximum);
    m_playhead = std::clamp(m_playhead, m_minimum, m_maximum);
    update();
}

void RangeSlider::setFrameRate(double fps)
{
    if (m_frameRate == fps)
        return;
    m_frameRate = fps;
    update();
}

void RangeSlider::setLabelsInSeconds(bool seconds)
{
    if (m_labelsInSeconds == seconds)
        return;
    m_labelsInSeconds = seconds;
    update();
}

void RangeSlider::setChunksVisible(bool visible)
{
    if (m_chunksVisible == visible)
        return;
    m_chunksVisible = visible;
    update();
}

QIcon RangeSlider::chunkMarksIcon()
{
    QIcon icon;
    for (auto mode : {QIcon::Normal, QIcon::Active, QIcon::Selected, QIcon::Disabled})
        for (auto state : {QIcon::Off, QIcon::On}) {
            QPixmap pixmap(96, 96);
            pixmap.setDevicePixelRatio(4);
            pixmap.fill(Qt::transparent);
            QPainter p(&pixmap);
            p.setRenderHint(QPainter::Antialiasing);
            const bool disabled = mode == QIcon::Disabled, on = state == QIcon::On;
            const QColor line = disabled ? QColor("#606060") : on ? QColor("#eeeeee") : QColor("#888888");
            const QColor marks = disabled ? QColor("#606060") : on ? QColor(244, 197, 66) : QColor("#888888");
            p.setPen(QPen(line, 2, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(3, 12), QPointF(21, 12));
            p.setPen(QPen(marks, 2, Qt::SolidLine, Qt::RoundCap));
            for (double x : {6.0, 11.0, 18.0})
                p.drawLine(QPointF(x, 7), QPointF(x, 17));
            p.end();
            icon.addPixmap(pixmap, mode, state);
        }
    return icon;
}

void RangeSlider::setChunkBoundaries(const QVector<double> &frames)
{
    if (m_chunkBoundaries == frames)
        return;
    m_chunkBoundaries = frames;
    update();
}

QString RangeSlider::secondLabel(int second) const
{
    if (!m_labelsInSeconds)
        return QString::number(qRound(second * m_frameRate));
    if (second < 60)
        return QString("%1 s").arg(second);
    return QString("%1:%2").arg(second / 60).arg(second % 60, 2, 10, QChar('0'));
}

int RangeSlider::secondStep(double minimumPixels) const
{
    const double span = m_viewLast - m_viewFirst;
    if (m_frameRate <= 0 || span <= 0)
        return 0;
    const double perSecond = trackRect().width() / span * m_frameRate;
    static const int steps[] = {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200};
    for (int candidate : steps)
        if (candidate * perSecond >= minimumPixels)
            return candidate;
    return 0;
}

QVector<int> RangeSlider::labelledSeconds() const
{
    QVector<int> seconds;
    const QRect track = trackRect();
    const double span = m_viewLast - m_viewFirst;
    if (m_frameRate <= 0 || span <= 0)
        return seconds;
    const double perSecond = track.width() / span * m_frameRate;
    Q_UNUSED(perSecond); // however far out: the step grows to minutes
    QFont small = font(); small.setPointSizeF(std::max(6.0, small.pointSizeF() - 1));
    const QFontMetrics metrics(small);
    // As wide as the longest label in view, plus air on both sides.
    const int widest = metrics.horizontalAdvance(secondLabel(int(m_viewLast / m_frameRate) + 1));
    const int step = secondStep(widest + 36.0);
    if (!step)
        return seconds;
    for (int second = int(std::ceil(m_viewFirst / m_frameRate / step)) * step; second * m_frameRate <= m_viewLast; second += step) {
        const double x = frameX(second * m_frameRate);
        const int half = metrics.horizontalAdvance(secondLabel(second)) / 2 + 2;
        if (x - half < track.left() || x + half > track.right())
            continue; // it would hang past an end of the track
        if (std::abs(x - frameX(m_end)) < half + 10)
            continue; // the End marker hangs at the same height
        seconds.append(second);
    }
    return seconds;
}

void RangeSlider::setRangeValues(int start, int end)
{
    const int clampedStart = std::clamp(start, m_minimum, m_maximum);
    const int clampedEnd = std::clamp(end, clampedStart, std::max(clampedStart, m_maximum - m_tailFrames));
    if (m_start == clampedStart && m_end == clampedEnd)
        return;

    m_start = clampedStart;
    m_end = clampedEnd;
    m_playhead = std::clamp(m_playhead, m_start, m_end + m_tailFrames);
    update();
    emit rangeChanged(m_start, m_end, m_start);
}

void RangeSlider::setTailFrames(int frames)
{
    frames = std::max(0, frames);
    if (m_tailFrames == frames)
        return;
    m_tailFrames = frames;
    update();
}

void RangeSlider::setOverlapFrames(int frames)
{
    frames = std::max(0, frames);
    if (m_overlapFrames == frames)
        return;
    m_overlapFrames = frames;
    update();
}

void RangeSlider::setPlayheadValue(int value)
{
    const int clamped = std::clamp(value, m_minimum, m_maximum);
    if (m_playhead == clamped)
        return;

    m_playhead = clamped;
    // Zoomed in, the view pages along to keep the playhead in sight (playback, stepping).
    const double span = m_viewLast - m_viewFirst;
    if (m_playhead > m_viewLast)
        setView(m_playhead - span * 0.1, span);
    else if (m_playhead < m_viewFirst)
        setView(m_playhead - span * 0.9, span);
    update();
}

double RangeSlider::zoom() const
{
    const double span = m_viewLast - m_viewFirst;
    return span > 0 ? (m_maximum - m_minimum) / span : 1;
}

void RangeSlider::resetView()
{
    setView(m_minimum, m_maximum - m_minimum);
}

// The view keeps inside the capture and never narrower than two frames.
void RangeSlider::setView(double first, double span)
{
    const double full = m_maximum - m_minimum;
    span = std::clamp(span, std::min(full, 2.0), full);
    first = std::clamp(first, double(m_minimum), m_maximum - span);
    if (first == m_viewFirst && first + span == m_viewLast)
        return;
    m_viewFirst = first;
    m_viewLast = first + span;
    update();
    emit viewChanged(m_viewFirst, m_viewLast);
}

void RangeSlider::zoomAt(double factor, int x)
{
    const QRect track = trackRect();
    const double t = std::clamp((x - track.left()) / double(track.width()), 0.0, 1.0);
    const double span = m_viewLast - m_viewFirst, anchor = m_viewFirst + t * span;
    const double next = std::clamp(span / factor, std::min(double(m_maximum - m_minimum), 2.0), double(m_maximum - m_minimum));
    setView(anchor - t * next, next);
}

void RangeSlider::panByPixels(double pixels)
{
    const double span = m_viewLast - m_viewFirst;
    setView(m_viewFirst - pixels / std::max(1, trackRect().width()) * span, span);
}

QSize RangeSlider::sizeHint() const
{
    return QSize(640, 40);
}

void RangeSlider::setTrackInsets(int left, int right)
{
    // The end markers reach 8 px past the track on either side.
    left = std::max(9, left); right = std::max(9, right);
    if (m_leftInset == left && m_rightInset == right)
        return;
    m_leftInset = left; m_rightInset = right;
    update();
}

void RangeSlider::setLabel(const QString &text, int x)
{
    if (m_label == text && m_labelX == x)
        return;
    m_label = text; m_labelX = x;
    update();
}

// The track sits near the top: the Start marker above it, the End marker just below, and
// the row of second labels under that.
QRect RangeSlider::trackRect() const
{
    const int y = 14;
    return QRect(m_leftInset, y, std::max(1, width() - m_leftInset - m_rightInset), 4);
}

double RangeSlider::frameX(double value) const
{
    const QRect track = trackRect();
    const double span = m_viewLast - m_viewFirst;
    if (span <= 0)
        return track.left();
    return track.left() + (value - m_viewFirst) / span * track.width();
}

int RangeSlider::valueToX(int value) const
{
    return qRound(frameX(value));
}

int RangeSlider::xToValue(int x) const
{
    const QRect track = trackRect();
    if (m_maximum <= m_minimum)
        return m_minimum;

    const int clampedX = std::clamp(x, track.left(), track.right());
    const double t = static_cast<double>(clampedX - track.left()) / static_cast<double>(track.width());
    return std::clamp(int(std::lround(m_viewFirst + t * (m_viewLast - m_viewFirst))), m_minimum, m_maximum);
}

QRect RangeSlider::triangleHandleRect(int value, bool top) const
{
    constexpr int halfWidth = 8;
    constexpr int heightPx = 8;
    const int x = valueToX(value);
    const QRect track = trackRect();
    const int y = top ? track.top() - heightPx - 4 : track.bottom() + 3;
    return QRect(x - halfWidth, y, halfWidth * 2, heightPx);
}

// Where a press takes a triangle: its whole band above (Start) or below (End) the track,
// as wide as the triangle and a pixel more, so it is caught without aiming at its few pixels.
QRect RangeSlider::triangleHitRect(int value, bool top) const
{
    constexpr int halfWidth = 9;
    const int x = valueToX(value);
    const QRect track = trackRect();
    return top ? QRect(x - halfWidth, 0, halfWidth * 2, track.top())
               : QRect(x - halfWidth, track.bottom() + 1, halfWidth * 2, std::max(1, height() - track.bottom() - 1));
}

void RangeSlider::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    const QRect track = trackRect();
    if (!m_label.isEmpty()) {
        // Centred on the track; elided rather than reaching the Start marker.
        const QRect area(m_labelX, track.center().y() - height() / 2, track.left() - 12 - m_labelX, height());
        if (area.width() > 0) {
            painter.setPen(palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled, QPalette::Text));
            painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, fontMetrics().elidedText(m_label, Qt::ElideRight, area.width()));
            // Zoomed in, the level sits just left of the name, in its font but muted.
            if (zoom() > 1.001) {
                painter.setPen(palette().color(QPalette::Disabled, QPalette::Text));
                const QRect before(0, area.top(), std::max(0, m_labelX - 6), area.height());
                painter.drawText(before, Qt::AlignRight | Qt::AlignVCenter, QString(QChar(0x00d7)) + QString::number(zoom(), 'f', zoom() < 10 ? 1 : 0));
            }
        }
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(70, 70, 70));
    painter.drawRoundedRect(track, 2, 2);

    QRect selected = track;
    selected.setLeft(std::max(track.left(), valueToX(m_start)));
    selected.setRight(std::min(track.right(), valueToX(m_end)));
    painter.setBrush(QColor(65, 176, 24));
    if (selected.width() > 0)
        painter.drawRoundedRect(selected, 2, 2);
    // A Loop morph's frames, after End: they play with the range, in the morph's violet.
    if (m_tailFrames > 0) {
        QRect tail = track;
        tail.setLeft(std::max(track.left(), valueToX(m_end) + 1));
        tail.setRight(std::min(track.right(), valueToX(m_end + m_tailFrames)));
        painter.setBrush(QColor(139, 92, 246));
        if (tail.width() > 0)
            painter.drawRoundedRect(tail, 2, 2);
    }
    // Or the frames before End it overlaps, in the same violet over the range.
    if (m_overlapFrames > 0) {
        QRect overlap = track;
        overlap.setLeft(std::max(track.left(), valueToX(m_end - m_overlapFrames)));
        overlap.setRight(std::min(track.right(), valueToX(m_end - 1)));
        painter.setBrush(QColor(139, 92, 246));
        if (overlap.width() > 0)
            painter.drawRoundedRect(overlap, 2, 2);
    }

    // Ticks in a much lighter green, every second or every few as the zoom lets them stay
    // apart: long and bright where a label goes, short and faint between. Zoomed in, one per
    // frame too, halfway between that and the track's green. Packed closer they would smear.
    const double span = m_viewLast - m_viewFirst;
    if (m_frameRate > 0 && span > 0) {
        const double perFrame = track.width() / span, perSecond = perFrame * m_frameRate;
        // The labels' step, measured as they are (the smaller font), so the long ticks fall on them.
        QFont labelFont = font(); labelFont.setPointSizeF(std::max(6.0, labelFont.pointSizeF() - 1));
        const int tickStep = secondStep(14), labelStep = secondStep(QFontMetrics(labelFont).horizontalAdvance(secondLabel(int(m_viewLast / m_frameRate) + 1)) + 36.0);
        const bool seconds = tickStep == 1, frames = perFrame >= 6;
        Q_UNUSED(perSecond);
        painter.save(); painter.setRenderHint(QPainter::Antialiasing, false);
        auto tick = [&](double frame, int reach, const QColor &colour) {
            const int x = qRound(frameX(frame));
            painter.setPen(QPen(colour, 1)); painter.drawLine(x, track.top() - reach, x, track.bottom() + reach);
        };
        if (frames) {
            for (int frame = int(std::ceil(m_viewFirst)); frame <= m_viewLast; ++frame) {
                const double second = frame / m_frameRate;
                if (seconds && std::abs(second - std::round(second)) * m_frameRate < 0.5)
                    continue; // a second tick goes here
                tick(frame, 1, QColor(165, 222, 140)); // drawn alongside the seconds: a touch brighter
            }
        }
        if (tickStep)
            for (int second = int(std::ceil(m_viewFirst / m_frameRate / tickStep)) * tickStep; second * m_frameRate <= m_viewLast; second += tickStep) {
                const bool major = labelStep && second % labelStep == 0;
                tick(second * m_frameRate, major ? 2 : 1, major ? QColor(198, 236, 180) : QColor(150, 205, 128));
            }
        painter.restore();
        // Chunk changes, small and distinct from the frame/second ticks, unless hidden with the
        // toggle. Packed changes share a pixel rather than accumulating brightness when the
        // timeline is zoomed out.
        if (!m_chunkBoundaries.isEmpty() && m_chunksVisible) {
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing, false);
            painter.setClipRect(track.adjusted(0, -2, 0, 2));
            painter.setPen(QPen(QColor(244, 197, 66), 2));
            int previousX = -1;
            for (double frame : m_chunkBoundaries) {
                if (!std::isfinite(frame) || frame < m_viewFirst || frame > m_viewLast)
                    continue;
                const int x = qRound(frameX(frame));
                if (x == previousX)
                    continue;
                painter.drawLine(x, track.top() - 2, x, track.bottom() + 2);
                previousX = x;
            }
            painter.restore();
        }
        // Some of the seconds, named: time or frame, as the timeline counts.
        const auto labelled = labelledSeconds();
        if (!labelled.isEmpty()) {
            painter.save();
            QFont small = font(); small.setPointSizeF(std::max(6.0, small.pointSizeF() - 1)); painter.setFont(small);
            QColor colour = palette().color(QPalette::Text); colour.setAlpha(150); painter.setPen(colour);
            const int top = track.bottom() + 7, height = QFontMetrics(small).height();
            for (int second : labelled) {
                const int x = qRound(frameX(second * m_frameRate));
                painter.drawText(QRect(x - 60, top, 120, height), Qt::AlignHCenter | Qt::AlignTop, secondLabel(second));
            }
            painter.restore();
        }
    }


    // Only what lies in the view is drawn; the markers still reach just past the track ends.
    auto visible = [&](int value) { return value >= m_viewFirst - 1e-6 && value <= m_viewLast + 1e-6; };
    const int playheadX = valueToX(m_playhead);
    // What a press takes lights up: the time in amber, Start or End in the editor's red.
    painter.setPen(QPen(m_hover == DragHandle::Playhead ? QColor(250, 170, 60) : QColor(Qt::white), 2));
    if (visible(m_playhead))
        painter.drawLine(playheadX, track.top() - 7, playheadX, track.bottom() + 11);

    auto drawTriangle = [&](int value, bool top, const QColor& fill) {
        const QRect rect = triangleHandleRect(value, top);
        const int x = valueToX(value);
        QPolygon polygon;
        if (top) {
            polygon << QPoint(x, rect.bottom())
                    << QPoint(rect.left(), rect.top())
                    << QPoint(rect.right(), rect.top());
        } else {
            polygon << QPoint(x, rect.top())
                    << QPoint(rect.left(), rect.bottom())
                    << QPoint(rect.right(), rect.bottom());
        }

        painter.setBrush(fill);
        painter.setPen(QPen(QColor(30, 30, 30), 1));
        painter.drawPolygon(polygon);
    };

    auto fill = [&](DragHandle handle) {
        if (m_locked) return QColor(115, 115, 115);
        return m_hover == handle || (m_dragging && m_dragHandle == handle) ? EditorTheme::accent() : QColor(245, 245, 245);
    };
    if (visible(m_start))
        drawTriangle(m_start, true, fill(DragHandle::Start));
    if (visible(m_end))
        drawTriangle(m_end, false, fill(DragHandle::End));
}

QIcon RangeSlider::lockIcon()
{
    QIcon icon;
    for (auto mode : {QIcon::Normal, QIcon::Active, QIcon::Selected, QIcon::Disabled})
        for (auto state : {QIcon::Off, QIcon::On}) {
            QPixmap pixmap(96, 96);
            pixmap.setDevicePixelRatio(4);
            pixmap.fill(Qt::transparent);
            QPainter p(&pixmap);
            p.setRenderHint(QPainter::Antialiasing);
            const bool on = state == QIcon::On;
            const QColor colour = mode == QIcon::Disabled ? QColor("#606060") : on ? QColor("#eeeeee") : QColor("#888888");
            // The shackle: shut into the body, or lifted and swung open.
            p.setPen(QPen(colour, 2, Qt::SolidLine, Qt::RoundCap));
            p.setBrush(Qt::NoBrush);
            QPainterPath shackle;
            if (on) {
                shackle.moveTo(8, 11); shackle.lineTo(8, 8);
                shackle.arcTo(QRectF(8, 4, 8, 8), 180, -180);
                shackle.lineTo(16, 11);
            } else {
                shackle.moveTo(16, 11); shackle.lineTo(16, 6);
                shackle.arcTo(QRectF(16, 2, 8, 8), 180, -180);
                shackle.lineTo(24, 7);
            }
            p.drawPath(shackle);
            p.setPen(Qt::NoPen);
            p.setBrush(colour);
            p.drawRoundedRect(QRectF(5.5, 11, 13, 10), 2, 2);
            p.end();
            icon.addPixmap(pixmap, mode, state);
        }
    return icon;
}

void RangeSlider::setRangeLocked(bool locked)
{
    if (m_locked == locked)
        return;
    m_locked = locked;
    update();
}

// On a triangle itself, that one; otherwise near the time line a press takes it, even over
// Start's or End's band: only away from it does the band take its triangle.
RangeSlider::DragHandle RangeSlider::handleAt(const QPoint &pos) const
{
    const QRect track = trackRect();
    if (!m_locked && triangleHandleRect(m_start, true).adjusted(-2, -2, 2, 2).contains(pos))
        return DragHandle::Start;
    if (!m_locked && triangleHandleRect(m_end, false).adjusted(-2, -2, 2, 2).contains(pos))
        return DragHandle::End;
    if (std::abs(pos.x() - valueToX(m_playhead)) <= 4 && pos.y() >= track.top() - 9 && pos.y() <= track.bottom() + 13)
        return DragHandle::Playhead;
    if (!m_locked && triangleHitRect(m_start, true).contains(pos))
        return DragHandle::Start;
    if (!m_locked && triangleHitRect(m_end, false).contains(pos))
        return DragHandle::End;
    return DragHandle::Playhead;
}

void RangeSlider::setHover(DragHandle hover)
{
    if (m_hover == hover)
        return;
    m_hover = hover;
    if (hover == DragHandle::Start || hover == DragHandle::End)
        setCursor(Qt::SizeHorCursor);
    else
        unsetCursor();
    update();
}

void RangeSlider::leaveEvent(QEvent* event)
{
    if (m_dragHandle == DragHandle::None)
        setHover(DragHandle::None);
    QWidget::leaveEvent(event);
}

void RangeSlider::mousePressEvent(QMouseEvent* event)
{
    if (event->button()==Qt::MiddleButton) {m_panning=true;m_panX=event->position().x();setCursor(Qt::ClosedHandCursor);return;}
    if (event->button()!=Qt::LeftButton) {event->ignore();return;}
    // The name to the left is not part of the track.
    if (event->position().x() < trackRect().left() - 10) {event->ignore();return;}
    const QPoint pos = event->position().toPoint();
    // Anywhere but on Start's or End's triangle sets the time: they move only by their
    // triangles, and only when dragged.
    m_dragHandle = handleAt(pos);
    m_dragging = false;
    m_pressX = pos.x();
    if (m_dragHandle == DragHandle::Playhead) {
        setDraggedValue(xToValue(pos.x()));
        return;
    }
    m_grabDx = valueToX(m_dragHandle == DragHandle::Start ? m_start : m_end) - pos.x();
}

void RangeSlider::mouseMoveEvent(QMouseEvent* event)
{
    if (m_panning) {panByPixels(event->position().x()-m_panX);m_panX=event->position().x();return;}
    const int x = qRound(event->position().x());
    if (m_dragHandle == DragHandle::None) {
        // The time line lights up only near it: elsewhere a click still sets the time.
        const QPoint pos = event->position().toPoint();
        const DragHandle hover = handleAt(pos);
        setHover(hover != DragHandle::Playhead || std::abs(pos.x() - valueToX(m_playhead)) <= 4 ? hover : DragHandle::None);
        return;
    }
    if (m_dragHandle == DragHandle::Playhead) {
        setDraggedValue(xToValue(x));
        return;
    }
    if (!m_dragging && std::abs(x - m_pressX) < 4)
        return;
    m_dragging = true;
    setDraggedValue(xToValue(x + m_grabDx));
}

void RangeSlider::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button()==Qt::MiddleButton && m_panning) {m_panning=false;unsetCursor();return;}
    const bool edited = draggingRange();
    m_dragHandle = DragHandle::None;
    m_dragging = false;
    setHover(DragHandle::None);
    update();
    if (edited)
        emit rangeEditFinished(m_start, m_end);
}

// Double-click the name (or the middle button anywhere): back to the whole capture.
void RangeSlider::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button()==Qt::MiddleButton || (event->button()==Qt::LeftButton && event->position().x() < trackRect().left() - 10)) {resetView();return;}
    mousePressEvent(event);
}

// Wheel zooms about the pointer; Shift+wheel or a horizontal wheel pans.
void RangeSlider::wheelEvent(QWheelEvent* event)
{
    const QPoint delta = event->angleDelta();
    if (delta.x() != 0 || (event->modifiers() & Qt::ShiftModifier)) {
        const int steps = delta.x() != 0 ? delta.x() : delta.y();
        panByPixels(steps / 120.0 * trackRect().width() * 0.1);
    } else if (delta.y() != 0) {
        zoomAt(std::pow(1.25, delta.y() / 120.0), qRound(event->position().x()));
    }
    event->accept();
}

void RangeSlider::setDraggedValue(int value)
{
    int previewFrame = value;
    if (m_dragHandle == DragHandle::Start) {
        m_start = std::clamp(value, m_minimum, m_end);
        m_playhead = m_start;
        previewFrame = m_start;
    } else if (m_dragHandle == DragHandle::End) {
        m_end = std::clamp(value, m_start, std::max(m_start, m_maximum - m_tailFrames));
        m_playhead = m_end;
        previewFrame = m_end;
    } else if (m_dragHandle == DragHandle::Playhead) {
        // Locked, the time stays within the range (and the morph frames it plays).
        m_playhead = m_locked ? std::clamp(value, m_start, std::min(m_maximum, m_end + m_tailFrames))
                              : std::clamp(value, m_minimum, m_maximum);
        previewFrame = m_playhead;
        update();
        emit playheadChanged(m_playhead);
        return;
    }

    update();
    emit rangeChanged(m_start, m_end, previewFrame);
}

bool RangeSlider::event(QEvent* event)
{
    if (event->type() == QEvent::ToolTip && !m_chunkBoundaries.isEmpty()) {
        auto* help = static_cast<QHelpEvent*>(event);
        const QRect track = trackRect();
        if (help->pos().x() >= track.left() && help->pos().x() <= track.right() && std::abs(help->pos().y() - track.center().y()) <= 8) {
            const double frame = m_viewFirst + (help->pos().x() - track.left()) / std::max(1.0, double(track.width())) * (m_viewLast - m_viewFirst);
            const int chunk = int(std::upper_bound(m_chunkBoundaries.begin(), m_chunkBoundaries.end(), frame + 0.5) - m_chunkBoundaries.begin());
            const int first = chunk == 0 ? m_minimum : int(std::lround(m_chunkBoundaries[chunk - 1]));
            const int last = chunk < m_chunkBoundaries.size() ? int(std::lround(m_chunkBoundaries[chunk])) - 1 : m_maximum;
            QToolTip::showText(help->globalPos(), tr("%1 %2 \u00b7 frames %3\u2013%4").arg(m_chunkName).arg(chunk).arg(first).arg(last), this);
            return true;
        }
    }
    return QWidget::event(event);
}
