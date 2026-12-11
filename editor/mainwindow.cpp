// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#include "mainwindow.h"
#include "licensemanagement.h"
#include "displayscaling.h"
#include "viewport.h"
#include "viewcube.h"
#include "modifierpanel.h"
#include "animationpanel.h"
#include "capturesettingsdialog.h"
#include "exportcapture.h"
#include "exporttask.h"
#include "taskqueuedialog.h"
#include "audiopreview.h"
#include "loopmorph.h"
#include <QSplitter>
#include <QToolBar>
#include <QProgressDialog>
#include <QDialogButtonBox>
#include <atomic>
#include <QAction>
#include <QApplication>
#include <iterator>
#include <QEventLoop>
#include <QJsonObject>
#include <QDateTime>
#include <QStandardPaths>
#include <QBuffer>
#include <QCheckBox>
#include <QButtonGroup>
#include <QComboBox>
#include <QCursor>
#include <QDesktopServices>
#include <QCloseEvent>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <set>
#include <QFileInfo>
#include <QFormLayout>
#include <QStyleOptionComboBox>
#include <QStylePainter>
#include <QHeaderView>
#include <QTableWidget>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QImage>
#include <QInputDialog>
#include <QLineEdit>
#include <QAbstractSpinBox>
#include <QPointer>
#include <QJsonDocument>
#include <QIcon>
#include <QLabel>
#include <QResizeEvent>
#include <QMenuBar>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QAbstractItemView>
#include <QHelpEvent>
#include <QToolTip>
#include <QPushButton>
#include <QPixmap>
#include <QPainter>
#include <QPainterPath>
#include <QHash>
#include <QSettings>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QScreen>
#include "rangeslider.h"
#include <QSpinBox>
#include <functional>
#include <utility>
#include <QSlider>
#include <QStatusBar>
#include <QStyle>
#include <QStyleOptionButton>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

class AudioPathLabel final : public QLabel {
    QString fullText_;
    bool external_ = false;
    void updateText() {
        setText(external_ ? fontMetrics().elidedText(fullText_,Qt::ElideMiddle,
            std::max(0,contentsRect().width()-2*margin())) : fullText_);
    }
public:
    AudioPathLabel() {
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    }
    void setSource(const QString &path,const QString &description) {
        external_=!path.isEmpty();
        const QString fullPath=external_ ? QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()) : QString();
        fullText_=external_ ? fullPath+(QFileInfo::exists(path) ? QString() : tr(" (not found)")) : description;
        setToolTip(fullPath);
        setWordWrap(!external_);
        updateText();
    }
protected:
    void resizeEvent(QResizeEvent *event) override {QLabel::resizeEvent(event);updateText();}
    void changeEvent(QEvent *event) override {
        QLabel::changeEvent(event);
        if (event->type()==QEvent::FontChange || event->type()==QEvent::StyleChange) updateText();
    }
};

static QIcon transportIcon(QStyle *style,QStyle::StandardPixmap symbol,const QColor &colour = QColor("#eeeeee")) {
    QIcon icon;
    for (auto mode : {QIcon::Normal,QIcon::Disabled}) {
        QPixmap pixmap = style->standardIcon(symbol).pixmap(24,24);
        QPainter painter(&pixmap); painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(pixmap.rect(),mode==QIcon::Disabled ? QColor("#777777") : colour); painter.end();
        icon.addPixmap(pixmap,mode);
    }
    return icon;
}
// Stepping a frame: a bar and an open triangle pointing away from it, |< or >|, drawn in the
// transport's greys.
static QIcon frameStepIcon(bool forward) {
    QIcon icon;
    for (auto mode:{QIcon::Normal,QIcon::Disabled}) {
        QPixmap pixmap(48,48);pixmap.setDevicePixelRatio(2);pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);painter.setRenderHint(QPainter::Antialiasing);
        const QColor colour=mode==QIcon::Disabled ? QColor("#777777") : QColor("#eeeeee");
        QTransform mirror;if (forward) mirror=QTransform(-1,0,0,1,24,0);painter.setTransform(mirror);
        painter.setPen(Qt::NoPen);painter.setBrush(colour);painter.drawRect(QRectF(5.5,6,2,12));
        painter.setPen(QPen(colour,1.6,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));painter.setBrush(Qt::NoBrush);
        painter.drawPolygon(QPolygonF{{18.5,6.5},{18.5,17.5},{9.5,12}});
        painter.end();icon.addPixmap(pixmap,mode);
    }
    return icon;
}
static QIcon bakeCacheIcon() {
    QIcon icon;
    for (auto mode:{QIcon::Normal,QIcon::Disabled}) {
        QPixmap pixmap(48,48);pixmap.setDevicePixelRatio(2);pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);painter.setRenderHint(QPainter::Antialiasing);
        const QColor colour=mode==QIcon::Disabled ? QColor("#777777") : QColor("#eeeeee");
        painter.setPen(QPen(colour,1.4,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(QRectF(3,4,13,4.5));painter.drawLine(QPointF(3,6.25),QPointF(3,18));painter.drawLine(QPointF(16,6.25),QPointF(16,18));
        painter.drawArc(QRectF(3,9.25,13,4.5),180*16,180*16);painter.drawArc(QRectF(3,15.5,13,5),180*16,180*16);
        QPainterPath bolt;bolt.addPolygon(QPolygonF{{17,9},{13,16},{16.5,16},{15,22},{21,13},{17.5,13},{20,9}});bolt.closeSubpath();
        // A transparent gap keeps the bolt distinct from the cylinder on hover too.
        painter.setCompositionMode(QPainter::CompositionMode_Clear);painter.setPen(QPen(colour,3,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));painter.setBrush(colour);painter.drawPath(bolt);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);painter.setPen(Qt::NoPen);painter.drawPath(bolt);
        painter.end();icon.addPixmap(pixmap,mode);
    }
    return icon;
}
static QIcon cacheInfoIcon() {
    QIcon icon;
    for (auto mode:{QIcon::Normal,QIcon::Disabled}) {
        QPixmap pixmap(40,40);pixmap.setDevicePixelRatio(2);pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);painter.setRenderHint(QPainter::Antialiasing);
        const QColor colour=mode==QIcon::Disabled ? QColor("#777777") : QColor("#eeeeee");
        painter.setPen(QPen(colour,1.5,Qt::SolidLine,Qt::RoundCap));painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(QRectF(3,3,14,14));painter.drawPoint(QPointF(10,6.5));painter.drawLine(QPointF(10,9.5),QPointF(10,14));
        painter.end();icon.addPixmap(pixmap,mode);
    }
    return icon;
}
// A system theme icon (the same set as the modifier toolbar), tinted to the editor's greys.
static QIcon themeIcon(QIcon::ThemeIcon name,const QIcon &fallback) {
    const QIcon source=QIcon::fromTheme(name,fallback);QIcon icon;
    for (auto mode:{QIcon::Normal,QIcon::Disabled}) {
        QPixmap pixmap=source.pixmap(20,20);QPainter tint(&pixmap);tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
        tint.fillRect(pixmap.rect(),mode==QIcon::Disabled ? QColor("#666666") : QColor("#e6e6e6"));tint.end();icon.addPixmap(pixmap,mode);
    }
    return icon;
}
static QIcon editorButtonIcon(const QString &resource,bool checkedOnly,const QString &offResource={}) {
    // State variants are generated at runtime; the supplied PNGs remain untouched.
    static QHash<QString,QIcon> cache;
    const QString key = resource+(checkedOnly ? ":toggle:" : ":selection:")+offResource;
    if (cache.contains(key)) return cache.value(key);
    const QPixmap original(resource),off(offResource.isEmpty() ? resource : offResource);
    auto tinted = [&](const QPixmap &source,const QColor &colour) {
        QPixmap result = source; QPainter painter(&result);
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn); painter.fillRect(result.rect(),colour);
        painter.end(); return result;
    };
    const QPixmap inactive=tinted(off,QColor("#888888")),disabledOn=tinted(original,QColor("#606060")),disabledOff=tinted(off,QColor("#606060"));
    QIcon icon;
    for (auto mode : {QIcon::Normal,QIcon::Active,QIcon::Selected}) {
        icon.addPixmap(original,mode,QIcon::On);
        icon.addPixmap(checkedOnly ? inactive : off,mode,QIcon::Off);
    }
    icon.addPixmap(disabledOn,QIcon::Disabled,QIcon::On); icon.addPixmap(disabledOff,QIcon::Disabled,QIcon::Off);
    cache.insert(key,icon); return icon;
}

static QIcon timelineClockIcon() {
    // Qt has no StandardPixmap clock; use its icon theme with a vector fallback.
    QPixmap fallback(48,48);fallback.fill(Qt::transparent);
    QPainter painter(&fallback);painter.setRenderHint(QPainter::Antialiasing);painter.setPen(QPen(Qt::white,3,Qt::SolidLine,Qt::RoundCap));
    painter.drawEllipse(QPointF(24,24),18,18);painter.drawLine(QPointF(24,24),QPointF(24,13));painter.drawLine(QPointF(24,24),QPointF(33,28));painter.end();
    const auto source=QIcon::fromTheme("clock",QIcon::fromTheme("preferences-system-time",QIcon(fallback)));
    QIcon result;
    for (auto mode:{QIcon::Normal,QIcon::Active,QIcon::Selected,QIcon::Disabled}) for (auto state:{QIcon::Off,QIcon::On}) {
        auto pixmap=source.pixmap(24,24);QPainter tint(&pixmap);tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
        tint.fillRect(pixmap.rect(),mode==QIcon::Disabled ? QColor("#606060") : state==QIcon::On ? QColor("#eeeeee") : QColor("#888888"));tint.end();result.addPixmap(pixmap,mode,state);
    }
    return result;
}

// Drag horizontally on an axis label to scrub its spin box (Shift fine, Ctrl coarse, Esc cancels).
// A click without dragging focuses the field for typing. The cursor is hidden and warped back
// to the press point so the drag never runs into a screen edge.
// Qt also fires a "1" shortcut from the numpad's 1 when that key finds no shortcut of its
// own. Numpad digits are the viewport's views, so they go to the focused widget as keys.
// A combo that reads "Label: value" while closed, like the Background button and the Point
// size field beside it; the open list shows the plain choices. An item may carry a shorter
// closed form in ClosedTextRole ("2" rather than "SH2").
class PrefixedComboBox : public QComboBox {
public:
    static constexpr int ClosedTextRole = Qt::UserRole+1;
    explicit PrefixedComboBox(const QString &prefix,QWidget *parent=nullptr) : QComboBox(parent),prefix_(prefix) {
        connect(this,&QComboBox::currentIndexChanged,this,[this] {setAccessibleName(closedText());});
    }
    QString closedText() const {
        const auto closed = currentData(ClosedTextRole).toString();
        return prefix_+": "+(closed.isEmpty() ? currentText() : closed);
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QStylePainter painter(this);QStyleOptionComboBox option;initStyleOption(&option);option.currentText=closedText();
        painter.drawComplexControl(QStyle::CC_ComboBox,option);painter.drawControl(QStyle::CE_ComboBoxLabel,option);
    }
private:
    QString prefix_;
};
class NumpadDigitsAreNotShortcuts : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *watched,QEvent *event) override {
        if (event->type()==QEvent::ShortcutOverride) {
            const auto *key=static_cast<QKeyEvent *>(event);
            const auto *widget=qobject_cast<QWidget *>(watched);
            const bool numberField=widget && (qobject_cast<const QAbstractSpinBox *>(widget) || qobject_cast<const QAbstractSpinBox *>(widget->parentWidget()));
            // 1/2 switch render style elsewhere. A number field owns its digits,
            // including keys delivered to the spin box rather than its line edit.
            if (key->key()>=Qt::Key_0 && key->key()<=Qt::Key_9 &&
                ((key->modifiers() & Qt::KeypadModifier) || (numberField && !(key->modifiers() & (Qt::ControlModifier|Qt::AltModifier|Qt::MetaModifier))))) {event->accept();return true;}
        }
        return QObject::eventFilter(watched,event);
    }
};
// Counts mouse presses, so that one drag is told from the next, and lets Undo and Redo reach
// the editor from a number field instead of undoing the text typed in it.
class UndoInput : public QObject {
public:
    using QObject::QObject;
    static inline quint64 presses = 0, keys = 0;
    static inline bool held = false; // a mouse button is down, as the events have said
    bool eventFilter(QObject *watched,QEvent *event) override {
        if (event->type()==QEvent::MouseButtonPress || event->type()==QEvent::MouseButtonRelease) {
            held=static_cast<QMouseEvent *>(event)->buttons()!=Qt::NoButton;if (event->type()==QEvent::MouseButtonPress) ++presses;
        }
        else if (event->type()==QEvent::KeyPress) ++keys;
        else if (event->type()==QEvent::ShortcutOverride) {
            const auto *key=static_cast<QKeyEvent *>(event);const auto *widget=qobject_cast<QWidget *>(watched);
            const bool inField=widget && (qobject_cast<const QAbstractSpinBox *>(widget) || qobject_cast<const QAbstractSpinBox *>(widget->parentWidget()));
            const QKeySequence pressed(key->keyCombination());
            if (inField && (pressed==QKeySequence("Ctrl+Z") || pressed==QKeySequence("Ctrl+Y") || pressed==QKeySequence("Ctrl+Shift+Z"))) return true;
        }
        return QObject::eventFilter(watched,event);
    }
};
class SpinScrubber final : public QObject {
public:
    static void attach(QWidget *label,QDoubleSpinBox *spin,double pixelStep) {
        new SpinScrubber(label,spin,[spin] {return spin->value();},[spin](double v) {spin->setValue(v);},pixelStep);
    }
    // Whole numbers: the drag accumulates fractions and the field takes the nearest one.
    static void attach(QWidget *label,QSpinBox *spin,double pixelStep) {
        new SpinScrubber(label,spin,[spin] {return double(spin->value());},[spin](double v) {spin->setValue(int(std::lround(v)));},pixelStep);
    }
    // Any field, through functions that read and write its value in the units to scrub in.
    static void attach(QWidget *label,QAbstractSpinBox *spin,std::function<double()> get,std::function<void(double)> set,double pixelStep) {
        new SpinScrubber(label,spin,std::move(get),std::move(set),pixelStep);
    }
    // The label of a field laid out by a QFormLayout, if it has one.
    template<class Spin> static void attachFormLabel(Spin *spin,double pixelStep) {
        auto *form=spin->parentWidget() ? qobject_cast<QFormLayout *>(spin->parentWidget()->layout()) : nullptr;
        auto *label=form ? form->labelForField(spin) : nullptr;if (!label) return;
        attach(label,spin,pixelStep);
        spin->setToolTip(spin->toolTip()+(spin->toolTip().isEmpty() ? QString() : QStringLiteral("\n"))+tr("Drag the label to scrub: Shift fine, Ctrl coarse, Esc cancels."));
    }
protected:
    bool eventFilter(QObject *watched,QEvent *event) override {
        auto *label=static_cast<QWidget *>(watched);
        switch (event->type()) {
        case QEvent::MouseButtonPress: {
            auto *e=static_cast<QMouseEvent *>(event);
            if (e->button()!=Qt::LeftButton || !spin_->isEnabled()) return false;
            pressed_=true;dragging_=false;accumulated_=0;startValue_=get_();
            pressPos_=lastPos_=e->globalPosition().toPoint();label->grabKeyboard();
            return true;
        }
        case QEvent::MouseMove: {
            if (!pressed_) return false;
            auto *e=static_cast<QMouseEvent *>(event);const QPoint pos=e->globalPosition().toPoint();
            if (!dragging_) {
                if (std::abs(pos.x()-pressPos_.x())<3) return true;
                dragging_=true;label->setCursor(Qt::BlankCursor);
            }
            const double factor=e->modifiers()&Qt::ShiftModifier ? 0.1 : e->modifiers()&Qt::ControlModifier ? 10.0 : 1.0;
            accumulated_+=(pos.x()-lastPos_.x())*pixelStep_*factor;
            set_(startValue_+accumulated_);
            QCursor::setPos(pressPos_);lastPos_=pressPos_;
            return true;
        }
        case QEvent::MouseButtonRelease: {
            if (!pressed_ || static_cast<QMouseEvent *>(event)->button()!=Qt::LeftButton) return false;
            const bool clicked=!dragging_;finish(label);
            if (clicked) {spin_->setFocus(Qt::MouseFocusReason);spin_->selectAll();}
            return true;
        }
        case QEvent::ShortcutOverride:
            // Keep the window's Esc shortcut from swallowing the cancel key mid-drag.
            if (pressed_ && static_cast<QKeyEvent *>(event)->key()==Qt::Key_Escape) {event->accept();return true;}
            return false;
        case QEvent::KeyPress:
            if (pressed_ && static_cast<QKeyEvent *>(event)->key()==Qt::Key_Escape) {set_(startValue_);finish(label);return true;}
            return false;
        default: return false;
        }
    }
private:
    SpinScrubber(QWidget *label,QAbstractSpinBox *spin,std::function<double()> get,std::function<void(double)> set,double pixelStep)
        : QObject(label),spin_(spin),get_(std::move(get)),set_(std::move(set)),pixelStep_(pixelStep) {
        label->setCursor(Qt::SizeHorCursor);label->installEventFilter(this);
    }
    void finish(QWidget *label) {
        pressed_=dragging_=false;label->releaseKeyboard();label->setCursor(Qt::SizeHorCursor);
    }
    QAbstractSpinBox *spin_;
    std::function<double()> get_;
    std::function<void(double)> set_;
    double pixelStep_,startValue_=0,accumulated_=0;
    QPoint pressPos_,lastPos_;
    bool pressed_=false,dragging_=false;
};

// Covers the viewport and the timeline while a capture opens: says what is loading and for how
// long, with a turning arc, and takes the clicks meant for what it covers. It appears only after
// a moment, so a quick open does not flash.
class LoadingOverlay final : public QWidget {
public:
    explicit LoadingOverlay(QWidget *parent) : QWidget(parent) {
        setObjectName("loadingOverlay");setProperty("loading",false);hide();
        parent->installEventFilter(this);setGeometry(parent->rect());
        delay_.setSingleShot(true);delay_.setInterval(200);
        connect(&delay_,&QTimer::timeout,this,[this] {setGeometry(parentWidget()->rect());raise();show();tick_.start();});
        tick_.setInterval(40);connect(&tick_,&QTimer::timeout,this,[this] {update();});
    }
    void start(const QString &name) {
        name_=name;clock_.start();setProperty("loading",true);
        if (!cursor_) {QApplication::setOverrideCursor(Qt::BusyCursor);cursor_=true;}
        delay_.start();
    }
    void stop() {
        setProperty("loading",false);delay_.stop();tick_.stop();hide();
        if (cursor_) {QApplication::restoreOverrideCursor();cursor_=false;}
    }
protected:
    bool eventFilter(QObject *watched,QEvent *event) override {
        if (watched==parent() && event->type()==QEvent::Resize) setGeometry(parentWidget()->rect());
        return QWidget::eventFilter(watched,event);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.fillRect(rect(),QColor(10,12,14,170));
        const QPointF centre=QRectF(rect()).center()-QPointF(0,20);const double radius=18;
        p.setPen(QPen(QColor(255,255,255,40),4));p.drawEllipse(centre,radius,radius);
        const int angle=int(clock_.elapsed()*0.36)%360;
        p.setPen(QPen(QColor("#e6e6e6"),4,Qt::SolidLine,Qt::RoundCap));p.drawArc(QRectF(centre.x()-radius,centre.y()-radius,2*radius,2*radius),-angle*16,100*16);
        p.setPen(QColor("#e6e6e6"));auto font=p.font();font.setPointSizeF(font.pointSizeF()*1.15);p.setFont(font);
        const QRectF text(0,centre.y()+radius+14,width(),26);
        p.drawText(text,Qt::AlignCenter,tr("Loading %1…").arg(name_));
        font.setPointSizeF(font.pointSizeF()/1.15);p.setFont(font);p.setPen(QColor("#9a9a9a"));
        p.drawText(text.translated(0,26),Qt::AlignCenter,tr("%1 s").arg(clock_.elapsed()/1000.0,0,'f',1));
    }
    void mousePressEvent(QMouseEvent *event) override {event->accept();}
    void wheelEvent(QWheelEvent *event) override {event->accept();}
private:
    QString name_;
    QElapsedTimer clock_;
    QTimer delay_,tick_;
    bool cursor_=false;
};

class CenteredPlaybackLayout final : public QHBoxLayout {
public:
    void setGeometry(const QRect &rect) override {
        QHBoxLayout::setGeometry(rect);
        if (count()!=5) return;
        // Keep transport centred in the viewport when both side groups fit.
        // At smaller widths it stays in the available gap without overlapping.
        auto *middle=itemAt(2);auto position=middle->geometry();
        const int first=itemAt(0)->geometry().right()+spacing()+1,last=itemAt(4)->geometry().left()-spacing()-position.width();
        position.moveLeft(std::clamp(rect.x()+(rect.width()-position.width())/2,first,std::max(first,last)));middle->setGeometry(position);
    }
};

MainWindow::MainWindow(QWidget *parent,const QString &presetDirectory,const QString &systemPresetDirectory) : QMainWindow(parent), presetStore_(presetDirectory,systemPresetDirectory), worker_(new CaptureWorker) {
    qRegisterMetaType<FramePtr>(); qRegisterMetaType<CaptureInfo>();qRegisterMetaType<PreviewCacheState>();
    qRegisterMetaType<Project>();
    project_ = defaultProject();
    buildUi();
    // A typed number takes effect when it is entered (Enter, Tab or leaving the field), not at
    // every key: "0.355" is not applied as 0, 0.3 and 0.35 on the way, each a recompute and
    // a reformatting of what is being typed. Arrows, the wheel and scrubbing still apply at once.
    for (auto *spin:findChildren<QAbstractSpinBox *>()) spin->setKeyboardTracking(false);
    // While playing, frames go to the GPU packed, with what the modifiers made of them, rather
    // than uploaded whole (CaptureWorker::setPackedDisplay). VGS_EDITOR_FLOATS=1 turns it off.
    worker_->setPackedDisplay(!qEnvironmentVariableIsSet("VGS_EDITOR_FLOATS"));
    worker_->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
    connect(this, &MainWindow::openRequested, worker_, &CaptureWorker::openSourceRequest);
    connect(worker_,&CaptureWorker::sourceProgress,this,[this](int done,int total,const QString &,quint64 gen,quint64 request) {
        if (loading_ && gen==openingGeneration_ && request==openingRequest_) statusBar()->showMessage(tr("Reading PLY sequence: %1 / %2").arg(done).arg(total));
    });
    connect(worker_,&CaptureWorker::sourceReindexed,this,[this](CaptureInfo info,quint64 gen) {
        if (gen!=generation_ || info.plySequence.rowOffset!=project_.captureSettings.plyRowOffset) return;
        project_.plySequence=info.plySequence;info_=info;syncPlyTiming();recordUndo();syncUi();
    });
    connect(this, &MainWindow::decodeRequested, worker_, &CaptureWorker::decodeRequest);
    connect(worker_, &CaptureWorker::openedRequest, this, [this](CaptureInfo info, FramePtr frame, quint64 gen, quint64 request) {
        if (gen != openingGeneration_ || request!=openingRequest_) return;
        const QScopedValueRollback<bool> origin(remoteCommand_,openingRemote_);
        loadingOverlay_->stop();
        loading_ = false; loaded_ = true; decoding_ = pendingDecode_ = false;requests_.clear();
        generation_ = gen; info_ = info;
        QVector<double> chunkFrames;
        chunkFrames.reserve(info.chunkBoundaries.size());
        for (double seconds : info.chunkBoundaries) chunkFrames.append(seconds * info.fps);
        slider_->setChunkBoundaries(chunkFrames); modifierPanel_->setChunks(chunkFrames);
        viewport_->setGhost(false); slider_->resetView(); // a newly imported capture is seen whole
        viewport_->setSplatAntialiasing(info.antialiased);
        processingState_={};
        project_ = pendingProject_.value_or(defaultProject()); project_.asset = info.path;
        project_.plySequence=info.plySequence;
        if (!info.plySequence.empty()) {project_.captureSettings.plyFps=info.fps;project_.captureSettings.plyRowOffset=info.plySequence.rowOffset;}
        // A newly imported soundtrack is visible and editable in the stack. Saved
        // projects keep their own choices, including a muted or removed Audio layer.
        if (!pendingProject_ && !info.audio.isEmpty()) {
            Modifier audio;audio.id=Project::newId();audio.name=tr("Capture audio");audio.type=ModifierType::Audio;
            project_.modifiers.append(audio);
        }
        if (project_.captureSettings.title.isEmpty()) project_.captureSettings.title = info.title;
        projectPath_ = pendingProjectPath_;
        const bool recovered=recovering_;
        if (recovering_) {projectPath_=recoveredProject_;recovering_=false;QFile::remove(recoveryFile_);QFile::remove(recoveryFile_+".json");}
        discardAutosave();
        history_.remember(projectPath_.isEmpty() ? info.path : projectPath_); updateRecentMenu();
        const double last = double(info.frames-1)/info.fps;
        if (!pendingProject_) project_.out = last;
        project_.in = std::clamp(project_.in, 0.0, last);
        project_.out = std::clamp(project_.out, project_.in, last);
        {const auto [first,end]=timeBounds(project_,info.fps,last);project_.time = std::clamp(project_.time, first, end);}
        // Keep all transport controls on the capture's actual frame boundaries.
        project_.in = std::round(project_.in*info.fps)/info.fps;
        project_.out = std::round(project_.out*info.fps)/info.fps;
        project_.time = std::round(project_.time*info.fps)/info.fps;
        viewport_->setTransformMode(TransformMode::None);
        viewport_->setCropEditing(false); viewport_->setCrop(project_.crop());
        viewport_->setTransform(project_.transform);
        for (int g=0; g<3; ++g) viewport_->setCoordinateSpace(TransformMode(g+1),project_.spaces[g]);
        if (pendingProject_) viewport_->setCamera(project_.camera);
        else viewport_->fit(info.minimum, info.maximum);
        project_.camera = viewport_->camera();
        if (!pendingProject_) {fitCrop();viewport_->setCropEditing(false);viewport_->setTransformMode(TransformMode::None);}
        setWindowModified(!pendingProject_.has_value() || recovered || pendingRelocated_);
        pendingProject_.reset();pendingRelocated_=false; refreshPresets(); syncUi(); title();
        // What was opened is where the history starts: opening is not undone.
        resetUndo();
        viewport_->setPlaybackRate(false,info_.fps*project_.speed);
        viewport_->setFrame(frame);
        if (project_.time > 0) requestFrame();
        else {shown(currentFrame(),ahead_.epoch());receiveFrame(frame);}
        statusBar()->showMessage(tr("Capture ready: %1").arg(info.title), 5000);
    });
    connect(worker_, &CaptureWorker::decodedRequest, this, [this](FramePtr frame, quint64 gen, quint64 request) {
        // The worker answers in order, so this is the oldest request; one not listed is from
        // before a reset.
        const auto found=std::find_if(requests_.begin(),requests_.end(),[&](const Request &r) {return r.id==request;});
        if (gen != generation_ || found==requests_.end()) return;
        const auto answered=*found;requests_.erase(requests_.begin(),found+1);decoding_=!requests_.empty();
        if (playback_.isActive()) ahead_.decoded(answered.clock.nsecsElapsed()/1e9);
        if (!answered.ahead) {shown(answered.frame,answered.epoch);receiveFrame(frame);}
        else if (playback_.isActive() && answered.epoch==ahead_.epoch()) {
            // Shown now if the clock has reached it, held if it is still to come. One that comes
            // late is shown only over a frame from before an edit, which it is newer than.
            if (answered.frame==currentFrame() || (!ahead_.store(answered.frame,answered.epoch,frame,upcomingFrames()) && shownEpoch_!=ahead_.epoch())) {
                if (answered.frame==currentFrame()) ahead_.shownAt(tickSeconds_);
                shown(answered.frame,answered.epoch);receiveFrame(frame);
            }
        }
        if (pendingDecode_ && !loading_ && !decoding_) {
            pendingDecode_ = false;const QScopedValueRollback<bool> origin(remoteCommand_,pendingDecodeRemote_);showOrDecodeFrame();
        }
        scheduleAhead();
    });
    connect(worker_,&CaptureWorker::cacheReduced,this,[this](quint64 gen) {if (gen==generation_) modifierPanel_->clearCacheState();});
    connect(worker_,&CaptureWorker::cacheComputing,this,[this](int groups,quint64 gen,quint64 revision) {
        if (gen==generation_ && revision==previewRevision_) modifierPanel_->setCacheWorking(groups);
    });
    connect(worker_,&CaptureWorker::cacheStateReady,this,[this](PreviewCacheState state,quint64 gen) {
        if (gen==generation_ && state.revision==previewRevision_) modifierPanel_->setCacheState(state);
    });
    connect(worker_,&CaptureWorker::cacheProgress,this,[this](int done,int total,quint64 gen,quint64 request) {
        if (!cachePreparing_ || gen!=generation_ || request!=cacheRequest_) return;
        QPointer<QProgressDialog> dialog(cacheDialog_);
        dialog->setLabelText(tr("Baking cache\u2026\nFrame %1 of %2").arg(done).arg(total));
        dialog->setRange(0,total);
        // A modal QProgressDialog processes events in setValue(). Completion
        // can run reentrantly and dispose of the dialog, so this must be last.
        if (dialog && cachePreparing_ && cacheDialog_==dialog) dialog->setValue(done);
    });
    connect(worker_,&CaptureWorker::cacheFinished,this,[this](int done,int total,bool limited,const QString &error,quint64 gen,quint64 request) {
        if (!cachePreparing_ || gen!=generation_ || request!=cacheRequest_) return;
        cachePreparing_=false;cacheDialog_->close();cacheDialog_->deleteLater();cacheDialog_=nullptr;
        viewport_->setBusyText({});viewport_->setUpdatesEnabled(true);modifierPanel_->clearCacheState();
        cacheAction_->setEnabled(cacheEnabledAction_->isChecked() && loaded_ && !loading_);pendingDecode_=false;requestFrame();
        if (!error.isEmpty()) reportOperationError(error,false);
        else statusBar()->showMessage((done==total ? tr("Cache baked: %1 frames.") : tr("Cache bake stopped: %1 frames.")).arg(done)+
            (limited ? tr(" Some entries could not be retained within the memory limits.") : QString()),15000);
    });
    connect(worker_, &CaptureWorker::failedRequest, this, [this](QString message, quint64 gen, bool opening, quint64 request) {
        const bool remote=opening ? openingRemote_ : decodeRemote_;
        if (opening) {
            if (gen != openingGeneration_ || request!=openingRequest_) return;
            loadingOverlay_->stop();recovering_=false;
            loading_ = false; pendingProject_.reset(); pendingProjectPath_.clear();
        } else {
            if (gen != generation_ || std::none_of(requests_.begin(),requests_.end(),[&](const Request &r) {return r.id==request;})) return;
            requests_.clear();decoding_ = pendingDecode_ = false;
            // That frame cannot be shown: stopping does not ask for it again.
            shown(currentFrame(),ahead_.epoch());
        }
        play(false); syncUi(); reportOperationError(message,remote);
    });
    connect(viewport_, &Viewport::renderFailed, this, [this](const QString &error) {
        statusBar()->showMessage(error);
        if (!smokeOutput_.isEmpty()) { qCritical("OpenGL: %s", qPrintable(error)); qApp->exit(2); }
    });
    connect(viewport_, &Viewport::cameraChanged, this, [this] {
        project_.camera = viewport_->camera(); if (loaded_ && !loading_) dirty();
    });
    connect(viewport_, &Viewport::transformModeChanged, this, &MainWindow::syncTransformButtons);
    connect(viewport_, &Viewport::transformEdited, this, [this](const Transform &transform) {
        const int frame=int(std::round(project_.time*info_.fps));
        if (project_.modifier() && project_.modifier()->type==ModifierType::AnimateTransform) project_.setAnimatedPose(frame,transform);
        else project_.transform=Transform::fromMatrix(transform.matrix()*project_.animationMatrix(frame).inverted());
        syncUi();dirty();
    });
    connect(viewport_,&Viewport::cropEdited,this,[this](const CropVolume &crop) {
        if (!project_.modifier() || project_.modifier()->type!=ModifierType::Crop) return;
        const bool enabled=project_.crop().enabled;project_.crop() = crop;project_.crop().enabled=enabled;keyCrop();syncUi();dirty();
    });
    connect(viewport_,&Viewport::frameRequested,this,&MainWindow::fitCurrentTarget);
    playback_.setInterval(8); playback_.setTimerType(Qt::PreciseTimer);
    connect(&playback_, &QTimer::timeout, this, [this] {
        bool finished=false;tickSeconds_=clock_.nsecsElapsed()/1e9;const double t=playbackTime(tickSeconds_,&finished);
        {const QScopedValueRollback<bool> tick(playbackTick_,true);setTime(t,false);}
        if (finished) {play(false);return;}
        scheduleAhead();
    });
    autosaveDirectory_=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/autosave";
    autosave_.setInterval(2*60*1000);connect(&autosave_,&QTimer::timeout,this,&MainWindow::autosaveNow);autosave_.start();
    thread_.start(); syncUi(); title();
    restoreGeometry(settings_.value("geometry").toByteArray());
    restoreState(settings_.value("windowState").toByteArray());
    if (!timelineSplit_->restoreState(settings_.value("Interface/TimelineSplit").toByteArray())) timelineSplit_->setSizes({1000,300});
    installCompactControls(this,settings_.value("Interface/CompactDensity",true).toBool());
}
MainWindow::~MainWindow() {
    // Focus-out can emit valueChanged. Finish it while project/UI members still
    // exist, before QWidget's base destructor starts destroying the child widgets.
    syncing_=true;if (auto *focus=QApplication::focusWidget();focus && isAncestorOf(focus)) focus->clearFocus();
    worker_->cancelPrecalculate(cacheRequest_);playback_.stop(); thread_.quit(); thread_.wait();
}

