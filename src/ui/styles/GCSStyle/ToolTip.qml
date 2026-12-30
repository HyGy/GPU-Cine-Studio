// Adapted from Qt's Fusion style (QtQuick/Controls/Fusion/ToolTip.qml,
// Copyright (C) 2017 The Qt Company Ltd., SPDX-License-Identifier:
// LicenseRef-Qt-Commercial OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only).
// The one difference is the width: Fusion takes the implicit width of a wrapping
// Text, and for a text of several lines that is the length of all of them in one.

import QtQuick
import QtQuick.Templates as T

T.ToolTip {
    id: control

    readonly property real longestLine: {
        var lines = text.split("\n"), w = 0
        for (var i = 0; i < lines.length; i++) w = Math.max(w, metrics.advanceWidth(lines[i]))
        return Math.ceil(w) + 1
    }

    x: parent ? (parent.width - implicitWidth) / 2 : 0
    y: -implicitHeight - 3

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            (text === "" ? contentWidth : Math.min(longestLine, 560)) + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             contentHeight + topPadding + bottomPadding)

    margins: 6
    padding: 6

    closePolicy: T.Popup.CloseOnEscape | T.Popup.CloseOnPressOutsideParent | T.Popup.CloseOnReleaseOutsideParent

    FontMetrics { id: metrics; font: control.font }

    contentItem: Text {
        text: control.text
        font: control.font
        wrapMode: Text.Wrap
        color: control.palette.toolTipText
    }

    background: Rectangle {
        color: control.palette.toolTipBase
        border.color: control.palette.toolTipText
    }
}
