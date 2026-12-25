// Filtros de ShaderGlass (RetroArch): categoria, busqueda, lista y lineas de entrada.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

VGroup {
    id: panel
    objectName: "picture-filters"
    readonly property string current: veyra.preferences.filterId || ""
    readonly property int lines: veyra.preferences.filterLines ?? 0
    property string category: ""
    property string state_: "off"
    property var found: []
    readonly property var names: ({
        "anamorphic": "Anamórfico", "anti-aliasing": "Suavizado de bordes (AA)", "auto-box": "Ajuste automático", "bezel": "Marcos de televisor",
        "blurs": "Desenfoques", "border": "Bordes decorativos", "cel": "Dibujo animado", "crt": "CRT (tele de tubo)", "deblur": "Enfoque (deblur)",
        "deinterlacing": "Desentrelazado", "denoisers": "Quitar ruido", "dithering": "Tramado", "downsample": "Reducción", "edge-smoothing": "Escaladores pixel art (xBR, xBRZ, FSR...)",
        "film": "Película", "gpu": "GPU antigua (3dfx, PowerVR)", "handheld": "Consolas portátiles (LCD)", "interpolation": "Interpolación", "linear": "Lineal",
        "misc": "Varios", "motionblur": "Desenfoque de movimiento", "motion-interpolation": "Interpolación de movimiento", "ntsc": "Señal NTSC", "pal": "Señal PAL", "pixel-art-scaling": "Pixel art nítido",
        "presets": "Combinaciones", "reshade": "ReShade (LUT, bloom)", "retro-crisis": "Retro Crisis (CRT)", "scanlines": "Líneas de barrido",
        "sharpen": "Nitidez", "sonkun": "Sonkun (CRT)", "stereoscopic-3d": "3D estereoscópico", "stock": "Sin efecto", "vhs": "VHS", "warp": "Deformación" })
    readonly property var categories: [{ id: "", label: "Todas" }].concat(
        veyra.pictureFilterCategories().map(c => ({ id: c, label: names[c] || c })))
    function refresh() { found = veyra.pictureFilters(category, search.text) }
    function shortName(id) { return id.substring(id.lastIndexOf("/") + 1) }
    function step(by) {
        if (!found.length) return
        const at = found.indexOf(current)
        const next = at < 0 ? 0 : (at + by + found.length) % found.length
        veyra.setPreference("filterId", found[next])
        list.positionViewAtIndex(next, ListView.Contain)
    }
    onVisibleChanged: if (visible && !found.length) refresh()
    Component.onCompleted: if (visible) refresh()
    Timer { interval: 400; repeat: true; running: panel.visible; triggeredOnStart: true; onTriggered: panel.state_ = veyra.pictureFilterState() }
    Timer { id: typing; interval: 200; onTriggered: panel.refresh() }

    VRow {
        label: "Filtro ShaderGlass"
        hint: panel.categories.length < 2 ? "Falta filters\\shaderglass.bin en la carpeta de GoyraFX"
            : !panel.current ? "Elige un filtro de la lista. Se ve en la ventana; no se guarda en grabaciones ni exportaciones."
            : panel.state_ === "loading" ? "Cargando " + panel.shortName(panel.current) + "..."
            : panel.state_ === "failed" ? "No se pudo cargar " + panel.shortName(panel.current) + ". El motivo está en el registro."
            : panel.state_ === "unsupported" ? "En pausa: los filtros no funcionan con salida HDR, XeSS, comparación, giro ni ultrapanorámico adaptable."
            : panel.current
        hintBelow: true
        RowLayout {
            spacing: 6
            VButton { objectName: "filter-previous"; text: "<"; ghost: true; Accessible.name: "Filtro anterior"; onClicked: panel.step(-1) }
            VButton { objectName: "filter-next"; text: ">"; ghost: true; Accessible.name: "Filtro siguiente"; onClicked: panel.step(1) }
            VButton { objectName: "filter-off"; text: "Quitar"; ghost: true; enabled: panel.current !== ""; onClicked: veyra.setPreference("filterId", "") }
        }
    }
    VRow {
        label: "Categoría"
        VSelect {
            objectName: "filter-category"
            implicitWidth: 220
            title: "Categoría"
            options: panel.categories
            value: (panel.categories.find(o => o.id === panel.category) || panel.categories[0]).label
            onPicked: id => { panel.category = id; panel.refresh() }
        }
    }
    VRow {
        label: "Resolución de entrada"
        hint: "Los filtros CRT y de pixel art necesitan pocas líneas. Automático la ajusta a tu ventana; en un juego retro elige la suya (240, 480...)."
        hintBelow: true
        VSelect {
            objectName: "filter-lines"
            implicitWidth: 220
            title: "Resolución de entrada"
            options: [{ id: "0", label: "Automático" }, { id: "1", label: "Completa" }].concat([160, 224, 240, 288, 360, 480, 540, 720, 1080].map(n => ({ id: String(n), label: n + " líneas" })))
            value: (options.find(o => o.id === String(panel.lines)) || options[0]).label
            onPicked: id => veyra.setPreference("filterLines", Number(id))
        }
    }
    DialogTextField {
        id: search
        objectName: "filter-search"
        Layout.fillWidth: true
        placeholder: "Buscar: royale, xbrz, vhs, gameboy, scanlines..."
        onTyped: typing.restart()
    }
    Text {
        text: panel.found.length + (panel.found.length === 1 ? " filtro" : " filtros")
        color: Theme.t3; font.family: Theme.fontUi; font.pixelSize: Theme.fsBody
    }
    ListView {
        id: list
        objectName: "filter-list"
        Layout.fillWidth: true
        Layout.preferredHeight: 280
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: panel.found
        ScrollBar.vertical: VScrollBar {}
        delegate: Rectangle {
            id: entry
            required property string modelData
            readonly property bool chosen: modelData === panel.current
            width: list.width - 8
            height: 30
            radius: 8
            color: chosen ? Theme.tint(0.12) : over.hovered ? Theme.tint(0.06) : "transparent"
            Accessible.role: Accessible.ListItem
            Accessible.name: modelData
            HoverHandler { id: over; cursorShape: Qt.PointingHandCursor }
            TapHandler { onTapped: veyra.setPreference("filterId", entry.chosen ? "" : entry.modelData) }
            Text {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideMiddle
                text: panel.category && entry.modelData.startsWith(panel.category + "/") ? entry.modelData.substring(panel.category.length + 1) : entry.modelData
                color: entry.chosen ? Theme.accent : Theme.t1
                font.family: Theme.fontUi
                font.pixelSize: Theme.fsBody
            }
        }
    }
}
