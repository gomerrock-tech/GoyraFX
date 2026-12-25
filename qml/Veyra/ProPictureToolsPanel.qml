// Corrección de la capturadora, lupa y mira (de CapturaFX).
import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: tools
    objectName: "picture-tools"
    Layout.fillWidth: true
    spacing: 6
    readonly property var prefs: veyra.preferences
    function number(key, fallback) { return Number(prefs[key] ?? fallback) }

    component NumberRow: VRow {
        id: entry
        property string key: ""
        property real fallback: 0
        property alias low: rail.from
        property alias high: rail.to
        property alias step: rail.stepSize
        property real unit: 1
        property string suffix: ""
        value: Number((tools.number(key, fallback) * unit).toFixed(1)) + suffix
        VSlider {
            id: rail
            objectName: "tool-" + entry.key
            implicitWidth: 130
            stepSize: 1
            inputScale: entry.unit
            value: tools.number(entry.key, entry.fallback)
            defaultValue: entry.fallback
            resettable: true
            onMoved: amount => veyra.setPreference(entry.key, Math.round(amount))
        }
    }

    VGroup {
        VRow {
            label: "Color nítido (capturadora)"
            hint: "La capturadora recibe el color a menos resolución que el brillo. Esto lo rehace a partir del brillo. Elige el formato que uses. Solo SDR."
            hintBelow: true
            VSeg {
                objectName: "tool-capChroma"
                options: [{ id: "0", label: "No" }, { id: "1", label: "NV12 / MJPG" }, { id: "2", label: "YUY2" }]
                current: String(tools.number("capChroma", 0))
                onPicked: id => veyra.setPreference("capChroma", Number(id))
            }
        }
        VRow {
            label: "Quitar escalones en degradados"
            VSeg {
                objectName: "tool-capDeband"
                options: [{ id: "0", label: "No" }, { id: "1", label: "Suave" }, { id: "2", label: "Normal" }, { id: "3", label: "Fuerte" }]
                current: String(tools.number("capDeband", 0))
                onPicked: id => veyra.setPreference("capDeband", Number(id))
            }
        }
        VRow {
            label: "Quitar bloques del MJPG"
            hint: "Solo si la capturadora manda MJPG."
            VSwitch { objectName: "tool-capDeblock"; checked: !!tools.prefs.capDeblock; onToggled: on => veyra.setPreference("capDeblock", on) }
        }
    }
    VGroup {
        VRow {
            label: "Lupa"
            hint: "Amplía el centro de la pantalla. Tecla " + (veyra.shortcuts.magnifier || "sin asignar") + ". No sale en las grabaciones."
            VSwitch { objectName: "tool-lensOn"; checked: !!tools.prefs.lensOn; onToggled: on => veyra.setPreference("lensOn", on) }
        }
        NumberRow { visible: !!tools.prefs.lensOn; label: "Aumento"; key: "lensZoom"; fallback: 25; low: 15; high: 60; step: 5; unit: 0.1; suffix: "x" }
        NumberRow { visible: !!tools.prefs.lensOn; label: "Tamaño"; key: "lensSize"; fallback: 30; low: 15; high: 60; step: 5; suffix: "%" }
        VRow {
            visible: !!tools.prefs.lensOn
            label: "Redonda"
            VSwitch { objectName: "tool-lensRound"; checked: tools.prefs.lensRound ?? true; onToggled: on => veyra.setPreference("lensRound", on) }
        }
        VRow {
            label: "Mira"
            hint: "Tecla " + (veyra.shortcuts.crosshair || "sin asignar") + ". No sale en las grabaciones."
            VSwitch { objectName: "tool-aimOn"; checked: !!tools.prefs.aimOn; onToggled: on => veyra.setPreference("aimOn", on) }
        }
        VRow {
            visible: !!tools.prefs.aimOn
            label: "Forma"
            VSelect {
                objectName: "tool-aimShape"
                title: "Forma"
                options: [{ id: "0", label: "Cruz con punto" }, { id: "1", label: "Cruz" }, { id: "2", label: "Punto" }, { id: "3", label: "Círculo con punto" }, { id: "4", label: "En T" }]
                value: options[tools.number("aimShape", 0)].label
                onPicked: id => veyra.setPreference("aimShape", Number(id))
            }
        }
        VRow {
            visible: !!tools.prefs.aimOn
            label: "Color"
            VSelect {
                objectName: "tool-aimColour"
                title: "Color"
                options: ["Verde", "Rojo", "Cian", "Amarillo", "Magenta", "Blanco"].map((label, id) => ({ id: String(id), label: label }))
                value: options[tools.number("aimColour", 0)].label
                onPicked: id => veyra.setPreference("aimColour", Number(id))
            }
        }
        NumberRow { visible: !!tools.prefs.aimOn; label: "Tamaño"; key: "aimSize"; fallback: 10; low: 2; high: 40; suffix: " px" }
        NumberRow { visible: !!tools.prefs.aimOn; label: "Grosor"; key: "aimThickness"; fallback: 2; low: 1; high: 8; suffix: " px" }
        NumberRow { visible: !!tools.prefs.aimOn; label: "Hueco central"; key: "aimGap"; fallback: 4; low: 0; high: 20; suffix: " px" }
        NumberRow { visible: !!tools.prefs.aimOn; label: "Opacidad"; key: "aimOpacity"; fallback: 90; low: 20; high: 100; step: 5; suffix: "%" }
        VRow {
            visible: !!tools.prefs.aimOn
            label: "Borde negro"
            VSwitch { objectName: "tool-aimOutline"; checked: tools.prefs.aimOutline ?? true; onToggled: on => veyra.setPreference("aimOutline", on) }
        }
        NumberRow { visible: !!tools.prefs.aimOn || !!tools.prefs.lensOn; label: "Mover a los lados"; key: "aimX"; fallback: 0; low: -300; high: 300; suffix: " px" }
        NumberRow { visible: !!tools.prefs.aimOn || !!tools.prefs.lensOn; label: "Mover arriba / abajo"; key: "aimY"; fallback: 0; low: -300; high: 300; suffix: " px" }
    }
}
