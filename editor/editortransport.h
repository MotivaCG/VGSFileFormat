// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
#pragma once
#include <QStyle>
#include <QIcon>
#include <QPainter>

inline QIcon transportIcon(QStyle *style,QStyle::StandardPixmap symbol,const QColor &colour = QColor("#eeeeee")) {
    QIcon icon;
    for (auto mode : {QIcon::Normal,QIcon::Disabled}) {
        QPixmap pixmap = style->standardIcon(symbol).pixmap(24,24);
        QPainter painter(&pixmap); painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(pixmap.rect(),mode==QIcon::Disabled ? QColor("#777777") : colour); painter.end();
        icon.addPixmap(pixmap,mode);
    }
    return icon;
}