void MainWindow::setMcpAvailable(bool available, const QString &reason) {
    mcpAction_->setEnabled(available);
    mcpAction_->setText(available || reason.isEmpty() ? tr("Enable MCP") : tr("Enable MCP (not installed)"));
    mcpAction_->setToolTip(reason.isEmpty() ? tr("Allow connected AI assistants to inspect and control this editor.") : reason);
    mcpAction_->setStatusTip(reason);
}
void MainWindow::setMcpConnectionState(bool enabled) {
    const QSignalBlocker blocker(mcpAction_);mcpAction_->setChecked(enabled);
}
void MainWindow::rememberMcpEnabled(bool enabled) {settings_.setValue("MCP/Enabled",enabled);settings_.sync();}
void MainWindow::buildUi() {
    resize(1400, 900); setAcceptDrops(true);
    auto *file = menuBar()->addMenu(tr("File"));
    auto *newAction = file->addAction(tr("New project"), QKeySequence::New, this, &MainWindow::newProject);
    // Projects open; a capture is imported, into a new project.
    auto *openProject = file->addAction(tr("Open project…"), QKeySequence::Open, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Open project"), history_.openPath("Project"), tr("VGS project (*.vgsproj)"));
        if (!path.isEmpty()) openPath(path);
    });
    auto *openAction = file->addAction(tr("Import capture…"), QKeySequence("Ctrl+I"), this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import capture"), history_.openPath("Capture"), tr("Captures (*.vgs *.pgs *.mint *.ply)"));
        if (!path.isEmpty()) openPath(path);
    });
    recentMenu_ = file->addMenu(tr("Open recent")); recentMenu_->setToolTipsVisible(true);
    connect(recentMenu_, &QMenu::aboutToShow, this, &MainWindow::updateRecentMenu);
    file->addSeparator();
    saveAction_ = file->addAction(tr("Save project"), QKeySequence::Save, this, [this] { save(); });
    saveAsAction_ = file->addAction(tr("Save project as…"), QKeySequence::SaveAs, this, [this] { save(true); });
    file->addSeparator(); auto *exitAction = file->addAction(tr("Exit"), QKeySequence::Quit, this, &QWidget::close);
    auto *edit = menuBar()->addMenu(tr("Edit")); edit->setToolTipsVisible(true);
    undoAction_ = edit->addAction(tr("Undo"), this, [this] { stepUndo(false); }); undoAction_->setObjectName("editUndo");
    undoAction_->setShortcut(QKeySequence("Ctrl+Z"));
    undoAction_->setIcon(themeIcon(QIcon::ThemeIcon::EditUndo,style()->standardIcon(QStyle::SP_ArrowBack)));
    undoAction_->setToolTip(tr("Undo the last edit to the project (Ctrl+Z): transform, modifiers and their settings, keys, the Start/End range or the export settings.\nThe view, the playhead and display options are not edits."));
    redoAction_ = edit->addAction(tr("Redo"), this, [this] { stepUndo(true); }); redoAction_->setObjectName("editRedo");
    redoAction_->setShortcuts({QKeySequence("Ctrl+Y"),QKeySequence("Ctrl+Shift+Z")});
    redoAction_->setIcon(themeIcon(QIcon::ThemeIcon::EditRedo,style()->standardIcon(QStyle::SP_ArrowForward)));
    redoAction_->setToolTip(tr("Redo the edit just undone (Ctrl+Y or Ctrl+Shift+Z)."));
    edit->addSeparator();
    mcpAction_ = edit->addAction(tr("Enable MCP"));mcpAction_->setObjectName("editMcp");
    mcpAction_->setCheckable(true);mcpAction_->setEnabled(false);
    mcpAction_->setToolTip(tr("Allow connected AI assistants to inspect and control this editor."));
    connect(mcpAction_,&QAction::toggled,this,&MainWindow::mcpEnabledRequested);
    qApp->installEventFilter(new UndoInput(this));
    // Everything that writes something other than the project.
    auto *cacheMenu=menuBar()->addMenu(tr("Cache"));cacheMenu->setObjectName("cacheMenu");cacheMenu->setToolTipsVisible(true);
    cacheEnabledAction_=cacheMenu->addAction(tr("Enable cache"));cacheEnabledAction_->setObjectName("enableCache");cacheEnabledAction_->setCheckable(true);
    cacheEnabledAction_->setShortcut(QKeySequence("Ctrl+Alt+B"));cacheEnabledAction_->setAutoRepeat(false);
    cacheEnabledAction_->setToolTip(tr("Enable or disable preview cache (Ctrl+Alt+B)."));
    cacheEnabledAction_->setChecked(settings_.value("Cache/Enabled",true).toBool());
    cacheAction_=cacheMenu->addAction(bakeCacheIcon(),tr("Bake cache"),this,&MainWindow::precalculateCache);cacheAction_->setObjectName("precalculateCache");cacheAction_->setEnabled(false);
    cacheAction_->setShortcut(QKeySequence("Ctrl+B"));cacheAction_->setAutoRepeat(false);
    connect(cacheEnabledAction_,&QAction::toggled,this,[this](bool enabled) {
        settings_.setValue("Cache/Enabled",enabled);modifierPanel_->setCacheEnabled(enabled);
        cacheAction_->setEnabled(enabled && loaded_ && !loading_ && !cachePreparing_);
        QMetaObject::invokeMethod(worker_,[worker=worker_,enabled] {worker->setCachingEnabled(enabled);},Qt::QueuedConnection);
        requestFrame();
    });
    {const bool enabled=cacheEnabledAction_->isChecked();QMetaObject::invokeMethod(worker_,[worker=worker_,enabled] {worker->setCachingEnabled(enabled);},Qt::QueuedConnection);}
    cacheAction_->setToolTip(tr("Bake cache (Ctrl+B)\nCalculate preview caches over Start/End and the morph frames without drawing each frame."));
    auto *cacheInfo=cacheMenu->addAction(cacheInfoIcon(),tr("Info\u2026"),this,&MainWindow::showCacheInfo);cacheInfo->setObjectName("cacheInfo");
    cacheInfo->setShortcut(QKeySequence("Ctrl+Shift+B"));cacheInfo->setAutoRepeat(false);
    cacheInfo->setToolTip(tr("Show per-layer cache status and memory use (Ctrl+Shift+B)."));
    cacheInfo->setEnabled(cacheAction_->isEnabled());
    connect(cacheAction_,&QAction::changed,cacheInfo,[this,cacheInfo] {cacheInfo->setEnabled(cacheAction_->isEnabled());});
    auto *exportMenu = menuBar()->addMenu(tr("Export")); exportMenu->setToolTipsVisible(true);
    exportAction_ = exportMenu->addAction(tr("Export capture\u2026"), QKeySequence("Ctrl+E"), this, &MainWindow::exportCapture);
    exportAction_->setToolTip(tr("Export the selected Start/End range to VGS (compressed or not) or MINT, baking capture transforms and active modifiers (Ctrl+E). MINT omits capture metadata."));
    plyAction_ = exportMenu->addAction(tr("Export current frame as PLY\u2026"), QKeySequence("Ctrl+Alt+E"), this, &MainWindow::exportFrame);
    plyAction_->setToolTip(tr("Write the frame on screen as a 3D Gaussian Splatting .ply, edited as Export capture would write it: transform, modifiers, color processing and SH degree (Ctrl+Alt+E)."));
    estimateAction_ = exportMenu->addAction(tr("Estimate export size\u2026"), QKeySequence("Ctrl+Alt+S"), this, &MainWindow::estimateExport);
    estimateAction_->setToolTip(tr("How much a .vgs export of the Start/End range would weigh, and the bitrate it needs to stream, with every modifier and setting as it is now (Ctrl+Alt+S).\nA few seconds are exported for real and extrapolated; short ranges are measured exactly."));
    estimateAction_->setIcon(themeIcon(QIcon::ThemeIcon::DocumentProperties,style()->standardIcon(QStyle::SP_FileDialogInfoView)));
    // Pictures of the capture, apart from the exports of it.
    exportMenu->addSeparator();
    imageAction_ = exportMenu->addAction(tr("Export viewport image\u2026"), QKeySequence("Ctrl+Shift+I"), this, &MainWindow::exportImage);
    inspectionAction_ = exportMenu->addAction(tr("Export inspection image\u2026"), QKeySequence("Ctrl+Alt+I"), this, &MainWindow::exportInspection);
    inspectionAction_->setObjectName("exportInspection");
    inspectionAction_->setToolTip(tr("Save one image to check a cleanup: the view on screen, nine views of this frame from every side and from above and below, and top and front views across Start/End with the crop drawn (Ctrl+Alt+I)."));
    inspectionAction_->setIcon(themeIcon(QIcon::ThemeIcon::EditFind,style()->standardIcon(QStyle::SP_FileDialogContentsView)));
    exportMenu->addSeparator();
    taskAction_ = exportMenu->addAction(tr("Export task\u2026"), QKeySequence("Ctrl+T"), this, &MainWindow::exportTask);
    taskAction_->setToolTip(tr("Choose an output as for Export capture, and write a .vgstask beside it instead of exporting.\nThe task keeps a copy of the project as it is now. Run it later with Process tasks (Ctrl+T)."));
    auto *processAction = exportMenu->addAction(tr("Process tasks\u2026"), QKeySequence("Ctrl+Shift+T"), this, &MainWindow::processTasks);
    processAction->setToolTip(tr("Open one or more .vgstask files and export them one after another (Ctrl+Shift+T)."));
    taskAction_->setIcon(themeIcon(QIcon::ThemeIcon::ListAdd,style()->standardIcon(QStyle::SP_FileDialogNewFolder)));
    processAction->setIcon(themeIcon(QIcon::ThemeIcon::MediaPlaybackStart,style()->standardIcon(QStyle::SP_MediaPlay)));
    imageAction_->setToolTip(tr("Save the viewport as it looks now as a PNG (Ctrl+Shift+I)."));
    newAction->setIcon(themeIcon(QIcon::ThemeIcon::DocumentNew,style()->standardIcon(QStyle::SP_FileIcon)));
    openAction->setIcon(themeIcon(QIcon::ThemeIcon::DocumentOpen,style()->standardIcon(QStyle::SP_DirOpenIcon)));
    saveAction_->setIcon(themeIcon(QIcon::ThemeIcon::DocumentSave,style()->standardIcon(QStyle::SP_DialogSaveButton)));
    // Every entry carries an icon from the same set, so the labels line up.
    openProject->setIcon(themeIcon(QIcon::ThemeIcon::FolderOpen,style()->standardIcon(QStyle::SP_DirIcon)));
    recentMenu_->setIcon(themeIcon(QIcon::ThemeIcon::DocumentOpenRecent,style()->standardIcon(QStyle::SP_FileDialogDetailedView)));
    saveAsAction_->setIcon(themeIcon(QIcon::ThemeIcon::DocumentSaveAs,style()->standardIcon(QStyle::SP_DialogSaveButton)));
    exitAction->setIcon(themeIcon(QIcon::ThemeIcon::ApplicationExit,style()->standardIcon(QStyle::SP_DialogCloseButton)));
    exportAction_->setIcon(themeIcon(QIcon::ThemeIcon::CameraVideo,style()->standardIcon(QStyle::SP_MediaPlay)));
    plyAction_->setIcon(themeIcon(QIcon::ThemeIcon::DocumentSend,style()->standardIcon(QStyle::SP_FileIcon)));
    imageAction_->setIcon(themeIcon(QIcon::ThemeIcon::CameraPhoto,style()->standardIcon(QStyle::SP_DesktopIcon)));
    updateRecentMenu();
    newAction->setToolTip(tr("Create an empty project (Ctrl+N)."));
    openAction->setToolTip(tr("Import a VGS, PGS or MINT capture into a new project (Ctrl+I)."));
    openProject->setToolTip(tr("Restore a saved editor project (Ctrl+O)."));
    saveAction_->setToolTip(tr("Save this project and its crop settings (Ctrl+S)."));
    auto *center = new QWidget; auto *layout = new QVBoxLayout(center);
    layout->setContentsMargins(0,0,0,0); layout->setSpacing(0);
    // The viewport over the timeline, the border between them dragged to give the modifier
    // bars more or less room; remembered between sessions.
    timelineSplit_ = new QSplitter(Qt::Vertical); timelineSplit_->setObjectName("timelineSplit"); timelineSplit_->setChildrenCollapsible(false);
    timelineSplit_->setHandleWidth(5); layout->addWidget(timelineSplit_);
    viewport_ = new Viewport; timelineSplit_->addWidget(viewport_);
    timeline_ = new QWidget; timeline_->setObjectName("timeline");
    auto *tl = new QVBoxLayout(timeline_); tl->setContentsMargins(18,8,18,12);tl->setSpacing(6);
    slider_ = new RangeSlider; slider_->setObjectName("captureRangeSlider");
    slider_->setToolTip(tr("Drag the upper marker to set Start, the lower marker to set End, or the white playhead to seek. The selected range is exported.\n"
        "Wheel: zoom · Shift+wheel or middle drag: pan · Double-click Capture: whole capture."));
    auto *controls = new CenteredPlaybackLayout;controls->setSpacing(8);
    auto *frameControls=new QWidget;frameControls->setObjectName("timelineFrameControls");frameControls->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
    frameControls->setStyleSheet("QDoubleSpinBox { padding: 3px; min-height: 20px; font-size: 9pt; }");
    auto *frames=new QHBoxLayout(frameControls);frames->setContentsMargins(0,0,0,0);frames->setSpacing(5);
    auto field=[&](const QString &name) {auto *spin=new QDoubleSpinBox;spin->setObjectName(name);spin->setKeyboardTracking(false);spin->setCorrectionMode(QAbstractSpinBox::CorrectToNearestValue);spin->setDecimals(0);spin->setRange(0,0);frames->addWidget(spin);return spin;};
    inFrame_=field("timelineIn");frameSpin_=field("timelineFrame");outFrame_=field("timelineOut");
    // After End: the range locked, Start and End grey and put, the time dragged within them.
    rangeLock_=new QToolButton;rangeLock_->setObjectName("timelineRangeLock");rangeLock_->setCheckable(true);
    rangeLock_->setIcon(RangeSlider::lockIcon());rangeLock_->setIconSize({22,22});rangeLock_->setFixedSize(30,30);rangeLock_->setAccessibleName(tr("Lock playback range"));
    rangeLock_->setToolTip(tr("Lock Start and End: their markers turn grey and stay put, and dragging the time stays within them."));
    rangeLock_->setProperty("neutralToggle",true);frames->addWidget(rangeLock_);
    timelineSecondsButton_=new QToolButton;timelineSecondsButton_->setObjectName("timelineSeconds");timelineSecondsButton_->setCheckable(true);timelineSecondsButton_->setChecked(settings_.value("Playback/SecondsDisplay",false).toBool());
    timelineSecondsButton_->setIcon(timelineClockIcon());timelineSecondsButton_->setIconSize({22,22});timelineSecondsButton_->setFixedSize(30,30);timelineSecondsButton_->setAccessibleName(tr("Timeline units"));
    timelineSecondsButton_->setProperty("neutralToggle",true);frames->insertWidget(0,timelineSecondsButton_);
    // Before the clock: the capture's chunk changes on the timeline, shown or hidden.
    {
        auto *marks=new QToolButton;marks->setObjectName("timelineChunkMarks");marks->setCheckable(true);marks->setChecked(settings_.value("Playback/ChunkMarks",true).toBool());
        marks->setIcon(RangeSlider::chunkMarksIcon());marks->setIconSize({22,22});marks->setFixedSize(30,30);marks->setAccessibleName(tr("Chunk marks"));
        marks->setToolTip(tr("Show where the capture's chunks change (the yellow marks on the timeline)."));marks->setProperty("neutralToggle",true);
        slider_->setChunksVisible(marks->isChecked());
        connect(marks,&QToolButton::toggled,this,[this](bool on) {settings_.setValue("Playback/ChunkMarks",on);slider_->setChunksVisible(on);});
        frames->insertWidget(0,marks);
    }
    controls->addWidget(frameControls);controls->addStretch();
    auto *playbackControls=new QWidget;playbackControls->setObjectName("timelinePlaybackControls");playbackControls->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
    auto *transport=new QHBoxLayout(playbackControls);transport->setContentsMargins(0,0,0,0);transport->setSpacing(5);
    auto button = [&](QStyle::StandardPixmap icon, const QString &tip, auto fn) {
        auto *b = new QPushButton; b->setIcon(transportIcon(style(),icon)); b->setToolTip(tip); b->setFixedSize(34,30);
        transport->addWidget(b); connect(b, &QPushButton::clicked, this, fn); return b;
    };
    button(QStyle::SP_MediaSkipBackward, tr("Go to the playback range start (Home, Up Arrow)."), [this] { play(false); setTime(project_.in, true); });
    button(QStyle::SP_MediaSeekBackward, tr("Pause and step back one frame within the range (Left Arrow; Shift: ten)."), [this] { stepFrames(-1); })->setIcon(frameStepIcon(false));
    playButton_ = button(QStyle::SP_MediaPlay, tr("Play / pause (Space)"), [this] { play(!playback_.isActive()); });playButton_->setObjectName("playPause");
    button(QStyle::SP_MediaSeekForward, tr("Pause and step forward one frame within the range (Right Arrow; Shift: ten)."), [this] { stepFrames(1); })->setIcon(frameStepIcon(true));
    button(QStyle::SP_MediaSkipForward, tr("Go to the playback range end (End, Down Arrow)."), [this] { play(false); setTime(rangeEnd(), true); });
    transport->addSpacing(15); // 20 px including the group's normal 5 px gap.
    auto *bake=new QToolButton;bake->setObjectName("bakeCacheButton");bake->setDefaultAction(cacheAction_);bake->setFixedSize(34,30);bake->setIconSize({20,20});
    bake->setAccessibleName(tr("Bake cache"));transport->addWidget(bake);
    controls->addWidget(playbackControls);controls->addStretch();
    auto *speedControls=new QWidget;speedControls->setObjectName("timelineSpeedControls");speedControls->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
    auto *speedLayout=new QHBoxLayout(speedControls);speedLayout->setContentsMargins(0,0,0,0);speedLayout->setSpacing(5);
    loop_ = new QCheckBox(tr("Loop"));loop_->setObjectName("playbackLoop");speedLayout->addWidget(loop_);speedLayout->addWidget(new QLabel(tr("Speed")));
    speed_ = new QDoubleSpinBox; speed_->setObjectName("playbackSpeed"); speed_->setRange(0.1,4); speed_->setSingleStep(0.25); speed_->setSuffix(" ×"); speedLayout->addWidget(speed_);
    controls->addWidget(speedControls);tl->addLayout(controls);tl->addWidget(slider_);
    loop_->setToolTip(tr("Toggle looping within the playback range (L)."));
    modifierPanel_=new ModifierPanel;modifierPanel_->setCacheEnabled(cacheEnabledAction_->isChecked());tl->addWidget(modifierPanel_,1);
    // Down the left side, as in T4DEditor: an icon per group of kinds; a click adds one (into
    // the gap at the time on the selected modifier's track when it is of the same kind).
    modifierToolbar_=new QToolBar(tr("Modifiers"),this);modifierToolbar_->setObjectName("modifierToolbar");modifierToolbar_->setMovable(false);
    modifierToolbar_->setIconSize({32,32});modifierToolbar_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    addToolBar(Qt::LeftToolBarArea,modifierToolbar_);modifierPanel_->fillToolbar(modifierToolbar_);
    // The timeline's track runs exactly over the modifier bars, so a frame sits at the same x
    // in both; the space to its left heads the names column below. Queued: both settle first.
    connect(modifierPanel_,&ModifierPanel::trackMoved,this,&MainWindow::alignTimeline,Qt::QueuedConnection);
    modifierPanel_->setMinimumNameWidth(slider_->fontMetrics().horizontalAdvance(tr("Capture")));
    // One zoom and pan for the timeline and the bars: the timeline owns it.
    connect(slider_,&RangeSlider::viewChanged,modifierPanel_,&ModifierPanel::setView);
    connect(modifierPanel_,&ModifierPanel::zoomRequested,this,[this](double factor,int globalX) {slider_->zoomAt(factor,slider_->mapFromGlobal(QPoint(globalX,0)).x());});
    connect(modifierPanel_,&ModifierPanel::panRequested,slider_,&RangeSlider::panByPixels);
    connect(modifierPanel_,&ModifierPanel::resetViewRequested,slider_,&RangeSlider::resetView);
    connect(modifierPanel_,&ModifierPanel::selectionChanged,this,[this] {
        const auto modifier=modifierPanel_->project().selectedModifier;
        viewport_->setTransformMode(TransformMode::None);
        viewport_->setCropEditing(false);project_.selectedModifier=modifier;
        viewport_->setCrop(project_.crop());
        syncUi();dirty();revealModifierProperties();
    });
    connect(modifierPanel_,&ModifierPanel::stackChanged,this,[this] {
        const auto modifiers=modifierPanel_->project().modifiers;const auto modifier=modifierPanel_->project().selectedModifier;
        const bool targetChanged=project_.selectedModifier!=modifier;
        const bool keepEditing=viewport_->cropEditing() && project_.selectedModifier==modifier;
        if (project_.selectedModifier!=modifier) viewport_->setTransformMode(TransformMode::None);
        viewport_->setCropEditing(false);project_.modifiers=modifiers;project_.selectedModifier=modifier;
        if (project_.modifier() && project_.modifier()->type==ModifierType::AnimateTransform && !project_.modifier()->enabled) viewport_->setTransformMode(TransformMode::None);
        viewport_->setCrop(project_.crop());if (keepEditing && project_.modifier() && project_.modifier()->type==ModifierType::Crop) viewport_->setCropEditing(true);syncUi();dirty();
        if (targetChanged) revealModifierProperties();
    });
    connect(modifierPanel_,&ModifierPanel::cropAdded,this,&MainWindow::fitCrop);
    connect(modifierPanel_,&ModifierPanel::seekFrame,this,[this](int frame) {play(false);setTime(frame/info_.fps,true);});
    timelineSplit_->addWidget(timeline_); timelineSplit_->setStretchFactor(0,1); timelineSplit_->setStretchFactor(1,0); setCentralWidget(center);
    loadingOverlay_ = new LoadingOverlay(center);
    auto *dock = new QDockWidget(tr("Tools"), this); dock->setObjectName("toolsDock");
    dock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    tools_ = new QWidget; auto *side = new QVBoxLayout(tools_); side->setContentsMargins(16,16,16,16);
    auto *toolsHeading = new QLabel(tr("CAPTURE TOOLS")); toolsHeading->setObjectName("sectionTitle"); side->addWidget(toolsHeading);
    presetBox_ = new QGroupBox(tr("Presets")); auto *presetLayout = new QVBoxLayout(presetBox_);
    auto *savedPresetRow = new QHBoxLayout;
    presetCombo_ = new QComboBox; presetCombo_->setObjectName("savedPresetCombo"); presetCombo_->setMinimumContentsLength(18);
    presetCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    presetCombo_->setToolTip(tr("Choose a saved preset to restore capture transforms, modifiers and playback settings, and frame the capture."));
    savedPresetRow->addWidget(presetCombo_,1);
    presetFolderButton_ = new QToolButton; presetFolderButton_->setIcon(transportIcon(style(),QStyle::SP_DirOpenIcon,Qt::white));
    presetFolderButton_->setFixedSize(34,34); presetFolderButton_->setAccessibleName(tr("Open presets folder"));
    presetFolderButton_->setToolTip(tr("Open the presets folder in the system file manager (Ctrl+Alt+P).")); savedPresetRow->addWidget(presetFolderButton_);
    presetLayout->addLayout(savedPresetRow);
    savePresetButton_ = new QPushButton(tr("Save preset…")); savePresetButton_->setObjectName("saveEditorPreset");
    savePresetButton_->setToolTip(tr("Save capture transforms, modifiers and playback settings (Ctrl+Shift+P). Viewport display controls stay independent. Metadata templates are stored as separate .presetmetadata files."));
    presetLayout->addWidget(savePresetButton_);
    connect(savePresetButton_,&QPushButton::clicked,this,&MainWindow::savePreset);
    connect(presetFolderButton_,&QToolButton::clicked,this,&MainWindow::openPresetFolder);
    connect(presetCombo_,&QComboBox::activated,this,[this](int) { loadSelectedPreset(); });
    refreshPresets();
    assetLabel_ = new QLabel(tr("No capture")); assetLabel_->setWordWrap(true); assetLabel_->setObjectName("assetTitle"); side->addWidget(assetLabel_);
    assetLabel_->setMinimumWidth(0);assetLabel_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    metadata_ = new QLabel; metadata_->setWordWrap(true); metadata_->setTextInteractionFlags(Qt::TextSelectableByMouse); side->addWidget(metadata_);
    captureSettingsButton_ = new QPushButton(tr("Metadata and processing…")); captureSettingsButton_->setObjectName("captureSettingsButton");
    captureSettingsButton_->setToolTip(tr("Prepare metadata and processing options, including despill, before exporting (Ctrl+M).")); side->addWidget(captureSettingsButton_);
    connect(captureSettingsButton_,&QPushButton::clicked,this,&MainWindow::editCaptureSettings);
    side->addWidget(presetBox_);
    const QString groups[] = {tr("Position"), tr("Rotation"), tr("Scale")};
    const QString axes[] = {"X", "Y", "Z"};
    const QString shortcuts[] = {"G", "R", "S"};
    const QString modeIcons[] = {":/icons/move.png",":/icons/rotate.png",":/icons/scale.png"};
    const QString accessibleModes[] = {tr("Move"),tr("Rotate"),tr("Scale")};
    const QString modeNames[] = {tr("Click to toggle Move.\nG activates Move, and repeating G switches Global/Local.\nEsc exits all modes."),tr("Click to toggle Rotate.\nR activates Rotate, and repeating R switches Global/Local.\nEsc exits all modes."),tr("Click to toggle Scale.\nS activates Scale, and repeating S switches Global/Local.\nCrop scaling stays anchored at its base.\nEsc exits all modes.")};
    transformModes_ = new QButtonGroup(this); transformModes_->setExclusive(true);
    auto *transformBox=new QGroupBox(tr("Transform · Capture"));transformBox_=transformBox;transformBox->setObjectName("transformProperties");transformBox->setProperty("transformGroup",true);
    transformBox->setStyleSheet("QDoubleSpinBox {padding: 3px; min-height: 18px; font-size: 9pt;}");
    auto *transformLayout=new QGridLayout(transformBox);transformLayout->setHorizontalSpacing(5);transformLayout->setVerticalSpacing(6);
    const QColor axisColours[]={{240,60,90},{85,185,105},{67,147,214}};
    for (int g = 0; g < 3; ++g) {
        transformLayout->addWidget(new QLabel(groups[g]),g,0);
        auto *modeButton = new QToolButton; modeButtons_[g] = modeButton;
        modeButton->setText(shortcuts[g]); modeButton->setCheckable(true); modeButton->setFixedSize(34,34);
        modeButton->setIcon(editorButtonIcon(modeIcons[g],true)); modeButton->setIconSize(QSize(26,26));
        modeButton->setToolButtonStyle(Qt::ToolButtonIconOnly); modeButton->setAccessibleName(accessibleModes[g]);
        modeButton->setToolTip(modeNames[g]); modeButton->setObjectName(QString("transformMode_%1").arg(g));
        transformModes_->addButton(modeButton,g); transformLayout->addWidget(modeButton,g,1);
        connect(modeButton,&QToolButton::clicked,this,[this,g] { toggleTransformMode(TransformMode(g+1)); viewport_->setFocus(); });
        auto *space = new QToolButton; spaceButtons_[g] = space; space->setText(tr("Global"));
        space->setObjectName(QString("coordinateSpace_%1").arg(g)); space->setFixedSize(34,34);
        space->setToolButtonStyle(Qt::ToolButtonIconOnly); space->setIconSize(QSize(26,26));
        space->setIcon(editorButtonIcon(":/icons/global.png",false)); transformLayout->addWidget(space,g,2);
        connect(space,&QToolButton::clicked,this,[this,g] { toggleCoordinateSpace(g); viewport_->setFocus(); });
        for (int axis = 0; axis < 3; ++axis) {
            auto *spin = new QDoubleSpinBox; transform_[g][axis] = spin; spin->setDecimals(g == 1 ? 2 : 4);
            spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
            spin->setRange(g == 2 ? 0.0001 : (g == 1 ? -36000 : -1e6), g == 2 ? 10000 : (g == 1 ? 36000 : 1e6));
            spin->setSingleStep(g == 1 ? 1 : 0.01);
            // Avoid a wide minimum size driven by the largest representable number.
            spin->setMinimumWidth(0); spin->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
            spin->setObjectName(QString("transform_%1_%2").arg(g).arg(axis));
            spin->setToolTip(groups[g] + " " + axes[axis] + (g==1 ? tr(" (degrees)") : QString()));
            auto *label = new QLabel(axes[axis]); label->setBuddy(spin);
            label->setObjectName(QString("transformAxis_%1_%2").arg(g).arg(axis));label->setStyleSheet(QString("color: %1; font-weight: 600;").arg(axisColours[axis].name()));
            SpinScrubber::attach(label,spin,g==1 ? 0.5 : 0.005);
            spin->setToolTip(spin->toolTip()+tr("\nDrag the axis label to scrub: Shift fine, Ctrl coarse, Esc cancels."));
            transformLayout->addWidget(label,g,3+axis*2);transformLayout->addWidget(spin,g,4+axis*2);transformLayout->setColumnStretch(4+axis*2,1);
            connect(spin, &QDoubleSpinBox::valueChanged, this, [this, g, axis](double v) {
                if (syncing_) return;
                viewport_->setDisplayedComponent(g,axis,float(v));
            });
        }
    }
    side->addWidget(transformBox);
    auto *reset = new QPushButton(tr("Reset transform")); transformLayout->addWidget(reset,3,0,1,transformLayout->columnCount());
    resetTransformButton_ = reset;
    reset->setToolTip(tr("Reset the current target's position, rotation and scale (Alt+Home)."));
    connect(reset, &QPushButton::clicked, this, &MainWindow::resetTransform);
    side->addStretch(1);
    parametersHeading_=new QLabel(tr("PARAMETERS"));parametersHeading_->setObjectName("sectionTitle");side->addWidget(parametersHeading_);
    auto *cropBox = new QGroupBox(tr("Crop modifier")); cropProperties_=cropBox; auto *cropForm = new QFormLayout(cropBox); cropForm_ = cropForm;
    cropBox->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
    cropShapeCombo_ = new QComboBox; cropShapeCombo_->addItem(tr("Cylinder"),int(CropShape::Cylinder)); cropShapeCombo_->addItem(tr("Box"),int(CropShape::Box));
    cropShapeCombo_->setObjectName("cropShape"); cropShapeCombo_->setToolTip(tr("Choose Cylinder or Box.\nBoth share the same base pivot and transform, and each keeps its own dimensions."));
    connect(cropShapeCombo_,&QComboBox::activated,this,[this](int) {
        if (syncing_ || !loaded_ || loading_ || !project_.modifier() || project_.modifier()->type!=ModifierType::Crop) return;
        project_.crop().shape = CropShape(cropShapeCombo_->currentData().toInt()); viewport_->setCrop(project_.crop()); syncUi(); dirty(); viewport_->setFocus();
    });
    cropEditButton_ = new QPushButton(tr("Edit")); cropEditButton_->setCheckable(true);
    cropEditButton_->setObjectName("editCropVolume");
    cropEditButton_->setToolTip(tr("Toggle crop editing (Tab / C). On: show the wire volume and edit it with G/R/S. Repeat the active mode key to switch Global/Local. Off: apply the crop preview."));
    t4dsPresetButton_ = new QPushButton(tr("T4DS Preset")); smnPresetButton_ = new QPushButton(tr("SMN Preset"));
    t4dsPresetButton_->setToolTip(tr("Reset the cylinder at (0, 0, 0), height 2.5 m, radius 1.5 m (Ctrl+Alt+1)."));
    smnPresetButton_->setToolTip(tr("Reset the cylinder at (0, 0, 0), height 2.5 m, radius 1 m (Ctrl+Alt+2)."));
    auto *presets = new QWidget; auto *presetRow = new QHBoxLayout(presets); presetRow->setContentsMargins(0,0,0,0);
    const int presetMinimumWidth = std::max(t4dsPresetButton_->minimumSizeHint().width(),smnPresetButton_->minimumSizeHint().width());
    const int presetHeight = std::max(t4dsPresetButton_->sizeHint().height(),smnPresetButton_->sizeHint().height());
    for (auto *button : {cropEditButton_,t4dsPresetButton_,smnPresetButton_}) {
        button->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
        button->setMinimumWidth(presetMinimumWidth); button->setFixedHeight(presetHeight); presetRow->addWidget(button,1);
    }
    cropForm->addRow(presets);
    cropForm->addRow(tr("Shape"),cropShapeCombo_);
    // Static or Animated, switchable at any time: each keeps its own pose and the keys survive.
    cropAnimationCombo_=new QComboBox;cropAnimationCombo_->setObjectName("cropAnimation");cropAnimationCombo_->addItem(tr("Static"),0);cropAnimationCombo_->addItem(tr("Animated"),1);
    cropAnimationCombo_->setToolTip(tr("Static: one pose and size for the whole capture. Animated: position, rotation, scale and size follow keys on the timeline. Switching adds no key: editing the crop or Set key adds one at the current frame. Switching keeps both the static pose and the keys. Shape, mode and the editing preview are never animated."));
    cropForm->addRow(tr("Animation"),cropAnimationCombo_);
    connect(cropAnimationCombo_,&QComboBox::activated,this,[this](int) {
        if (syncing_ || !project_.modifier() || project_.modifier()->type!=ModifierType::Crop) return;
        setCropAnimated(cropAnimationCombo_->currentData().toInt()==1);viewport_->setFocus();
    });
    cropModeCombo_=new QComboBox;cropModeCombo_->setObjectName("cropMode");cropModeCombo_->addItem(tr("Keep inside"),0);cropModeCombo_->addItem(tr("Remove inside"),1);
    cropModeCombo_->setToolTip(tr("Keep preserves what is inside, Remove deletes it.\nWhere they overlap, Remove wins.\nWith only Remove crops, everything outside them is kept."));
    cropForm->addRow(tr("Mode"),cropModeCombo_);
    cropPreviewCombo_=new QComboBox;cropPreviewCombo_->setObjectName("cropEditPreview");cropPreviewCombo_->addItem(tr("Color code"),1);cropPreviewCombo_->addItem(tr("Hide removed"),0);
    cropPreviewCombo_->setToolTip(tr("While this crop is edited:\nColor code lightens what the crops keep and shows what they delete in red.\nHide removed hides what they delete.\nEditing only: the normal view and the export are unaffected."));
    cropForm->addRow(tr("While editing"),cropPreviewCombo_);
    connect(cropModeCombo_,&QComboBox::activated,this,[this](int) {
        if (syncing_ || !project_.modifier() || project_.modifier()->type!=ModifierType::Crop) return;
        project_.crop().remove=cropModeCombo_->currentData().toInt()==1;viewport_->setCrop(project_.crop());syncModifiers();dirty();
    });
    connect(cropPreviewCombo_,&QComboBox::activated,this,[this](int) {
        if (syncing_ || !project_.modifier() || project_.modifier()->type!=ModifierType::Crop) return;
        project_.crop().showRemovedInRed=cropPreviewCombo_->currentData().toInt()==1;viewport_->setCrop(project_.crop());syncModifiers();dirty();
    });
    connect(t4dsPresetButton_,&QPushButton::clicked,this,[this] { applyCropPreset(1.5f); });
    connect(smnPresetButton_,&QPushButton::clicked,this,[this] { applyCropPreset(1.0f); });
    cropRadius_ = new QDoubleSpinBox; cropRadiusZ_ = new QDoubleSpinBox; cropHeight_ = new QDoubleSpinBox; cropWidth_ = new QDoubleSpinBox; cropDepth_ = new QDoubleSpinBox;
    for (auto *spin : {cropRadius_,cropRadiusZ_,cropHeight_,cropWidth_,cropDepth_}) { spin->setRange(0.0001,1e6); spin->setDecimals(4); spin->setSingleStep(0.05); spin->setSuffix(" m"); }
    cropRadius_->setObjectName("cropRadiusX"); cropRadiusZ_->setObjectName("cropRadiusZ");
    cropForm->addRow(tr("Radius X"),cropRadius_); cropForm->addRow(tr("Radius Z"),cropRadiusZ_); cropForm->addRow(tr("Height"),cropHeight_);
    cropForm->addRow(tr("Width"),cropWidth_); cropForm->addRow(tr("Depth"),cropDepth_);
    // An animated crop's keys; hidden while it is static, which keeps them.
    cropKeys_=new QWidget;cropKeys_->setObjectName("cropKeys");auto *keysLayout=new QVBoxLayout(cropKeys_);keysLayout->setContentsMargins(0,0,0,0);
    auto *keyButtons=new QHBoxLayout;auto *setCropKey=new QPushButton(tr("Set key"));setCropKey->setObjectName("setCropKey");
    setCropKey->setToolTip(tr("Add or update a key at the current frame with the crop as it is now. Editing the crop also sets one."));
    cropRemoveKey_=new QPushButton(tr("Remove key"));cropRemoveKey_->setObjectName("removeCropKey");
    keyButtons->addWidget(setCropKey);keyButtons->addWidget(cropRemoveKey_);keysLayout->addLayout(keyButtons);
    cropKeyTable_=new QTableWidget;cropKeyTable_->setObjectName("cropKeyTable");cropKeyTable_->setColumnCount(4);cropKeyTable_->setHorizontalHeaderLabels({tr("Frame"),tr("Position"),tr("Rotation"),tr("Size")});
    cropKeyTable_->setSelectionBehavior(QAbstractItemView::SelectRows);cropKeyTable_->setSelectionMode(QAbstractItemView::SingleSelection);cropKeyTable_->setAlternatingRowColors(true);
    cropKeyTable_->verticalHeader()->hide();cropKeyTable_->verticalHeader()->setDefaultSectionSize(28);
    {auto palette=cropKeyTable_->palette();palette.setColor(QPalette::Highlight,QColor(73,73,73));palette.setColor(QPalette::HighlightedText,Qt::white);cropKeyTable_->setPalette(palette);}
    cropKeyTable_->setStyleSheet("QTableWidget::item:selected { background: #494949; color: #ffffff; }");
    cropKeyTable_->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);for (int col=1;col<4;++col) cropKeyTable_->horizontalHeader()->setSectionResizeMode(col,QHeaderView::Stretch);
    cropKeyTable_->setToolTip(tr("Click a key to go to its frame. Double-click a frame to move the key. Edit the crop at a frame to change or add its key."));
    keysLayout->addWidget(cropKeyTable_);cropForm->addRow(cropKeys_);
    connect(setCropKey,&QPushButton::clicked,this,[this] {
        auto *m=project_.modifier();if (!m || m->type!=ModifierType::Crop || !m->cropAnimation.animated) return;keyCrop();syncUi();dirty();
    });
    connect(cropRemoveKey_,&QPushButton::clicked,this,[this] {
        auto *m=project_.modifier();if (!m || m->type!=ModifierType::Crop || m->cropAnimation.keys.isEmpty()) return;
        const int row=cropKeyTable_->currentRow();const auto &keys=m->cropAnimation.keys;
        m->cropAnimation.removeKey(row>=0 && row<keys.size() ? keys[row].frame : currentFrame());syncUi();dirty();
    });
    connect(cropKeyTable_,&QTableWidget::cellClicked,this,[this](int row,int) {
        const auto *m=std::as_const(project_).modifier();if (syncing_ || !m || m->type!=ModifierType::Crop || row>=m->cropAnimation.keys.size()) return;
        play(false);setTime(m->cropAnimation.keys[row].frame/info_.fps,true);
    });
    connect(cropKeyTable_,&QTableWidget::itemChanged,this,[this](QTableWidgetItem *item) {
        auto *m=project_.modifier();if (syncing_ || item->column()!=0 || !m || m->type!=ModifierType::Crop || item->row()>=m->cropAnimation.keys.size()) return;
        auto &keys=m->cropAnimation.keys;bool ok;const int frame=item->text().toInt(&ok);
        bool valid=ok && frame>=0 && frame<=std::max(0,info_.frames-1);
        for (int i=0;i<keys.size();++i) if (i!=item->row() && keys[i].frame==frame) valid=false;
        if (valid) {keys[item->row()].frame=frame;std::sort(keys.begin(),keys.end(),[](const auto &a,const auto &b) {return a.frame<b.frame;});}
        syncUi();if (valid) dirty();
    });
    auto *cropButtons = new QWidget; auto *cropRow = new QHBoxLayout(cropButtons); cropRow->setContentsMargins(0,0,0,0);
    cropFitButton_ = new QPushButton(tr("Fit capture")); cropClearButton_ = new QPushButton(tr("Disable crop"));
    cropFitButton_->setToolTip(tr("Fit the crop volume to the capture bounds and enter Move mode (Ctrl+F)."));
    cropClearButton_->setToolTip(tr("Disable this crop modifier without deleting its settings (Ctrl+Shift+C)."));
    cropRow->addWidget(cropFitButton_); cropRow->addWidget(cropClearButton_); cropForm->addRow(cropButtons);
    cropStatus_ = new QLabel; cropStatus_->setWordWrap(true); cropForm->addRow(cropStatus_); side->addWidget(cropBox);
    connect(cropEditButton_,&QPushButton::clicked,this,[this](bool checked) { editCrop(checked); viewport_->setFocus(); });
    connect(cropFitButton_,&QPushButton::clicked,this,&MainWindow::fitCrop);
    connect(cropClearButton_,&QPushButton::clicked,this,&MainWindow::clearCrop);
    connect(cropRadius_,&QDoubleSpinBox::valueChanged,this,[this](double value) {
        if (syncing_) return; project_.crop().radius = float(value); keyCrop(); viewport_->setCrop(project_.crop()); syncModifiers(); dirty();
    });
    connect(cropRadiusZ_,&QDoubleSpinBox::valueChanged,this,[this](double value) {
        if (syncing_) return; project_.crop().radiusZ = float(value); keyCrop(); viewport_->setCrop(project_.crop()); syncModifiers(); dirty();
    });
    connect(cropHeight_,&QDoubleSpinBox::valueChanged,this,[this](double value) {
        if (syncing_) return; project_.crop().height = float(value); keyCrop(); viewport_->setCrop(project_.crop()); syncModifiers(); dirty();
    });
    connect(cropWidth_,&QDoubleSpinBox::valueChanged,this,[this](double value) { if (!syncing_) { project_.crop().width = float(value); keyCrop(); viewport_->setCrop(project_.crop()); syncModifiers(); dirty(); } });
    connect(cropDepth_,&QDoubleSpinBox::valueChanged,this,[this](double value) { if (!syncing_) { project_.crop().depth = float(value); keyCrop(); viewport_->setCrop(project_.crop()); syncModifiers(); dirty(); } });
    greenProperties_=new QGroupBox(tr("Remove green points"));greenProperties_->setObjectName("greenModifierProperties");auto *greenForm=new QFormLayout(greenProperties_);
    greenProperties_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
    greenSaturation_=new QDoubleSpinBox;greenSaturation_->setObjectName("greenMinimumSaturation");greenSaturation_->setRange(0,100);greenSaturation_->setDecimals(1);greenSaturation_->setSuffix(" %");greenSaturation_->setValue(50);
    greenSaturation_->setToolTip(tr("Minimum HSV saturation of source base RGB. Camera and SH shading do not affect the classification."));
    greenHue_=new QDoubleSpinBox;greenHue_->setObjectName("greenHueTolerance");greenHue_->setRange(0,180);greenHue_->setDecimals(1);greenHue_->setSuffix(QString(QChar(0x00b0)));greenHue_->setValue(45);
    greenHue_->setToolTip(tr("Maximum circular hue distance from pure green (120 degrees). Smaller values target a narrower green range."));
    greenForm->addRow(tr("Minimum saturation"),greenSaturation_);greenForm->addRow(tr("Hue distance"),greenHue_);
    greenLinearRgb_=new QCheckBox(tr("Linear RGB"));greenLinearRgb_->setObjectName("greenLinearRgb");greenLinearRgb_->setChecked(true);
    greenLinearRgb_->setToolTip(tr("Convert source base RGB from sRGB to linear RGB before HSV matching. Saved older presets keep their original color space."));greenForm->addRow(greenLinearRgb_);
    auto *greenNote=new QLabel(tr("Removes matching source RGB points over the full timeline, after the union of enabled crops."));greenNote->setWordWrap(true);greenForm->addRow(greenNote);side->addWidget(greenProperties_);
    auto greenChanged=[this] {
        if (syncing_ || !project_.modifier() || project_.modifier()->type!=ModifierType::RemoveGreen) return;
        project_.modifier()->green.minimumSaturation=float(greenSaturation_->value()/100);project_.modifier()->green.hueTolerance=float(greenHue_->value());project_.modifier()->green.linearRgb=greenLinearRgb_->isChecked();syncModifiers();dirty();
    };
    connect(greenSaturation_,&QDoubleSpinBox::valueChanged,this,[greenChanged](double) {greenChanged();});connect(greenHue_,&QDoubleSpinBox::valueChanged,this,[greenChanged](double) {greenChanged();});
    connect(greenLinearRgb_,&QCheckBox::toggled,this,[greenChanged](bool) {greenChanged();});
    animationProperties_=new AnimationPanel;side->addWidget(animationProperties_);
    connect(animationProperties_,&AnimationPanel::setKeyRequested,this,[this] {auto *m=project_.modifier();if (!m || m->type!=ModifierType::AnimateTransform) return;const int frame=int(std::round(project_.time*info_.fps));m->animation.setKey(frame,m->animation.evaluate(frame));syncUi();dirty();});
    connect(animationProperties_,&AnimationPanel::animationChanged,this,[this](const TransformAnimation &animation) {auto *m=project_.modifier();if (!m || m->type!=ModifierType::AnimateTransform) return;m->animation=animation;syncUi();dirty();});
    connect(animationProperties_,&AnimationPanel::seekFrame,this,[this](int frame) {play(false);setTime(frame/info_.fps,true);});
    isolationProperties_=new QGroupBox(tr("Purge Isolated"));isolationProperties_->setObjectName("isolationModifierProperties");auto *isolationForm=new QFormLayout(isolationProperties_);
    isolationProperties_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
    isolationNeighbour_=new QSpinBox;isolationNeighbour_->setObjectName("isolationNeighbour");isolationNeighbour_->setRange(1,256);isolationNeighbour_->setValue(4);
    isolationPercent_=new QDoubleSpinBox;isolationPercent_->setObjectName("isolationMedianPercent");isolationPercent_->setRange(0,1000000);isolationPercent_->setDecimals(1);isolationPercent_->setSuffix(" %");isolationPercent_->setValue(700);
    isolationForm->addRow(tr("Nth neighbor"),isolationNeighbour_);isolationForm->addRow(tr("Distance / median"),isolationPercent_);
    auto *isolationNote=new QLabel(tr("Removes points whose distance to neighbor N exceeds this percentage\nof the frame's median Nth-neighbor distance, after crop and color filtering.\n100% is the median, 700% is 7 times the median."));isolationNote->setWordWrap(true);isolationForm->addRow(isolationNote);side->addWidget(isolationProperties_);
    // Prune low contribution: up to a share of each chunk's splats, those that add least to
    // the image, never one above the protection threshold.
    pruneProperties_=new QGroupBox(tr("Prune low contribution"));pruneProperties_->setObjectName("pruneModifierProperties");auto *pruneForm=new QFormLayout(pruneProperties_);
    pruneProperties_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
    prunePercent_=new QDoubleSpinBox;prunePercent_->setObjectName("prunePercent");prunePercent_->setRange(0,90);prunePercent_->setDecimals(0);prunePercent_->setSuffix(" %");prunePercent_->setValue(15);
    prunePercent_->setToolTip(tr("At most this share of each chunk's splats is removed, those that add least to the image first."));
    pruneProtect_=new QDoubleSpinBox;pruneProtect_->setObjectName("pruneProtectAbove");pruneProtect_->setRange(0,1000);pruneProtect_->setDecimals(2);pruneProtect_->setSingleStep(0.05);pruneProtect_->setSuffix(" px");pruneProtect_->setValue(0.25);
    pruneProtect_->setToolTip(tr("A splat that covers more than this is never removed, whatever the share above:\nits area at full weight in a 1080p view, averaged over the views it is scored from.\nIn a capture where every splat counts, nothing is removed."));
    pruneForm->addRow(tr("Remove up to"),prunePercent_);pruneForm->addRow(tr("Protect above"),pruneProtect_);
    pruneStatus_=new QLabel;pruneStatus_->setObjectName("pruneStatus");pruneStatus_->setWordWrap(true);pruneForm->addRow(pruneStatus_);
    auto *pruneNote=new QLabel(tr("Each chunk is rendered from around the capture, from afar, from close, from above and from below, at a few instants. "
        "A splat's contribution is what those images would lose without it. Hidden, faint and tiny splats contribute almost nothing. "
        "A splat is kept or removed for its whole life in the chunk."));pruneNote->setWordWrap(true);pruneForm->addRow(pruneNote);side->addWidget(pruneProperties_);
    SpinScrubber::attachFormLabel(prunePercent_,0.1);SpinScrubber::attachFormLabel(pruneProtect_,0.005);
    auto pruneChanged=[this] {if (syncing_ || !project_.modifier() || project_.modifier()->type!=ModifierType::PruneLowContribution) return;project_.modifier()->prune={prunePercent_->value(),pruneProtect_->value()};syncModifiers();dirty();};
    connect(prunePercent_,&QDoubleSpinBox::valueChanged,this,[pruneChanged](double) {pruneChanged();});connect(pruneProtect_,&QDoubleSpinBox::valueChanged,this,[pruneChanged](double) {pruneChanged();});
    // Audio: the capture's own track or a file, and where it sits on the timeline.
    audioProperties_=new QGroupBox(tr("Audio"));audioProperties_->setObjectName("audioModifierProperties");auto *audioForm=new QFormLayout(audioProperties_);
    audioProperties_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
    audioSourceType_=new QComboBox;audioSourceType_->setObjectName("audioSourceType");
    audioSourceType_->addItem(tr("Included in capture"));audioSourceType_->addItem(tr("External file"));
    audioSourceType_->setToolTip(tr("Use the audio embedded in the MINT or VGS capture, or choose a separate sound file."));audioForm->addRow(tr("Source"),audioSourceType_);
    audioSource_=new AudioPathLabel;audioSource_->setObjectName("audioSource");audioForm->addRow(tr("Track"),audioSource_);
    auto *audioButtons=new QWidget;auto *audioRow=new QHBoxLayout(audioButtons);audioRow->setContentsMargins(0,0,0,0);
    auto *audioFile=new QPushButton(tr("Choose file\u2026"));audioFile->setObjectName("audioChooseFile");audioFile->setToolTip(tr("Play a sound file with the capture: MP3, AAC (.m4a), Opus or WAV.\nExports mix it with the other Audio modifiers into one track, cut to the exported range: AAC for VGS, MP3 for MINT."));
    audioRow->addWidget(audioFile);audioForm->addRow(audioButtons);
    audioOffset_=new QDoubleSpinBox;audioOffset_->setObjectName("audioOffset");audioOffset_->setRange(-3600,3600);audioOffset_->setDecimals(3);audioOffset_->setSingleStep(0.04);audioOffset_->setSuffix(" s");
    audioOffset_->setToolTip(tr("When the track starts on the capture's timeline: positive delays it, negative starts it earlier.\nUse it to line the sound up with the picture."));
    audioForm->addRow(tr("Offset"),audioOffset_);
    audioVolume_=new QDoubleSpinBox;audioVolume_->setObjectName("audioVolume");audioVolume_->setRange(0,100);audioVolume_->setDecimals(0);audioVolume_->setSingleStep(5);audioVolume_->setSuffix(" %");
    audioVolume_->setToolTip(tr("This track's level in the mix: 100% as recorded, 0% silent.\nSeveral Audio modifiers play together, each at its own volume."));
    audioForm->addRow(tr("Volume"),audioVolume_);
    audioLoop_=new QCheckBox(tr("Loop"));audioLoop_->setObjectName("audioLoop");audioLoop_->setToolTip(tr("Repeat the track from its start whenever it ends, for as long as the capture plays."));
    audioForm->addRow(audioLoop_);
    auto *audioNote=new QLabel(tr("Plays with the timeline, at its speed; every enabled Audio modifier plays, mixed. Disable one to mute it. "
                                  "Exports mix them into one track cut to the exported range: AAC for VGS, MP3 for MINT."));
    audioNote->setWordWrap(true);audioForm->addRow(audioNote);side->addWidget(audioProperties_);
    SpinScrubber::attachFormLabel(audioOffset_,0.005);SpinScrubber::attachFormLabel(audioVolume_,0.5);
    auto chooseAudioFile=[this] {
        auto *m=project_.modifier();if (!m || m->type!=ModifierType::Audio) return;
        const QString path=QFileDialog::getOpenFileName(this,tr("Choose a sound file"),history_.openPath("Audio"),tr("Sound (*.mp3 *.m4a *.aac *.opus *.ogg *.wav)"));
        if (path.isEmpty()) {syncUi();return;}
        m->audioFile=QFileInfo(path).absoluteFilePath();syncUi();dirty();viewport_->setFocus();
    };
    connect(audioFile,&QPushButton::clicked,this,chooseAudioFile);
    connect(audioSourceType_,&QComboBox::activated,this,[this,chooseAudioFile](int source) {
        auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::Audio) return;
        if (source==1) {if (m->audioFile.isEmpty()) chooseAudioFile();return;}
        m->audioFile.clear();syncUi();dirty();viewport_->setFocus();
    });
    connect(audioOffset_,&QDoubleSpinBox::valueChanged,this,[this](double value) {auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::Audio) return;m->audioOffset=value;syncAudio();dirty();});
    connect(audioVolume_,&QDoubleSpinBox::valueChanged,this,[this](double value) {auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::Audio) return;m->audioVolume=value/100;syncAudio();dirty();});
    connect(audioLoop_,&QCheckBox::toggled,this,[this](bool on) {auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::Audio) return;m->audioLoop=on;syncAudio();dirty();});
    // Colour: one matrix on the colour, shown in the viewport; despill at export.
    colourProperties_=new QGroupBox(tr("Color"));colourProperties_->setObjectName("colourModifierProperties");auto *colourForm=new QFormLayout(colourProperties_);
    colourProperties_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
    auto colourSpin=[&](const char *name,double lo,double hi,double step,int decimals,const QString &suffix,const QString &tip) {
        auto *spin=new QDoubleSpinBox;spin->setObjectName(name);spin->setRange(lo,hi);spin->setSingleStep(step);spin->setDecimals(decimals);spin->setSuffix(suffix);spin->setToolTip(tip);return spin;};
    colourOpacity_=colourSpin("colourOpacity",0,8,0.05,2,tr(" \u00d7"),tr("Every splat's opacity times this, at most fully opaque: above 1 fills faint, hazy areas in, below 1 thins the capture out.\nThe opacity boost of SuperSplat and of Spirula's trainer, on a finished capture. Shown with Gaussian rendering."));
    colourForm->addRow(tr("Opacity"),colourOpacity_);SpinScrubber::attachFormLabel(colourOpacity_,0.005);
    colourExposure_=colourSpin("colourExposure",-4,4,0.1,2,tr(" EV"),tr("Brightness in stops: +1 doubles it, -1 halves it."));
    colourTemperature_=colourSpin("colourTemperature",-2,2,0.05,2,QString(),tr("White balance: positive warmer (more red, less blue), negative cooler."));
    colourTint_=colourSpin("colourTint",-2,2,0.05,2,QString(),tr("White balance: positive greener, negative more magenta."));
    colourSaturation_=colourSpin("colourSaturation",0,300,1,0,tr(" %"),tr("100% leaves the color as it is, 0% is gray, above 100% more vivid."));
    colourForm->addRow(tr("Exposure"),colourExposure_);colourForm->addRow(tr("Temperature"),colourTemperature_);colourForm->addRow(tr("Tint"),colourTint_);colourForm->addRow(tr("Saturation"),colourSaturation_);
    // Despill: the same settings as Metadata and processing; when on, these override those.
    colourDespill_=new QComboBox;colourDespill_->setObjectName("colourDespill");
    colourDespill_->addItem(tr("None"),int(Modifier::DespillNone));colourDespill_->addItem(tr("Only on export"),int(Modifier::DespillOnExport));colourDespill_->addItem(tr("Always"),int(Modifier::DespillAlways));
    colourDespill_->setToolTip(tr("Remove green-screen spill from the color.\nNone: never. Only on export: the viewport shows the source color. Always: the viewport shows it too.\nThe settings start as THE4DSCANNER's."));
    colourDespillStrength_=colourSpin("colourDespillStrength",0,1,0.05,4,QString(),tr("How much of the spill is removed."));
    colourGreenGain_=colourSpin("colourGreenGain",0,2,0.01,3,QString(),tr("Gain on the green channel before the spill is measured."));
    colourViewChroma_=colourSpin("colourViewChroma",0,1,0.05,4,QString(),tr("How much of the view-dependent color's chroma is kept."));
    colourRecoverSkin_=new QCheckBox(tr("Recover skin color"));colourRecoverSkin_->setObjectName("colourRecoverSkin");colourRecoverSkin_->setToolTip(tr("Recover skin tones from nearby clean skin while protecting neutral clothing."));
    colourRemoveFringe_=new QCheckBox(tr("Remove magenta fringe"));colourRemoveFringe_->setObjectName("colourRemoveFringe");colourRemoveFringe_->setToolTip(tr("Recolor the translucent magenta halo at hair and clothing edges from the clean splats around it. Opaque splats and magenta objects are left alone."));
    colourForm->addRow(tr("Apply despill"),colourDespill_);colourForm->addRow(tr("Strength"),colourDespillStrength_);colourForm->addRow(tr("Green gain"),colourGreenGain_);colourForm->addRow(tr("View chroma"),colourViewChroma_);colourForm->addRow(colourRecoverSkin_);colourForm->addRow(colourRemoveFringe_);
    colourNote_=new QLabel;colourNote_->setWordWrap(true);colourForm->addRow(colourNote_);side->addWidget(colourProperties_);
    for (auto *spin:{colourExposure_,colourTemperature_,colourTint_}) SpinScrubber::attachFormLabel(spin,0.01);
    SpinScrubber::attachFormLabel(colourSaturation_,0.5);
    for (auto *spin:{colourDespillStrength_,colourGreenGain_,colourViewChroma_}) SpinScrubber::attachFormLabel(spin,0.002);
    auto colourChanged=[this] {
        auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::Colour) return;
        m->colourOpacity=colourOpacity_->value();m->colourExposure=colourExposure_->value();m->colourTemperature=colourTemperature_->value();m->colourTint=colourTint_->value();m->colourSaturation=colourSaturation_->value()/100;
        m->colourDespill=colourDespill_->currentData().toInt();m->colourDespillStrength=colourDespillStrength_->value();m->colourGreenGain=colourGreenGain_->value();
        m->colourViewChroma=colourViewChroma_->value();m->colourRecoverSkin=colourRecoverSkin_->isChecked();m->colourRemoveFringe=colourRemoveFringe_->isChecked();syncUi();dirty();
    };
    for (auto *spin:{colourOpacity_,colourExposure_,colourTemperature_,colourTint_,colourSaturation_,colourDespillStrength_,colourGreenGain_,colourViewChroma_}) connect(spin,&QDoubleSpinBox::valueChanged,this,[colourChanged](double) {colourChanged();});
    connect(colourRecoverSkin_,&QCheckBox::toggled,this,[colourChanged](bool) {colourChanged();});
    connect(colourRemoveFringe_,&QCheckBox::toggled,this,[colourChanged](bool) {colourChanged();});
    connect(colourDespill_,&QComboBox::activated,this,[colourChanged](int) {colourChanged();});
    // Erase: pick splats with a brush or a lasso; they are removed, chunk by chunk.
    eraseProperties_=new QGroupBox(tr("Eraser"));eraseProperties_->setObjectName("eraseModifierProperties");auto *eraseForm=new QFormLayout(eraseProperties_);
    eraseProperties_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
    eraseEdit_=new QToolButton;eraseEdit_->setText(tr("Edit"));eraseEdit_->setObjectName("eraseEdit");eraseEdit_->setCheckable(true);eraseEdit_->setChecked(true);
    eraseEdit_->setToolTip(tr("Toggle editing the picks (Tab).\nOn: the brush or lasso picks, and the picks show in pink.\nOff: the viewport shows the result, the picks removed, with the usual navigation."));
    connect(eraseEdit_,&QToolButton::clicked,this,[this](bool checked) {setEraseEditing(checked);viewport_->setFocus();});
    auto *toolRow=new QWidget;auto *toolLayout=new QHBoxLayout(toolRow);toolLayout->setContentsMargins(0,0,0,0);
    eraseBrush_=new QToolButton;eraseBrush_->setText(tr("Brush"));eraseBrush_->setObjectName("eraseBrush");eraseBrush_->setCheckable(true);eraseBrush_->setChecked(true);
    eraseLasso_=new QToolButton;eraseLasso_->setText(tr("Lasso"));eraseLasso_->setObjectName("eraseLasso");eraseLasso_->setCheckable(true);
    eraseBrush_->setToolTip(tr("Paint over the splats to pick them."));eraseLasso_->setToolTip(tr("Draw round the splats to pick them."));
    auto *tools=new QButtonGroup(this);tools->addButton(eraseBrush_);tools->addButton(eraseLasso_);tools->setExclusive(true);
    toolLayout->addWidget(eraseEdit_);toolLayout->addWidget(eraseBrush_);toolLayout->addWidget(eraseLasso_);toolLayout->addStretch();eraseForm->addRow(tr("Tool"),toolRow);
    eraseBrushSize_=new QDoubleSpinBox;eraseBrushSize_->setObjectName("eraseBrushSize");eraseBrushSize_->setRange(2,300);eraseBrushSize_->setDecimals(0);eraseBrushSize_->setSuffix(" px");
    eraseBrushSize_->setValue(settings_.value("Erase/BrushRadius",20).toDouble());eraseBrushSize_->setToolTip(tr("The brush's radius on screen. Ctrl + mouse wheel over the viewport changes it."));
    eraseForm->addRow(tr("Brush radius"),eraseBrushSize_);SpinScrubber::attachFormLabel(eraseBrushSize_,0.5);
    eraseStatus_=new QLabel;eraseStatus_->setObjectName("eraseStatus");eraseStatus_->setWordWrap(true);eraseForm->addRow(eraseStatus_);
    auto *clearRow=new QWidget;auto *clearLayout=new QHBoxLayout(clearRow);clearLayout->setContentsMargins(0,0,0,0);
    eraseClearChunk_=new QPushButton(tr("Clear this chunk"));eraseClearChunk_->setObjectName("eraseClearChunk");eraseClearAll_=new QPushButton(tr("Clear all"));eraseClearAll_->setObjectName("eraseClearAll");
    clearLayout->addWidget(eraseClearChunk_);clearLayout->addWidget(eraseClearAll_);eraseForm->addRow(clearRow);
    auto *eraseNote=new QLabel(tr("While Edit is on (Tab) the picks show in pink; with it off, with the modifier not selected, and in exports, they are removed. "
        "Drag to add to the picks of the chunk on screen; Ctrl replaces them, Alt subtracts. The right button orbits and the middle one pans. "
        "A splat is itself only within one chunk, so each chunk keeps its own picks."));eraseNote->setWordWrap(true);eraseForm->addRow(eraseNote);side->addWidget(eraseProperties_);
    connect(tools,&QButtonGroup::buttonClicked,this,[this](QAbstractButton *) {syncEraseTool();viewport_->setFocus();});
    connect(eraseBrushSize_,&QDoubleSpinBox::valueChanged,this,[this](double value) {settings_.setValue("Erase/BrushRadius",value);syncEraseTool();});
    connect(viewport_,&Viewport::brushRadiusRequested,this,[this](float radius) {
        // At least a pixel per step, so small brushes still grow and shrink.
        const double now=eraseBrushSize_->value();double next=std::round(radius);
        if (next==now) next+=radius>now ? 1 : -1;
        eraseBrushSize_->setValue(next);});
    connect(viewport_,&Viewport::selectionStroke,this,[this](std::vector<uint32_t> records,Viewport::SelectMode mode) {applyStroke(records,int(mode));});
    connect(eraseClearChunk_,&QPushButton::clicked,this,[this] {auto *m=project_.modifier();if (!m || m->type!=ModifierType::Erase || screenChunk_<0) return;m->erased.erase(screenChunk_);syncUi();dirty();});
    connect(eraseClearAll_,&QPushButton::clicked,this,[this] {auto *m=project_.modifier();if (!m || m->type!=ModifierType::Erase) return;m->erased.clear();syncUi();dirty();});
    walkProperties_=new QGroupBox(tr("Walk"));walkProperties_->setObjectName("walkModifierProperties");auto *walkForm=new QFormLayout(walkProperties_);
    walkProperties_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Minimum);
    walkSpeed_=new QDoubleSpinBox;walkSpeed_->setObjectName("walkSpeed");walkSpeed_->setRange(0,100);walkSpeed_->setDecimals(2);walkSpeed_->setSingleStep(.1);walkSpeed_->setSuffix(" m/s");walkSpeed_->setValue(1);
    walkSpeed_->setToolTip(tr("How fast the capture advances along +Z, from the start of the export range."));
    // The speed is stored in m/s; this only chooses how it is shown, and is kept with the
    // modifier so projects and presets reopen showing the same unit.
    walkUnits_=new QToolButton;walkUnits_->setObjectName("walkUnits");walkUnits_->setCheckable(true);walkUnits_->setProperty("neutralToggle",true);
    {
        const QIcon source=QIcon::fromTheme(QIcon::ThemeIcon::MediaPlaylistRepeat,style()->standardIcon(QStyle::SP_BrowserReload));QIcon icon;
        for (auto mode:{QIcon::Normal,QIcon::Disabled}) {
            QPixmap pixmap=source.pixmap(20,20);QPainter tint(&pixmap);tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
            tint.fillRect(pixmap.rect(),mode==QIcon::Disabled ? QColor("#666666") : QColor("#e6e6e6"));tint.end();icon.addPixmap(pixmap,mode);
        }
        walkUnits_->setIcon(icon);
    }
    walkUnits_->setIconSize({18,18});walkUnits_->setFixedSize(30,30);walkUnits_->setAccessibleName(tr("Speed units"));
    walkUnits_->setToolTip(tr("Show the speed in km/h instead of m/s. It is always stored in m/s."));
    auto *walkRow=new QWidget;auto *walkRowLayout=new QHBoxLayout(walkRow);walkRowLayout->setContentsMargins(0,0,0,0);walkRowLayout->setSpacing(4);
    walkRowLayout->addWidget(walkSpeed_,1);walkRowLayout->addWidget(walkUnits_);walkForm->addRow(tr("Speed"),walkRow);
    auto *walkNote=new QLabel(tr("Preview: the capture stays and the floor slides back under it, with a finer grid. At the right speed a planted foot stays on the grid. Export does not move the capture: VGS mark it as walking at this speed along +Z in the header, for players to carry it. Rotate the capture to choose the direction."));walkNote->setWordWrap(true);walkForm->addRow(walkNote);side->addWidget(walkProperties_);
    // Loop morph: frames after End that carry the capture back to Start, guided by markers
    // placed by clicking the same points of the subject on both frames.
    morphProperties_=new QGroupBox(tr("Loop morph"));morphProperties_->setObjectName("loopMorphProperties");auto *morphForm=new QFormLayout(morphProperties_);
    morphProperties_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Minimum);
    morphSeconds_=new QDoubleSpinBox;morphSeconds_->setObjectName("morphSeconds");morphSeconds_->setRange(-60,60);morphSeconds_->setDecimals(3);morphSeconds_->setSingleStep(.1);morphSeconds_->setSuffix(" s");
    morphFrames_=new QSpinBox;morphFrames_->setObjectName("morphFrames");morphFrames_->setRange(-60000,60000);morphFrames_->setSuffix(tr(" frames"));
    morphSeconds_->setToolTip(tr("How long the morph from End back to Start lasts. Its frames are added after End and play with the range.\n"
        "Negative, it overlaps the frames before End instead: the capture plays on and takes the correction on\n"
        "gradually, End standing for Start - for cycles such as a walk, with End on the pose that matches Start."));
    morphFrames_->setToolTip(tr("The same length, in frames of the capture."));
    morphLeadIn_=new QCheckBox(tr("Blend into the frames before Start"));morphLeadIn_->setObjectName("morphLeadIn");
    morphLeadIn_->setToolTip(tr("Overlapping only: the motion passes into that of as many frames before Start as the morph is long,\n"
        "rather than into the Start frame held still. The source needs those frames before Start."));
    morphPlaceEnd_=new QToolButton;morphPlaceEnd_->setText(tr("Place on End"));morphPlaceEnd_->setObjectName("morphPlaceEnd");morphPlaceEnd_->setCheckable(true);
    morphPlaceStart_=new QToolButton;morphPlaceStart_->setText(tr("Place on Start"));morphPlaceStart_->setObjectName("morphPlaceStart");morphPlaceStart_->setCheckable(true);
    morphPlaceStart_->setToolTip(tr("Place markers, starting on the Start frame (Tab).\nA click places marker N on Start and goes to End for its pair; the click there\ngoes back to Start for the next one. Ctrl+click stays on the same frame.\nWith three pairs a yellow target suggests where the pair goes: Enter takes it.\nBackspace removes the last point; Alt+click on a marker removes its pair, here or not placing.\nEsc or this button again stops. A drag still orbits."));
    morphPlaceEnd_->setToolTip(tr("Place markers starting on the End frame instead, alternating the same way."));
    auto *placeRow=new QWidget;auto *placeLayout=new QHBoxLayout(placeRow);placeLayout->setContentsMargins(0,0,0,0);
    placeLayout->addWidget(morphPlaceStart_);placeLayout->addWidget(morphPlaceEnd_);placeLayout->addStretch();morphForm->addRow(tr("Markers"),placeRow);
    morphMarkerTable_=new QTableWidget;morphMarkerTable_->setObjectName("morphMarkerTable");morphMarkerTable_->setColumnCount(4);morphMarkerTable_->setHorizontalHeaderLabels({tr("Marker"),tr("Start"),tr("End"),tr("Off")});
    morphMarkerTable_->setSelectionBehavior(QAbstractItemView::SelectRows);morphMarkerTable_->setSelectionMode(QAbstractItemView::ExtendedSelection);morphMarkerTable_->setAlternatingRowColors(true);
    morphMarkerTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);morphMarkerTable_->verticalHeader()->hide();morphMarkerTable_->verticalHeader()->setDefaultSectionSize(26);
    {auto palette=morphMarkerTable_->palette();palette.setColor(QPalette::Highlight,QColor(73,73,73));palette.setColor(QPalette::HighlightedText,Qt::white);morphMarkerTable_->setPalette(palette);}
    morphMarkerTable_->setStyleSheet("QTableWidget::item:selected { background: #494949; color: #ffffff; }");
    morphMarkerTable_->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);for (int col=1;col<3;++col) morphMarkerTable_->horizontalHeader()->setSectionResizeMode(col,QHeaderView::Stretch);
    morphMarkerTable_->horizontalHeader()->setSectionResizeMode(3,QHeaderView::ResizeToContents);
    morphMarkerTable_->setToolTip(tr("Select a marker to place or replace its point.\nClick its Start or End to go to that frame.\nOff: how far its End point is from where the other pairs put it. One far off\nthe rest is usually two different points paired by mistake."));
    morphForm->addRow(morphMarkerTable_);
    auto *markerButtons=new QWidget;auto *markerLayout=new QHBoxLayout(markerButtons);markerLayout->setContentsMargins(0,0,0,0);
    morphRemoveMarker_=new QPushButton(tr("Remove selected"));morphRemoveMarker_->setObjectName("morphRemoveMarker");morphClearMarkers_=new QPushButton(tr("Clear all"));morphClearMarkers_->setObjectName("morphClearMarkers");
    markerLayout->addWidget(morphRemoveMarker_);markerLayout->addWidget(morphClearMarkers_);markerLayout->addStretch();morphForm->addRow(markerButtons);
    // The morph's own transport, as the timeline's but about the morph alone: its first and last
    // frame, a frame back and forward, and play - the seam, half a second either side of it,
    // over and over.
    morphTransport_=new QWidget;morphTransport_->setObjectName("morphTransport");auto *morphTransportLayout=new QHBoxLayout(morphTransport_);morphTransportLayout->setContentsMargins(0,0,0,0);morphTransportLayout->setSpacing(5);
    auto morphButton=[&](QStyle::StandardPixmap icon,const QString &name,const QString &tip,auto action) {
        auto *b=new QPushButton;b->setObjectName(name);b->setIcon(transportIcon(style(),icon));b->setToolTip(tip);b->setFixedSize(34,30);
        morphTransportLayout->addWidget(b);connect(b,&QPushButton::clicked,this,action);return b;
    };
    morphButton(QStyle::SP_MediaSkipBackward,"morphFirst",tr("Go to the morph's first frame (Ctrl+Home)."),[this] {play(false);setTime(project_.morphStart(info_.fps),true);});
    morphButton(QStyle::SP_MediaSeekBackward,"morphBack",tr("Pause and step back one frame."),[this] {play(false);setTime(project_.time-1.0/info_.fps,true);})->setIcon(frameStepIcon(false));
    morphPlay_=morphButton(QStyle::SP_MediaPlay,"morphPlay",tr("Play the morph's frames alone, over and over (Ctrl+Space).\nAgain, or any other playback or seek, stops it."),[this] {toggleMorphPlay(MorphPlay::Morph);});
    morphSeamPlay_=morphButton(QStyle::SP_MediaSeekForward,"morphSeamPlay",tr("Play the seam over and over (Shift+Space): a second before End, the morph,\nand a second after Start. Again, or any other playback or seek, stops it."),[this] {toggleMorphPlay(MorphPlay::Seam);});
    morphButton(QStyle::SP_MediaSeekForward,"morphForward",tr("Pause and step forward one frame."),[this] {play(false);setTime(project_.time+1.0/info_.fps,true);})->setIcon(frameStepIcon(true));
    morphButton(QStyle::SP_MediaSkipForward,"morphLast",tr("Go to the morph's last frame (Ctrl+End)."),[this] {play(false);setTime(project_.playbackEnd(info_.fps),true);});
    // Then its length, in seconds and in frames: one row, no labels.
    morphSeconds_->setMinimumWidth(70);morphFrames_->setMinimumWidth(70);
    morphTransportLayout->addSpacing(6);morphTransportLayout->addWidget(morphSeconds_,1);morphTransportLayout->addWidget(morphFrames_,1);
    morphForm->insertRow(0,morphTransport_);
    morphForm->insertRow(1,morphLeadIn_);
    morphStatus_=new QLabel;morphStatus_->setObjectName("morphStatus");morphStatus_->setWordWrap(true);morphForm->addRow(morphStatus_);
    auto *morphNote=new QLabel(tr("The End frame is deformed onto the Start frame and back as rigidly as the markers allow, fading from one into the other. "
        "Cleaning modifiers above this one shape the two frames; those below it apply to its frames too. Its frames follow End on the timeline, in violet, and are exported after the range. "
        "With a negative length they are the frames before End instead, the capture moving on through them."));
    morphNote->setWordWrap(true);morphForm->addRow(morphNote);side->addWidget(morphProperties_);
    // No length is zero: stepping through it goes on to a frame the other way.
    connect(morphSeconds_,&QDoubleSpinBox::valueChanged,this,[this](double value) {
        auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::LoopMorph) return;
        m->morphSeconds=std::abs(value)>=.0005 ? value : (m->morphSeconds>0 ? -1 : 1)/std::max(1.,info_.fps);syncUi();dirty();
    });
    connect(morphFrames_,&QSpinBox::valueChanged,this,[this](int frames) {
        auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::LoopMorph || !(info_.fps>0)) return;
        m->morphSeconds=(frames ? frames : m->morphSeconds>0 ? -1 : 1)/info_.fps;syncUi();dirty();
    });
    connect(morphLeadIn_,&QCheckBox::toggled,this,[this](bool on) {
        auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::LoopMorph) return;m->morphLeadIn=on;syncUi();dirty();
    });
    connect(morphPlaceEnd_,&QToolButton::clicked,this,[this](bool on) {setMorphPlacing(on ? MorphSide::End : MorphSide::None);viewport_->setFocus();});
    connect(morphPlaceStart_,&QToolButton::clicked,this,[this](bool on) {setMorphPlacing(on ? MorphSide::Start : MorphSide::None);viewport_->setFocus();});
    connect(viewport_,&Viewport::pointPicked,this,&MainWindow::placeMorphMarker);
    connect(viewport_,&Viewport::enterPressed,this,[this] {if (morphPlacing_!=MorphSide::None && morphSuggestion_) placeMorphMarker(*morphSuggestion_);});
    connect(viewport_,&Viewport::backspacePressed,this,&MainWindow::removeLastMorphPoint);
    // Alt+click on a marker: the whole pair goes, placing or not.
    connect(viewport_,&Viewport::markerRemoveRequested,this,[this](int number) {
        auto *m=project_.modifier();if (!m || m->type!=ModifierType::LoopMorph) return;
        const int before=int(m->morphMarkers.size());
        m->morphMarkers.erase(std::remove_if(m->morphMarkers.begin(),m->morphMarkers.end(),[number](const MorphMarker &k) {return k.number==number;}),m->morphMarkers.end());
        if (int(m->morphMarkers.size())==before) return;
        morphHistory_.erase(std::remove_if(morphHistory_.begin(),morphHistory_.end(),[number](const auto &entry) {return entry.first==number;}),morphHistory_.end());
        if (morphSelected_==number) morphSelected_=0;morphChosen_.erase(number);
        statusBar()->showMessage(tr("Marker %1 removed from both frames.").arg(number),4000);syncUi();dirty();
    });
    connect(worker_,&CaptureWorker::morphFitting,this,[this](bool fitting) {
        morphFitting_=fitting;
        if (cachePreparing_) return;
        // The fit takes a while: playing on would only skip through it. Playback waits for it,
        // and goes on as it was - the timeline's, or the morph's own - once the fit is done.
        if (fitting && playback_.isActive()) {
            const auto mode=morphPlaying_;const double phase=morphPhase_+clock_.elapsed()*.001*project_.speed;
            play(false);resumeAfterFit_=mode;resumeMorphPhase_=phase;
        } else if (!fitting && resumeAfterFit_) {morphPlaying_=*resumeAfterFit_;morphPhase_=resumeMorphPhase_;play(true);}
        viewport_->setBusyText(fitting ? tr("Fitting the loop morph\u2026") : QString());
        if (fitting) statusBar()->showMessage(tr("Fitting the loop morph to the End and Start frames\u2026"));else statusBar()->clearMessage();
    });
    // One row or several (Ctrl or Shift+click): one is the marker the next click places too.
    connect(morphMarkerTable_,&QTableWidget::itemSelectionChanged,this,[this] {
        const auto *m=std::as_const(project_).modifier();if (syncing_ || !m || m->type!=ModifierType::LoopMorph) return;
        morphChosen_.clear();for (const auto &index:morphMarkerTable_->selectionModel()->selectedRows()) if (index.row()<m->morphMarkers.size()) morphChosen_.insert(m->morphMarkers[index.row()].number);
        morphSelected_=morphChosen_.size()==1 ? *morphChosen_.begin() : 0;
        morphRemoveMarker_->setEnabled(!morphChosen_.empty());syncMorphMarkers();
    });
    connect(morphMarkerTable_,&QTableWidget::cellClicked,this,[this](int row,int column) {
        const auto *m=std::as_const(project_).modifier();if (syncing_ || !m || m->type!=ModifierType::LoopMorph || row>=m->morphMarkers.size()) return;
        if (QGuiApplication::keyboardModifiers() & (Qt::ControlModifier|Qt::ShiftModifier)) return; // choosing rows, not going anywhere
        const auto &marker=m->morphMarkers[row];
        if (column==1 && marker.hasStart) {play(false);setTime(marker.startFrame/info_.fps,true);}
        else if (column==2 && marker.hasEnd) {play(false);setTime(marker.endFrame/info_.fps,true);}
    });
    connect(morphRemoveMarker_,&QPushButton::clicked,this,[this] {
        auto *m=project_.modifier();if (!m || m->type!=ModifierType::LoopMorph || morphChosen_.empty()) return;
        const int before=int(m->morphMarkers.size());
        m->morphMarkers.erase(std::remove_if(m->morphMarkers.begin(),m->morphMarkers.end(),[this](const MorphMarker &k) {return morphChosen_.count(k.number)>0;}),m->morphMarkers.end());
        morphChosen_.clear();morphSelected_=0;
        if (int(m->morphMarkers.size())!=before) {syncUi();dirty();}
    });
    {auto *remove=new QShortcut(QKeySequence::Delete,morphMarkerTable_);remove->setContext(Qt::WidgetShortcut);connect(remove,&QShortcut::activated,morphRemoveMarker_,&QPushButton::click);}
    connect(morphClearMarkers_,&QPushButton::clicked,this,[this] {
        auto *m=project_.modifier();if (!m || m->type!=ModifierType::LoopMorph || m->morphMarkers.isEmpty()) return;m->morphMarkers.clear();morphSelected_=0;morphChosen_.clear();syncUi();dirty();
    });
    // Bake anti-aliasing: prepares a capture trained with anti-aliasing for renderers that
    // do not compensate, for a viewing distance and screen.
    bakeProperties_=new QGroupBox(tr("Bake anti-aliasing"));bakeProperties_->setObjectName("bakeModifierProperties");auto *bakeForm=new QFormLayout(bakeProperties_);
    bakeProperties_->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Minimum);
    bakeDistance_=new QDoubleSpinBox;bakeDistance_->setObjectName("bakeDistance");bakeDistance_->setRange(.01,1000);bakeDistance_->setDecimals(2);bakeDistance_->setSingleStep(.1);bakeDistance_->setSuffix(" m");bakeDistance_->setValue(2.5);
    bakeDistance_->setToolTip(tr("How far the capture is usually seen from.\nCloser than this it looks slightly softer.\nMuch farther away some aliasing comes back, as in any plain capture."));
    bakeScreenHeight_=new QSpinBox;bakeScreenHeight_->setObjectName("bakeScreenHeight");bakeScreenHeight_->setRange(16,16384);bakeScreenHeight_->setSingleStep(120);bakeScreenHeight_->setSuffix(" px");bakeScreenHeight_->setValue(1080);
    bakeScreenHeight_->setToolTip(tr("Vertical resolution of the screen it is seen on, at a 45 degree vertical field of view."));
    bakeForm->addRow(tr("Viewing distance"),bakeDistance_);bakeForm->addRow(tr("Screen height"),bakeScreenHeight_);
    bakeSizeLabel_=new QLabel;bakeSizeLabel_->setObjectName("bakeSize");bakeForm->addRow(tr("Minimum size"),bakeSizeLabel_);
    auto *bakeNote=new QLabel(tr("For captures trained with anti-aliasing (every Gracia .mint). Each splat grows to at least about a pixel at that distance and its opacity falls by as much, so needle splats fade instead of drawing as solid lines in renderers that do not compensate. Exports drop the anti-aliasing hint, and .vgs/.pgs keep the per-splat opacity factor in an optional attribute."));
    bakeNote->setWordWrap(true);bakeForm->addRow(bakeNote);side->addWidget(bakeProperties_);
    SpinScrubber::attachFormLabel(bakeDistance_,0.01);
    auto bakeChanged=[this] {
        if (syncing_ || !project_.modifier() || project_.modifier()->type!=ModifierType::BakeAntialiasing) return;
        project_.modifier()->bakeDistance=bakeDistance_->value();project_.modifier()->bakeScreenHeight=bakeScreenHeight_->value();
        bakeSizeLabel_->setText(tr("%1 mm").arg(project_.modifier()->bakeSize()*1000,0,'f',2));syncModifiers();dirty();
    };
    connect(bakeDistance_,&QDoubleSpinBox::valueChanged,this,[bakeChanged](double) {bakeChanged();});
    connect(bakeScreenHeight_,&QSpinBox::valueChanged,this,[bakeChanged](int) {bakeChanged();});
    connect(walkUnits_,&QToolButton::toggled,this,[this](bool kmh) {
        auto *m=project_.modifier();if (syncing_ || !m || m->type!=ModifierType::Walk) return;
        m->walkKmh=kmh;showWalkSpeed(*m);syncModifiers();dirty();
    });
    connect(walkSpeed_,&QDoubleSpinBox::valueChanged,this,[this](double value) {
        if (syncing_ || !project_.modifier() || project_.modifier()->type!=ModifierType::Walk) return;
        project_.modifier()->walkSpeed=project_.modifier()->walkKmh ? value/3.6 : value;viewport_->setFloorScroll(project_.walkSpeed()>0,project_.walkDistance(project_.time));syncModifiers();dirty();
    });
    // Modifier parameters scrub from their labels like the transform fields: per pixel, a
    // step that suits the unit (metres, percent, degrees, whole neighbours, m/s).
    for (auto *spin:{cropRadius_,cropRadiusZ_,cropHeight_,cropWidth_,cropDepth_}) SpinScrubber::attachFormLabel(spin,0.005);
    SpinScrubber::attachFormLabel(greenSaturation_,0.25);SpinScrubber::attachFormLabel(greenHue_,0.25);
    SpinScrubber::attachFormLabel(isolationNeighbour_,0.05);SpinScrubber::attachFormLabel(isolationPercent_,1.0);
    // The speed's label belongs to its row (field and unit button), and it scrubs in m/s
    // whichever unit is shown, so a pixel moves the walk by the same amount either way.
    if (auto *label=walkForm->labelForField(walkRow)) {
        SpinScrubber::attach(label,walkSpeed_,[this] {return walkUnits_->isChecked() ? walkSpeed_->value()/3.6 : walkSpeed_->value();},
                             [this](double v) {walkSpeed_->setValue(walkUnits_->isChecked() ? v*3.6 : v);},0.01);
        walkSpeed_->setToolTip(walkSpeed_->toolTip()+"\n"+tr("Drag the label to scrub: Shift fine, Ctrl coarse, Esc cancels."));
    }
    isolationNeighbour_->setToolTip(tr("Nearest-neighbor rank, excluding the point itself. Frames with too few surviving points are preserved."));isolationPercent_->setToolTip(tr("Maximum Nth-neighbor distance as a percentage of the frame median. Lower values remove more points."));
    auto isolationChanged=[this] {if (syncing_ || !project_.modifier() || project_.modifier()->type!=ModifierType::PurgeIsolated) return;project_.modifier()->isolation={isolationNeighbour_->value(),isolationPercent_->value()};syncModifiers();dirty();};
    connect(isolationNeighbour_,&QSpinBox::valueChanged,this,[isolationChanged](int) {isolationChanged();});connect(isolationPercent_,&QDoubleSpinBox::valueChanged,this,[isolationChanged](double) {isolationChanged();});
    displayControls_=new QWidget;displayControls_->setObjectName("viewportDisplayControls");
    // QSS heights exclude the 1 px border, so the field matches the painted Background button exactly.
    displayControls_->setStyleSheet(QString("QWidget#viewportDisplayControls QLabel { color: #dddddd; font-size: 9pt; }"
        "QWidget#viewportDisplayControls QDoubleSpinBox { padding: 0 16px 0 7px; min-height: %1px; max-height: %1px; font-size: 9pt; border-radius: 4px; }"
        "QWidget#viewportDisplayControls QComboBox { padding: 0 7px; min-height: %1px; max-height: %1px; font-size: 9pt; border-radius: 4px; }").arg(ViewCube::rowHeight-2));
    auto *displayLayout=new QVBoxLayout(displayControls_);displayLayout->setContentsMargins(0,0,0,0);displayLayout->setSpacing(4);
    pointSize_ = new QDoubleSpinBox;pointSize_->setObjectName("displayPointSize");pointSize_->setDecimals(1);pointSize_->setRange(1,12); pointSize_->setSingleStep(0.5); pointSize_->setPrefix(tr("Point size  "));pointSize_->setSuffix(" px");pointSize_->setValue(5);
    pointSize_->setToolTip(tr("Opaque point diameter in viewport pixels. Default: 5 px."));
    pointSize_->setMinimumWidth(0);pointSize_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    // Points or Gaussian splats; a display preference kept in the settings, not in projects.
    renderStyle_=new PrefixedComboBox(tr("Render"));renderStyle_->setObjectName("displayRenderStyle");
    renderStyle_->addItem(tr("3D points"));renderStyle_->addItem(tr("Gaussian"));
    renderStyle_->setToolTip(tr("Draw each record as an opaque point (1), or as its Gaussian (2):\nsized, oriented and blended back to front as a splat viewer shows it.\nDisplay only. Exports are unaffected."));
    renderStyle_->setMinimumWidth(0);renderStyle_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    displayLayout->addWidget(renderStyle_);
    displayLayout->addWidget(pointSize_); // same edges and height as the painted Background button
    // Splats take the point size's place with the spherical-harmonic bands they evaluate.
    splatSh_=new PrefixedComboBox(tr("SH"));splatSh_->setObjectName("displaySplatSh");
    for (int degree=0;degree<=3;++degree) {
        splatSh_->addItem(degree ? tr("SH%1").arg(degree) : tr("SH0 (base color)"),degree);
        splatSh_->setItemData(degree,degree ? QString::number(degree) : tr("0 (base color)"),PrefixedComboBox::ClosedTextRole);
    }
    splatSh_->addItem(tr("All"),-1);
    splatSh_->setToolTip(tr("Spherical-harmonic bands evaluated for the splats' view-dependent color.\nAll uses every band the capture has.\nDisplay only. The export settings decide what is written."));
    splatSh_->setMinimumWidth(0);splatSh_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    displayLayout->addWidget(splatSh_);
    auto showRenderStyle=[this] {const bool splats=renderStyle_->currentIndex()==1;pointSize_->setVisible(!splats);splatSh_->setVisible(splats);viewport_->setSplatRendering(splats);};
    {
        QSignalBlocker a(renderStyle_),b(splatSh_);
        renderStyle_->setCurrentIndex(settings_.value("Display/Splats",true).toBool() ? 1 : 0);
        splatSh_->setCurrentIndex(std::clamp(settings_.value("Display/SplatSh",4).toInt(),0,4));
        viewport_->setSplatShDegree(splatSh_->currentData().toInt()); showRenderStyle();
        for (auto *combo:{renderStyle_,splatSh_}) combo->setAccessibleName(static_cast<PrefixedComboBox *>(combo)->closedText());
    }
    connect(renderStyle_,&QComboBox::currentIndexChanged,this,[this,showRenderStyle](int index) {settings_.setValue("Display/Splats",index==1);showRenderStyle();viewport_->setFocus();});
    connect(splatSh_,&QComboBox::currentIndexChanged,this,[this](int index) {settings_.setValue("Display/SplatSh",index);viewport_->setSplatShDegree(splatSh_->currentData().toInt());viewport_->setFocus();});
    ghostButton_=new QToolButton;ghostButton_->setObjectName("ghostComparison");ghostButton_->setCheckable(true);ghostButton_->setChecked(false);ghostButton_->setIcon(editorButtonIcon(":/icons/ghost.png",true,":/icons/ghost_off.png"));ghostButton_->setIconSize({24,24});ghostButton_->setFixedSize(30,30);ghostButton_->setAccessibleName(tr("Ghost comparison"));
    ghostButton_->setProperty("neutralToggle",true);
    ghostButton_->setToolTip(tr("Freeze currently visible points as a faint white ghost with a soft outline. Timeline and transform changes leave the copy fixed. Switch off to remove it."));displayLayout->addWidget(ghostButton_,0,Qt::AlignHCenter);
    ghostOpacitySlider_=new QSlider(Qt::Horizontal);ghostOpacitySlider_->setObjectName("ghostOpacity");ghostOpacitySlider_->setRange(0,100);ghostOpacitySlider_->setValue(15);ghostOpacitySlider_->setEnabled(false);
    ghostOpacitySlider_->setAccessibleName(tr("Ghost opacity"));ghostOpacitySlider_->setToolTip(tr("Adjust the frozen ghost's opacity."));ghostOpacitySlider_->setMinimumHeight(16);
    ghostOpacitySlider_->setStyleSheet("QSlider::groove:horizontal {height: 4px; background: #3b3b3b; border: 1px solid #626262; border-radius: 2px;}"
        "QSlider::sub-page:horizontal {background: #aaaaaa; border-radius: 2px;} QSlider::handle:horizontal {width: 9px; margin: -4px 0; background: #eeeeee; border: 1px solid #999999; border-radius: 3px;}"
        "QSlider::sub-page:horizontal:disabled {background: #555555;} QSlider::handle:horizontal:disabled {background: #606060; border-color: #777777;}");displayLayout->addWidget(ghostOpacitySlider_);
    connect(ghostOpacitySlider_,&QSlider::valueChanged,this,[this](int value) {viewport_->setGhostOpacity(value/100.0f);});
    connect(ghostButton_,&QToolButton::toggled,this,[this](bool checked) {const bool active=viewport_->setGhost(checked);QSignalBlocker blocker(ghostButton_);ghostButton_->setChecked(active);ghostOpacitySlider_->setEnabled(active && loaded_ && !loading_);if (checked && !active) statusBar()->showMessage(tr("No visible points to freeze."),5000);viewport_->setFocus();});
    connect(viewport_,&Viewport::ghostChanged,this,[this](bool active) {QSignalBlocker blocker(ghostButton_);ghostButton_->setChecked(active);ghostOpacitySlider_->setEnabled(active && loaded_ && !loading_);});
    viewport_->setDisplayControls(displayControls_);
    auto *note = new QLabel(tr("Projects save the capture reference, transform and view.")); note->setWordWrap(true); side->addWidget(note);
    auto *toolsScroll = new QScrollArea; toolsScroll->setWidgetResizable(true); toolsScroll->setFrameShape(QFrame::NoFrame);
    toolsScroll->setObjectName("toolsScrollArea");
    toolsScroll->setWidget(tools_);
    dock->setWidget(toolsScroll); dock->setMinimumWidth(450); addDockWidget(Qt::RightDockWidgetArea, dock);
    auto *viewMenu = menuBar()->addMenu(tr("View")); viewMenu->addAction(dock->toggleViewAction());
    auto *density=viewMenu->addAction(tr("Compact controls on smaller screens"));density->setObjectName("compactInterfaceDensity");density->setCheckable(true);density->setChecked(settings_.value("Interface/CompactDensity",true).toBool());
    density->setToolTip(tr("Reduce control sizes and spacing on smaller screens while preserving readable text and native Windows DPI. Changes apply at the next launch."));
    connect(density,&QAction::toggled,this,[this](bool compact) {settings_.setValue("Interface/CompactDensity",compact);statusBar()->showMessage(tr("Interface density preference saved. Restart the editor to apply it."),7000);});
    gridAction_ = viewMenu->addAction(tr("Grid")); gridAction_->setObjectName("showGrid"); gridAction_->setCheckable(true);
    gridAction_->setShortcut(QKeySequence("Shift+G")); gridAction_->setToolTip(tr("Toggle the floor grid (Shift+G)."));
    connect(gridAction_, &QAction::toggled, this, [this](bool value) { if (!syncing_) { project_.grid = value; settings_.setValue("Display/Grid",value); viewport_->setGrid(value); dirty(); } });
    axesAction_ = viewMenu->addAction(tr("Axes")); axesAction_->setObjectName("showAxes"); axesAction_->setCheckable(true);
    axesAction_->setToolTip(tr("Toggle the coloured X (red), Y (green) and Z (blue) axes."));
    connect(axesAction_, &QAction::toggled, this, [this](bool value) { if (!syncing_) { project_.axes = value; settings_.setValue("Display/Axes",value); viewport_->setAxes(value); dirty(); } });
    markerAction_ = viewMenu->addAction(tr("Origin and front marker")); markerAction_->setObjectName("showFrontMarker"); markerAction_->setCheckable(true);
    markerAction_->setToolTip(tr("Toggle the floor markers: a faint square round the origin, and a grey chevron just past a metre along +Z pointing the way the capture faces."));
    connect(markerAction_, &QAction::toggled, this, [this](bool value) { if (!syncing_) { project_.frontMarker = value; settings_.setValue("Display/FrontMarker",value); viewport_->setFrontMarker(value); dirty(); } });
    auto *frameAction = viewMenu->addAction(tr("Focus visible"),this,&MainWindow::fitCurrentTarget);
    frameAction->setShortcuts({QKeySequence(Qt::KeypadModifier|Qt::Key_Delete),QKeySequence(Qt::KeypadModifier|Qt::Key_Period),QKeySequence(Qt::KeypadModifier|Qt::Key_Comma),QKeySequence("F")});
    frameAction->setToolTip(tr("Focus visible capture and ghost points (Numpad decimal / Numpad Del / F)."));
    auto *standardViews = viewMenu->addMenu(tr("Standard views"));
    const QString viewNames[] = {tr("Perspective"),tr("Front (Numpad 1)"),tr("Back (Ctrl+Numpad 1)"),tr("Left (Ctrl+Numpad 3)"),tr("Right (Numpad 3)"),tr("Top (Numpad 7)"),tr("Bottom (Ctrl+Numpad 7)")};
    for (int i=0; i<7; ++i) standardViews->addAction(viewNames[i],this,[this,i] { viewport_->setViewPreset(ViewPreset(i)); viewport_->setFocus(); });
    auto *helpMenu = menuBar()->addMenu(tr("Help"));
    helpMenu->addAction(tr("About VGS Editor"), this, [this] {
        QMessageBox dialog(this);
        dialog.setWindowTitle(tr("About VGS Editor"));
        dialog.setIconPixmap(QPixmap(":/icons/logo_vgs.png").scaled(64,64,Qt::KeepAspectRatio,Qt::SmoothTransformation));
        dialog.setTextFormat(Qt::RichText);
        dialog.setText(tr("<h2>VGS Editor</h2><p>Version %1</p><p>4D Gaussian capture editor</p>"
                          "<p>Víctor M. Feliz</p>"
                          "<p>The4DScanner · ScanMeNow</p>").arg(QStringLiteral(VERSION_NAME)));
        dialog.exec();
    });
    helpMenu->addAction(tr("About Qt"), qApp, &QApplication::aboutQt);
    connect(slider_, &RangeSlider::playheadChanged, this, [this](int f) { if (!syncing_) { play(false); setTime(f/info_.fps, true); } });
    connect(slider_, &RangeSlider::rangeChanged, this, [this](int first,int last,int preview) {
        if (syncing_ || !loaded_) return; play(false); project_.in=first/info_.fps; project_.out=last/info_.fps;
        setTime(preview/info_.fps,true); syncUi(); dirty();
    });
    connect(timelineSecondsButton_,&QToolButton::toggled,this,[this](bool seconds) {if (syncing_) return;settings_.setValue("Playback/SecondsDisplay",seconds);syncUi();});
    connect(frameSpin_, &QDoubleSpinBox::valueChanged, this, [this](double value) { if (!syncing_) { play(false); setTime(timelineFrame(value,true)/info_.fps, true);syncUi(); } });
    connect(inFrame_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (syncing_) return; play(false); project_.in = timelineFrame(value)/info_.fps; project_.out = std::max(project_.out, project_.in);
        setTime(std::max(project_.time, project_.in), true); syncUi(); dirty();
    });
    connect(outFrame_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (syncing_) return; play(false); project_.out = timelineFrame(value)/info_.fps; project_.in = std::min(project_.in, project_.out);
        setTime(std::min(project_.time, project_.out), true); syncUi(); dirty();
    });
    connect(loop_, &QCheckBox::toggled, this, [this](bool value) { if (!syncing_) { project_.loop = value; settings_.setValue("Playback/Loop",value); dirty(); } });
    connect(rangeLock_, &QToolButton::toggled, this, [this](bool locked) {
        if (syncing_) return; project_.rangeLocked = locked;
        if (locked && loaded_) setTime(project_.time, false); // into the range
        syncUi(); dirty();
    });
    connect(pointSize_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!syncing_) { project_.pointSize = value; settings_.setValue("Display/PointSize",value); viewport_->setPointSize(float(value)); dirty(); }
    });
    connect(speed_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (syncing_) return; const bool playing = playback_.isActive(); play(false); project_.speed = value;
        settings_.setValue("Playback/Speed",value); dirty(); if (playing) play(true);
    });
    auto *space = new QShortcut(QKeySequence(Qt::Key_Space), this); connect(space, &QShortcut::activated, this, [this] { play(!playback_.isActive()); });
    // The arrows step through the range, stopping at its ends; with Shift, ten frames.
    for (const auto &[key,frames]:{std::pair{QKeySequence(Qt::Key_Left),-1},std::pair{QKeySequence(Qt::Key_Right),1},
                                    std::pair{QKeySequence(Qt::SHIFT|Qt::Key_Left),-10},std::pair{QKeySequence(Qt::SHIFT|Qt::Key_Right),10}}) {
        auto *step = new QShortcut(key, this); connect(step, &QShortcut::activated, this, [this,frames] { stepFrames(frames); });
    }
    for (int g=0; g<3; ++g) {
        auto *shortcut = new QShortcut(QKeySequence(shortcuts[g]),this);
        shortcut->setAutoRepeat(false);
        connect(shortcut,&QShortcut::activated,this,[this,g] { activateTransformShortcut(TransformMode(g+1)); });
    }
    auto *escape = new QShortcut(QKeySequence(Qt::Key_Escape),this);
    // Esc leaves every mode: the transform's, and what Tab entered - crop or Eraser editing.
    auto leaveModes=[this] {
        viewport_->setTransformMode(TransformMode::None);
        if (viewport_->cropEditing()) editCrop(false);
        if (eraseEditing_) setEraseEditing(false);
        if (morphPlacing_!=MorphSide::None) setMorphPlacing(MorphSide::None);
    };
    connect(escape,&QShortcut::activated,this,leaveModes);
    connect(viewport_,&Viewport::escapePressed,this,leaveModes);
    auto shortcut = [&](const QString &key,auto action) { auto *s = new QShortcut(QKeySequence(key),this); s->setAutoRepeat(false); connect(s,&QShortcut::activated,this,action); };
    shortcut("Home",[this] { play(false); setTime(project_.in,true); });
    shortcut("End",[this] { play(false); setTime(rangeEnd(),true); });
    // With a Loop morph selected, Ctrl+Home/End/Space are its transport's; otherwise the timeline's.
    shortcut("Ctrl+Home",[this] { play(false); setTime(morphSelected() ? project_.morphStart(info_.fps) : project_.in,true); });
    shortcut("Ctrl+End",[this] { play(false); setTime(morphSelected() ? project_.playbackEnd(info_.fps) : rangeEnd(),true); });
    shortcut("Ctrl+Space",[this] { if (morphSelected()) toggleMorphPlay(MorphPlay::Morph); else play(!playback_.isActive()); });
    // Not Alt+Space: Windows opens the window's menu with it.
    shortcut("Shift+Space",[this] { if (morphSelected()) toggleMorphPlay(MorphPlay::Seam); });
    shortcut("Alt+Home",[this] { resetTransform(); });
    // Tab toggles editing what is selected: an Eraser's picks, or a crop's volume.
    shortcut("Tab",[this] {
        if (const auto *m=std::as_const(project_).modifier();m && m->type==ModifierType::Erase) setEraseEditing(!eraseEditing_);
        else if (m && m->type==ModifierType::LoopMorph) setMorphPlacing(morphPlacing_==MorphSide::None ? MorphSide::Start : MorphSide::None);
        else editCrop(!viewport_->cropEditing());
        viewport_->setFocus();
    });
    // 1 and 2 on the main keyboard switch 3D points / Gaussian; the numpad keeps its views.
    shortcut("1",[this] { renderStyle_->setCurrentIndex(0); });
    shortcut("2",[this] { renderStyle_->setCurrentIndex(1); });
    qApp->installEventFilter(new NumpadDigitsAreNotShortcuts(this));
    shortcut("C",[this] { editCrop(!viewport_->cropEditing()); });
    shortcut("Ctrl+F",[this] { fitCrop(); });
    shortcut("Ctrl+Shift+C",[this] { clearCrop(); });
    shortcut("Ctrl+Alt+1",[this] { applyCropPreset(1.5f); });
    shortcut("Ctrl+Alt+2",[this] { applyCropPreset(1.0f); });
    shortcut("Ctrl+Shift+P",[this] { savePreset(); });
    shortcut("Ctrl+Alt+P",[this] { openPresetFolder(); });
    shortcut("Ctrl+M",[this] { editCaptureSettings(); });
    shortcut("L",[this] { if (loaded_ && !loading_) loop_->toggle(); });
    statusBar()->showMessage(tr("Import a capture (Ctrl+I) or open a project (Ctrl+O) to begin."));
}

