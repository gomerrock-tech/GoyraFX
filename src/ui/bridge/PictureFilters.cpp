// SPDX-License-Identifier: GPL-3.0-only
// QML bridge: the ShaderGlass filter library (gfx::FilterChain).
#include "../QmlPlayerBridge_p.h"
#include "veyra/gfx/FilterChain.h"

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
QString QmlPlayerBridge::pictureFilterState() const {
    switch (impl_->engine.pictureFilterState()) {
    case gfx::FilterState::Off: return QStringLiteral("off");
    case gfx::FilterState::Loading: return QStringLiteral("loading");
    case gfx::FilterState::Active: return QStringLiteral("active");
    case gfx::FilterState::Failed: return QStringLiteral("failed");
    case gfx::FilterState::Unsupported: return QStringLiteral("unsupported");
    }
    return {};
}
}
