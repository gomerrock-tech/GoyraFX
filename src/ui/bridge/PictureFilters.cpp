// SPDX-License-Identifier: GPL-3.0-only
// QML bridge: the ShaderGlass filter library (gfx::FilterChain).
#include "../QmlPlayerBridge_p.h"
#include "veyra/gfx/FilterChain.h"
#include "veyra/gfx/PictureTools.h"
#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QPainter>
#include <QTime>
#include <cstring>
#include <algorithm>
#include <cmath>

namespace veyra::ui {
QStringList QmlPlayerBridge::pictureFilterCategories() const {
    QStringList out;
    for (const auto& f : gfx::FilterLibrary::instance().filters()) {
        const auto root = QString::fromStdString(f.category).section(u'/', 0, 0);
        if (!out.contains(root)) out << root;
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}
QStringList QmlPlayerBridge::pictureFilters(const QString& category, const QString& search) const {
    QStringList out;
    const auto words = search.simplified().split(u' ', Qt::SkipEmptyParts);
    for (const auto& f : gfx::FilterLibrary::instance().filters()) {
        const auto id = QString::fromStdString(f.id());
        if (!category.isEmpty() && id.section(u'/', 0, 0) != category) continue;
        bool match = true;
        for (const auto& word : words) match = match && id.contains(word, Qt::CaseInsensitive);
        if (match) out << id;
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}
namespace {
QString stateName(gfx::FilterState state) {
    switch (state) {
    case gfx::FilterState::Off: return QStringLiteral("off");
    case gfx::FilterState::Loading: return QStringLiteral("loading");
    case gfx::FilterState::Active: return QStringLiteral("active");
    case gfx::FilterState::Failed: return QStringLiteral("failed");
    case gfx::FilterState::Unsupported: return QStringLiteral("unsupported");
    }
    return {};
}
}
QString QmlPlayerBridge::pictureFilterState() const { return stateName(impl_->engine.pictureFilterState()); }
QString QmlPlayerBridge::pictureNetworkState() const { return stateName(impl_->engine.pictureNetworkState()); }

// Kept per filter in the "filterParams" preference: only what differs from the filter's own values.
QVariantList QmlPlayerBridge::pictureFilterParameters(const QString& id) const {
    QVariantList out;
    const auto& library = gfx::FilterLibrary::instance();
    const auto* filter = library.find(id.toStdString());
    if (!filter) return out;
    const auto changed = impl_->prefs.value(QStringLiteral("filterParams")).toMap().value(id).toMap();
    for (const auto& p : library.parameters(*filter)) {
        const auto name = QString::fromStdString(p.name);
        const auto label = QString::fromStdString(p.description).simplified();
        out << QVariantMap{{"name", name}, {"label", label.isEmpty() ? name : label}, {"min", p.min}, {"max", p.max}, {"step", p.step},
                           {"initial", p.value}, {"value", changed.value(name, p.value)}};
    }
    return out;
}
void QmlPlayerBridge::setPictureFilterParameter(const QString& id, const QString& name, double value) {
    auto all = impl_->prefs.value(QStringLiteral("filterParams")).toMap();
    auto changed = all.value(id).toMap();
    for (const auto& entry : pictureFilterParameters(id)) {
        const auto p = entry.toMap();
        if (p.value("name").toString() != name) continue;
        if (std::abs(value - p.value("initial").toDouble()) < 1e-6) changed.remove(name);
        else changed[name] = std::clamp(value, p.value("min").toDouble(), p.value("max").toDouble());
    }
    if (changed.isEmpty()) all.remove(id); else all[id] = changed;
    impl_->prefs[QStringLiteral("filterParams")] = all;
    impl_->savePrefs();
    applyPictureFilter();
}
void QmlPlayerBridge::resetPictureFilterParameters(const QString& id) {
    auto all = impl_->prefs.value(QStringLiteral("filterParams")).toMap();
    all.remove(id);
    impl_->prefs[QStringLiteral("filterParams")] = all;
    impl_->savePrefs();
    applyPictureFilter();
}
void QmlPlayerBridge::applyPictureFilter() {
    const auto id = impl_->prefString("filterId");
    gfx::FilterSelection selection{id.toStdString(), uint32_t(std::max(0, impl_->prefs.value(QStringLiteral("filterLines"), 0).toInt())), {}};
    const auto changed = impl_->prefs.value(QStringLiteral("filterParams")).toMap().value(id).toMap();
    for (auto it = changed.begin(); it != changed.end(); ++it) selection.params.emplace_back(it.key().toStdString(), it.value().toFloat());
    impl_->engine.setPictureFilter(std::move(selection));
}
void QmlPlayerBridge::applyPictureExtras() {
    static constexpr float colours[6][3] = {{40, 255, 40}, {255, 40, 40}, {0, 235, 255}, {255, 235, 0}, {255, 40, 255}, {255, 255, 255}};
    const auto number = [&](const char* key, int fallback) { return impl_->prefs.value(QLatin1String(key), fallback).toInt(); };
    engine::EngineController::PictureExtras extras;
    extras.network = impl_->prefString("netScaler").toStdString();
    extras.filterInRecordings = impl_->prefBool("filterInRecordings", true);
    auto& t = extras.tools;
    t.magnifier = impl_->prefBool("lensOn", false); t.round = impl_->prefBool("lensRound", true);
    t.zoom = number("lensZoom", 25) / 10.0f; t.lensSize = number("lensSize", 30) / 100.0f;
    t.crosshair = impl_->prefBool("aimOn", false); t.outline = impl_->prefBool("aimOutline", true);
    t.shape = number("aimShape", 0); t.size = float(number("aimSize", 10)); t.thickness = float(number("aimThickness", 2)); t.gap = float(number("aimGap", 4));
    t.opacity = number("aimOpacity", 90) / 100.0f; t.offsetX = float(number("aimX", 0)); t.offsetY = float(number("aimY", 0));
    const auto* colour = colours[std::clamp(number("aimColour", 0), 0, 5)];
    for (int i = 0; i < 3; ++i) t.colour[i] = colour[i] / 255.0f;
    extras.motionBlur = float(number("motionBlur", 0)) / 100.0f;
    extras.beam = {number("beamMode", 0), float(number("beamGain", 70)) / 100.0f, number("bfiLit", 1)};
    const auto step = impl_->calibrationStep;
    const auto calibration = [&](const char* key, int fallback) {
        const auto name = QLatin1String(key);
        return float(step >= 0 && impl_->calibrationDraft.contains(name) ? impl_->calibrationDraft.value(name).toInt() : number(key, fallback));
    };
    auto& c = extras.calibration;
    c.enabled = step >= 0 || impl_->prefBool("calOn", false);
    c.step = step;
    if (c.enabled) {
        c.peak = std::clamp(calibration("calPeak", 1000), 100.0f, 10000.0f);
        c.white = std::clamp(calibration("calWhite", 203), 80.0f, 500.0f);
        c.temperature = std::clamp(calibration("calTemp", 6500), 5000.0f, 9300.0f);
        c.tint = std::clamp(calibration("calTint", 0), -20.0f, 20.0f);
        c.saturation = std::clamp(calibration("calSat", 100), 50.0f, 150.0f) / 100.0f;
    }
    extras.tools.white = c.white;
    impl_->engine.setPictureExtras(std::move(extras));
}
QVariantMap QmlPlayerBridge::pictureExtrasStatus() const {
    const auto s = impl_->engine.pictureExtrasStatus();
    const bool running = impl_->snapshot.running;
    return {{"beam", running ? s.beam.mode : 0}, {"videoHz", s.beam.videoHz}, {"refreshHz", s.beam.refreshHz}, {"tooSlow", running && s.beam.tooSlow},
            {"beamBlocked", running && s.beamBlocked}, {"blurBlocked", running && s.blurBlocked}, {"hdr", running && s.hdr}};
}
void QmlPlayerBridge::previewCalibration(int step, const QVariantMap& values) {
    impl_->calibrationStep = std::clamp(step, -1, 3);
    impl_->calibrationDraft = values;
    applyPictureExtras();
    drawNotices();
}
namespace {
// Lines of white text on a dark box; the first line is larger. Null when it does not fit.
std::shared_ptr<const engine::GpuOverlayImage> noticeImage(uint64_t extent, const QStringList& lines, int pixels, int corner) {
    const int width = int(extent >> 32), height = int(extent & 0xffffffffu);
    std::vector<QFont> fonts;
    int w = 0, h = 0;
    const int pad = std::max(4, pixels / 2);
    for (int i = 0; i < lines.size(); ++i) {
        QFont font(QStringLiteral("Segoe UI"));
        font.setPixelSize(std::max(8, i ? pixels * 3 / 4 : pixels));
        font.setWeight(i ? QFont::Normal : QFont::DemiBold);
        const QFontMetrics metrics(font);
        w = std::max(w, metrics.horizontalAdvance(lines[i]) + 2); h += metrics.height();
        fonts.push_back(font);
    }
    w += pad * 2; h += pad;
    const int margin = std::max(4, height / 60);
    if (w + margin * 2 > width || h + margin * 2 > height) return {};
    QImage picture(w, h, QImage::Format_RGBA8888_Premultiplied);
    picture.fill(Qt::transparent);
    {
        QPainter painter(&picture);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen); painter.setBrush(QColor(0, 0, 0, 150));
        painter.drawRoundedRect(QRectF(0, 0, w, h), pad * 0.6, pad * 0.6);
        painter.setPen(QColor(235, 235, 235));
        int y = pad / 2;
        for (int i = 0; i < lines.size(); ++i) {
            const int line = QFontMetrics(fonts[size_t(i)]).height();
            painter.setFont(fonts[size_t(i)]);
            painter.drawText(QRect(0, y, w, line), Qt::AlignCenter, lines[i]);
            y += line;
        }
    }
    auto image = std::make_shared<engine::GpuOverlayImage>();
    image->serial = engine::GpuOverlayMailbox::nextSerial();
    image->canvasWidth = uint32_t(width); image->canvasHeight = uint32_t(height);
    image->rectW = uint32_t(w); image->rectH = uint32_t(h);
    // Corners: 0 top left, 1 top right, 2 bottom left, 3 bottom right; -1 bottom centre.
    image->rectX = uint32_t(corner < 0 ? (width - w) / 2 : corner & 1 ? width - w - margin : margin);
    image->rectY = uint32_t(corner < 0 || corner & 2 ? height - h - margin : margin);
    image->pixels.resize(size_t(w) * size_t(h) * 4u);
    for (int y = 0; y < h; ++y) std::memcpy(image->pixels.data() + size_t(y) * size_t(w) * 4u, picture.constScanLine(y), size_t(w) * 4u);
    return image;
}
}
// Called five times a second: draws only what changed.
void QmlPlayerBridge::drawNotices() {
    auto& stack = impl_->engine.notices();
    const auto show = [](engine::GpuOverlayMailbox& box, QString& shown, const QStringList& lines, int divisor, int corner) {
        const auto extent = box.extent.load(std::memory_order_relaxed);
        const auto key = lines.isEmpty() || !extent ? QString() : lines.join(u'\n') + QString::number(extent) + u'/' + QString::number(corner);
        if (key == shown) return;
        shown = key;
        box.publish(key.isEmpty() ? nullptr : noticeImage(extent, lines, std::max(12, int(extent & 0xffffffffu) / divisor), corner));
    };
    QStringList clock;
    if (impl_->prefBool("clockOn", false))
        clock << QTime::currentTime().toString(impl_->prefBool("clockSeconds", false) ? QStringLiteral("HH:mm:ss") : QStringLiteral("HH:mm"));
    show(stack.gameSubHud, impl_->clockShown, clock, 32, std::clamp(impl_->prefs.value(QStringLiteral("clockCorner"), 1).toInt(), 0, 3));

    QStringList text;
    if (impl_->calibrationStep >= 0 && impl_->engine.pictureExtrasStatus().hdr) {
        const auto value = [&](const char* key, int fallback) { return impl_->calibrationDraft.value(QLatin1String(key), fallback).toInt(); };
        switch (impl_->calibrationStep) {
        case 0: text << QStringLiteral("1 de 4 · Brillo máximo: %1 nits").arg(value("calPeak", 1000)) << QStringLiteral("Sube hasta que el cuadrado del centro deje de verse."); break;
        case 1: text << QStringLiteral("2 de 4 · Blanco de referencia: %1 nits").arg(value("calWhite", 203)) << QStringLiteral("Debe verse como un papel bien iluminado, sin deslumbrar."); break;
        case 2: text << QStringLiteral("3 de 4 · Punto de blanco: %1 K, tinte %2").arg(value("calTemp", 6500)).arg(value("calTint", 0)) << QStringLiteral("Los grises deben verse neutros, sin tono azul, amarillo, verde ni rosa."); break;
        default: text << QStringLiteral("4 de 4 · Saturación: %1 %").arg(value("calSat", 100)) << QStringLiteral("Colores vivos pero naturales. Fíjate en la piel y en la hierba."); break;
        }
    }
    show(stack.subtitles, impl_->calibrationShown, text, 36, -1);
}
}
