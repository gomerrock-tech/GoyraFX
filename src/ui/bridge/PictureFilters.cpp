// SPDX-License-Identifier: GPL-3.0-only
// QML bridge: the ShaderGlass filter library (gfx::FilterChain).
#include "../QmlPlayerBridge_p.h"
#include "veyra/gfx/FilterChain.h"
#include "veyra/gfx/PictureTools.h"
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
    impl_->engine.setPictureExtras(std::move(extras));
}
}
