import QtQuick
import QtQuick.Controls
import QtQuick.Window
import IgittStyle as Styles
import Cache

// A formula of a note shown large ($$, ```math), drawn as SVG: sharp
// however far the canvas zooms, and no wider than the note.
Item {
    id: block

    required property var segment
    readonly property real natural: segment.width || 0

    implicitHeight: picture.height + 4
    implicitWidth: natural

    Image {
        id: picture
        // In the middle, as in print
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        anchors.topMargin: 2
        width: Math.min(block.width, block.natural)
        height: block.natural > 0 ? width * block.segment.height / block.natural : 0
        source: block.segment.url || ""
        // Drawn for the zoom the canvas is at, and the screen
        sourceSize: Qt.size(Math.ceil(width * Theme.iconZoom * Screen.devicePixelRatio),
                            Math.ceil(height * Theme.iconZoom * Screen.devicePixelRatio))
        smooth: true
        mipmap: true
        fillMode: Image.PreserveAspectFit

        Rectangle { // see Redacted.qml: the shape stays, not what it says
            anchors.fill: parent
            visible: Theme.redacting
            radius: Theme.radius
            color: Styles.Primitives.alpha(Theme.textMuted, 0.25)
        }
    }

    // What wasn't understood in a formula
    Label {
        anchors.top: picture.bottom
        anchors.horizontalCenter: parent.horizontalCenter
        visible: (block.segment.error || "") !== ""
        text: qsTr("Not known: %1").arg(block.segment.error || "")
        font.pixelSize: Styles.Primitives.fontSize.small
        color: Theme.textMuted
    }
}
