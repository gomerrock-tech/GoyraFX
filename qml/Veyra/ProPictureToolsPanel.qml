// Corrección de la capturadora, lupa y mira (de CapturaFX).
import QtQuick
import QtQuick.Layouts

ColumnLayout {
    id: tools
    objectName: "picture-tools"
    Layout.fillWidth: true
    spacing: 6
    readonly property var prefs: veyra.preferences
    property var status: ({})
    Timer { interval: 400; repeat: true; running: tools.visible; triggeredOnStart: true; onTriggered: tools.status = veyra.pictureExtrasStatus() }

    // Calibración guiada: valores en curso; se guardan al terminar.
    property int step: -1
    property var draft: ({})
    readonly property var calibrationDefaults: ({ calPeak: 1000, calWhite: 203, calTemp: 6500, calTint: 0, calSat: 100 })
    function calibrate(next) {
        if (step < 0) {
            const values = {}
            for (const key in calibrationDefaults) values[key] = number(key, calibrationDefaults[key])
            draft = values
        }
        step = next
        veyra.previewCalibration(step, draft)
    }
    function tune(key, value) {
        const values = Object.assign({}, draft)
        values[key] = Math.round(value)
        draft = values
        veyra.previewCalibration(step, draft)
    }
    function finish(save) {
        const values = draft
        step = -1
        if (save) {
            for (const key in values) veyra.setPreference(key, values[key])
            veyra.setPreference("calOn", true)
        }
        veyra.previewCalibration(-1, {})
    }
    onVisibleChanged: if (!visible && step >= 0) finish(false)
    Component.onDestruction: if (step >= 0) veyra.previewCalibration(-1, {})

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

    component TuneRow: VRow {
        id: tuned
        property string key: ""
        property alias low: tuneRail.from
        property alias high: tuneRail.to
        property alias step: tuneRail.stepSize
        property string suffix: ""
        value: (tools.draft[key] ?? 0) + suffix
        VSlider {
            id: tuneRail
            objectName: "tool-" + tuned.key
            implicitWidth: 150
            stepSize: 1
            value: tools.draft[tuned.key] ?? 0
            defaultValue: tools.calibrationDefaults[tuned.key] ?? 0
            resettable: true
            onMoved: amount => tools.tune(tuned.key, amount)
        }
    }

    VGroup {
        VRow {
            label: "Haz CRT / fotogramas negros"
            hint: {
                const mode = tools.number("beamMode", 0)
                if (mode === 0) return "Mejora la nitidez en movimiento. Parpadea: no lo uses si eres sensible a la luz."
                if (tools.status.beamBlocked) return "Ahora mismo no se puede usar (por ejemplo, con XeSS)."
                if (tools.status.tooSlow) return "El monitor necesita al menos el doble de Hz que la imagen (" + tools.status.videoHz + "). Se muestra normal."
                if (!tools.status.beam) return "Se activa al reproducir algo. Parpadea: no lo uses si eres sensible a la luz."
                const rate = "Imagen a " + tools.status.videoHz + " Hz en un monitor de " + Math.round(tools.status.refreshHz) + " Hz."
                return mode === 1 && tools.status.beam === 2 ? "En HDR el haz CRT se cambia por fotogramas negros. " + rate : rate
            }
            hintBelow: true
            VSeg {
                objectName: "tool-beamMode"
                options: [{ id: "0", label: "No" }, { id: "1", label: "Haz CRT" }, { id: "2", label: "Negros (BFI)" }]
                current: String(tools.number("beamMode", 0))
                onPicked: id => veyra.setPreference("beamMode", Number(id))
            }
        }
        NumberRow { visible: tools.number("beamMode", 0) === 1; label: "Brillo del haz"; hint: "Más brillo, algo menos de nitidez."; key: "beamGain"; fallback: 70; low: 30; high: 100; step: 5; suffix: "%" }
        NumberRow { visible: tools.number("beamMode", 0) === 2 || tools.status.beam === 2; label: "Refrescos con imagen"; hint: "Más refrescos: más brillo y menos nitidez."; key: "bfiLit"; fallback: 1; low: 1; high: 4 }
        NumberRow {
            label: "Desenfoque de movimiento"
            hint: tools.status.blurBlocked && tools.number("motionBlur", 0) > 0 ? "No funciona a la vez que la generación de fotogramas." : "Suaviza el movimiento a pocos FPS, como en el cine."
            key: "motionBlur"; fallback: 0; low: 0; high: 100; step: 10; suffix: "%"
        }
    }
    VGroup {
        VRow {
            label: "Calibración HDR"
            hint: tools.status.hdr ? "Ajusta tu monitor en cuatro pasos. No afecta a las grabaciones." : "Necesita una imagen en marcha con salida HDR."
            hintBelow: true
            VButton {
                objectName: "tool-calibrate"
                visible: tools.step < 0
                enabled: !!tools.status.hdr
                text: "Calibrar"
                onClicked: tools.calibrate(0)
            }
        }
        VRow {
            visible: tools.step < 0
            label: "Usar la calibración"
            VSwitch { objectName: "tool-calOn"; checked: !!tools.prefs.calOn; onToggled: on => veyra.setPreference("calOn", on) }
        }
        VRow {
            visible: tools.step >= 0
            label: ["1 de 4 · Brillo máximo", "2 de 4 · Blanco de referencia", "3 de 4 · Punto de blanco", "4 de 4 · Saturación"][tools.step] ?? ""
            hint: ["Sube hasta que el cuadrado del centro deje de verse.",
                   "Como un papel bien iluminado. Lo usan los filtros, la lupa y la mira.",
                   "Los grises deben verse neutros.",
                   "Colores vivos pero naturales. Fíjate en la piel y en la hierba."][tools.step] ?? ""
            hintBelow: true
        }
        TuneRow { visible: tools.step === 0; label: "Brillo"; key: "calPeak"; low: 100; high: tools.draft.calPeak > 4000 ? 10000 : 4000; step: 20; suffix: " nits" }
        TuneRow { visible: tools.step === 1; label: "Blanco"; key: "calWhite"; low: 80; high: 500; step: 5; suffix: " nits" }
        TuneRow { visible: tools.step === 2; label: "Temperatura"; key: "calTemp"; low: 5000; high: 9300; step: 50; suffix: " K" }
        TuneRow { visible: tools.step === 2; label: "Tinte"; key: "calTint"; low: -20; high: 20; step: 1 }
        TuneRow { visible: tools.step === 3; label: "Saturación"; key: "calSat"; low: 50; high: 150; step: 1; suffix: "%" }
        RowLayout {
            visible: tools.step >= 0
            Layout.fillWidth: true
            Layout.margins: 8
            spacing: 6
            VButton { text: "Cancelar"; ghost: true; onClicked: tools.finish(false) }
            Item { Layout.fillWidth: true }
            VButton { visible: tools.step > 0; text: "Anterior"; onClicked: tools.calibrate(tools.step - 1) }
            VButton { objectName: "tool-calNext"; primary: true; text: tools.step < 3 ? "Siguiente" : "Guardar"; onClicked: tools.step < 3 ? tools.calibrate(tools.step + 1) : tools.finish(true) }
        }
    }
    VGroup {
        VRow {
            label: "Reloj"
            hint: "Tecla " + (veyra.shortcuts.clock || "sin asignar") + ". No sale en las grabaciones."
            VSwitch { objectName: "tool-clockOn"; checked: !!tools.prefs.clockOn; onToggled: on => veyra.setPreference("clockOn", on) }
        }
        VRow {
            visible: !!tools.prefs.clockOn
            label: "Segundos"
            VSwitch { objectName: "tool-clockSeconds"; checked: !!tools.prefs.clockSeconds; onToggled: on => veyra.setPreference("clockSeconds", on) }
        }
        VRow {
            visible: !!tools.prefs.clockOn
            label: "Esquina"
            VSelect {
                objectName: "tool-clockCorner"
                title: "Esquina"
                options: [{ id: "0", label: "Arriba izquierda" }, { id: "1", label: "Arriba derecha" }, { id: "2", label: "Abajo izquierda" }, { id: "3", label: "Abajo derecha" }]
                value: options[tools.number("clockCorner", 1)].label
                onPicked: id => veyra.setPreference("clockCorner", Number(id))
            }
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
