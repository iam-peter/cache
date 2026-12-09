import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import IgittStyle as Styles
import Cache

// A new Jira issue from a note: its title the summary, the rest the
// description (as Jira's markup). Once created, the issue's card goes
// beside the note, connected to it; the note stays, with what Jira
// can't take (its pictures and files).
Dialog {
    id: dialog

    required property Item canvas
    property string noteId
    property var types: []
    property bool loadingTypes: false
    property bool sending: false
    property string error
    readonly property string site: siteBox.currentText
    readonly property string project: projectBox.editText.trim().toUpperCase()
    // The kinds asked for last, to know which answer is the one wanted
    property string typesFor
    // The site each project's issues at hand are on: {IDS5: "x.atlassian.net"}
    property var projectSites: ({})
    // The site of the project typed or picked, if known
    function siteForProject() {
        const site = projectSites[project]
        const i = site ? siteBox.model.indexOf(site) : -1
        if (i >= 0)
            siteBox.currentIndex = i
    }

    function show(noteId) {
        const note = Board.getById(noteId)
        if (!note.id)
            return
        dialog.noteId = noteId
        error = ""
        sending = false
        const lines = (note.text || "").split("\n")
        const first = lines.findIndex(l => l.trim() !== "")
        const heading = first >= 0 ? lines[first].replace(/^#+\s*/, "").trim() : ""
        summary.text = heading
        description.text = first >= 0 ? lines.slice(first + 1).join("\n").trim() : ""
        // The projects of the issues at hand: on the board, then assigned
        const urls = []
        for (let row = 0; row < Board.count; ++row) {
            const it = Board.get(row)
            if (it.type === "link")
                urls.push(it.text)
        }
        for (const r of Links.assigned)
            urls.push(r.url)
        const sites = {}
        for (const url of urls) {
            const key = Links.issueKey(url)
            const host = (url.match(/^https?:\/\/([^\/?#]+)/) || [])[1]
            if (key !== "" && host && !sites[key.split("-")[0]])
                sites[key.split("-")[0]] = host
        }
        projectSites = sites
        projectBox.model = Links.projectsOf(urls)
        siteBox.model = Links.issueSites()
        projectBox.editText = projectBox.model.length > 0 ? projectBox.model[0] : ""
        siteForProject()
        askTypes()
        open()
        summary.forceActiveFocus()
    }
    function askTypes() {
        types = []
        if (site === "" || project === "")
            return
        loadingTypes = true
        typesFor = site + " " + project
        Links.issueTypes(site, project)
    }
    function create() {
        if (sending || summary.text.trim() === "" || typeBox.currentIndex < 0)
            return
        sending = true
        error = ""
        Links.createIssue(site, project, types[typeBox.currentIndex].id, summary.text.trim(), description.text)
    }

    title: qsTr("New Jira issue from the note")
    modal: true
    closeButton: true
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: 560

    Timer {
        id: typesSoon
        interval: 500
        onTriggered: {
            dialog.siteForProject()
            dialog.askTypes()
        }
    }
    Connections {
        target: Links
        function onIssueDone(what, url, ok, message, value) {
            if (what === "types" && url === dialog.typesFor) {
                dialog.loadingTypes = false
                dialog.types = ok ? value : []
                // A bug, if the project has them
                const bug = dialog.types.findIndex(t => /bug/i.test(t.name))
                typeBox.currentIndex = bug >= 0 ? bug : dialog.types.length > 0 ? 0 : -1
                dialog.error = ok ? "" : qsTr("Couldn't ask %1 about %2: %3").arg(dialog.site, dialog.project, message)
            } else if (what === "create" && dialog.sending) {
                dialog.sending = false
                if (!ok) {
                    dialog.error = qsTr("Jira didn't create it: %1").arg(message)
                    return
                }
                dialog.close()
                dialog.canvas.addIssueBeside(dialog.noteId, value)
                dialog.canvas.showMessage(qsTr("Created %1").arg(message))
            }
        }
    }

    GridLayout {
        width: parent.width
        columns: 2
        columnSpacing: Styles.Primitives.spacing.sp150
        rowSpacing: Styles.Primitives.spacing.sp100

        Label { text: qsTr("Site") }
        ComboBox {
            id: siteBox
            Layout.fillWidth: true
            enabled: !dialog.sending
            onActivated: dialog.askTypes()
        }
        Label { text: qsTr("Project") }
        ComboBox {
            id: projectBox
            Layout.fillWidth: true
            editable: true
            enabled: !dialog.sending
            onActivated: {
                dialog.siteForProject()
                dialog.askTypes()
            }
            onEditTextChanged: if (dialog.opened) typesSoon.restart()
        }
        Label { text: qsTr("Type") }
        ComboBox {
            id: typeBox
            Layout.fillWidth: true
            enabled: !dialog.sending && dialog.types.length > 0
            model: dialog.types.map(t => t.name)
            displayText: dialog.loadingTypes ? qsTr("Asking Jira…") : currentIndex < 0 ? qsTr("Pick a project") : currentText
        }
        Label { text: qsTr("Summary") }
        TextField {
            id: summary
            Layout.fillWidth: true
            enabled: !dialog.sending
        }
        Label {
            Layout.alignment: Qt.AlignTop
            text: qsTr("Description")
        }
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: 200
            TextArea {
                id: description
                wrapMode: TextEdit.Wrap
                enabled: !dialog.sending
                placeholderText: qsTr("Markdown, sent as Jira's markup. Pictures in the project stay in the note.")
            }
        }
        Label {
            Layout.columnSpan: 2
            Layout.fillWidth: true
            visible: dialog.error !== ""
            text: dialog.error
            wrapMode: Text.Wrap
            color: Theme.s.danger_default
        }
        RowLayout {
            Layout.columnSpan: 2
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            Button {
                text: qsTr("Cancel")
                onClicked: dialog.close()
            }
            Button {
                text: dialog.sending ? qsTr("Creating…") : qsTr("Create")
                highlighted: true
                enabled: !dialog.sending && summary.text.trim() !== "" && typeBox.currentIndex >= 0
                onClicked: dialog.create()
            }
        }
    }
}
