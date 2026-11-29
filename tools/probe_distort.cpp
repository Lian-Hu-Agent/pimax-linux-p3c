// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "common/Log.h"
#include "display/HeadsetDisplay.h"
#include "driver/Config.h"
#include <cstdio>
int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "config/pimax.json";
    pimax::Log::setLevel(pimax::LogLevel::Error);
    bool loaded = false;
    auto cfg = pimax::config::load(path, &loaded);
    if (!loaded) {
        std::fprintf(stderr, "usage: probe_distort [config.json]\n");
        std::fprintf(stderr, "cannot load '%s'; run it from the repository root or name a config.\n", path);
        return 2;
    }
    pimax::HeadsetDisplay d;
    d.configure(cfg);
    std::printf("--- %s ---\n", path);
    std::printf("   u     v    green(u,v)      red            blue\n");
    const float pts[5][2] = {{0,0},{0,-1},{0,1},{-1,0},{1,0}};
    for (auto &p : pts) {
        auto g = d.computeDistortion(0, 0.5f + 0.5f*p[0], 0.5f + 0.5f*p[1]);
        std::printf(" %5.2f %5.2f  %7.4f %7.4f  %7.4f %7.4f  %7.4f %7.4f\n", p[0], p[1],
                    g.green.x, g.green.y, g.red.x, g.red.y, g.blue.x, g.blue.y);
    }
    return 0;
}
