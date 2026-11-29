// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pimax {
namespace edid {

struct PatchResult {
    bool changed = false;
    std::string log;
};

// The three edits this project needs, applied to a raw EDID blob in place:
//
//   hmdVsdb       append the Microsoft vendor-specific data block that makes the display enumerate as a
//                 non-desktop HMD. Creates a CTA-861 extension block if the EDID has none.
//   yuvFix        clear the YCbCr 4:2:2 and 4:4:4 flags in the CTA-861 block. Some headsets advertise them
//                 and then show nothing when the source picks one.
//   displayIdSum  recompute the checksum of a DisplayID extension block if it is wrong.
//
// Every edit recomputes the checksum it invalidates, and the blob is only touched when something actually
// changes. This is the same transform edid-json-tools' `patch_edid -d -m -y` performs, implemented here so
// the driver does not depend on a Python tool being installed on the user's machine.
PatchResult applyFixes(std::vector<uint8_t> &edid, bool hmdVsdb, bool yuvFix, bool displayIdSum);

} // namespace edid
} // namespace pimax
