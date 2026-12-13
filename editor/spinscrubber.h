// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
#pragma once
#include <QObject>
#include <QAbstractSpinBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QFormLayout>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QCursor>
#include <functional>
#include <cmath>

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
