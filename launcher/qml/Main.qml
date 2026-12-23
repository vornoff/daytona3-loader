// Launcher window: own dark look, usable with mouse, keyboard and controller.
import QtQuick
import QtQuick.Window
import QtQuick.Dialogs

Window {
    id: win
    required property var backend
    property string page: "play"
    readonly property var pages: ["play", "display", "controls", "mapping", "system"]
    property var rows: []
    property int current: 0
    readonly property color bg: "#0b0d12"
    readonly property color panel: "#151922"
    readonly property color line: "#252b38"
    readonly property color text: "#f3f5f9"
    readonly property color dim: "#8b94a7"
    readonly property color hot: "#ff3b2f"
    readonly property color gold: "#ffc21a"
    readonly property string face: "Barlow Condensed"
    width: 1180; height: 740; minimumWidth: 940; minimumHeight: 620
    visible: true; color: bg; title: "Daytona 3 Loader"

    function reload() { rows = page === "play" ? [] : backend.rows(page); if (current >= rows.length) current = Math.max(0, rows.length - 1) }
    function go(p) { page = p; current = 0; reload(); list.positionViewAtBeginning() }
    function turn(d) { go(pages[(pages.indexOf(page) + d + pages.length) % pages.length]) }
    function move(d) { if (rows.length) { current = Math.max(0, Math.min(rows.length - 1, current + d)); list.positionViewAtIndex(current, ListView.Contain) } }
    function change(d) { if (rows.length && ["choice", "slider", "toggle"].indexOf(rows[current].kind) >= 0) backend.step(rows[current].key, d) }
    function press() {
        if (page === "play") { main(); return }
        if (rows.length) use(rows[current].key)
    }
    function use(key) { if (key === "game_folder") folder.open(); else backend.activate(key) }
    function main() { if (!backend.ready && !backend.running && backend.mainAction === backend.t("choose_game")) folder.open(); else backend.main() }
    onPageChanged: reload()

    Connections {
        target: backend
        function onChanged() { win.reload() }
        function onMenu(b) {
            if (backend.learning !== "" || backend.running) return
            if (b & 1) win.move(-1); if (b & 2) win.move(1); if (b & 4) win.change(-1); if (b & 8) win.change(1)
            if (b & 16) win.press(); if (b & 32) win.go("play"); if (b & 64) win.turn(-1); if (b & 128) win.turn(1)
            if (b & 256) { win.go("play"); win.main() }
        }
    }
    FolderDialog { id: folder; title: backend.t("game_folder"); onAccepted: backend.setGame(selectedFolder) }

    // ---- background: asphalt, speed stripes, chequered corner
    Rectangle { anchors.fill: parent; gradient: Gradient { GradientStop { position: 0; color: "#141925" } GradientStop { position: 0.55; color: win.bg } GradientStop { position: 1; color: "#08090d" } } }
    Item {
        anchors.fill: parent; clip: true; opacity: win.page === "play" ? 1 : 0.35
        Behavior on opacity { NumberAnimation { duration: 250 } }
        Repeater {
            model: [{ x: 0.60, w: 150, c: "#ff3b2f", o: 0.16 }, { x: 0.75, w: 44, c: "#ffc21a", o: 0.18 }, { x: 0.81, w: 14, c: "#ffffff", o: 0.16 }, { x: 0.86, w: 260, c: "#ff3b2f", o: 0.07 }]
            Rectangle { required property var modelData; x: win.width * modelData.x; y: -200; width: modelData.w; height: win.height + 400; rotation: 22; color: modelData.c; opacity: modelData.o; antialiasing: true }
        }
        Grid {
            anchors { right: parent.right; bottom: parent.bottom; margins: -14 }
            columns: 10; rotation: -8; opacity: 0.07
            Repeater { model: 40; Rectangle { required property int index; width: 34; height: 34; color: (index + Math.floor(index / 10)) % 2 ? "white" : "transparent" } }
        }
    }

    // ---- keyboard
    Item {
        focus: true; anchors.fill: parent
        Keys.onPressed: e => {
            e.accepted = true
            if (backend.learning !== "") { if (!e.isAutoRepeat) backend.learnKey(e.key); return }
            if (e.key === Qt.Key_Up) win.move(-1); else if (e.key === Qt.Key_Down) win.move(1)
            else if (e.key === Qt.Key_Left) win.change(-1); else if (e.key === Qt.Key_Right) win.change(1)
            else if (e.key === Qt.Key_Tab) win.turn(1); else if (e.key === Qt.Key_Backtab) win.turn(-1)
            else if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter || e.key === Qt.Key_Space) win.press()
            else if (e.key === Qt.Key_Escape) win.go("play"); else e.accepted = false
        }
    }

    // ---- header
    Item {
        id: head; height: 84; anchors { left: parent.left; right: parent.right; top: parent.top; leftMargin: 44; rightMargin: 44 }
        Row {
            anchors.verticalCenter: parent.verticalCenter; spacing: 10
            Text { text: "DAYTONA"; color: win.text; font { family: win.face; pixelSize: 30; weight: Font.ExtraBold; italic: true } }
            Rectangle {
                width: 30; height: 30; radius: 5; color: win.hot; anchors.verticalCenter: parent.verticalCenter
                Text { anchors.centerIn: parent; anchors.horizontalCenterOffset: -1; text: "3"; color: "white"; font { family: win.face; pixelSize: 27; weight: Font.ExtraBold; italic: true } }
            }
        }
        Row {
            anchors { right: parent.right; verticalCenter: parent.verticalCenter } spacing: 4
            Repeater {
                model: win.pages
                Item {
                    id: tab
                    required property string modelData
                    readonly property bool sel: win.page === modelData
                    width: label.width + 36; height: 44
                    Rectangle { anchors.fill: parent; radius: 22; color: tab.sel ? win.text : tabArea.containsMouse ? "#1d2330" : "transparent"; Behavior on color { ColorAnimation { duration: 140 } } }
                    Text { id: label; anchors.centerIn: parent; text: backend.t(tab.modelData); color: tab.sel ? win.bg : win.dim; font { family: win.face; pixelSize: 20; weight: Font.DemiBold } }
                    MouseArea { id: tabArea; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: win.go(tab.modelData) }
                }
            }
        }
    }

    // ---- start page
    Item {
        visible: win.page === "play"; anchors { left: parent.left; right: parent.right; top: head.bottom; bottom: foot.top; leftMargin: 44; rightMargin: 44 }
        Column {
            id: hero; anchors { left: parent.left; verticalCenter: parent.verticalCenter; verticalCenterOffset: -8 } width: parent.width * 0.54; spacing: 0
            Text { text: "CHAMPIONSHIP"; color: win.gold; font { family: win.face; pixelSize: 26; weight: Font.Bold; italic: true; letterSpacing: 7 } }
            Text { text: "DAYTONA USA"; color: win.text; font { family: win.face; pixelSize: Math.min(108, win.width * 0.088); weight: Font.ExtraBold; italic: true } topPadding: -14; bottomPadding: -6 }
            Row {
                spacing: 12
                Rectangle { width: 10; height: 10; radius: 5; anchors.verticalCenter: parent.verticalCenter; color: backend.ready ? "#35d07f" : win.gold }
                Text { text: backend.status; color: win.text; width: hero.width - 24; wrapMode: Text.Wrap; font { family: win.face; pixelSize: 22; weight: Font.Medium } }
            }
            Text { visible: !backend.ready && backend.mainAction === backend.t("choose_game"); text: backend.t("no_game_hint"); color: win.dim; width: hero.width - 24; wrapMode: Text.Wrap; topPadding: 6; leftPadding: 22; font { family: win.face; pixelSize: 18; weight: Font.Medium } }
            Item { width: 1; height: 26 }
            Rectangle {
                id: startBtn; height: 78; width: Math.max(300, startText.width + 110); radius: 14; antialiasing: true; scale: startArea.pressed ? 0.97 : startArea.containsMouse ? 1.02 : 1
                opacity: backend.busy ? 0.55 : 1
                Behavior on scale { NumberAnimation { duration: 110; easing.type: Easing.OutQuad } }
                gradient: Gradient { orientation: Gradient.Horizontal; GradientStop { position: 0; color: backend.running ? "#39414f" : "#ff2d2d" } GradientStop { position: 1; color: backend.running ? "#2a303c" : "#ff7a1a" } }
                Text { id: startText; anchors.centerIn: parent; text: backend.mainAction; color: "white"; font { family: win.face; pixelSize: 38; weight: Font.ExtraBold; italic: true; letterSpacing: 2 } }
                MouseArea { id: startArea; anchors.fill: parent; hoverEnabled: true; enabled: !backend.busy; cursorShape: Qt.PointingHandCursor; onClicked: win.main() }
            }
            Rectangle {
                visible: backend.progress >= 0; width: startBtn.width; height: 6; radius: 3; color: win.line; y: 8
                Rectangle { width: parent.width * Math.max(0, backend.progress); height: parent.height; radius: 3; color: win.gold }
            }
            Item { width: 1; height: 30 }
            Row {
                spacing: 34
                Repeater {
                    model: backend.summary
                    Column { required property var modelData; spacing: 0
                        Text { text: modelData.k.toUpperCase(); color: win.dim; font { family: win.face; pixelSize: 15; weight: Font.DemiBold; letterSpacing: 1.5 } }
                        Text { text: modelData.v; color: win.text; font { family: win.face; pixelSize: 25; weight: Font.DemiBold } } }
                }
            }
        }
        // live instrument: rev counter = accelerator, needle colour = brake, bar = steering
        Item {
            id: dash; anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter; verticalCenterOffset: -6 } width: Math.min(parent.width * 0.38, parent.height * 0.86); height: width
            Canvas {
                id: dial; anchors.fill: parent; antialiasing: true
                property real v: backend.gas; Behavior on v { NumberAnimation { duration: 90 } } onVChanged: requestPaint(); onWidthChanged: requestPaint()
                onPaint: {
                    const c = getContext("2d"), r = width / 2, a0 = Math.PI * 0.75, span = Math.PI * 1.5; c.reset(); c.translate(r, r)
                    c.beginPath(); c.arc(0, 0, r * 0.97, 0, Math.PI * 2); c.fillStyle = "rgba(14,17,24,0.88)"; c.fill()
                    c.lineWidth = r * 0.055; c.lineCap = "butt"; c.strokeStyle = "#262d3b"; c.beginPath(); c.arc(0, 0, r * 0.84, a0, a0 + span); c.stroke()
                    c.strokeStyle = "#5a1d1f"; c.beginPath(); c.arc(0, 0, r * 0.84, a0 + span * 0.82, a0 + span); c.stroke()
                    const g = c.createLinearGradient(-r, 0, r, 0); g.addColorStop(0, "#ffc21a"); g.addColorStop(1, "#ff3b2f"); c.strokeStyle = g
                    if (v > 0.004) { c.beginPath(); c.arc(0, 0, r * 0.84, a0, a0 + span * v); c.stroke() }
                    for (let i = 0; i <= 40; i++) { const a = a0 + span * i / 40, big = i % 5 === 0; c.strokeStyle = i > 32 ? "#ff3b2f" : big ? "#f3f5f9" : "#566074"; c.lineWidth = big ? 3 : 1.5
                        c.beginPath(); c.moveTo(Math.cos(a) * r * 0.76, Math.sin(a) * r * 0.76); c.lineTo(Math.cos(a) * r * (big ? 0.68 : 0.72), Math.sin(a) * r * (big ? 0.68 : 0.72)); c.stroke() }
                    c.fillStyle = "#f3f5f9"; c.font = "italic 700 " + Math.round(r * 0.13) + "px '" + win.face + "'"; c.textAlign = "center"; c.textBaseline = "middle"
                    for (let i = 0; i <= 8; i++) { const a = a0 + span * i / 8; c.fillText(i, Math.cos(a) * r * 0.57, Math.sin(a) * r * 0.57) }
                    const a = a0 + span * v; c.strokeStyle = "#ff3b2f"; c.lineWidth = r * 0.028; c.lineCap = "round"; c.beginPath(); c.moveTo(-Math.cos(a) * r * 0.1, -Math.sin(a) * r * 0.1); c.lineTo(Math.cos(a) * r * 0.66, Math.sin(a) * r * 0.66); c.stroke()
                    c.fillStyle = "#1b202b"; c.beginPath(); c.arc(0, 0, r * 0.09, 0, Math.PI * 2); c.fill(); c.strokeStyle = "#ff3b2f"; c.lineWidth = 3; c.stroke()
                }
            }
            Column {
                anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: dash.height * 0.10 } spacing: 8; width: dash.width * 0.40
                Bar { label: backend.t("g_brake"); value: backend.brake; tint: win.hot; width: parent.width }
                Bar { label: backend.t("steering"); value: backend.steer; centered: true; tint: win.gold; width: parent.width }
            }
        }
    }
    component Bar: Column {
        id: bar
        property string label; property real value; property bool centered: false; property color tint
        spacing: 3
        Text { text: bar.label; color: win.dim; anchors.horizontalCenter: parent.horizontalCenter; font { family: win.face; pixelSize: 13; weight: Font.DemiBold; letterSpacing: 2 } }
        Rectangle { width: parent.width; height: 6; radius: 3; color: "#262d3b"
            Rectangle { height: 6; radius: 3; color: bar.tint; width: Math.abs(bar.value) * parent.width / (bar.centered ? 2 : 1); x: bar.centered ? (bar.value < 0 ? parent.width / 2 - width : parent.width / 2) : 0 }
            Rectangle { visible: bar.centered; width: 2; height: 12; y: -3; x: parent.width / 2 - 1; color: win.text } }
    }

    // ---- settings pages
    ListView {
        id: list; visible: win.page !== "play"; clip: true; spacing: 8; boundsBehavior: Flickable.StopAtBounds
        anchors { top: head.bottom; bottom: foot.top; horizontalCenter: parent.horizontalCenter; topMargin: 6; bottomMargin: 6 }
        width: Math.min(980, parent.width - 88); model: win.rows.length
        delegate: Rectangle {
            id: item
            required property int index
            readonly property var d: win.rows[index] || ({ key: "", kind: "", label: "", hint: "", value: "", frac: 0, on: false })
            readonly property bool sel: win.current === index
            width: ListView.view.width; height: d.hint === "" ? 52 : 70; radius: 14; color: sel ? "#1e2430" : Qt.rgba(0.082, 0.098, 0.133, 0.9); border { width: 1; color: sel ? "#3a4357" : win.line }
            Behavior on color { ColorAnimation { duration: 120 } }
            Rectangle { visible: item.sel; width: 4; height: parent.height - 28; radius: 2; color: win.hot; x: 12; anchors.verticalCenter: parent.verticalCenter }
            MouseArea { anchors.fill: parent; hoverEnabled: true; onEntered: win.current = item.index; onClicked: win.use(item.d.key); cursorShape: Qt.PointingHandCursor }
            Column {
                anchors { left: parent.left; leftMargin: 30; verticalCenter: parent.verticalCenter } width: parent.width * 0.52
                Text { text: item.d.label; color: win.text; font { family: win.face; pixelSize: 22; weight: Font.DemiBold } }
                Text { visible: text !== ""; text: item.d.hint; color: win.dim; width: parent.width; elide: Text.ElideRight; font { family: win.face; pixelSize: 16; weight: Font.Medium } }
            }
            // value on the right: arrows, slider, switch, button or mapping
            Row {
                visible: item.d.kind === "choice"; anchors { right: parent.right; rightMargin: 14; verticalCenter: parent.verticalCenter } spacing: 6
                Arrow { glyph: "‹"; onTap: { win.current = item.index; backend.step(item.d.key, -1) } }
                Text { width: Math.min(330, item.width * 0.32); text: item.d.value; color: win.text; elide: Text.ElideRight; horizontalAlignment: Text.AlignHCenter; anchors.verticalCenter: parent.verticalCenter; font { family: win.face; pixelSize: 20; weight: Font.DemiBold } }
                Arrow { glyph: "›"; onTap: { win.current = item.index; backend.step(item.d.key, 1) } }
            }
            Row {
                visible: item.d.kind === "slider"; anchors { right: parent.right; rightMargin: 24; verticalCenter: parent.verticalCenter } spacing: 18
                Item {
                    width: Math.min(280, item.width * 0.28); height: 32; anchors.verticalCenter: parent.verticalCenter
                    Rectangle { anchors.verticalCenter: parent.verticalCenter; width: parent.width; height: 8; radius: 4; color: "#2a3140"
                        Rectangle { width: parent.width * item.d.frac; height: 8; radius: 4; gradient: Gradient { orientation: Gradient.Horizontal; GradientStop { position: 0; color: win.gold } GradientStop { position: 1; color: win.hot } } } }
                    Rectangle { width: 20; height: 20; radius: 10; color: "white"; anchors.verticalCenter: parent.verticalCenter; x: (parent.width - width) * item.d.frac }
                    MouseArea { anchors.fill: parent; preventStealing: true; onPressed: m => backend.slide(item.d.key, m.x / width); onPositionChanged: m => backend.slide(item.d.key, Math.max(0, Math.min(1, m.x / width))) }
                }
                Text { width: 52; text: item.d.value; color: win.text; horizontalAlignment: Text.AlignRight; anchors.verticalCenter: parent.verticalCenter; font { family: win.face; pixelSize: 20; weight: Font.DemiBold } }
            }
            Rectangle {
                visible: item.d.kind === "toggle"; anchors { right: parent.right; rightMargin: 24; verticalCenter: parent.verticalCenter } width: 58; height: 32; radius: 16; color: item.d.on ? win.hot : "#2a3140"
                Behavior on color { ColorAnimation { duration: 140 } }
                Rectangle { width: 24; height: 24; radius: 12; y: 4; x: item.d.on ? 30 : 4; color: "white"; Behavior on x { NumberAnimation { duration: 140; easing.type: Easing.OutQuad } } }
            }
            Text { visible: item.d.kind === "action" || item.d.kind === "bind"; text: item.d.value; color: item.d.kind === "bind" ? win.gold : win.text; elide: Text.ElideMiddle; width: Math.min(implicitWidth, item.width * 0.42)
                anchors { right: parent.right; rightMargin: 26; verticalCenter: parent.verticalCenter } font { family: win.face; pixelSize: 20; weight: Font.DemiBold } }
        }
    }
    component Arrow: Rectangle {
        id: arrow
        property string glyph; signal tap()
        width: 38; height: 38; radius: 19; color: area.containsMouse ? "#323b4e" : "#232a38"
        Text { anchors.centerIn: parent; anchors.verticalCenterOffset: -2; text: arrow.glyph; color: win.text; font { family: win.face; pixelSize: 27; weight: Font.DemiBold } }
        MouseArea { id: area; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: arrow.tap() }
    }

    // ---- footer: controller and hints
    Item {
        id: foot; height: 58; anchors { left: parent.left; right: parent.right; bottom: parent.bottom; leftMargin: 44; rightMargin: 44 }
        Row {
            anchors.verticalCenter: parent.verticalCenter; spacing: 10
            Rectangle { width: 8; height: 8; radius: 4; anchors.verticalCenter: parent.verticalCenter; color: backend.devices !== "" ? "#35d07f" : win.dim }
            Text { text: backend.devices || backend.t("no_pad"); color: win.dim; elide: Text.ElideRight; width: Math.min(implicitWidth, foot.width * 0.4); font { family: win.face; pixelSize: 17; weight: Font.Medium } }
        }
        Row {
            anchors { right: parent.right; verticalCenter: parent.verticalCenter } spacing: 20
            Repeater {
                model: win.page === "play" ? [["L1 R1", "h_page"], ["START", "h_start"]] : [["L1 R1", "h_page"], ["◀ ▶", "h_change"], ["✕ / A", "h_select"]]
                Row { required property var modelData; spacing: 8
                    Rectangle { width: cap.width + 16; height: 24; radius: 6; color: "#1d2330"; border { width: 1; color: win.line } Text { id: cap; anchors.centerIn: parent; text: modelData[0]; color: win.text; font { family: win.face; pixelSize: 14; weight: Font.DemiBold } } }
                    Text { text: backend.t(modelData[1]); color: win.dim; anchors.verticalCenter: parent.verticalCenter; font { family: win.face; pixelSize: 16; weight: Font.Medium } } }
            }
            Text { text: backend.version; color: "#4a5266"; anchors.verticalCenter: parent.verticalCenter; font { family: win.face; pixelSize: 15; weight: Font.Medium } }
        }
    }

    // ---- mapping dialog
    Rectangle {
        anchors.fill: parent; color: "#d9080a0f"; visible: opacity > 0; opacity: backend.learning !== "" ? 1 : 0; Behavior on opacity { NumberAnimation { duration: 120 } }
        MouseArea { anchors.fill: parent }
        Column {
            anchors.centerIn: parent; spacing: 6; width: parent.width * 0.7
            Text { text: backend.learning; color: win.gold; width: parent.width; horizontalAlignment: Text.AlignHCenter; font { family: win.face; pixelSize: 60; weight: Font.ExtraBold; italic: true } }
            Text { text: backend.t("learn"); color: win.text; width: parent.width; horizontalAlignment: Text.AlignHCenter; font { family: win.face; pixelSize: 28; weight: Font.DemiBold } }
            Text { text: backend.t("learn_h"); color: win.dim; width: parent.width; wrapMode: Text.Wrap; horizontalAlignment: Text.AlignHCenter; font { family: win.face; pixelSize: 18; weight: Font.Medium } }
        }
    }
}