void MainWindow::syncModifiers() {
    // A Loop morph's frames are drawn with what is below it; the frames it morphs, above it,
    // are decided in the worker.
    syncViewportPose();modifierPanel_->setProject(project_);syncAudio();
    const CompiledModifiers compiled(project_);const bool purge=!compiled.isolations.isEmpty() || !compiled.prunes.isEmpty() || !compiled.erased.empty() || compiled.despillPreview || project_.loopMorph();
    QJsonObject state;if (purge) state={{"modifiers",project_.modifierJson()},{"transform",project_.json({})["transform"]},{"processing",project_.captureSettings.json()},{"cropEditing",viewport_->cropEditing()},{"selected",eraseEditing_ ? project_.selectedModifier : QString()},{"eraseEditing",eraseEditing_}};
    if (state!=processingState_ || project_.previewMorphKey.isEmpty()) {
        const auto oldVisibility=project_.previewVisibilityKeys;const auto oldMorph=project_.previewMorphKey,oldColour=project_.previewColourKey;
        processingState_=state;project_.updatePreviewCacheKeys();++previewRevision_;
        modifierPanel_->invalidateCacheState(oldVisibility[showingMorph() ? 2 : 0]!=project_.previewVisibilityKeys[showingMorph() ? 2 : 0],
            oldVisibility[1]!=project_.previewVisibilityKeys[1],oldMorph!=project_.previewMorphKey,oldColour!=project_.previewColourKey);
        requestFrame();
    }
}
// The Walk speed in the unit its modifier shows: range, suffix and value, without
// writing anything back.
void MainWindow::showWalkSpeed(const Modifier &m) {
    const bool kmh=m.walkKmh,was=syncing_;syncing_=true;
    QSignalBlocker blocker(walkUnits_);walkUnits_->setChecked(kmh);
    walkSpeed_->setRange(0,kmh ? 360 : 100);walkSpeed_->setSuffix(kmh ? " km/h" : " m/s");walkSpeed_->setValue(kmh ? m.walkSpeed*3.6 : m.walkSpeed);
    syncing_=was;
}
void MainWindow::revealModifierProperties() {
    QTimer::singleShot(0,this,[this] {
        const auto *m=std::as_const(project_).modifier();auto *scroll=findChild<QScrollArea *>("toolsScrollArea");if (!m || !scroll) return;
        QWidget *panel=m->type==ModifierType::AnimateTransform ? static_cast<QWidget *>(animationProperties_) : m->type==ModifierType::PurgeIsolated ? isolationProperties_ : m->type==ModifierType::Walk ? walkProperties_ : m->type==ModifierType::BakeAntialiasing ? bakeProperties_ : m->type==ModifierType::PruneLowContribution ? pruneProperties_ : m->type==ModifierType::Audio ? audioProperties_ : m->type==ModifierType::Colour ? colourProperties_ : m->type==ModifierType::Erase ? eraseProperties_ : m->type==ModifierType::LoopMorph ? morphProperties_ : m->type==ModifierType::Crop ? cropProperties_ : greenProperties_;
        scroll->ensureWidgetVisible(panel,0,12);
    });
}
void MainWindow::alignTimeline() {
    const auto [left,width]=modifierPanel_->trackSpan();
    const int start=left-slider_->mapToGlobal(QPoint(0,0)).x();
    slider_->setTrackInsets(start,slider_->width()-start-width);
    // The timeline reads as the first row of the list below: the capture's own track.
    slider_->setLabel(tr("Capture"),modifierPanel_->nameLeft()-slider_->mapToGlobal(QPoint(0,0)).x());
}
int MainWindow::currentFrame() const {return int(std::round(project_.time*info_.fps));}
void MainWindow::keyCrop() {
    auto *m=project_.modifier();
    if (!m || m->type!=ModifierType::Crop || !m->cropAnimation.animated) return;
    m->cropAnimation.setKey(currentFrame(),m->crop);showCropKeys(*m);
}
void MainWindow::setCropAnimated(bool animated) {
    auto *m=project_.modifier();if (!m || m->type!=ModifierType::Crop || m->cropAnimation.animated==animated) return;
    auto &a=m->cropAnimation;
    if (animated) {
        // The static pose is set aside. Switching adds no key: until the first edit or Set key
        // the crop stays where it is, and that edit is the first key.
        a.still=m->crop;a.animated=true;
        m->crop=a.evaluate(m->crop,currentFrame());
    } else {m->crop=m->staticCrop();a.animated=false;}
    viewport_->setCrop(m->crop);syncUi();dirty();
}
void MainWindow::showCropKeys(const Modifier &m) {
    auto text=[](QVector3D v) {return QString("%1, %2, %3").arg(v.x(),0,'g',5).arg(v.y(),0,'g',5).arg(v.z(),0,'g',5);};
    const auto &keys=m.cropAnimation.keys;const bool box=m.crop.shape==CropShape::Box;const int frame=currentFrame();
    QSignalBlocker blocker(cropKeyTable_);cropKeyTable_->setRowCount(int(keys.size()));
    for (int row=0;row<keys.size();++row) {
        const auto &key=keys[row];
        const QString size=box ? tr("W %1 · D %2 · H %3").arg(key.width,0,'g',4).arg(key.depth,0,'g',4).arg(key.height,0,'g',4)
                               : tr("Rx %1 · Rz %2 · H %3").arg(key.radius,0,'g',4).arg(key.radiusZ,0,'g',4).arg(key.height,0,'g',4);
        const QString values[]={QString::number(key.frame),text(key.transform.position),text(key.transform.rotation),size};
        for (int col=0;col<4;++col) {
            auto *item=cropKeyTable_->item(row,col);if (!item) {item=new QTableWidgetItem;cropKeyTable_->setItem(row,col,item);}
            if (item->text()!=values[col]) item->setText(values[col]);
            item->setFlags(col==0 ? (item->flags()|Qt::ItemIsEditable) : (item->flags()&~Qt::ItemIsEditable));
        }
        if (key.frame==frame) cropKeyTable_->setCurrentCell(row,0);
    }
    cropRemoveKey_->setEnabled(!keys.isEmpty());
    cropRemoveKey_->setToolTip(keys.isEmpty() ? tr("No keys yet.\nEdit the crop or press Set key to add the first one at the current frame.") : tr("Remove the selected key, or the key at the current frame."));
    cropKeyTable_->setFixedHeight(std::clamp(cropKeyTable_->horizontalHeader()->height()+4+28*std::max(1,int(keys.size())),100,220));
}
namespace {
// A number half typed into a field stays as typed, cursor and all, while the rest of the window
// is brought up to date around it - during playback that is every frame. Setting the field's
// value would format it ("0.3" becoming "0.300") and leave nothing to type into.
class KeepTyping {
public:
    KeepTyping() {
        QWidget *focus=QApplication::focusWidget();auto *spin=qobject_cast<QAbstractSpinBox *>(focus);
        if (!spin && focus) spin=qobject_cast<QAbstractSpinBox *>(focus->parentWidget());
        if (auto *edit=spin ? spin->findChild<QLineEdit *>() : nullptr;edit && edit->isModified()) {edit_=edit;text_=edit->text();cursor_=edit->cursorPosition();}
    }
    ~KeepTyping() {
        if (!edit_ || edit_->text()==text_) return;
        const QSignalBlocker block(edit_.data());edit_->setText(text_);edit_->setCursorPosition(cursor_);edit_->setModified(true);
    }
private:
    QPointer<QLineEdit> edit_;QString text_;int cursor_=0;
};
}
void MainWindow::syncUi() {
    const KeepTyping typing;
    syncing_ = true;
    // Animated crops show their pose at this frame. Edits are keyed before they get here.
    project_.showCropsAtFrame(currentFrame());
    if (project_.modifier() && project_.modifier()->type==ModifierType::Crop && project_.modifier()->cropAnimation.active()) viewport_->setCrop(project_.crop());
    syncModifiers();
    const auto *selected=std::as_const(project_).modifier();const bool selectedCrop=selected && selected->type==ModifierType::Crop;
    parametersHeading_->setVisible(selected!=nullptr);
    cropProperties_->setVisible(selectedCrop);greenProperties_->setVisible(selected && selected->type==ModifierType::RemoveGreen);
    const bool animation=selected && selected->type==ModifierType::AnimateTransform,isolation=selected && selected->type==ModifierType::PurgeIsolated;
    animationProperties_->setVisible(animation);isolationProperties_->setVisible(isolation);
    const bool walk=selected && selected->type==ModifierType::Walk;walkProperties_->setVisible(walk);
    const bool bake=selected && selected->type==ModifierType::BakeAntialiasing;bakeProperties_->setVisible(bake);
    const bool prune=selected && selected->type==ModifierType::PruneLowContribution;pruneProperties_->setVisible(prune);
    const bool erase=selected && selected->type==ModifierType::Erase;eraseProperties_->setVisible(erase);
    const bool morph=selected && selected->type==ModifierType::LoopMorph;morphProperties_->setVisible(morph);
    if (morph) showMorph(*selected);
    // Placing stops once the frame it places on is no longer shown, or the morph is not selected.
    if (morphPlacing_!=MorphSide::None && (!morph || !selected->enabled || currentFrame()!=int(std::lround((morphPlacing_==MorphSide::End ? project_.out : project_.in)*info_.fps))))
        setMorphPlacing(MorphSide::None);
    if (erase) {
        eraseProperties_->setTitle(tr("Eraser: %1").arg(selected->name));
        size_t total=0,here=0;for (const auto &[chunk,records]:selected->erased) {total+=records.size();if (chunk==screenChunk_) here=records.size();}
        eraseStatus_->setText(tr("This chunk: %1 splats picked.\nAll chunks: %2 splats in %3 chunks.").arg(qulonglong(here)).arg(qulonglong(total)).arg(qulonglong(selected->erased.size())));
        eraseClearChunk_->setEnabled(here>0);eraseClearAll_->setEnabled(total>0);
    }
    syncEraseTool();
    const bool colour=selected && selected->type==ModifierType::Colour;colourProperties_->setVisible(colour);
    if (colour) {
        colourProperties_->setTitle(tr("Color: %1").arg(selected->name));colourOpacity_->setValue(selected->colourOpacity);colourExposure_->setValue(selected->colourExposure);colourTemperature_->setValue(selected->colourTemperature);
        colourTint_->setValue(selected->colourTint);colourSaturation_->setValue(selected->colourSaturation*100);colourDespill_->setCurrentIndex(colourDespill_->findData(selected->colourDespill));
        colourDespillStrength_->setValue(selected->colourDespillStrength);colourGreenGain_->setValue(selected->colourGreenGain);colourViewChroma_->setValue(selected->colourViewChroma);
        colourRecoverSkin_->setChecked(selected->colourRecoverSkin);colourRemoveFringe_->setChecked(selected->colourRemoveFringe);
        // None turns the despill settings off, their labels with them.
        auto *colourForm=static_cast<QFormLayout *>(colourProperties_->layout());const bool despills=selected->colourDespill!=Modifier::DespillNone;
        for (QWidget *field:std::initializer_list<QWidget *>{colourDespillStrength_,colourGreenGain_,colourViewChroma_,colourRecoverSkin_,colourRemoveFringe_}) {
            field->setEnabled(despills);if (auto *label=colourForm->labelForField(field)) label->setEnabled(despills);}
        colourNote_->setText(selected->colourDespill==Modifier::DespillOnExport ? tr("Opacity, exposure, white balance and saturation show in the viewport; despill only in exports.")
                                                                                 : tr("Everything here shows in the viewport as it will be exported."));
    }
    const bool audio=selected && selected->type==ModifierType::Audio;audioProperties_->setVisible(audio);
    if (audio) {
        audioProperties_->setTitle(tr("Audio: %1").arg(selected->name));audioOffset_->setValue(selected->audioOffset);audioVolume_->setValue(selected->audioVolume*100);audioLoop_->setChecked(selected->audioLoop);
        audioSourceType_->setCurrentIndex(selected->audioFile.isEmpty() ? 0 : 1);
        audioSource_->setSource(selected->audioFile,
            !info_.audio.isEmpty() ? tr("The capture's own track (%1)").arg(info_.audioSuffix.toUpper()) : tr("None: the capture carries no track. Choose a file."));
    }
    if (prune) {pruneProperties_->setTitle(tr("Prune low contribution: %1").arg(selected->name));prunePercent_->setValue(selected->prune.percent);pruneProtect_->setValue(selected->prune.protectAbove);showPruneStatus();}
    if (bake) {bakeProperties_->setTitle(tr("Bake anti-aliasing: %1").arg(selected->name));bakeDistance_->setValue(selected->bakeDistance);bakeScreenHeight_->setValue(selected->bakeScreenHeight);
        bakeSizeLabel_->setText(tr("%1 mm").arg(selected->bakeSize()*1000,0,'f',2));}
    if (walk) {walkProperties_->setTitle(tr("Walk: %1").arg(selected->name));showWalkSpeed(*selected);}
    if (animation) {animationProperties_->setTitle(tr("Animate transform: %1").arg(selected->name));animationProperties_->setAnimation(selected->animation,int(std::round(project_.time*info_.fps)),std::max(0,info_.frames-1));}
    if (isolation) {isolationProperties_->setTitle(tr("Purge Isolated: %1").arg(selected->name));isolationNeighbour_->setValue(selected->isolation.neighbour);isolationPercent_->setValue(selected->isolation.medianPercent);}
    syncViewportPose();
    displayControls_->setEnabled(true);
    ghostButton_->setEnabled(loaded_ && !loading_);
    ghostOpacitySlider_->setEnabled(viewport_->ghostEnabled() && loaded_ && !loading_);
    if (selected) {cropProperties_->setTitle(tr("Crop: %1").arg(selected->name));greenProperties_->setTitle(tr("Remove green: %1").arg(selected->name));greenSaturation_->setValue(selected->green.minimumSaturation*100);greenHue_->setValue(selected->green.hueTolerance);greenLinearRgb_->setChecked(selected->green.linearRgb);}
    // Nothing is edited while a capture opens: what it would edit is about to be replaced.
    tools_->setEnabled(!loading_); timeline_->setEnabled(loaded_ && !loading_);if (modifierToolbar_) modifierToolbar_->setEnabled(loaded_ && !loading_);
    for (auto *group : tools_->findChildren<QGroupBox *>(QString(),Qt::FindDirectChildrenOnly))
        group->setEnabled(group==presetBox_ || (loaded_ && !loading_ && !(animation && !selected->enabled && group->property("transformGroup").toBool())));
    resetTransformButton_->setEnabled(loaded_ && !loading_ && !(animation && !selected->enabled));
    // A crop's size is its radius, width, depth and height: scaling it is not a separate value.
    for (int a=0; a<3; ++a) transform_[2][a]->setEnabled(!viewport_->cropEditing());
    captureSettingsButton_->setEnabled(loaded_ && !loading_);
    savePresetButton_->setEnabled(loaded_ && !loading_); presetCombo_->setEnabled(loaded_ && !loading_ && presetCombo_->count()>1);
    presetFolderButton_->setEnabled(loaded_ && !loading_);
    saveAction_->setEnabled(loaded_ && !loading_); saveAsAction_->setEnabled(loaded_ && !loading_); imageAction_->setEnabled(loaded_ && !loading_); inspectionAction_->setEnabled(loaded_ && !loading_); exportAction_->setEnabled(loaded_ && !loading_); plyAction_->setEnabled(loaded_ && !loading_); taskAction_->setEnabled(loaded_ && !loading_); estimateAction_->setEnabled(loaded_ && !loading_);
    assetLabel_->setText(loaded_ ? info_.title : tr("No capture"));
    if (!project_.plySequence.empty() && project_.plySequence.chunks.isEmpty())
        for (auto *action:{saveAction_,saveAsAction_,exportAction_,plyAction_,taskAction_,estimateAction_}) action->setEnabled(false);
    assetLabel_->setToolTip(project_.asset);
    metadata_->setText(loaded_ ? tr("%1 · %2 fps\n%3 s · %4 frames").arg(info_.format).arg(info_.fps,0,'f',2).arg(info_.duration,0,'f',3).arg(info_.frames)
                                     +(info_.normals.isEmpty() ? QString() : tr("\nNormals: %1").arg(info_.normals)) : QString());
    const auto target = viewport_->displayedTransform();
    const QVector3D vectors[] = {target.position,target.rotation,target.scale};
    for (int g=0; g<3; ++g) for (int a=0; a<3; ++a) transform_[g][a]->setValue(vectors[g][a]);
    const int maximum = std::max(0, info_.frames-1), tail = loaded_ ? project_.morphTail(info_.fps) : 0;
    slider_->setTailFrames(tail); slider_->setOverlapFrames(loaded_ && project_.morphOverlaps() ? project_.morphFrames(info_.fps) : 0); slider_->setFrameRange(0,maximum+tail); slider_->setFrameRate(info_.fps); slider_->setLabelsInSeconds(timelineSecondsButton_->isChecked()); slider_->setRangeValues(int(std::round(project_.in*info_.fps)),int(std::round(project_.out*info_.fps)));
    const bool seconds=timelineSecondsButton_->isChecked();const double divisor=seconds ? info_.fps : 1.0;
    const int decimals=seconds ? std::max(3,int(std::ceil(std::log10(std::max(1.0,info_.fps))))+1) : 0;
    for (auto *field:{frameSpin_,inFrame_,outFrame_}) {field->setDecimals(decimals);field->setRange(0,(field==frameSpin_ ? maximum+tail : maximum)/divisor);field->setSingleStep(1.0/divisor);field->setSuffix(seconds ? tr(" s") : QString());}
    frameSpin_->setPrefix(seconds ? tr("Time ") : tr("Frame "));
    frameSpin_->setSuffix(seconds ? tr(" of %1 s").arg(info_.duration,0,'f',decimals) : tr(" of %1").arg(info_.frames));
    inFrame_->setPrefix(tr("Start "));outFrame_->setPrefix(tr("End "));
    rangeLock_->setChecked(project_.rangeLocked);slider_->setRangeLocked(project_.rangeLocked);
    inFrame_->setEnabled(!project_.rangeLocked);outFrame_->setEnabled(!project_.rangeLocked);
    inFrame_->setValue(std::round(project_.in*info_.fps)/divisor);outFrame_->setValue(std::round(project_.out*info_.fps)/divisor);
    const int frame = int(std::round(project_.time*info_.fps)); slider_->setPlayheadValue(frame); frameSpin_->setValue(frame/divisor);
    bool timelineWidthChanged=false;
    for (auto *field:{frameSpin_,inFrame_,outFrame_}) {
        field->ensurePolished();const int width=field->sizeHint().width();
        if (field->minimumWidth()!=width) {field->setMinimumWidth(width);timelineWidthChanged=true;}
    }
    if (timelineWidthChanged) {frameSpin_->parentWidget()->layout()->activate();timeline_->layout()->invalidate();timeline_->layout()->activate();}
    frameSpin_->setToolTip(seconds ? tr("Current time of the full capture duration. Entered seconds snap to the nearest valid frame; within Start/End when the range is locked.") : tr("Current zero-based frame index of %1 total frames. Seeking stays within Start/End when the range is locked.").arg(info_.frames));
    inFrame_->setToolTip(tr("First included frame of the playback/export range. Seconds snap to the nearest valid frame."));outFrame_->setToolTip(tr("Last included frame of the playback/export range. Seconds snap to the nearest valid frame."));
    timelineSecondsButton_->setToolTip(seconds ? tr("Display time in seconds. Click to display frame indices. Entries snap to the nearest valid frame.") : tr("Display frame indices. Click to display time in seconds. Entries snap to the nearest valid frame."));
    modifierPanel_->setTimeline(frame,maximum+tail);
    syncMorphMarkers();
    viewport_->setPlaybackTime(project_.time,info_.duration);
    viewport_->setFloorScroll(project_.walkSpeed()>0,project_.walkDistance(project_.time));
    speed_->setValue(project_.speed); loop_->setChecked(project_.loop); gridAction_->setChecked(project_.grid); axesAction_->setChecked(project_.axes); markerAction_->setChecked(project_.frontMarker);
    syncTransformButtons();
    // The group title names what the fields edit: the capture, or the selected crop/animation modifier.
    transformBox_->setTitle(tr("Transform · %1").arg(viewport_->cropEditing() || animation ? (selected ? selected->name : tr("Crop")) : tr("Capture")));
    for (int g=0; g<3; ++g) {
        const bool local = (g==2 && viewport_->cropEditing()) || project_.spaces[g]==CoordinateSpace::Local;
        spaceButtons_[g]->setText(local ? tr("Local") : tr("Global"));
        // This single button displays the chosen reference space; both choices are active selections.
        spaceButtons_[g]->setIcon(editorButtonIcon(local ? ":/icons/local.png" : ":/icons/global.png",false));
        spaceButtons_[g]->setAccessibleName(local ? tr("Local reference space") : tr("Global reference space"));
        const QString modeKeys[]={"G","R","S"};
        spaceButtons_[g]->setToolTip(tr("Toggle Global/Local reference space (repeat %1 in this mode). Current: %2.").arg(modeKeys[g],local ? tr("Local") : tr("Global")));
    }
    cropEditButton_->setChecked(viewport_->cropEditing());
    cropRadius_->setValue(project_.crop().radius); cropRadiusZ_->setValue(project_.crop().radiusZ); cropHeight_->setValue(project_.crop().height);
    cropShapeCombo_->setCurrentIndex(cropShapeCombo_->findData(int(project_.crop().shape)));
    cropModeCombo_->setCurrentIndex(cropModeCombo_->findData(project_.crop().remove ? 1 : 0));
    {
        const auto *m=std::as_const(project_).modifier();const bool animatedCrop=m && m->type==ModifierType::Crop && m->cropAnimation.animated;
        cropAnimationCombo_->setCurrentIndex(animatedCrop ? 1 : 0);cropForm_->setRowVisible(cropKeys_,animatedCrop);
        if (animatedCrop) showCropKeys(*m);
    }
    cropPreviewCombo_->setCurrentIndex(cropPreviewCombo_->findData(project_.crop().showRemovedInRed ? 1 : 0));
    cropWidth_->setValue(project_.crop().width); cropDepth_->setValue(project_.crop().depth);
    cropForm_->setRowVisible(cropRadius_,project_.crop().shape==CropShape::Cylinder); cropForm_->setRowVisible(cropRadiusZ_,project_.crop().shape==CropShape::Cylinder);
    cropForm_->setRowVisible(cropWidth_,project_.crop().shape==CropShape::Box); cropForm_->setRowVisible(cropDepth_,project_.crop().shape==CropShape::Box);
    cropWidth_->setEnabled(selectedCrop); cropDepth_->setEnabled(selectedCrop);
    cropRadius_->setEnabled(selectedCrop); cropRadiusZ_->setEnabled(selectedCrop); cropHeight_->setEnabled(selectedCrop); cropClearButton_->setEnabled(project_.crop().enabled);
    cropStatus_->setText(!project_.crop().enabled ? tr("Modifier disabled. Its settings are kept, and Edit adjusts this volume.") : viewport_->cropEditing()
        ? (project_.crop().showRemovedInRed ? tr("Editing the selected crop, color coded: kept points lightened, deleted points red.") : tr("Editing the selected crop: what the crops would delete is hidden."))
        : tr("Keep crops preserve what is inside any of them. Remove crops delete what is inside them and win where they overlap, over the full timeline."));
    pointSize_->setValue(project_.pointSize); viewport_->setPointSize(float(project_.pointSize)); viewport_->setGrid(project_.grid); viewport_->setAxes(project_.axes); viewport_->setFrontMarker(project_.frontMarker);
    updateUndoActions();
    syncing_ = false;
}
void MainWindow::title() {
    setWindowTitle(tr("%1[*] — VGS Editor %2").arg(projectPath_.isEmpty() ? tr("Untitled project") : QFileInfo(projectPath_).fileName(),QStringLiteral(VERSION_NAME)));
}
QString MainWindow::autosaveFile() const {return autosaveDirectory_+QStringLiteral("/recovery-%1.vgsproj").arg(QCoreApplication::applicationPid());}
void MainWindow::autosaveNow() {
    if (!loaded_ || loading_ || !isWindowModified() || autosaveDirectory_.isEmpty()) return;
    if (!project_.plySequence.empty() && project_.plySequence.chunks.isEmpty()) return;
    QDir().mkpath(autosaveDirectory_);project_.camera=viewport_->camera();QString error;
    if (!project_.write(autosaveFile(),&error)) {statusBar()->showMessage(tr("Autosave failed: %1").arg(error),5000);return;}
    QFile about(autosaveFile()+".json");
    if (about.open(QIODevice::WriteOnly)) about.write(QJsonDocument(QJsonObject{{"project",projectPath_},{"asset",project_.asset},{"saved",QDateTime::currentDateTime().toString(Qt::ISODate)}}).toJson());
}
void MainWindow::discardAutosave() {QFile::remove(autosaveFile());QFile::remove(autosaveFile()+".json");}
void MainWindow::offerRecovery() {
    QDir directory(autosaveDirectory_);
    auto copies=directory.entryInfoList({"recovery-*.vgsproj"},QDir::Files,QDir::Time);
    copies.erase(std::remove_if(copies.begin(),copies.end(),[&](const QFileInfo &f) {return f.absoluteFilePath()==QFileInfo(autosaveFile()).absoluteFilePath();}),copies.end());
    if (copies.isEmpty()) return;
    const QString copy=copies.front().absoluteFilePath();QFile aboutFile(copy+".json");QJsonObject about;
    if (aboutFile.open(QIODevice::ReadOnly)) about=QJsonDocument::fromJson(aboutFile.readAll()).object();aboutFile.close();
    const QString what=!about["project"].toString().isEmpty() ? QFileInfo(about["project"].toString()).fileName() : QFileInfo(about["asset"].toString()).fileName();
    const QString when=QDateTime::fromString(about["saved"].toString(),Qt::ISODate).toString(QLocale().dateTimeFormat(QLocale::ShortFormat));
    const auto answer=QMessageBox::question(this,tr("Recover unsaved changes"),tr("VGS Editor closed without saving %1. A copy was kept at %2.\n\nRecover it?").arg(what.isEmpty() ? tr("a project") : what,when),
                                            QMessageBox::Yes|QMessageBox::No,QMessageBox::Yes);
    if (answer==QMessageBox::Yes) recover(copy);
    else {QFile::remove(copy);QFile::remove(copy+".json");}
}
bool MainWindow::recover(const QString &autosave) {
    if (loading_ || !QFileInfo::exists(autosave)) return false;
    QFile aboutFile(autosave+".json");QJsonObject about;if (aboutFile.open(QIODevice::ReadOnly)) about=QJsonDocument::fromJson(aboutFile.readAll()).object();
    recoveredProject_=about["project"].toString();recoveryFile_=QFileInfo(autosave).absoluteFilePath();recovering_=true;
    openPath(recoveryFile_);
    if (!loading_) {recovering_=false;return false;}
    return true;
}
void MainWindow::dirty() { if (loaded_) { setWindowModified(true); recordUndo(); } }
// What an undo step restores, as the project file writes it: animated crops by their keys
// and static pose, so moving the playhead, which shows them at another frame, is not an edit.
QByteArray MainWindow::undoKey(const Project &project) {
    const QJsonObject full=project.json({});
    return QJsonDocument(QJsonObject{{"transform",full["transform"]},{"modifiers",full["modifiers"]},{"in",project.in},{"out",project.out},
        {"captureSettings",full["captureSettings"]}}).toJson(QJsonDocument::Compact);
}
// Called after every change to the project. A change to what is undone becomes a step, the
// project as it was before it; the rest (camera, playhead, selection) only refreshes that
// "before". The edits of one drag, or of typing in one field without pausing, are one step.
void MainWindow::recordUndo() {
    if (!loaded_ || loading_) return;
    const QByteArray key=undoKey(project_);
    if (key==undoKey_) { undoBase_=project_; return; }
    const bool pressed=UndoInput::held;
    QWidget *focus=QApplication::focusWidget();const bool typing=focus && (qobject_cast<QAbstractSpinBox *>(focus) || qobject_cast<QAbstractSpinBox *>(focus->parentWidget()));
    // Everything one action does before the event loop runs again is that action: adding a
    // crop also fits it to the capture.
    const bool merge=undoOpen_ && !undo_.isEmpty() && (undoBatch_ || (undoPress_==UndoInput::presses &&
        // The release that ends a drag still belongs to it.
        (pressed || (undoPressed_ && undoClock_.elapsed()<250) || (typing && focus==undoFocus_ && undoKeys_!=UndoInput::keys && undoClock_.elapsed()<1500))));
    if (!merge) {
        undo_.append({undoBase_,undoKey_});if (undo_.size()>200) undo_.removeFirst();
        undoOpen_=true;
    } else if (undo_.last().key==key) {
        // A drag cancelled back to where it began leaves nothing to undo.
        undo_.removeLast();undoOpen_=false;
    }
    redo_.clear();undoBase_=project_;undoKey_=key;
    undoPress_=UndoInput::presses;undoKeys_=UndoInput::keys;undoPressed_=pressed;undoFocus_=focus;undoClock_.restart();
    if (!undoBatch_) {undoBatch_=true;QMetaObject::invokeMethod(this,[this] {undoBatch_=false;},Qt::QueuedConnection);}
    updateUndoActions();
}
void MainWindow::resetUndo() {
    undo_.clear();redo_.clear();undoBase_=project_;undoKey_=undoKey(project_);undoOpen_=false;updateUndoActions();
}
void MainWindow::stepUndo(bool redo) {
    auto &from=redo ? redo_ : undo_;auto &to=redo ? undo_ : redo_;
    if (!loaded_ || loading_ || from.isEmpty()) return;
    play(false);
    to.append({project_,undoKey(project_)});
    const Project target=from.takeLast().project;const double previousFps=info_.fps;
    // Only what is undone comes back; the view, the playhead and the display stay as they are.
    if (project_.selectedModifier!=target.selectedModifier) viewport_->setTransformMode(TransformMode::None);
    project_.transform=target.transform;project_.modifiers=target.modifiers;project_.selectedModifier=target.selectedModifier;
    project_.in=target.in;project_.out=target.out;project_.captureSettings=target.captureSettings;
    project_.plySequence=target.plySequence;
    syncPlyTiming();
    if (!project_.plySequence.empty()) project_.time*=previousFps/info_.fps;
    {const auto [first,last]=timeBounds();project_.time=std::clamp(project_.time,first,last);}
    if (viewport_->cropEditing() && !(project_.modifier() && project_.modifier()->type==ModifierType::Crop)) viewport_->setCropEditing(false);
    project_.showCropsAtFrame(currentFrame());viewport_->setCrop(project_.crop());
    undoBase_=project_;undoKey_=undoKey(project_);undoOpen_=false;
    syncUi();setWindowModified(true);requestFrame();updateUndoActions();revealModifierProperties();
    statusBar()->showMessage(redo ? tr("Redone.") : tr("Undone."),2000);
}
void MainWindow::updateUndoActions() {
    if (!undoAction_) return;
    undoAction_->setEnabled(loaded_ && !loading_ && !undo_.isEmpty());redoAction_->setEnabled(loaded_ && !loading_ && !redo_.isEmpty());
}
bool MainWindow::canDiscard() {
    if (!isWindowModified()) return true;
    const auto answer = QMessageBox::question(this, tr("Unsaved changes"), tr("Save changes to this project?"), QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (answer == QMessageBox::Cancel) return false;
    return answer != QMessageBox::Save || save();
}
bool MainWindow::save(bool saveAs) {
    if (!loaded_ || loading_) return false;
    QString path = projectPath_;
    if (path.isEmpty() || saveAs) {
        const QString initial = path.isEmpty() ? history_.savePath("Project",QFileInfo(project_.asset).completeBaseName()+".vgsproj") : path;
        path = QFileDialog::getSaveFileName(this, tr("Save project"), initial, tr("VGS project (*.vgsproj)"));
    }
    if (path.isEmpty()) return false;
    if (!path.endsWith(".vgsproj", Qt::CaseInsensitive)) path += ".vgsproj";
    QString error;
    if (!saveTo(path,&error)) { showError(error);return false; }
    return true;
}
bool MainWindow::saveTo(const QString &path, QString *error) {
    if (!loaded_ || loading_) {if (error) *error=tr("Import a capture or open a project first, and wait for loading.");return false;}
    if (!project_.plySequence.empty() && project_.plySequence.chunks.isEmpty()) {if (error) *error=tr("Wait for PLY identities to finish reindexing before saving.");return false;}
    project_.camera=viewport_->camera();QString failure;
    if (!project_.write(path,&failure)) {if (error) *error=failure;return false;}
    projectPath_=QFileInfo(path).absoluteFilePath();history_.remember(projectPath_);updateRecentMenu();
    setWindowModified(false);title();discardAutosave();statusBar()->showMessage(tr("Project saved."),3000);return true;
}
void MainWindow::newProject() {
    if (loading_ || !canDiscard()) return;
    play(false); loaded_ = decoding_ = pendingDecode_ = false; requests_.clear(); generation_ = ++serial_;
    viewport_->setTransformMode(TransformMode::None);
    viewport_->setCropEditing(false); viewport_->setCrop({});
    project_ = defaultProject(); info_ = {}; projectPath_.clear(); slider_->setChunkBoundaries({}); modifierPanel_->setChunks({}); viewport_->setFrame({}); viewport_->setTransform({});
    for (int g=0; g<3; ++g) viewport_->setCoordinateSpace(TransformMode(g+1),project_.spaces[g]);
    viewport_->setCamera(project_.camera); setWindowModified(false); refreshPresets(); syncUi(); title(); resetUndo(); discardAutosave();
    // Release the source and its caches in their owning thread.
    QMetaObject::invokeMethod(worker_, &CaptureWorker::clear, Qt::QueuedConnection);
}
void MainWindow::openPath(const QString &path) {
    QString error;
    if (!openPath(path,Interaction::Gui,false,&error) && !error.isEmpty()) showError(error);
}
bool MainWindow::openPath(const QString &path, Interaction interaction, bool discardUnsaved, QString *error) {
    auto failed=[error](const QString &message) {if (error) *error=message;return false;};
    if (error) error->clear();
    if (loading_ || (interaction==Interaction::Automation && decoding_)) return failed(tr("Editor is busy."));
    if (interaction==Interaction::Gui) {if (!canDiscard()) return false;}
    else if (isWindowModified() && !discardUnsaved) return failed(tr("Unsaved project. Save it or explicitly set discard_unsaved=true."));
    const QString absolute=QFileInfo(path).absoluteFilePath();
    if (!QFileInfo(absolute).isFile()) return failed(tr("Capture or project does not exist."));
    QString asset=absolute;std::optional<Project> candidate;bool relocated=false;
    const QString suffix=QFileInfo(absolute).suffix().toLower();
    if (suffix=="vgsproj") {
        Project p;QString failure;
        if (!Project::read(absolute,&p,&failure)) return failed(failure);
        if (!QFileInfo(p.asset).isFile()) {
            if (interaction!=Interaction::Gui) return failed(tr("The project's source capture is missing."));
            if (!locateSource(&p)) return false;
            relocated=true;
        }
        candidate=p;asset=p.asset;
    } else if (suffix!="vgs" && suffix!="pgs" && suffix!="mint" && suffix!="ply") return failed(tr("Open a VGS, PGS, MINT, PLY or VGSPROJ file."));
    pendingProject_=candidate;pendingProjectPath_=candidate ? absolute : QString();pendingRelocated_=relocated;
    openingRemote_=interaction==Interaction::Automation;openingRequest_=++requestSerial_;
    automationError_.clear();
    play(false); viewport_->setTransformMode(TransformMode::None); viewport_->setCropEditing(false); loading_ = true; openingGeneration_ = ++serial_; syncUi();
    loadingOverlay_->start(QFileInfo(asset).fileName());
    statusBar()->showMessage(tr("Loading %1…").arg(QFileInfo(asset).fileName()));
    Project opening=candidate.value_or(defaultProject());if (!candidate) {opening.captureSettings.plyFps=30;opening.captureSettings.plyRowOffset=0;}
    emit openRequested(asset, openingGeneration_, true, openingRequest_,opening);return true;
}
bool MainWindow::locateSource(Project *project) {
    const QFileInfo old(project->asset);
    // The dialog opens on the old name in the nearest folder still there.
    QString folder=old.absolutePath();
    while (!QFileInfo(folder).isDir()) {const QString parent=QFileInfo(folder).path();if (parent==folder) break;folder=parent;}
    const QString suffix=old.suffix().toLower();
    const QString path=QFileDialog::getOpenFileName(this,tr("Where is %1?").arg(old.fileName()),QDir(folder).filePath(old.fileName()),
        tr("%1 capture (*.%2);;Captures (*.vgs *.pgs *.mint *.ply)").arg(suffix.toUpper(),suffix));
    if (path.isEmpty()) return false;
    const QFileInfo found(path);
    // A PLY sequence's frames and birth events keep their places relative to its first frame.
    if (!project->plySequence.empty()) {
        const QDir from=old.absoluteDir(),to=found.absoluteDir();
        auto moved=[&](const QString &file) {return file.isEmpty() ? file : QDir::cleanPath(to.absoluteFilePath(from.relativeFilePath(file)));};
        auto &spec=project->plySequence;
        for (auto &file:spec.files) file=moved(file);
        spec.births=moved(spec.births);
        const auto missing=std::find_if(spec.files.begin(),spec.files.end(),[](const QString &file) {return !QFileInfo(file).isFile();});
        if (missing!=spec.files.end()) {
            showError(tr("The PLY sequence is not all beside %1: %2 is missing.").arg(found.fileName(),QDir::toNativeSeparators(*missing)));
            return false;
        }
    }
    project->asset=found.absoluteFilePath();
    return true;
}
int MainWindow::timelineFrame(double displayedValue, bool tail) const {
    const int last=std::max(0,info_.frames-1)+(tail ? project_.morphTail(info_.fps) : 0);
    return int(std::clamp(std::round(displayedValue*(timelineSecondsButton_->isChecked() ? info_.fps : 1.0)),0.0,double(last)));
}
std::pair<double,double> MainWindow::timeBounds(const Project &project,double fps,double last) {
    if (project.rangeLocked || project.morphTail(fps)>0) {
        const double end=project.timelineEnd(fps);
        return {project.rangeLocked ? project.in : 0.0,end};
    }
    return {0.0,std::max(project.timelineEnd(fps),last)};
}
std::pair<double,double> MainWindow::timeBounds() const {
    return timeBounds(project_,info_.fps,info_.fps>0 ? double(std::max(0,info_.frames-1))/info_.fps : 0.0);
}
void MainWindow::stepFrames(int frames) {
    if (!loaded_) return;
    play(false);
    setTime(std::clamp(project_.time+frames/info_.fps,project_.in,project_.timelineEnd(info_.fps)),true);
}
// The range's last frame played: End, or with an overlapping Loop morph the frame before it,
// End standing for Start there.
double MainWindow::rangeEnd() const {return project_.morphOverlaps() ? project_.playbackEnd(info_.fps) : project_.out;}
void MainWindow::keyPressEvent(QKeyEvent *event) {
    if (loaded_ && !(event->modifiers() & ~Qt::KeypadModifier) && (event->key()==Qt::Key_Up || event->key()==Qt::Key_Down)) {
        play(false);setTime(event->key()==Qt::Key_Up ? project_.in : rangeEnd(),true);return;
    }
    QMainWindow::keyPressEvent(event);
}
void MainWindow::setTime(double seconds, bool edited) {
    if (!loaded_ || loading_) return;
    const auto [first,last]=timeBounds();
    seconds = std::clamp(std::round(seconds*info_.fps)/info_.fps, first, last);
    if (std::abs(project_.time-seconds) < 1e-8) return;
    project_.time = seconds;if (playback_.isActive()) syncPlaybackUi();else syncUi();if (edited) dirty(); requestFrame();
}
void MainWindow::syncPlaybackUi() {
    const QScopedValueRollback<bool> guard(syncing_,true);
    project_.showCropsAtFrame(currentFrame());syncViewportPose();
    const auto target=viewport_->displayedTransform();const QVector3D vectors[]={target.position,target.rotation,target.scale};
    for (int g=0;g<3;++g) for (int a=0;a<3;++a) transform_[g][a]->setValue(vectors[g][a]);
    const int frame=currentFrame();slider_->setPlayheadValue(frame);
    frameSpin_->setValue(timelineSecondsButton_->isChecked() ? frame/info_.fps : frame);
    modifierPanel_->setTimeline(frame,std::max(0,info_.frames-1)+project_.morphTail(info_.fps));
    viewport_->setPlaybackTime(project_.time,info_.duration);
    viewport_->setFloorScroll(project_.walkSpeed()>0,project_.walkDistance(project_.time));
    syncAudio();
}
// Each active Audio modifier's track at the timeline's time: a file sits `offset` seconds into
// the capture's timeline; the capture's own track starts where the capture starts on its
// source's. A player goes with the modifier that had it.
void MainWindow::syncAudio() {
    std::set<QString> live;
    if (loaded_ && !loading_) for (const auto *m:project_.audioModifiers()) {
        auto *&player=audio_[m->id];if (!player) player=new AudioPreview(this);
        live.insert(m->id);double at=project_.time-m->audioOffset;
        if (!m->audioFile.isEmpty()) player->setFile(m->audioFile);
        else if (!info_.audio.isEmpty()) {player->setBytes(info_.audio,info_.audioSuffix);at+=info_.startSeconds;}
        else {player->clear();continue;}
        // Out of its part of the timeline it is silent; over a fade, partly heard.
        player->setVolume(m->audioVolume*m->weightAt(currentFrame()));player->setLoop(m->audioLoop);
        player->follow(at,playback_.isActive(),project_.speed);
    }
    for (auto it=audio_.begin();it!=audio_.end();) {
        if (live.count(it->first)) {++it;continue;}
        it->second->clear();it->second->deleteLater();it=audio_.erase(it);
    }
}
void MainWindow::requestFrame() {
    if (!playbackTick_) dropAhead();
    showOrDecodeFrame();
}
double MainWindow::playbackTime(double elapsed,bool *finished) const {
    if (finished) *finished=false;
    // A Loop morph's frames play after End, before the loop comes back to Start.
    const double end=project_.playbackEnd(info_.fps);
    if (morphPlaying_!=MorphPlay::None) {
        // The morph's frames alone; or a second before End, through the morph, then a
        // second after Start.
        const double frame=1.0/info_.fps,u=morphPhase_+elapsed*project_.speed;
        if (morphPlaying_==MorphPlay::Morph) {const double first=project_.morphStart(info_.fps);return first+std::fmod(u,end-first+frame);}
        const double before=std::max(project_.in,project_.morphStart(info_.fps)-frame-1.0),after=std::min(project_.out,project_.in+1.0);
        const double first=end-before+frame,second=after-project_.in+frame,v=std::fmod(u,first+second);
        return v<first ? before+v : project_.in+(v-first);
    }
    double t=playStart_+elapsed*project_.speed;
    if (t>end) {
        // Wrapping half a frame past End: frames are the nearest, so the time never rounds to
        // the one after End, now that the playhead may stand outside the range.
        if (project_.loop && end>project_.in) {const double half=0.5/info_.fps;t=project_.in-half+std::fmod(t-project_.in+half,end-project_.in+2*half);}
        else {if (finished) *finished=true;return end;}
    }
    return t;
}
// The frame setTime() lands on for that time.
int MainWindow::timelineFrameAt(double seconds) const {
    const auto [first,last]=timeBounds();
    return int(std::lround(std::clamp(std::round(seconds*info_.fps)/info_.fps,first,last)*info_.fps));
}
std::vector<PlaybackAhead::Upcoming> MainWindow::upcomingFrames() const {
    const double now=clock_.nsecsElapsed()/1e9;
    if (!playback_.isActive() || !(info_.fps>0) || !(project_.speed>0)) return {{currentFrame(),now}};
    const double frameSeconds=1.0/(info_.fps*project_.speed);
    return PlaybackAhead::upcoming(currentFrame(),now,frameSeconds,[this](double elapsed)->std::optional<int> {
        bool finished=false;const double t=playbackTime(elapsed,&finished);
        if (finished) return std::nullopt;
        return timelineFrameAt(t);
    },ahead_.lookahead(frameSeconds,PlaybackAhead::spacing(frameSeconds,displaySeconds())));
}
// One refresh of the screen the viewport is on.
double MainWindow::displaySeconds() const {
    const QScreen *screen=viewport_->screen();
    return screen && screen->refreshRate()>1 ? 1.0/screen->refreshRate() : 1.0/60;
}
bool MainWindow::currentFrameShown() const {return coveredFrame_==currentFrame() && shownEpoch_==ahead_.epoch();}
void MainWindow::dropAhead() {ahead_.invalidate();}
void MainWindow::showOrDecodeFrame() {
    if (!loaded_ || loading_) return;
    const int frame=currentFrame();
    if (playback_.isActive()) {
        // Playing, what to decode is the scheduler's: the frame the clock will be at when it is
        // decoded, which is this one only when decoding keeps up.
        if (currentFrameShown()) return;
        int taken=frame;
        if (auto held=ahead_.take(frame,tickSeconds_,&taken)) {shown(taken,ahead_.epoch(),frame);receiveFrame(std::move(held));return;}
        scheduleAhead();return;
    }
    if (cachePreparing_) {pendingDecode_=true;return;}
    if (decoding_) {pendingDecode_ = true;pendingDecodeRemote_=remoteCommand_;return;}
    issueDecode(frame,false);
}
// While playing: the next frames the clock will show, up to two requests with the worker.
void MainWindow::scheduleAhead() {
    if (!playback_.isActive() || !loaded_ || loading_ || cachePreparing_) return;
    // A request left from before playing is the scheduler's now.
    pendingDecode_=false;
    const double frameSeconds=info_.fps>0 && project_.speed>0 ? 1.0/(info_.fps*project_.speed) : 0;
    const double spacing=PlaybackAhead::spacing(frameSeconds,displaySeconds());
    while (int(requests_.size())<PlaybackAhead::MaxRequests) {
        std::vector<int> decoding;for (const auto &r:requests_) if (r.epoch==ahead_.epoch()) decoding.push_back(r.frame);
        const auto list=upcomingFrames();
        const auto next=ahead_.next(list,clock_.nsecsElapsed()/1e9,currentFrameShown(),decoding,spacing);
        if (!next) break;
        issueDecode(*next,true);
    }
}
void MainWindow::issueDecode(int frame,bool ahead) {
    Project snapshot=project_;if (viewport_->cropEditing()) for (auto &m:snapshot.modifiers) if (m.type==ModifierType::Crop) m.enabled=false;
    for (qsizetype i=0;i<std::as_const(snapshot.modifiers).size();++i) {
        const auto &m=std::as_const(snapshot.modifiers)[i];
        if (m.type==ModifierType::Erase && m.showErased!=(m.id==project_.selectedModifier && eraseEditing_))
            snapshot.modifiers[i].showErased=m.id==project_.selectedModifier && eraseEditing_;
    }
    snapshot.previewPlaying=playback_.isActive();
    snapshot.previewRevision=previewRevision_;
    snapshot.previewCacheEnabled=cacheEnabledAction_->isChecked();
    const double time=ahead ? frame/info_.fps : project_.time;snapshot.time=time;
    decodeRemote_=!ahead && remoteCommand_;decodeRequest_=++requestSerial_;
    Request request{decodeRequest_,frame,ahead_.epoch(),ahead,{}};request.clock.start();
    requests_.push_back(request);decoding_=true;
    emit decodeRequested(time, generation_, true,snapshot,decodeRequest_);
}
void MainWindow::precalculateCache() {
    if (!loaded_ || loading_ || cachePreparing_ || !cacheEnabledAction_->isChecked()) return;
    play(false);if (viewport_->cropEditing()) editCrop(false);if (eraseEditing_) setEraseEditing(false);
    cachePreparing_=true;cacheRequest_=++requestSerial_;cacheAction_->setEnabled(false);
    modifierPanel_->clearCacheState();modifierPanel_->setCacheWorking();
    viewport_->setBusyText(tr("Baking cache\u2026"));viewport_->repaint();viewport_->setUpdatesEnabled(false);
    cacheDialog_=new QProgressDialog(tr("Preparing cache bake\u2026"),tr("Cancel"),0,0,this);
    cacheDialog_->setObjectName("precalculateCacheProgress");cacheDialog_->setWindowTitle(tr("Bake cache"));
    cacheDialog_->setWindowModality(Qt::ApplicationModal);cacheDialog_->setAutoClose(false);cacheDialog_->setAutoReset(false);cacheDialog_->setMinimumDuration(0);
    connect(cacheDialog_,&QProgressDialog::canceled,this,[this] {
        if (!cachePreparing_) return;worker_->cancelPrecalculate(cacheRequest_);
        QTimer::singleShot(0,this,[this] {if (cachePreparing_ && cacheDialog_) {cacheDialog_->setLabelText(tr("Stopping cache bake\u2026"));cacheDialog_->show();}});
    });cacheDialog_->show();
    QTimer::singleShot(0,this,&MainWindow::launchPrecalculate);
}
void MainWindow::showCacheInfo() {
    if (auto *existing=findChild<QDialog *>("cacheInfoDialog")) {existing->show();existing->raise();return;}
    auto *dialog=new QDialog(this);dialog->setObjectName("cacheInfoDialog");dialog->setWindowTitle(tr("Cache info"));dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto *layout=new QVBoxLayout(dialog);auto *summary=new QLabel;summary->setObjectName("cacheInfoSummary");summary->setWordWrap(true);layout->addWidget(summary);
    auto *table=new QTableWidget;table->setObjectName("cacheInfoLayers");table->setColumnCount(5);
    table->setHorizontalHeaderLabels({tr("Layer"),tr("State"),tr("Frames / entries"),tr("MiB"),tr("Details")});table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);table->horizontalHeader()->setSectionResizeMode(4,QHeaderView::Stretch);
    table->setWordWrap(true);layout->addWidget(table,1);
    auto *legend=new QLabel(tr("Green: complete cache. Half-filled green: some frames cached. Amber: calculating (held briefly for readability). Dark gray: no separate frame cache (direct processing or included in another layer).\nShared cache memory is shown once. Bake cache also visits frames skipped during Play."));legend->setWordWrap(true);layout->addWidget(legend);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);connect(buttons,&QDialogButtonBox::rejected,dialog,&QDialog::close);layout->addWidget(buttons);
    auto refresh=[this,summary,table] {
        if (loaded_ && !loading_ && !cachePreparing_) {
            const auto gen=generation_,revision=previewRevision_;auto *worker=worker_;
            QMetaObject::invokeMethod(worker,[worker,gen,revision] {worker->inspectCache(gen,revision);},Qt::QueuedConnection);
        }
        const auto &s=modifierPanel_->cacheState();const auto memory=previewmemory::systemSnapshot();
        summary->setText(tr("Preview cache: %1 MiB / 4096 MiB (morph %2, visibility %3, reusable buffers %4).\nDespill / skin: %5 MiB / 6144 MiB. System RAM available: %6 GiB; reserve: %7 GiB. %8")
            .arg((s.morphBytes+s.visibilityBytes+s.reusableBytes)/1048576.,0,'f',1).arg(s.morphBytes/1048576.,0,'f',1).arg(s.visibilityBytes/1048576.,0,'f',1).arg(s.reusableBytes/1048576.,0,'f',1)
            .arg(s.colourBytes/1048576.,0,'f',1).arg(memory.physicalAvailable/double(previewmemory::GiB),0,'f',1).arg(std::max(2*previewmemory::GiB,memory.physicalTotal/10)/double(previewmemory::GiB),0,'f',1)
            .arg(!cacheEnabledAction_->isChecked() ? tr("Cache disabled.") : s.memoryLimited ? tr("Retention paused by memory pressure.") : QString()));
        const auto rows=modifierPanel_->cacheLayers();table->setRowCount(rows.size());
        for (int i=0;i<rows.size();++i) {
            const auto &r=rows[i];const QStringList values{r.name,r.status,r.frames,QString::number(r.bytes/1048576.,'f',2),r.detail};
            for (int col=0;col<values.size();++col) {auto *item=table->item(i,col);if (!item) {item=new QTableWidgetItem;table->setItem(i,col,item);}item->setText(values[col]);item->setToolTip(values[col]);}
        }
        table->resizeRowsToContents();
    };
    auto *timer=new QTimer(dialog);timer->setInterval(500);connect(timer,&QTimer::timeout,dialog,refresh);refresh();timer->start();dialog->resize(1020,480);dialog->show();table->resizeRowsToContents();
}
void MainWindow::launchPrecalculate() {
    if (!cachePreparing_) return;
    if (decoding_) {QTimer::singleShot(20,this,&MainWindow::launchPrecalculate);return;}
    Project snapshot=project_;snapshot.previewRevision=previewRevision_;
    snapshot.previewCacheEnabled=cacheEnabledAction_->isChecked();
    const auto gen=generation_,request=cacheRequest_;auto *worker=worker_;
    QMetaObject::invokeMethod(worker,[worker,snapshot,gen,request] {worker->precalculate(snapshot,gen,request);},Qt::QueuedConnection);
}
void MainWindow::play(bool playing) {
    if (playing && cachePreparing_) return;
    const bool wasPlaying=playback_.isActive();
    resumeAfterFit_.reset(); // playing or stopping by hand while a morph is fitted overrides going on after it
    if (playing && (!loaded_ || loading_)) return;
    if (playing) {
        // From before Start (the range unlocked), playback starts at Start, as from its end.
        if (morphPlaying_==MorphPlay::None && (project_.time >= project_.playbackEnd(info_.fps) || project_.time < project_.in-1e-9)) setTime(project_.in,false);
        playStart_ = project_.time; clock_.restart(); tickSeconds_=0; playback_.start();
    } else {
        // Frames decoded ahead go. The frame on screen stays; when the clock had reached one
        // still being decoded, it is asked for again.
        // What is on screen, not the frame it stood in for; and all of it: a frame played packed
        // may have been decoded without its SH, which its floats, drawn paused, need.
        const auto onScreenFrame=viewport_->frame();
        const bool onScreen=shownFrame_==currentFrame() && shownEpoch_==ahead_.epoch() && !(onScreenFrame && onScreenFrame->shOmitted);
        playback_.stop();dropAhead();
        if (onScreen) shown(shownFrame_,ahead_.epoch());
        else if (wasPlaying) showOrDecodeFrame();
        morphPlaying_=MorphPlay::None;
        morphPhase_=0;
    }
    viewport_->setPlaybackRate(playing,info_.fps*project_.speed);
    syncAudio();
    playButton_->setIcon(transportIcon(style(),playing ? QStyle::SP_MediaPause : QStyle::SP_MediaPlay));
    // Whatever plays, both show Pause: either stops it (toggleMorphPlay).
    morphPlay_->setIcon(transportIcon(style(),playing ? QStyle::SP_MediaPause : QStyle::SP_MediaPlay));
    morphSeamPlay_->setIcon(transportIcon(style(),playing ? QStyle::SP_MediaPause : QStyle::SP_MediaSeekForward));
    syncMorphMarkers(); // hidden while playing
    if (!playing && wasPlaying) {
        syncUi(); // refresh properties evaluated during playback
        if (project_.inMorph(project_.time,info_.fps)) requestFrame(); // markers are evaluated only while paused
    }
}
// The selected Prune low contribution's effect on the chunk on screen: the share removed, and
// whether the protection kept it below what was asked.
void MainWindow::showPruneStatus() {
    const auto *m=std::as_const(project_).modifier();if (!m || m->type!=ModifierType::PruneLowContribution) return;
    QString text,style;
    if (!m->active()) text=tr("Disabled: nothing is removed.");
    else {
        int index=0;for (const auto &other:std::as_const(project_.modifiers)) {if (&other==m) break;if (other.active() && other.type==ModifierType::PruneLowContribution) ++index;}
        if (index>=int(pruneStats_.size()) || !pruneStats_[size_t(index)].records) text=tr("Scoring the chunk on screen\u2026");
        else {
            const auto &s=pruneStats_[size_t(index)];const double removed=100.0*double(s.removed)/double(s.records),asked=100.0*double(s.asked)/double(s.records);
            if (s.limited()) {text=tr("This chunk: %1% removed, not the %2% asked. Protect above kept %3 splats that count.").arg(removed,0,'f',1).arg(asked,0,'f',1).arg(qulonglong(s.asked-s.removed));style="color: #e8b04a;";}
            else text=tr("This chunk: %1% removed (%2 of %3 splats).").arg(removed,0,'f',1).arg(qulonglong(s.removed)).arg(qulonglong(s.records));
        }
    }
    pruneStatus_->setText(text);pruneStatus_->setStyleSheet(style);
}
// The pick tools are on while an enabled Erase modifier is selected and a capture is open.
void MainWindow::syncEraseTool() {
    const auto *m=std::as_const(project_).modifier();const bool on=loaded_ && !loading_ && m && m->type==ModifierType::Erase && m->enabled && eraseEditing_;
    for (QWidget *w:std::initializer_list<QWidget *>{eraseBrush_,eraseLasso_,eraseBrushSize_}) w->setEnabled(eraseEditing_);
    if (auto *label=static_cast<QFormLayout *>(eraseProperties_->layout())->labelForField(eraseBrushSize_)) label->setEnabled(eraseEditing_);
    viewport_->setSelectTool(on ? (eraseLasso_->isChecked() ? Viewport::SelectTool::Lasso : Viewport::SelectTool::Brush) : Viewport::SelectTool::None,float(eraseBrushSize_->value()));
}
void MainWindow::setEraseEditing(bool editing) {
    eraseEditing_=editing;{QSignalBlocker blocker(eraseEdit_);eraseEdit_->setChecked(editing);}
    syncEraseTool();syncModifiers(); // the picks show or go: a new frame
}
// A stroke's records on the picks of the chunk on screen: replace, add or subtract.
void MainWindow::applyStroke(const std::vector<uint32_t> &records,int mode) {
    auto *m=project_.modifier();if (!m || m->type!=ModifierType::Erase || screenChunk_<0) return;
    auto &picks=m->erased[screenChunk_];std::vector<uint32_t> result;
    if (mode==int(Viewport::SelectMode::Replace)) result=records;
    else if (mode==int(Viewport::SelectMode::Add)) std::set_union(picks.begin(),picks.end(),records.begin(),records.end(),std::back_inserter(result));
    else std::set_difference(picks.begin(),picks.end(),records.begin(),records.end(),std::back_inserter(result));
    if (result.empty()) m->erased.erase(screenChunk_);else picks=std::move(result);
    syncUi();dirty();
}
int MainWindow::shownFrame() const {
    const auto frame=viewport_->frame();
    return frame && frame->chunkIndex!=RenderFrame::MorphChunk ? int(std::lround(frame->seconds*info_.fps)) : -1;
}
bool MainWindow::showingMorph() const {const auto frame=viewport_->frame();return frame && frame->chunkIndex==RenderFrame::MorphChunk;}
int MainWindow::poseFrame() const {return project_.inMorph(project_.time,info_.fps) ? int(std::lround(project_.out*info_.fps)) : currentFrame();}
// The stack the frame on screen is drawn with follows that frame, not the playhead: stepping
// onto a Loop morph's frame keeps End cropped as End until the morph's frame arrives, a second
// or so while it is fitted, and the other way round. The transform follows the playhead, where
// keys are edited.
void MainWindow::syncViewportPose() {
    viewport_->setModifiers(showingMorph() ? project_.modifiersBelowMorph(int(std::lround(project_.out*info_.fps))) : project_.modifiersAtFrame(currentFrame()));
    viewport_->setTransform(project_.transformAtFrame(poseFrame()));
}
bool MainWindow::morphSelected() const {const auto *m=std::as_const(project_).modifier();return m && m->type==ModifierType::LoopMorph && m->enabled;}
// Starts that playback, or stops whatever is playing.
void MainWindow::toggleMorphPlay(MorphPlay mode) {
    const bool start=!playback_.isActive();play(false);
    if (!start || !loaded_ || loading_ || !project_.morphFrames(info_.fps)) return;
    morphPlaying_=mode;play(true);
}
int MainWindow::morphFrameOf(MorphSide side) const {return int(std::lround((side==MorphSide::End ? project_.out : project_.in)*info_.fps));}
bool MainWindow::morphPlaced(const MorphMarker &k,MorphSide side) const {
    return side==MorphSide::End ? k.hasEnd && k.endFrame==morphFrameOf(side) : side==MorphSide::Start && k.hasStart && k.startFrame==morphFrameOf(side);
}
int MainWindow::morphTarget(MorphSide side) const {
    const auto *m=std::as_const(project_).modifier();if (!m || m->type!=ModifierType::LoopMorph) return 0;
    for (const auto &k:m->morphMarkers) if (k.number==morphSelected_) return k.number;
    const MorphSide other=side==MorphSide::End ? MorphSide::Start : MorphSide::End;
    for (const auto &k:m->morphMarkers) if (morphPlaced(k,other) && !morphPlaced(k,side)) return k.number;
    int next=1;for (const auto &k:m->morphMarkers) next=std::max(next,k.number+1);
    return next;
}
// Placing a Loop morph's markers, begun on Start (Tab) or End: the playhead goes there, and each
// click places a marker and goes to the other frame for its pair, then back for the next one.
void MainWindow::setMorphPlacing(MorphSide side) {
    const auto *m=std::as_const(project_).modifier();
    if (!m || m->type!=ModifierType::LoopMorph || !m->enabled || !loaded_ || loading_) side=MorphSide::None;
    if (side!=MorphSide::None && side!=morphPlacing_) {morphHome_=side;morphSelected_=0;morphChosen_.clear();morphHistory_.clear();}
    morphPlacing_=side;
    {const QSignalBlocker a(morphPlaceEnd_),b(morphPlaceStart_);morphPlaceEnd_->setChecked(side==MorphSide::End);morphPlaceStart_->setChecked(side==MorphSide::Start);}
    if (side!=MorphSide::None) {play(false);setTime(morphFrameOf(side)/info_.fps,false);}
    syncMorphMarkers();
}
// Within a session: the other frame, for marker `number` there (0 for the next one).
void MainWindow::switchMorphSide(MorphSide side,int number) {
    morphPlacing_=side;morphSelected_=number;
    {const QSignalBlocker a(morphPlaceEnd_),b(morphPlaceStart_);morphPlaceEnd_->setChecked(side==MorphSide::End);morphPlaceStart_->setChecked(side==MorphSide::Start);}
    play(false);setTime(morphFrameOf(side)/info_.fps,false);syncUi();
}
void MainWindow::placeMorphMarker(const QVector3D &world) {
    auto *m=project_.modifier();if (!m || m->type!=ModifierType::LoopMorph || morphPlacing_==MorphSide::None) return;
    const MorphSide side=morphPlacing_,other=side==MorphSide::End ? MorphSide::Start : MorphSide::End;const int frame=morphFrameOf(side);
    // The frame shown must be that one: just after a switch it may still be on its way.
    if (currentFrame()!=frame || !viewport_->frame() || int(std::lround(viewport_->frame()->seconds*info_.fps))!=frame) {statusBar()->showMessage(tr("Wait for the frame to show, then click."),2000);return;}
    int number=0;if (!placeMorphPoint(*m,side,morphTarget(side),world,&number)) return;
    bool paired=false;for (const auto &k:m->morphMarkers) if (k.number==number) paired=morphPlaced(k,other);
    morphHistory_.push_back({number,side});
    morphSelected_=0;morphChosen_.clear();syncUi();dirty();
    // On to its pair on the other frame, or, the pair complete, back for the next one; Ctrl
    // stays on this frame.
    if (QGuiApplication::keyboardModifiers() & Qt::ControlModifier) return;
    if (!paired) switchMorphSide(other,number);
    else if (side!=morphHome_) switchMorphSide(morphHome_,0);
}
bool MainWindow::placeMorphPoint(Modifier &m,MorphSide side,int number,const QVector3D &world,int *placed) {
    const int frame=morphFrameOf(side);
    bool invertible=false;const QMatrix4x4 toCapture=project_.transformAtFrame(frame).matrix().inverted(&invertible);if (!invertible) return false;
    if (number<=0) number=morphTarget(side);
    auto found=std::find_if(m.morphMarkers.begin(),m.morphMarkers.end(),[&](const MorphMarker &k) {return k.number==number;});
    if (found==m.morphMarkers.end()) {MorphMarker k;k.number=number;m.morphMarkers.append(k);found=m.morphMarkers.end()-1;}
    if (side==MorphSide::End) {found->hasEnd=true;found->end=toCapture.map(world);found->endFrame=frame;}
    else {found->hasStart=true;found->start=toCapture.map(world);found->startFrame=frame;}
    std::sort(m.morphMarkers.begin(),m.morphMarkers.end(),[](const MorphMarker &a,const MorphMarker &b) {return a.number<b.number;});
    if (placed) *placed=number;
    return true;
}
std::map<int,float> MainWindow::morphOffsets(const Modifier &m,float *flagAbove) const {
    std::map<int,float> off;*flagAbove=0;
    const QMatrix4x4 endModel=project_.transformAtFrame(morphFrameOf(MorphSide::End)).matrix(),startModel=project_.transformAtFrame(morphFrameOf(MorphSide::Start)).matrix();
    const auto current=project_.loopMorph()==&m ? project_.morphPairs(info_.fps) : QVector<Project::MorphPair>{};
    std::vector<loopmorph::Pair> world;for (const auto &pair:current) world.push_back({endModel.map(pair.end),startModel.map(pair.start)});
    const auto deviation=loopmorph::deviations(world);for (size_t i=0;i<deviation.size();++i) if (std::isfinite(deviation[i])) off[current[int(i)].number]=deviation[i];
    std::vector<float> sorted;for (const auto &entry:off) sorted.push_back(entry.second);std::sort(sorted.begin(),sorted.end());
    if (!sorted.empty()) *flagAbove=std::max(.03f,2.5f*sorted[sorted.size()/2]);
    return off;
}
std::optional<QVector3D> MainWindow::morphGuess(const Modifier &m,MorphSide side,int number) const {
    const MorphSide other=side==MorphSide::End ? MorphSide::Start : MorphSide::End;const bool end=side==MorphSide::End;
    const auto marker=std::find_if(m.morphMarkers.begin(),m.morphMarkers.end(),[&](const MorphMarker &k) {return k.number==number;});
    if (marker==m.morphMarkers.end() || !morphPlaced(*marker,other) || shownFrame()!=morphFrameOf(side)) return std::nullopt;
    const QMatrix4x4 endModel=project_.transformAtFrame(morphFrameOf(MorphSide::End)).matrix(),startModel=project_.transformAtFrame(morphFrameOf(MorphSide::Start)).matrix();
    std::vector<loopmorph::Pair> pairs;for (const auto &pair:project_.morphPairs(info_.fps)) if (pair.number!=number) pairs.push_back({endModel.map(pair.end),startModel.map(pair.start)});
    QVector3D guess;if (!loopmorph::predict(pairs,end ? startModel.map(marker->start) : endModel.map(marker->end),end,&guess)) return std::nullopt;
    viewport_->nearestVisiblePoint(guess,&guess);
    return guess;
}
// Backspace: the last point placed goes, and placing goes back to it to place it again.
void MainWindow::removeLastMorphPoint() {
    auto *m=project_.modifier();if (!m || m->type!=ModifierType::LoopMorph) return;
    while (!morphHistory_.empty()) {
        const auto [number,side]=morphHistory_.back();morphHistory_.pop_back();
        auto found=std::find_if(m->morphMarkers.begin(),m->morphMarkers.end(),[&](const MorphMarker &k) {return k.number==number;});
        if (found==m->morphMarkers.end() || !(side==MorphSide::End ? found->hasEnd : found->hasStart)) continue;
        if (side==MorphSide::End) found->hasEnd=false;else found->hasStart=false;
        if (!found->hasEnd && !found->hasStart) m->morphMarkers.erase(found);
        morphSelected_=0;morphChosen_.clear();syncUi();dirty();
        if (morphPlacing_!=MorphSide::None) switchMorphSide(side,number);
        return;
    }
    // Nothing placed this session: the highest-numbered marker goes.
    if (m->morphMarkers.isEmpty()) return;
    m->morphMarkers.removeLast();morphSelected_=0;morphChosen_.clear();syncUi();dirty();
}
// The selected Loop morph's length and markers: each with its End and Start point, placed on
// the current frames, missing, or picked with an End or Start since moved.
void MainWindow::showMorph(const Modifier &m) {
    morphProperties_->setTitle(tr("Loop morph: %1").arg(m.name));
    const int asked=std::max(1,int(std::lround(std::abs(m.morphSeconds)*info_.fps))),overlaps=m.morphSeconds<0;
    morphSeconds_->setValue(m.morphSeconds);morphFrames_->setValue(overlaps ? -asked : asked);
    morphLeadIn_->setChecked(m.morphLeadIn);morphLeadIn_->setEnabled(overlaps);
    const int endFrame=int(std::lround(project_.out*info_.fps)),startFrame=int(std::lround(project_.in*info_.fps));
    const bool seconds=timelineSecondsButton_->isChecked();
    auto label=[&](int frame) {return seconds ? tr("%1 s").arg(frame/info_.fps,0,'f',3) : tr("frame %1").arg(frame);};
    auto where=[&](bool has,int frame,int current) {
        if (!has) return tr("— to place");
        if (frame==current) return tr("✓ placed");
        return seconds ? tr("at %1 s, not used").arg(frame/info_.fps,0,'f',3) : tr("at frame %1, not used").arg(frame);
    };
    float flagAbove=0;const auto off=morphOffsets(m,&flagAbove);
    morphMarkerTable_->setRowCount(int(m.morphMarkers.size()));int pairs=0;QStringList incomplete,stale,flagged;
    for (int row=0;row<m.morphMarkers.size();++row) {
        const auto &k=m.morphMarkers[row];const auto deviation=off.find(k.number);const bool far=deviation!=off.end() && deviation->second>flagAbove;
        if (far) flagged << QString::number(k.number);
        const QString texts[4]={QString::number(k.number),where(k.hasStart,k.startFrame,startFrame),where(k.hasEnd,k.endFrame,endFrame),
            deviation==off.end() ? QString() : tr("%1 cm").arg(deviation->second*100,0,'f',1)};
        for (int col=0;col<4;++col) {
            auto *item=morphMarkerTable_->item(row,col);if (!item) {item=new QTableWidgetItem;morphMarkerTable_->setItem(row,col,item);}
            item->setText(texts[col]);item->setTextAlignment(col==0 ? Qt::AlignCenter : col==3 ? Qt::AlignRight|Qt::AlignVCenter : Qt::AlignLeft|Qt::AlignVCenter);
            item->setForeground(far ? QBrush(QColor(255,170,60)) : QBrush());
            item->setToolTip(far ? tr("Marker %1 is %2 cm from where the other pairs put it: check it is the same point on both frames.").arg(k.number).arg(deviation->second*100,0,'f',1) : QString());
        }
        const bool endHere=k.hasEnd && k.endFrame==endFrame,startHere=k.hasStart && k.startFrame==startFrame;
        if (endHere && startHere) ++pairs;
        else if ((k.hasEnd && !endHere) || (k.hasStart && !startHere)) stale << QString::number(k.number);
        else incomplete << QString::number(k.number);
    }
    if (morphSelected_>0) morphChosen_={morphSelected_};
    std::set<int> present;for (const auto &k:m.morphMarkers) present.insert(k.number);
    for (auto it=morphChosen_.begin();it!=morphChosen_.end();) it=present.count(*it) ? std::next(it) : morphChosen_.erase(it);
    {
        const QSignalBlocker block(morphMarkerTable_);morphMarkerTable_->clearSelection();
        for (int row=0;row<m.morphMarkers.size();++row) if (morphChosen_.count(m.morphMarkers[row].number))
            morphMarkerTable_->selectionModel()->select(morphMarkerTable_->model()->index(row,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);
    }
    morphMarkerTable_->setFixedHeight(std::clamp(morphMarkerTable_->horizontalHeader()->height()+4+26*std::max(1,int(m.morphMarkers.size())),70,200));
    morphRemoveMarker_->setEnabled(!morphChosen_.empty());morphClearMarkers_->setEnabled(!m.morphMarkers.isEmpty());
    for (auto *button:morphTransport_->findChildren<QPushButton *>()) button->setEnabled(m.enabled && loaded_ && !loading_);
    QString text=tr("%n frame(s) after End, from %1 to %2.","",asked).arg(label(endFrame+1)).arg(label(endFrame+asked));
    if (overlaps) {
        // The frames it can take: all but Start's, before End.
        const int room=std::max(0,endFrame-startFrame-1),frames=std::min(asked,room);
        text=frames ? tr("Overlaps the %n frame(s) before End, from %1 to %2: the capture plays on into Start. End stands for Start and is not played.","",frames).arg(label(endFrame-frames)).arg(label(endFrame-1))
                    : tr("The range is too short to overlap: it needs at least three frames.");
        if (frames && frames<asked) text+=" "+tr("The range has room for %n of them.","",frames);
        if (frames && m.morphLeadIn) text+=" "+(startFrame>=frames ? tr("It blends into the frames before Start, %1 to %2.").arg(label(startFrame-frames)).arg(label(startFrame-1))
                                                                     : tr("There are only %n frame(s) before Start, so it ends on the Start frame held still.","",startFrame));
    }
    if (!m.enabled) text=overlaps ? tr("Disabled: the range plays to End as it is.") : tr("Disabled: no frames are added after End.");
    text+="\n"+(pairs ? tr("%n marker pair(s) guide the morph.","",pairs) : tr("No marker pairs yet: the frames are aligned by their centres. Three or more pairs also give it the turn."));
    if (pairs>0 && pairs<3) text+=" "+tr("With fewer than three, the turn between the frames is left to their shapes.");
    if (!incomplete.isEmpty()) text+="\n"+tr("Waiting for their second point: %1.").arg(incomplete.join(", "));
    if (!stale.isEmpty()) text+="\n"+tr("Placed before End or Start moved, so not used: %1. Place them again.").arg(stale.join(", "));
    if (!flagged.isEmpty()) text+="\n"+tr("Far from where the other pairs put them: %1. Check they are the same points on both frames.").arg(flagged.join(", "));
    morphStatus_->setText(text);
}
void MainWindow::syncMorphMarkers() {
    QVector<Viewport::ViewMarker> shown;const auto *m=std::as_const(project_).modifier();morphSuggestion_.reset();
    const bool morph=m && m->type==ModifierType::LoopMorph && loaded_ && !loading_;
    if (morph && !playback_.isActive()) {
        // On the frame shown, which after a jump between Start and End is still the old one
        // for a moment: its markers, not the new frame's drawn over it.
        const int frame=shownFrame(),endFrame=morphFrameOf(MorphSide::End),startFrame=morphFrameOf(MorphSide::Start);
        const QMatrix4x4 model=project_.transformAtFrame(std::max(0,frame)).matrix();
        for (const auto &k:m->morphMarkers) {
            const bool paired=morphPlaced(k,MorphSide::End) && morphPlaced(k,MorphSide::Start),selected=k.number==morphSelected_;
            if (frame==endFrame && morphPlaced(k,MorphSide::End)) shown.append({model.map(k.end),k.number,paired,selected});
            else if (frame==startFrame && morphPlaced(k,MorphSide::Start)) shown.append({model.map(k.start),k.number,paired,selected});
        }
        // On the morph's own frames, each pair where the morph has carried its End point: it
        // should stay on its feature and reach its Start point.
        if (const auto f=viewport_->frame();f && showingMorph()) {
            const QMatrix4x4 placed=project_.transformAtFrame(endFrame).matrix();
            for (const auto &[number,point]:f->morphMarkers) shown.append({placed.map(point),number,true,number==morphSelected_});
        }
    }
    QString hint;
    if (morph && morphPlacing_!=MorphSide::None) {
        const MorphSide side=morphPlacing_,other=side==MorphSide::End ? MorphSide::Start : MorphSide::End;const bool end=side==MorphSide::End;
        const int number=morphTarget(side);
        // With three pairs or more, where its pair probably is: from where it is on the other
        // frame, by the pairs, onto the nearest of the splats shown.
        (void)other;
        if (const auto guess=morphGuess(*m,side,number)) {morphSuggestion_=guess;shown.append({*guess,number,false,false,true});}
        hint=(end ? tr("Click marker %1 on End") : tr("Click marker %1 on Start")).arg(number)
            +(morphSuggestion_ ? tr("   ·   Enter: take the target") : QString())
            +tr("   ·   Ctrl+click: stay here   ·   Alt+click a marker: remove its pair   ·   Backspace: undo the last   ·   Drag: orbit   ·   Esc: stop");
    }
    viewport_->setViewMarkers(shown);
    viewport_->setPointPicking(morph && morphPlacing_!=MorphSide::None,hint);
}
void MainWindow::receiveFrame(FramePtr frame) {
    // A context that cannot draw packed frames draws their floats: packing them is then wasted.
    if (frame && frame->packed && !viewport_->packedRenderingAvailable() && !packedDisplayOff_) {
        packedDisplayOff_=true;QMetaObject::invokeMethod(worker_,[worker=worker_] {worker->setPackedDisplay(false);});
    }
    viewport_->setFrame(frame);
    syncViewportPose();
    syncMorphMarkers(); // the markers of the frame now shown
    if (frame && int(frame->chunkIndex)!=screenChunk_) {screenChunk_=int(frame->chunkIndex);if (const auto *m=std::as_const(project_).modifier();m && m->type==ModifierType::Erase) syncUi();}
    pruneStats_=frame->prune;showPruneStatus();
    cacheAction_->setEnabled(cacheEnabledAction_->isChecked() && loaded_ && !loading_ && !cachePreparing_);
    if (frame->cache.revision==previewRevision_) modifierPanel_->setCacheState(frame->cache);
    if (smokeOutput_.isEmpty()) return;
    qInfo("%s: %llu points / %llu records, t=%.3f, decode %.2f ms, SH=%d",
          qPrintable(info_.format), qulonglong(frame->points.size()), qulonglong(frame->records.size()), frame->seconds, frame->decodeMs, frame->coefficients);
    if (smokeStage_ == 0) {
        smokeStage_ = 1;
        project_.transform.position = {0.2f,0.1f,0}; project_.transform.rotation = {0,20,0}; project_.transform.scale = {1.1f,1.1f,1.1f};
        viewport_->setTransform(project_.transform); viewport_->fit(info_.minimum,info_.maximum);
        project_.camera = viewport_->camera(); project_.time = project_.out*0.5;
        project_.time = std::round(project_.time*info_.fps)/info_.fps;
        QString error; const QString path = smokeOutput_ + ".vgsproj";
        Project roundtrip;
        if (!project_.write(path,&error) || !Project::read(path,&roundtrip,&error) ||
            roundtrip.transform.position != project_.transform.position || roundtrip.asset != project_.asset) { showError(error); return; }
        syncUi(); requestFrame(); return;
    }
    if (smokeStage_ == 1) {
        smokeStage_ = 2;
        setTransformMode(TransformMode::Move);
        QTimer::singleShot(500,this,[this] {
            const QImage image = viewport_->grabFramebuffer();
            if (!viewport_->renderError().isEmpty() || image.isNull() || !image.save(smokeOutput_)) { qCritical("Viewport smoke test failed"); qApp->exit(2); return; }
            const bool ok = grab().save(smokeOutput_ + ".ui.png");
            const auto liveTransform=viewport_->transform();const auto liveCamera=viewport_->camera();
            if (!viewport_->setGhost(true)) {qCritical("Ghost snapshot failed");qApp->exit(2);return;}
            auto comparison=liveTransform;comparison.position.setX(comparison.position.x()+0.18f);viewport_->setTransform(comparison);
            viewport_->focusVisible();auto closeCamera=viewport_->camera();closeCamera.distance*=0.55f;viewport_->setCamera(closeCamera);
            if (!viewport_->grabFramebuffer().save(smokeOutput_+".ghost.png") || !grab().save(smokeOutput_+".ghost.ui.png")) {qApp->exit(2);return;}
            viewport_->setTransform(liveTransform);viewport_->setCamera(liveCamera);project_.camera=liveCamera;viewport_->setGhost(false);
            const bool seconds=timelineSecondsButton_->isChecked();timelineSecondsButton_->setChecked(!seconds);
            QCoreApplication::sendPostedEvents(nullptr,QEvent::LayoutRequest);
            if (!grab().save(smokeOutput_+".alternate-time.ui.png")) {qApp->exit(2);return;}
            timelineSecondsButton_->setChecked(seconds);
            auto *modifierType=modifierPanel_->findChild<QComboBox *>("newModifierType");modifierType->showPopup();
            QCoreApplication::sendPostedEvents(nullptr,QEvent::LayoutRequest);
            auto *popupView=modifierType->view();const auto hoverPosition=popupView->visualRect(modifierType->model()->index(2,0)).center();
            QMouseEvent hover(QEvent::MouseMove,QPointF(hoverPosition),QPointF(popupView->viewport()->mapToGlobal(hoverPosition)),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(popupView->viewport(),&hover);
            if (!popupView->window()->grab().save(smokeOutput_+".dropdown-hover.png")) {qApp->exit(2);return;}
            modifierType->hidePopup();
            QStyleOptionButton buttonOption;buttonOption.initFrom(captureSettingsButton_);buttonOption.state|=QStyle::State_MouseOver;buttonOption.rect=captureSettingsButton_->rect();buttonOption.text=captureSettingsButton_->text();
            QPixmap hoverImage(captureSettingsButton_->size()*captureSettingsButton_->devicePixelRatioF());hoverImage.setDevicePixelRatio(captureSettingsButton_->devicePixelRatioF());hoverImage.fill(Qt::transparent);
            QPainter buttonPainter(&hoverImage);buttonPainter.setFont(captureSettingsButton_->font());captureSettingsButton_->style()->drawControl(QStyle::CE_PushButton,&buttonOption,&buttonPainter,captureSettingsButton_);buttonPainter.end();
            if (!hoverImage.save(smokeOutput_+".button-hover.png")) {qApp->exit(2);return;}
            QHelpEvent buttonTip(QEvent::ToolTip,captureSettingsButton_->rect().center(),captureSettingsButton_->mapToGlobal(captureSettingsButton_->rect().center()));
            QApplication::sendEvent(captureSettingsButton_,&buttonTip);
            for (auto *window:QApplication::topLevelWidgets()) if (window->windowType()==Qt::ToolTip)
                if (!window->grab().save(smokeOutput_+".button-tooltip.png")) {qApp->exit(2);return;}
            QToolTip::hideText();
            for (int g=0; g<3; ++g) {
                setTransformMode(TransformMode(g+1));
                for (int other=0; other<3; ++other) if (modeButtons_[other]->isChecked() != (other==g)) { qApp->exit(2); return; }
                if (!viewport_->grabFramebuffer().save(smokeOutput_+QString(".gizmo-%1.png").arg(g))) { qApp->exit(2); return; }
            }
            viewport_->setTransformMode(TransformMode::None);
            for (auto *button : modeButtons_) if (button->isChecked()) { qApp->exit(2); return; }
            for (int g=0; g<3; ++g) {
                toggleTransformMode(TransformMode(g+1));
                if (!modeButtons_[g]->isChecked()) { qApp->exit(2); return; }
                toggleTransformMode(TransformMode(g+1));
                if (viewport_->transformMode()!=TransformMode::None || modeButtons_[g]->isChecked()) { qApp->exit(2); return; }
            }
            const Transform captureTransform = project_.transform;
            if (findChild<QObject *>("projectToolbar")) { qApp->exit(2); return; }
            for (int g=0; g<3; ++g) {
                if (project_.spaces[g]!=CoordinateSpace::Global) { qApp->exit(2); return; }
                setTransformMode(TransformMode(g+1));
                for (int other=0; other<3; ++other) if (spaceButtons_[other]->isEnabled()!=(other==g)) { qApp->exit(2); return; }
                toggleCoordinateSpace(g);
                if (spaceButtons_[g]->isChecked() || viewport_->coordinateSpace(TransformMode(g+1))!=CoordinateSpace::Local) { qApp->exit(2); return; }
                toggleCoordinateSpace(g);
            }
            viewport_->setTransformMode(TransformMode::None);
            for (auto *button : spaceButtons_) if (button->isEnabled()) { qApp->exit(2); return; }
            applyCropPreset(1.5f);
            if (project_.crop().radius!=1.5f || project_.crop().height!=2.5f || project_.crop().transform.position!=QVector3D() || project_.crop().transform.scale!=QVector3D(1,1,1)) { qApp->exit(2); return; }
            project_.crop().transform.position = {1,2,3}; project_.crop().transform.rotation = {10,20,30}; project_.crop().transform.scale = {2,3,4};
            viewport_->setCrop(project_.crop()); applyCropPreset(1.0f);
            if (project_.crop().radius!=1.0f || project_.crop().height!=2.5f || project_.crop().transform.position!=QVector3D() || project_.crop().transform.rotation!=QVector3D() || project_.crop().transform.scale!=QVector3D(1,1,1)) { qApp->exit(2); return; }
            setTransformMode(TransformMode::Scale); fitCrop();
            if (viewport_->transformMode()!=TransformMode::Move || focusWidget()!=viewport_ || !viewport_->cropEditing()) { qApp->exit(2); return; }
            toggleTransformMode(TransformMode::Scale);
            if (!modeButtons_[2]->isChecked()) { qApp->exit(2); return; }
            setTransformMode(TransformMode::Move);
            editCrop(true);
            const double cropX = viewport_->displayedTransform().position.x()+0.2;
            transform_[0][0]->setValue(cropX); cropRadius_->setValue(project_.crop().radius*0.7);
            if (project_.transform.position!=captureTransform.position || std::abs(viewport_->displayedTransform().position.x()-cropX)>0.001) { qApp->exit(2); return; }
            viewport_->setViewPreset(ViewPreset::Front);
            if (!viewport_->grabFramebuffer().save(smokeOutput_+".crop()-edit.png")) { qApp->exit(2); return; }
            if (!grab().save(smokeOutput_+".crop()-edit.ui.png")) { qApp->exit(2); return; }
            cropShapeCombo_->setCurrentIndex(cropShapeCombo_->findData(int(CropShape::Box)));
            QMetaObject::invokeMethod(cropShapeCombo_,"activated",Qt::DirectConnection,Q_ARG(int,cropShapeCombo_->currentIndex()));
            if (project_.crop().shape!=CropShape::Box || !cropWidth_->isVisible() || cropRadius_->isVisible()) { qApp->exit(2); return; }
            if (!viewport_->grabFramebuffer().save(smokeOutput_+".box-edit.png")) { qApp->exit(2); return; }
            CaptureSettings options = project_.captureSettings; options.title = "Editor metadata smoke"; options.despill = false; options.uncompressed = false; options.tags = {"test","crop"};
            CaptureSettingsDialog metadataDialog(project_,presetStore_,this); metadataDialog.setSettings(options);
            if (metadataDialog.settings().json()!=options.json() || !metadataDialog.grab().save(smokeOutput_+".metadata.ui.png")) { qApp->exit(2); return; }
            project_.captureSettings = options;
            editCrop(false);
            if (!viewport_->grabFramebuffer().save(smokeOutput_+".crop()-preview.png")) { qApp->exit(2); return; }
            const Project snapshot = project_; QString presetPath,presetError;
            if (!presetStore_.save("Smoke setup",snapshot,&presetPath,&presetError,PresetScope::Editor)) { showError(presetError); return; }
            refreshPresets(presetPath);
            project_.transform = {}; project_.crop() = {}; viewport_->setTransform({}); viewport_->setCrop({});
            const QString asset = project_.asset; const double time = project_.time;
            loadSelectedPreset();
            if (project_.asset!=asset || project_.time!=time || project_.transform.position!=snapshot.transform.position ||
                project_.crop().shape!=snapshot.crop().shape || project_.crop().radius!=snapshot.crop().radius || project_.captureSettings.title!=snapshot.captureSettings.title || viewport_->cropEditing()) { qApp->exit(2); return; }
            setTransformMode(TransformMode::Rotate);
            if (!grab().save(smokeOutput_+".preset-loaded.ui.png")) { qApp->exit(2); return; }
            viewport_->setTransformMode(TransformMode::None);
            QString cropError;
            if (!project_.write(smokeOutput_+".vgsproj",&cropError)) { showError(cropError); return; }
            const auto selectedModifier=project_.selectedModifier;
            for (const auto &m:project_.modifiers) if (m.type==ModifierType::AnimateTransform || m.type==ModifierType::PurgeIsolated) {
                project_.selectedModifier=m.id;syncUi();auto *scroll=findChild<QScrollArea *>("toolsScrollArea");QWidget *panel=m.type==ModifierType::AnimateTransform ? static_cast<QWidget *>(animationProperties_) : isolationProperties_;scroll->ensureWidgetVisible(panel,0,12);
                if (!grab().save(smokeOutput_+(m.type==ModifierType::AnimateTransform ? ".animation.ui.png" : ".isolation.ui.png"))) {qApp->exit(2);return;}
            }
            project_.selectedModifier=selectedModifier;syncUi();
            qInfo("Viewport smoke test: %s, %dx%d, project roundtrip OK", qPrintable(info_.format), image.width(),image.height());
            if (!ok) { qApp->exit(2); return; }
            setWindowModified(false); smokeStage_ = 3;
            newProject(); openPath(smokeOutput_ + ".vgsproj");
        });
    }
    else if (smokeStage_ == 3) {
        if (project_.transform.position != QVector3D(0.2f,0.1f,0) || !project_.crop().enabled || viewport_->cropEditing() ||
            project_.camera.preset!=ViewPreset::Front || !project_.camera.orthographic) { qApp->exit(2); return; }
        qInfo("New project and reopen saved crop/orthographic view OK"); setWindowModified(false); qApp->exit(0);
    }
}
// After Cancel the export thread stops at its next check, which can be a moment away (a
// chunk being decoded): the window keeps painting meanwhile, saying so, instead of freezing.
static void waitForCanceledJob(QWidget *parent,QThread *job) {
    if (job->isFinished()) {job->wait();return;}
    QProgressDialog stopping(QObject::tr("Canceling export\u2026"),QString(),0,0,parent);
    stopping.setWindowTitle(QObject::tr("Export capture"));stopping.setWindowModality(Qt::ApplicationModal);stopping.setMinimumDuration(0);
    QObject::connect(job,&QThread::finished,&stopping,&QDialog::accept);
    if (!job->isFinished()) stopping.exec();
    job->wait();
}
// Where Export capture and Export task write, and how: a .vgs compressed or not (one
// extension: the header tells readers which), a MINT, or a numbered PLY sequence. The dialog
// offers the last format used. Empty when cancelled or refused.
QString MainWindow::chooseExportDestination(const QString &title,bool *uncompressed,bool *lossy) {
    const QString compressedFilter=tr("VGS capture (*.vgs)"),uncompressedFilter=tr("VGS capture, uncompressed: quicker to read, larger (*.vgs)");
    const QString lossyFilter=tr("VGS capture, lossy: under half the size, small visible loss (*.vgs)");
    const QString mintFilter=tr("Gracia MINT capture (*.mint)"),plyFilter=tr("3DGS frame sequence (*.ply)");
    const QString last=QFileInfo(settings_.value("Export/LastFile").toString()).suffix().toLower();
    const QString extension=last=="mint" || last=="ply" ? last : "vgs";
    const QString suggested=QDir(settings_.value("Export/Directory",QFileInfo(project_.asset).absolutePath()).toString()).filePath(QFileInfo(project_.asset).completeBaseName()+"_edited."+extension);
    QString selectedFilter=extension=="mint" ? mintFilter : extension=="ply" ? plyFilter : settings_.value("Export/Lossy",false).toBool() ? lossyFilter
                           : settings_.value("Export/Uncompressed",false).toBool() ? uncompressedFilter : compressedFilter;
    QString destination=QFileDialog::getSaveFileName(this,title,suggested,QStringList{compressedFilter,uncompressedFilter,lossyFilter,mintFilter,plyFilter}.join(";;"),&selectedFilter);
    if (destination.isEmpty()) return {};
    if (QFileInfo(destination).suffix().isEmpty()) destination+=selectedFilter==mintFilter ? ".mint" : selectedFilter==plyFilter ? ".ply" : ".vgs";
    const auto outputExtension=QFileInfo(destination).suffix().toLower();
    if (outputExtension!="vgs" && outputExtension!="mint" && outputExtension!="ply") {showError(tr("Select a .vgs, .mint or .ply destination."));return {};}
    *uncompressed=outputExtension=="vgs" && selectedFilter==uncompressedFilter;
    *lossy=outputExtension=="vgs" && selectedFilter==lossyFilter;
    if (outputExtension=="vgs") {settings_.setValue("Export/Uncompressed",*uncompressed);settings_.setValue("Export/Lossy",*lossy);}
    return destination;
}
void MainWindow::exportCapture() {
    if (!loaded_ || loading_) return;
    play(false);
    bool uncompressed=false,lossy=false;QString destination=chooseExportDestination(tr("Export capture"),&uncompressed,&lossy);
    if (destination.isEmpty()) return;
    const auto outputExtension=QFileInfo(destination).suffix().toLower();
    auto lease=ExportLease::tryAcquire();
    if (!lease) {showError(tr("An export is already running in the editor or task queue."));return;}
    Project snapshot=project_;snapshot.captureSettings.uncompressed=uncompressed;snapshot.captureSettings.lossy=lossy;
    const qint64 originalBytes=QFileInfo(snapshot.asset).size();const QByteArray thumbnail=outputExtension=="mint" || outputExtension=="ply" ? QByteArray() : thumbnailJpeg();
    QProgressDialog progress(tr("Preparing export"),tr("Cancel"),0,100,this);
    progress.setWindowTitle(tr("Export capture"));progress.setWindowModality(Qt::ApplicationModal);
    progress.setAutoClose(false);progress.setAutoReset(false);progress.setMinimumDuration(0);
    std::atomic_bool cancelled{false};QString failure;ExportResult result;
    connect(&progress,&QProgressDialog::canceled,&progress,[&] {cancelled=true;});
    auto *job=QThread::create([&] {
        try { result=exportCaptureFile(snapshot,destination,[&](int value,const QString &message) {
            if (cancelled) return false;
            QMetaObject::invokeMethod(&progress,[&,value,message] {progress.setValue(value);progress.setLabelText(message);},Qt::QueuedConnection);
            return !cancelled.load();
        },thumbnail); }
        catch (const std::exception &e) {failure=QString::fromUtf8(e.what());}
    });
    connect(job,&QThread::finished,&progress,&QDialog::accept);
    job->start();progress.exec();cancelled = cancelled || progress.wasCanceled();waitForCanceledJob(this,job);delete job;
    if (!failure.isEmpty()) {if (!cancelled) showError(failure);return;}
    settings_.setValue("Export/Directory",QFileInfo(destination).absolutePath());
    settings_.setValue("Export/LastFile",destination);
    settings_.setValue("CaptureSettings/Last",QJsonDocument(snapshot.captureSettings.json()).toJson(QJsonDocument::Compact));
    statusBar()->showMessage(tr("Exported %1 frames to %2").arg(result.frames).arg(destination),15000);
    QMessageBox::information(this,tr("Export complete"),tr("Saved %1\nOriginal size: %2 MB  \u00b7  Exported size: %3 MB\n%4 frames \u00b7 %5 Gaussian samples kept \u00b7 %6 cropped.\n\n%7")
        .arg(destination).arg(originalBytes/1000000.0,0,'f',2).arg((result.bytes ? double(result.bytes) : double(QFileInfo(destination).size()))/1000000.0,0,'f',2)
        .arg(result.frames).arg(result.kept).arg(result.removed).arg(result.notes.join("\n")));
}

// The output is chosen as for Export capture; the task is written beside it, named after it.
void MainWindow::exportTask() {
    if (!loaded_ || loading_) return;
    play(false);
    bool uncompressed=false,lossy=false;const QString destination=chooseExportDestination(tr("Export task: choose the output"),&uncompressed,&lossy);
    if (destination.isEmpty()) return;
    ExportTask task;task.output=QFileInfo(destination).absoluteFilePath();task.project=project_;task.project.captureSettings.uncompressed=uncompressed;task.project.captureSettings.lossy=lossy;
    task.path=exportTaskPath(destination);
    task.frames=exportFrameCount(project_,info_.fps);
    if (QFileInfo(destination).suffix().compare("mint",Qt::CaseInsensitive)!=0 && QFileInfo(destination).suffix().compare("ply",Qt::CaseInsensitive)!=0) task.thumbnail=thumbnailJpeg();
    const QString problem=checkExportTask(task);
    if (!problem.isEmpty()) {showError(problem);return;}
    QString error;if (!writeExportTask(task,&error)) {showError(error);return;}
    settings_.setValue("Export/Directory",QFileInfo(destination).absolutePath());settings_.setValue("Tasks/Directory",QFileInfo(task.path).absolutePath());
    statusBar()->showMessage(tr("Task saved: %1 (%2 frames to %3)").arg(QDir::toNativeSeparators(task.path)).arg(task.frames).arg(QFileInfo(destination).fileName()),15000);
}
void MainWindow::processTasks() {
    play(false);
    auto *dialog=new TaskQueueDialog(this);dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->show();
}
void MainWindow::exportFrame() {
    if (!loaded_ || loading_) return;
    play(false);
    const int frame=currentFrame();
    const QString suggested=QDir(settings_.value("Export/PlyDirectory",settings_.value("Export/Directory",QFileInfo(project_.asset).absolutePath())).toString())
        .filePath(QString("%1_%2.ply").arg(QFileInfo(project_.asset).completeBaseName()).arg(frame,6,10,QChar('0')));
    QString destination=QFileDialog::getSaveFileName(this,tr("Export current frame as PLY"),suggested,tr("Gaussian splat (*.ply)"));
    if (destination.isEmpty()) return;
    if (QFileInfo(destination).suffix().compare("ply",Qt::CaseInsensitive)!=0) destination+=".ply";
    auto lease=ExportLease::tryAcquire();
    if (!lease) {showError(tr("An export is already running in the editor or task queue."));return;}
    const Project snapshot=project_;const double seconds=project_.time;
    QProgressDialog progress(tr("Preparing export"),tr("Cancel"),0,100,this);
    progress.setWindowTitle(tr("Export current frame"));progress.setWindowModality(Qt::ApplicationModal);
    progress.setAutoClose(false);progress.setAutoReset(false);progress.setMinimumDuration(400);
    std::atomic_bool cancelled{false};QString failure;ExportResult result;
    connect(&progress,&QProgressDialog::canceled,&progress,[&] {cancelled=true;});
    auto *job=QThread::create([&] {
        try { result=exportFramePly(snapshot,seconds,destination,[&](int value,const QString &message) {
            QMetaObject::invokeMethod(&progress,[&,value,message] {progress.setValue(value);progress.setLabelText(message);},Qt::QueuedConnection);
            return !cancelled.load();
        }); }
        catch (const std::exception &e) {failure=QString::fromUtf8(e.what());}
    });
    connect(job,&QThread::finished,&progress,&QDialog::accept);
    job->start();progress.exec();cancelled = cancelled || progress.wasCanceled();waitForCanceledJob(this,job);delete job;
    if (!failure.isEmpty()) {if (!cancelled) showError(failure);return;}
    settings_.setValue("Export/PlyDirectory",QFileInfo(destination).absolutePath());
    statusBar()->showMessage(tr("Frame %1 saved to %2: %3 Gaussians, %4 removed by modifiers.").arg(frame).arg(destination).arg(result.kept).arg(result.removed),15000);
}
// The viewport as an export's thumbnail: the scene alone, its centre square, 256 px, JPEG.
QByteArray MainWindow::thumbnailJpeg() {
    const QImage image=viewport_->cleanImage(256);QByteArray bytes;QBuffer buffer(&bytes);
    if (image.isNull() || !buffer.open(QIODevice::WriteOnly) || !image.save(&buffer,"JPG",88)) return {};
    return bytes;
}
void MainWindow::estimateExport() {
    if (!loaded_ || loading_) return;
    auto lease=ExportLease::tryAcquire();
    if (!lease) {showError(tr("An export is already running in the editor or task queue."));return;}
    play(false);const Project snapshot=project_;const QByteArray thumbnail=thumbnailJpeg();
    QProgressDialog progress(tr("Estimating export size"),tr("Cancel"),0,100,this);
    progress.setWindowTitle(tr("Estimate export size"));progress.setWindowModality(Qt::ApplicationModal);progress.setAutoClose(false);progress.setAutoReset(false);progress.setMinimumDuration(0);
    std::atomic_bool cancelled{false};QString failure;ExportEstimate estimate;
    connect(&progress,&QProgressDialog::canceled,&progress,[&] {cancelled=true;});
    auto *job=QThread::create([&] {
        try {estimate=estimateExportSize(snapshot,[&](int value,const QString &message) {
            if (cancelled) return false;
            QMetaObject::invokeMethod(&progress,[&,value,message] {progress.setValue(value);progress.setLabelText(message);},Qt::QueuedConnection);
            return !cancelled.load();},thumbnail);}
        catch (const std::exception &e) {failure=QString::fromUtf8(e.what());}
    });
    QEventLoop loop;connect(job,&QThread::finished,&loop,&QEventLoop::quit);job->start();loop.exec();job->wait();delete job;progress.close();
    if (cancelled) return;
    if (!failure.isEmpty()) {showError(failure);return;}
    auto streams=[&](double mbps) {return estimate.peakMbps<=mbps*0.8 ? tr("plays without waiting") : estimate.averageMbps<=mbps*0.8 ? tr("plays, with short waits at the heaviest moments") : tr("needs to download ahead");};
    QMessageBox::information(this,tr("Estimate export size"),
        tr("%1 export of %2 s:\nabout %3 MB (%4)\n\nData rate: %5 Mbit/s on average, %6 Mbit/s at the heaviest chunk.\n\nStreaming at 10 Mbit/s: %7.\nAt 25 Mbit/s: %8.\nAt 50 Mbit/s: %9.")
            .arg(".vgs").arg(estimate.seconds,0,'f',1).arg(estimate.bytes/1e6,0,'f',1)
            .arg(estimate.exact ? tr("exact: the whole range was exported") : tr("extrapolated from %1 one-second windows").arg(estimate.windows))
            .arg(estimate.averageMbps,0,'f',1).arg(estimate.peakMbps,0,'f',1).arg(streams(10),streams(25),streams(50)));
}
void MainWindow::exportImage() {
    QString path = QFileDialog::getSaveFileName(this,tr("Export image"),history_.savePath("Image",QFileInfo(project_.asset).completeBaseName()+".png"),tr("PNG image (*.png)"));
    if (path.isEmpty()) return;
    if (!path.endsWith(".png",Qt::CaseInsensitive)) path += ".png";
    if (!viewport_->grabFramebuffer().save(path)) { showError(tr("Could not save the image.")); return; }
    history_.rememberImage(path); statusBar()->showMessage(tr("Image saved."),3000);
}
void MainWindow::showError(const QString &message) {
    reportOperationError(message,remoteCommand_);
}
void MainWindow::reportOperationError(const QString &message, bool remote) {
    if (remote) {automationError_=message;statusBar()->showMessage(message,10000);return;}
    if (!smokeOutput_.isEmpty()) { qCritical("%s",qPrintable(message)); setWindowModified(false); qApp->exit(2); }
    else QMessageBox::critical(this,tr("VGS Editor"),message);
}
void MainWindow::smokeTest(const QString &path, const QString &output) {
    smokeOutput_ = output; openPath(path);
    QTimer::singleShot(60000,this,[] { qCritical("Smoke test timed out"); qApp->exit(3); });
}
void MainWindow::closeEvent(QCloseEvent *event) {
    if (cachePreparing_) {worker_->cancelPrecalculate(cacheRequest_);event->ignore();QTimer::singleShot(100,this,[this] {close();});return;}
    const auto pendingEdits=QJsonDocument(project_.json(projectPath_)).toJson(QJsonDocument::Compact);
    if (!closePending_ || approvedCloseEdits_!=pendingEdits || approvedCloseProject_!=projectPath_) {
        if (!canDiscard()) {closePending_=false;emit closeAborted();event->ignore();return;}
        approvedCloseEdits_=QJsonDocument(project_.json(projectPath_)).toJson(QJsonDocument::Compact);approvedCloseProject_=projectPath_;
    }
    bool stoppingQueue=false;
    for (auto *queue:findChildren<TaskQueueDialog *>()) if (queue->running()) {queue->close();stoppingQueue=true;}
    if (stoppingQueue) {closePending_=true;event->ignore();QTimer::singleShot(100,this,[this] {close();});return;}
    if (mcpCloseHandler_) {
        const auto result=mcpCloseHandler_();
        if (result!=EditorCloseResult::Ready) {
            closePending_=result==EditorCloseResult::Waiting;
            if (!closePending_) emit closeAborted();
            event->ignore();return;
        }
    }
    settings_.setValue("geometry",saveGeometry()); settings_.setValue("windowState",saveState()); settings_.setValue("Interface/TimelineSplit",timelineSplit_->saveState()); settings_.sync();
    discardAutosave(); event->accept();
}
void MainWindow::dragEnterEvent(QDragEnterEvent *event) {
    if (event->mimeData()->hasUrls() && event->mimeData()->urls().size() == 1 && event->mimeData()->urls().first().isLocalFile()) event->acceptProposedAction();
}
void MainWindow::dropEvent(QDropEvent *event) {
    if (!event->mimeData()->urls().isEmpty()) openPath(event->mimeData()->urls().first().toLocalFile());
}
Project MainWindow::defaultProject() const {
    Project p;
    p.crop().enabled=true;
    const auto last = QJsonDocument::fromJson(settings_.value("CaptureSettings/Last").toByteArray()); QString error;
    if (last.isObject()) CaptureSettings::fromJson(last.object(),&p.captureSettings,&error);
    p.captureSettings.despill=false; // despill is a Colour modifier's now
    p.pointSize = std::clamp(settings_.value("Display/PointSize",5).toDouble(),1.0,12.0);
    p.grid = settings_.value("Display/Grid",true).toBool();
    p.axes = settings_.value("Display/Axes",false).toBool();
    p.frontMarker = settings_.value("Display/FrontMarker",true).toBool();
    p.loop = settings_.value("Playback/Loop",true).toBool();
    p.speed = std::clamp(settings_.value("Playback/Speed",1).toDouble(),0.1,4.0);
    return p;
}
void MainWindow::setTransformMode(TransformMode mode) {
    if (!loaded_ || loading_) return;
    viewport_->setTransformMode(mode);
}
void MainWindow::toggleTransformMode(TransformMode mode) {
    if (!loaded_ || loading_) return;
    if (project_.modifier() && project_.modifier()->type==ModifierType::AnimateTransform && !project_.modifier()->enabled) return;
    viewport_->toggleTransformMode(mode);
    syncTransformButtons();viewport_->setFocus(Qt::OtherFocusReason);
}
void MainWindow::activateTransformShortcut(TransformMode mode) {
    if (!loaded_ || loading_ || mode==TransformMode::None) return;
    if (project_.modifier() && project_.modifier()->type==ModifierType::AnimateTransform && !project_.modifier()->enabled) return;
    const auto previous=viewport_->chosenCoordinateSpace(mode);viewport_->activateTransformShortcut(mode);
    const auto space=viewport_->chosenCoordinateSpace(mode);project_.spaces[int(mode)-1]=space;
    syncUi();if (previous!=space) dirty();viewport_->setFocus(Qt::OtherFocusReason);
}
void MainWindow::toggleCoordinateSpace(int group) {
    if (!loaded_ || loading_ || (group==2 && viewport_->cropEditing())) return;
    if (viewport_->transformMode()!=TransformMode(group+1)) return;
    const auto space = project_.spaces[group]==CoordinateSpace::Global ? CoordinateSpace::Local : CoordinateSpace::Global;
    viewport_->setCoordinateSpace(TransformMode(group+1),space); project_.spaces[group] = space;
    syncUi(); dirty(); viewport_->setFocus(Qt::OtherFocusReason);
}
void MainWindow::resetTransform() {
    if (!loaded_ || loading_) return;
    if (project_.modifier() && project_.modifier()->type==ModifierType::AnimateTransform && !project_.modifier()->enabled) return;
    viewport_->setTransformMode(TransformMode::None);
    if (viewport_->cropEditing()) { project_.crop().transform = {}; keyCrop(); viewport_->setCrop(project_.crop()); }
    else if (project_.modifier() && project_.modifier()->type==ModifierType::AnimateTransform) project_.modifier()->animation.setKey(int(std::round(project_.time*info_.fps)),{});
    else { project_.transform = {}; viewport_->setTransform(project_.transform); }
    syncUi(); dirty(); viewport_->setFocus(Qt::OtherFocusReason);
}
void MainWindow::refreshPresets(const QString &requestedPath) {
    if (!presetCombo_) return;
    const QString selected = requestedPath;
    QSignalBlocker blocker(presetCombo_); presetCombo_->clear(); presetCombo_->addItem(tr("Load preset…"),QString());
    for (const auto &entry : presetStore_.list()) {
        presetCombo_->addItem(entry.name,entry.path);
        if (entry.system) presetCombo_->setItemData(presetCombo_->count()-1,tr("Built-in preset, shipped with the editor."),Qt::ToolTipRole);
    }
    const int index = presetCombo_->findData(selected); presetCombo_->setCurrentIndex(index>=0 ? index : 0);
    presetCombo_->setEnabled(loaded_ && !loading_ && presetCombo_->count()>1);
}
void MainWindow::savePreset() {
    if (!loaded_ || loading_) return;
    play(false); bool accepted = false;
    const QString initial = presetCombo_->currentIndex()>0 ? presetCombo_->currentText() : QFileInfo(project_.asset).completeBaseName();
    const QString name = QInputDialog::getText(this,tr("Save preset"),tr("Preset name:"),QLineEdit::Normal,initial,&accepted).trimmed();
    if (!accepted) { viewport_->setFocus(); return; }
    for (const auto &entry : presetStore_.list()) if (entry.name.compare(name,Qt::CaseInsensitive)==0) {
        const QString question = entry.system ? tr("'%1' is a built-in preset. Save yours with that name? It takes the built-in one's place in the list; the built-in one is kept.").arg(entry.name)
                                              : tr("A preset named '%1' already exists. Replace it?").arg(entry.name);
        if (QMessageBox::question(this,tr("Replace preset"),question,QMessageBox::Yes | QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        break;
    }
    project_.camera = viewport_->camera(); QString path,error;
    if (!presetStore_.save(name,project_,&path,&error,PresetScope::Editor)) { showError(error); return; }
    refreshPresets(path);
    statusBar()->showMessage(tr("Preset saved: %1").arg(name),5000); viewport_->setFocus();
}
void MainWindow::applyPresetSettings(const Project &settings) {
    play(false); viewport_->setTransformMode(TransformMode::None); viewport_->setCropEditing(false);
    project_.transform = settings.transform; project_.modifiers=settings.modifiers;project_.selectedModifier=settings.selectedModifier; project_.camera = viewport_->camera();
    project_.speed = settings.speed; project_.loop = settings.loop;
    for (int g=0; g<3; ++g) { project_.spaces[g] = settings.spaces[g]; viewport_->setCoordinateSpace(TransformMode(g+1),settings.spaces[g]); }
    viewport_->setTransform(project_.transform); viewport_->setCrop(project_.crop());
    syncUi(); dirty(); viewport_->setFocus();
}
void MainWindow::editCaptureSettings() {
    if (!loaded_ || loading_) return;
    play(false); CaptureSettingsDialog dialog(project_,presetStore_,this);
    if (dialog.exec()==QDialog::Accepted) {
        applyCaptureSettings(dialog.settings());
        settings_.setValue("CaptureSettings/Last",QJsonDocument(project_.captureSettings.json()).toJson(QJsonDocument::Compact)); settings_.sync(); dirty();
        requestFrame();
    }
    refreshPresets(); viewport_->setFocus();
}
void MainWindow::syncPlyTiming() {
    if (project_.plySequence.empty()) return;
    info_.fps=project_.captureSettings.plyFps;info_.duration=info_.frames/info_.fps;info_.chunkBoundaries.clear();
    for (int start:project_.plySequence.chunks) if (start>0) info_.chunkBoundaries.append(start/info_.fps);
    QVector<double> boundaries;for (double start:info_.chunkBoundaries) boundaries.append(start*info_.fps);
    slider_->setChunkBoundaries(boundaries);modifierPanel_->setChunks(boundaries);
}
void MainWindow::applyCaptureSettings(const CaptureSettings &settings) {
    if (!project_.plySequence.empty()) {
        const double ratio=info_.fps/settings.plyFps;project_.time*=ratio;project_.in*=ratio;project_.out*=ratio;
        if (settings.plyRowOffset!=project_.captureSettings.plyRowOffset) {
            // The mapping changes record IDs. Clearing picks is part of this undoable
            // edit; Undo restores both the old source mapping and its picks.
            project_.plySequence.rowOffset=settings.plyRowOffset;
            project_.plySequence.chunks.clear();
            for (auto &m:project_.modifiers) if (m.type==ModifierType::Erase) m.erased.clear();
            statusBar()->showMessage(tr("Reindexing PLY identities; Erase picks cleared."),5000);
        }
    }
    project_.captureSettings=settings;syncPlyTiming();syncUi();
}
void MainWindow::loadSelectedPreset() {
    if (!loaded_ || loading_) return;
    const QString path = presetCombo_->currentData().toString(); if (path.isEmpty()) return;
    EditorPreset preset; QString error;
    if (!presetStore_.read(path,PresetScope::Editor,&preset,&error)) { showError(error); return; }
    applyPresetSettings(preset.settings);
    // A preset carries the capture's transform, so what it restores can land off screen -
    // or arrive while the camera is still framing whatever was there before. Framing it is
    // the same action the Focus button runs; the view angle is left alone, only where the
    // camera looks and how far away it sits.
    fitCurrentTarget();
    statusBar()->showMessage(tr("Preset loaded: %1").arg(preset.name),5000);
}
void MainWindow::openPresetFolder() {
    QString error;
    if (!presetStore_.ensureDirectory(&error)) { showError(error); return; }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(presetStore_.directory()))) showError(tr("Could not open the presets folder."));
}
void MainWindow::changeEvent(QEvent *event) {
    QMainWindow::changeEvent(event);
    if (event->type()==QEvent::ActivationChange && isActiveWindow() && presetCombo_) refreshPresets();
}
void MainWindow::clearCrop() {
    if (!loaded_ || loading_ || !project_.modifier() || project_.modifier()->type!=ModifierType::Crop) return;
    viewport_->setCropEditing(false);project_.modifier()->enabled=false;project_.crop().enabled=false;viewport_->setCrop(project_.crop());
    syncUi(); dirty(); viewport_->setFocus(Qt::OtherFocusReason);
}
void MainWindow::applyCropPreset(float radius) {
    if (!loaded_ || loading_ || !project_.modifier() || project_.modifier()->type!=ModifierType::Crop) return;
    project_.modifier()->enabled=true;
    viewport_->setTransformMode(TransformMode::None); viewport_->setCropEditing(false);
    const auto shape = project_.crop().shape;
    project_.crop() = {}; project_.crop().shape = shape; project_.crop().enabled = true; project_.crop().radius = project_.crop().radiusZ = radius; project_.crop().height = 2.5f;
    project_.crop().width = project_.crop().depth = 2*radius;
    keyCrop(); viewport_->setCrop(project_.crop()); viewport_->setCropEditing(true); viewport_->setTransformMode(TransformMode::Move);
    syncUi(); dirty(); viewport_->setFocus(Qt::OtherFocusReason);
}
void MainWindow::syncTransformFields() {
    const bool wasSyncing = syncing_; syncing_ = true;
    const auto target = viewport_->displayedTransform();
    const QVector3D values[] = {target.position,target.rotation,target.scale};
    for (int g=0; g<3; ++g) for (int a=0; a<3; ++a) transform_[g][a]->setValue(values[g][a]);
    syncing_ = wasSyncing;
}
void MainWindow::fitCrop() {
    if (!loaded_ || loading_ || !project_.modifier() || project_.modifier()->type!=ModifierType::Crop) return;
    project_.modifier()->enabled=true;
    viewport_->setTransformMode(TransformMode::None); viewport_->setCropEditing(false);
    const auto shape = project_.crop().shape; project_.crop() = {}; project_.crop().shape = shape; project_.crop().enabled = true;
    QVector3D minimum(1e30f,1e30f,1e30f),maximum(-1e30f,-1e30f,-1e30f);
    for (int i=0; i<8; ++i) {
        const auto p = project_.transformAtFrame(std::round(project_.time*info_.fps)).matrix().map(QVector3D((i&1)?info_.maximum.x():info_.minimum.x(),(i&2)?info_.maximum.y():info_.minimum.y(),(i&4)?info_.maximum.z():info_.minimum.z()));
        for (int a=0; a<3; ++a) { minimum[a] = std::min(minimum[a],p[a]); maximum[a] = std::max(maximum[a],p[a]); }
    }
    project_.crop().transform.position = (minimum+maximum)*0.5f;
    project_.crop().transform.position.setY(minimum.y());
    const auto extent = maximum-minimum;
    // The ellipse through the corners of the capture's footprint: each semi-axis is the
    // half-extent times sqrt(2), with the same 2% margin as the other dimensions.
    project_.crop().radius = std::clamp(extent.x()*0.5f*std::sqrt(2.0f)*1.02f,0.0001f,1e6f);
    project_.crop().radiusZ = std::clamp(extent.z()*0.5f*std::sqrt(2.0f)*1.02f,0.0001f,1e6f);
    project_.crop().height = std::clamp(extent.y()*1.02f,0.0001f,1e6f);
    project_.crop().width = std::clamp(extent.x()*1.02f,0.0001f,1e6f); project_.crop().depth = std::clamp(extent.z()*1.02f,0.0001f,1e6f);
    keyCrop(); viewport_->setCrop(project_.crop()); viewport_->setCropEditing(true); viewport_->setTransformMode(TransformMode::Move);
    syncUi(); dirty(); viewport_->setFocus(Qt::OtherFocusReason);
}
void MainWindow::editCrop(bool editing) {
    if (!loaded_ || loading_) return;
    if (!project_.modifier() || project_.modifier()->type!=ModifierType::Crop) return;
    if (editing && !project_.crop().enabled && project_.modifier()->enabled) { fitCrop(); return; }
    if (!editing) viewport_->setTransformMode(TransformMode::None);
    viewport_->setCrop(project_.crop());viewport_->setCropEditing(editing);
    if (editing && viewport_->transformMode()==TransformMode::None) viewport_->setTransformMode(TransformMode::Move);
    syncUi();
    viewport_->setFocus(Qt::OtherFocusReason);
}
void MainWindow::fitCurrentTarget() {
    if (!loaded_) return;
    if (!viewport_->focusVisible()) statusBar()->showMessage(tr("Nothing visible to focus."),5000);
}
void MainWindow::syncTransformButtons() {
    transformModes_->setExclusive(false);
    for (int g=0; g<3; ++g) {
        const bool active = viewport_->transformMode()==TransformMode(g+1);
        QSignalBlocker modeBlocker(modeButtons_[g]);QSignalBlocker spaceBlocker(spaceButtons_[g]);
        // A crop is scaled in its own axes only, so that reference space is not a choice.
        modeButtons_[g]->setChecked(active); spaceButtons_[g]->setEnabled(active && loaded_ && !loading_ && !(g==2 && viewport_->cropEditing()));
    }
    transformModes_->setExclusive(true);
}
void MainWindow::updateRecentMenu() {
    recentMenu_->clear();
    const QStringList files = history_.recent();
    recentMenu_->setEnabled(!files.isEmpty());
    int index = 0;
    for (const QString &path : files) {
        auto *action = recentMenu_->addAction(QString("%1 %2").arg(++index).arg(QFileInfo(path).fileName().replace('&',"&&")));
        action->setToolTip(QDir::toNativeSeparators(path)); action->setStatusTip(QDir::toNativeSeparators(path));
        connect(action,&QAction::triggered,this,[this,path] {
            if (!QFileInfo::exists(path)) {
                QMessageBox::warning(this,tr("File not found"),tr("The file no longer exists:\n%1").arg(QDir::toNativeSeparators(path)));
                return;
            }
            openPath(path);
        });
    }
    if (files.isEmpty()) return;
    recentMenu_->addSeparator();
    recentMenu_->addAction(tr("Clear recent"),this,[this] { history_.clearRecent(); updateRecentMenu(); });
}
