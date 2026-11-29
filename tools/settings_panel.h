// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
// The settings panel: a SteamVR dashboard overlay whose content is painted with Qt.
//
// Kept behind a small interface so the guide app can own the process and the lifetime without knowing how the
// page is drawn or where the state comes from.
#pragma once

#include <openvr.h>

namespace panel {

class Panel {
public:
    Panel();
    ~Panel();
    Panel(const Panel &) = delete;
    Panel &operator=(const Panel &) = delete;

    // Creates the dashboard overlay and paints the first page. `selfPath` is used to run the tools.
    bool create(vr::IVROverlay *overlay, const char *selfPath);
    // Drains pointer events and re-uploads the page only when what it says has changed.
    void poll(double now);
    void destroy();
    // Paints one page from the status file and writes it as raw RGBA. No overlay, no runtime.
    bool preview(const char *outPath);

private:
    struct Impl;
    Impl *impl_;
};

}  // namespace panel

// True when the user asked the panel to close; the host loop should then shut down.
extern bool gPanelShouldExit;

// Runs the panel until it is closed or the runtime goes away. Steals no VR handles: the caller has already
// initialised OpenVR and keeps ownership of shutdown.
int runSettingsPanel(vr::IVROverlay *overlay, const char *selfPath);

// Paints the page from the status file and writes it as raw RGBA, without touching SteamVR. Exists so the
// warnings the page draws can be exercised against fixtures instead of waiting for a driver to fail.
int previewSettingsPanel(const char *outPath);
