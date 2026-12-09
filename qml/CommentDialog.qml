import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import IgittStyle as Styles
import Cache

// A comment on a Jira issue, written in Markdown and posted as Jira's
// markup. Closes once Jira has it; says why if it doesn't.
Dialog {
    id: dialog

    required property Item canvas
    property string url
    property bool sending: false
    property string error

    function show(url) {
        dialog.url = url
        text.text = ""
        error = ""
        sending = false
        open()
        text.forceActiveFocus()
    }
    function post() {
        if (sending || text.text.trim() === "")
            return
        sending = true
        error = ""
        Links.commentOnIssue(url, text.text)
    }

    title: qsTr("Comment on %1").arg(Links.issueKey(url))
    modal: true
    closeButton: true
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: 520

    Connections {
        target: Links
        function onIssueDone(what, url, ok, message) {
            if (what !== "comment" || url !== dialog.url || !dialog.sending)
                return
            dialog.sending = false
            if (ok) {
                dialog.close()
                dialog.canvas.showMessage(qsTr("Commented on %1").arg(Links.issueKey(url)))
            } else {
                dialog.error = qsTr("Jira didn't take the comment: %1").arg(message)
            }
        }
    }

    ColumnLayout {
        width: parent.width
        spacing: Styles.Primitives.spacing.sp100

        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: 180
            TextArea {
                id: text
                placeholderText: qsTr("Markdown: **bold**, `code`, lists and links become Jira's own")
                wrapMode: TextEdit.Wrap
                enabled: !dialog.sending
                Keys.onPressed: (event) => {
                    if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                            && (event.modifiers & Qt.ControlModifier)) {
                        dialog.post()
                        event.accepted = true
                    }
                }
            }
        }
        Label {
            Layout.fillWidth: true
            visible: dialog.error !== ""
            text: dialog.error
            wrapMode: Text.Wrap
            color: Theme.s.danger_default
        }
        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            Button {
                text: qsTr("Cancel")
                onClicked: dialog.close()
            }
            Button {
                text: dialog.sending ? qsTr("Posting…") : qsTr("Post")
                highlighted: true
                enabled: !dialog.sending && text.text.trim() !== ""
                onClicked: dialog.post()
                ToolTip.visible: hovered
                ToolTip.delay: 500
                ToolTip.text: Theme.keys("Ctrl+Enter")
            }
        }
    }
}
