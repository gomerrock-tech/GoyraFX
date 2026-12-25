// SPDX-License-Identifier: GPL-3.0-only
// Every frame generation backend must pass validation and survive being saved and
// loaded, with every multiplier the interface offers. LSFG and CapturaFX were once
// added to the enumeration but not to these limits.
#include "veyra/engine/DisplayFgBudget.h"
#include "veyra/engine/PresetLibrary.h"
#include "veyra/engine/PresetStore.h"
#include <windows.h>
#include <cstdio>
#include <filesystem>
#include <string>

using namespace veyra::engine;
namespace {
int failures = 0;
void check(bool ok, int backend, unsigned multiplier, const char* what, const std::string& why = {}) {
    if (ok) return;
    ++failures;
    std::printf("FAIL backend=%d x%u %s %s\n", backend, multiplier, what, why.c_str());
}
}
int main() {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / (L"goyrafx-fg-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    int cases = 0;
    for (int b = 0; b <= int(kLastFrameGenerationBackend); ++b) for (unsigned m = 1; m <= 8; ++m) {
        const auto backend = FrameGenerationBackend(b);
        if (m > 1 && !displayFgMultiplierSelectable(backend, m)) continue;
        ++cases;
        fs::remove_all(dir, ec); fs::create_directories(dir, ec);
        EnhancementSettings s;
        s.frameGenerationBackend = backend; s.multiplier = m;
        check(s.validate().empty(), b, m, "validate", s.validate());
        {
            PresetStore store(dir / L"presets.txt"), again(dir / L"presets.txt");
            check(store.put(L"uno", s) && store.save(), b, m, "PresetStore save");
            check(again.load() && again.entries().size() == 1 && again.entries()[0].settings.frameGenerationBackend == backend &&
                  again.entries()[0].settings.multiplier == m, b, m, "PresetStore load");
        }
        {
            PresetEntry e;
            e.name = L"uno"; e.fg.backend = backend; e.fg.multiplier = m;
            PresetLibrary library(dir / L"library.txt"), again(dir / L"library.txt");
            library.setIncludeBuiltins(false); again.setIncludeBuiltins(false);
            check(library.load() && library.put(e) && library.save(), b, m, "PresetLibrary save");
            check(again.load() && again.entries().size() == 1 && again.entries()[0].fg.backend == backend &&
                  again.entries()[0].fg.multiplier == m, b, m, "PresetLibrary load");
        }
        {
            auto session = ChainSession::initial(s), read = ChainSession::initial(EnhancementSettings{});
            check(session.valid(), b, m, "ChainSession valid");
            ChainSessionStore store(dir / L"session.txt"), again(dir / L"session.txt");
            check(store.save(session), b, m, "ChainSession save");
            const bool loaded = again.load(read);
            EnhancementSettings back;
            read.configurations[0].apply(back);
            check(loaded && read == session && back.frameGenerationBackend == backend && back.multiplier == m, b, m, "ChainSession load");
        }
    }
    fs::remove_all(dir, ec);
    std::printf("fg backends: %d cases, %d failures\n", cases, failures);
    return failures ? 1 : 0;
}
