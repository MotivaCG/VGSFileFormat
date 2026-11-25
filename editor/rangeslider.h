// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#pragma once
#include <QVector>
#include <QIcon>
#include <QWidget>
// Adapted from Gracia Converter frame range control.
class RangeSlider : public QWidget
{
    Q_OBJECT

public:
    explicit RangeSlider(QWidget* parent = nullptr);

    void setFrameRange(int minimum, int maximum);
    // Frames per second, for the second and frame ticks.
    void setFrameRate(double fps);
    // Whether the second labels under the track read as times or as frame numbers.
    void setLabelsInSeconds(bool seconds);
    // Small yellow ticks at internal chunk changes. Empty by default (the viewer).
    // Positions are in frames and may be fractional, just like the second ticks.
    void setChunkBoundaries(const QVector<double> &frames);
    // Shown or hidden with the toggle before the timeline's clock.
    void setChunksVisible(bool visible);
    bool chunksVisible() const { return m_chunksVisible; }
    // That toggle's icon: a line with three marks, yellow when on.
    static QIcon chunkMarksIcon();
    // The range lock's icon: a padlock, open when off, shut when on.
    static QIcon lockIcon();
    // What a chunk is called in the tooltip over its band ("Chunk", "Interval").
    void setChunkName(const QString &name) { m_chunkName = name; }
    // The seconds labelled under the track: a regular step (1, 2, 5, 10, 15, 30 s, minutes...)
    // wide enough apart to read, none cut off at the track's ends; empty when the second
    // ticks themselves are too dense to draw.
    QVector<int> labelledSeconds() const;
    // Seconds between labels, and between ticks: steps of 1, 2, 5, 10, 15, 30 s, 1 min... wide
    // enough apart at this zoom (0: none fit).
    int secondStep(double minimumPixels) const;
    QString secondLabel(int second) const;
    void setRangeValues(int start, int end);
    // Frames added after End that play with the range (a Loop morph's), drawn after it; the
    // frame range must reach them. 0 for none.
    void setTailFrames(int frames);
    int tailFrames() const { return m_tailFrames; }
    // Frames just before End that a Loop morph overlaps instead, drawn over the range. 0 for none.
    void setOverlapFrames(int frames);
    int overlapFrames() const { return m_overlapFrames; }
    void setPlayheadValue(int value);
    int startValue() const { return m_start; }
    int endValue() const { return m_end; }
    int playheadValue() const { return m_playhead; }
    // Where the track runs, from each side of the widget; it can line up with other tracks.
    void setTrackInsets(int left, int right);
    // A name drawn left of the track from x, like the modifier names under it.
    void setLabel(const QString &text, int x);
    QString label() const { return m_label; }
    int labelX() const { return m_labelX; }
    // Zoom and pan: the frames the track shows, first to last. Not saved; a newly opened
    // capture starts at 100%.
    double viewFirst() const { return m_viewFirst; }
    double viewLast() const { return m_viewLast; }
    double zoom() const;
    void resetView();
    void zoomAt(double factor, int x);
    void panByPixels(double pixels);
    QRect trackRect() const;
    // Locked, Start and End are drawn grey and stay put, and the time is dragged only within
    // the range (and the morph frames it plays): a press anywhere takes the time.
    void setRangeLocked(bool locked);
    bool rangeLocked() const { return m_locked; }
    // Start or End is being dragged; rangeEditFinished follows on release.
    bool draggingRange() const { return m_dragging && (m_dragHandle == DragHandle::Start || m_dragHandle == DragHandle::End); }

signals:
    void rangeChanged(int start, int end, int previewFrame);
    void rangeEditFinished(int start, int end);
    void playheadChanged(int frame);
    void viewChanged(double first, double last);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;
    bool event(QEvent* event) override; // the chunk under the mouse, as a tooltip
    QSize sizeHint() const override;

private:
    enum class DragHandle { None, Start, End, Playhead };

    int valueToX(int value) const;
    int xToValue(int x) const;
    QRect triangleHandleRect(int value, bool top) const;
    QRect triangleHitRect(int value, bool top) const;
    DragHandle handleAt(const QPoint &pos) const;
    void setHover(DragHandle hover);
    void setDraggedValue(int value);
    void setView(double first, double span);
    double frameX(double value) const;

    int m_minimum = 0;
    int m_maximum = 0;
    int m_start = 0;
    int m_end = 0;
    int m_playhead = 0;
    int m_tailFrames = 0;
    int m_overlapFrames = 0;
    int m_leftInset = 10, m_rightInset = 10;
    QString m_label;
    double m_viewFirst = 0, m_viewLast = 0;
    double m_frameRate = 0;
    QVector<double> m_chunkBoundaries;
    bool m_chunksVisible = true;
    QString m_chunkName = QStringLiteral("Chunk");
    bool m_labelsInSeconds = false;
    bool m_panning = false;
    double m_panX = 0;
    int m_labelX = 0;
    DragHandle m_dragHandle = DragHandle::None;
    DragHandle m_hover = DragHandle::None;
    bool m_locked = false;
    // Start and End move only once dragged a few pixels, and by the drag: a click leaves them.
    bool m_dragging = false;
    int m_pressX = 0, m_grabDx = 0;
};

