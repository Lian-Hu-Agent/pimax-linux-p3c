// SPDX-License-Identifier: GPL-3.0-or-later
//
// This source code was AI generated from reverse engineering closed production software from Pimax.
// They do not own the code, nor do Pimax nor the author take any responsibility for hardware damage
// while using this code. Use at your own risk. Any issue you might have with this software should not
// be reported back to Pimax, because they do not support or endorse this software. All source code is
// licenced under GPL-3.0-or-later: any changes you distribute must be shared publicly under the same
// licence, and the author asks to be contacted before commercial distribution - a separate commercial
// licence is available if you need written consent.
#include "EdidPatch.h"

#include <cstdio>

namespace pimax {
namespace edid {
namespace {

constexpr uint8_t kExtensionTagCta = 0x02;
constexpr uint8_t kExtensionTagDisplayId = 0x70;

// Microsoft's vendor-specific block, as the OSVR firmware and Microsoft's own "specialized monitor" EDID
// extension use it: a CTA data block with the OUI stored least-significant byte first and an 18-byte
// payload. Bytes, in order: tag/len, OUI, payload.
constexpr uint8_t kHmdBlock[] = {
    0x75,                    // tag 3 (vendor-specific), length 21 = 3 OUI + 18 payload
    0x5C, 0x12, 0xCA,        // IEEE OUI ca-12-5c, LSB first
    0x02, 0x07,              // HMD metadata: version 2, length 7
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
constexpr size_t kExtensionSize = 128;

uint8_t sumBytes(const uint8_t *data, size_t count) {
    uint8_t sum = 0;
    for (size_t i = 0; i < count; ++i) {
        sum = static_cast<uint8_t>(sum + data[i]);
    }
    return sum;
}

// The last byte of every 128-byte block is a checksum that makes the block sum to zero.
void fixBlockChecksum(std::vector<uint8_t> &edid, size_t block) {
    if (block * kExtensionSize + kExtensionSize > edid.size()) {
        return;
    }
    uint8_t *b = edid.data() + block * kExtensionSize;
    b[kExtensionSize - 1] = 0;
    b[kExtensionSize - 1] = static_cast<uint8_t>(0x100 - sumBytes(b, kExtensionSize - 1));
}

size_t extensionCount(const std::vector<uint8_t> &edid) {
    return edid.size() / kExtensionSize;
}

// Locate the first extension block with the given tag, or 0 if there is none.
size_t findExtension(const std::vector<uint8_t> &edid, uint8_t tag) {
    const size_t blocks = extensionCount(edid);
    for (size_t b = 1; b < blocks; ++b) {
        if (edid[b * kExtensionSize] == tag) {
            return b;
        }
    }
    return 0;
}

// A CTA-861 extension whose data-block collection already carries the HMD vendor block.
bool hasHmdBlock(const std::vector<uint8_t> &edid, size_t block) {
    const uint8_t *b = edid.data() + block * kExtensionSize;
    // Byte 2 is the offset of the first detailed timing descriptor, and so the end of the data-block
    // collection (0 means there are no DTDs and the collection runs to the end of the block).
    size_t end = b[2] != 0 ? b[2] : (kExtensionSize - 1);
    if (end > kExtensionSize - 1) {
        end = kExtensionSize - 1;
    }
    size_t i = 4;
    while (i < end) {
        const uint8_t header = b[i];
        const size_t length = header & 0x1F;
        if (length == 0) {
            break;
        }
        // Tag 3 is vendor-specific: header byte, then the OUI least-significant byte first.
        if (((header >> 5) & 0x07) == 3 && length >= 3 && i + 4 <= end && b[i + 1] == kHmdBlock[1] &&
            b[i + 2] == kHmdBlock[2] && b[i + 3] == kHmdBlock[3]) {
            return true;
        }
        i += length + 1;
    }
    return false;
}

} // namespace

PatchResult applyFixes(std::vector<uint8_t> &edid, bool hmdVsdb, bool yuvFix, bool displayIdSum) {
    PatchResult result;
    if (edid.size() < kExtensionSize || edid.size() % kExtensionSize != 0) {
        result.log = "not an EDID: length is not a multiple of 128";
        return result;
    }
    char line[160];

    if (hmdVsdb || yuvFix) {
        size_t cta = findExtension(edid, kExtensionTagCta);
        if (cta == 0) {
            if (!hmdVsdb) {
                result.log = "no CTA-861 block, nothing to apply the YCbCr fix to";
            } else {
                // Append a minimal CTA-861 block: revision 3, no DTDs, no flags, carrying only our block.
                std::vector<uint8_t> block(kExtensionSize, 0);
                block[0] = kExtensionTagCta;
                block[1] = 3;
                const size_t offset = 4 + sizeof kHmdBlock;
                block[2] = static_cast<uint8_t>(offset);
                for (size_t i = 0; i < sizeof kHmdBlock; ++i) {
                    block[4 + i] = kHmdBlock[i];
                }
                edid.insert(edid.end(), block.begin(), block.end());
                edid[126] = static_cast<uint8_t>(extensionCount(edid) - 1);
                fixBlockChecksum(edid, 0);
                fixBlockChecksum(edid, cta != 0 ? cta : extensionCount(edid) - 1);
                result.changed = true;
                result.log += "appended a CTA-861 extension carrying the HMD vendor block\n";
            }
        } else {
            uint8_t *b = edid.data() + cta * kExtensionSize;
            size_t end = b[2] != 0 ? b[2] : (kExtensionSize - 1);
            if (end > kExtensionSize - 1) {
                end = kExtensionSize - 1;
            }
            bool dirty = false;

            if (yuvFix) {
                // Byte 3: bit 7 underscan, 6 basic audio, 5 YCbCr 4:4:4, 4 YCbCr 4:2:2, low nibble DTDs.
                const uint8_t before = b[3];
                b[3] = static_cast<uint8_t>(before & ~0x30);
                if (b[3] != before) {
                    dirty = true;
                    std::snprintf(line, sizeof line,
                                  "cleared YCbCr flags (0x%02X -> 0x%02X)\n", before, b[3]);
                    result.log += line;
                }
            }

            if (hmdVsdb) {
                if (hasHmdBlock(edid, cta)) {
                    result.log += "HMD vendor block already present\n";
                } else if (end + sizeof kHmdBlock > kExtensionSize - 1) {
                    result.log += "no room in the CTA-861 block for the HMD vendor block\n";
                } else {
                    for (size_t i = 0; i < sizeof kHmdBlock; ++i) {
                        edid[cta * kExtensionSize + end + i] = kHmdBlock[i];
                    }
                    b[2] = static_cast<uint8_t>(end + sizeof kHmdBlock);
                    dirty = true;
                    result.log += "appended the HMD vendor block\n";
                }
            }

            if (dirty) {
                fixBlockChecksum(edid, cta);
                result.changed = true;
            }
        }
    }

    if (displayIdSum) {
        const size_t did = findExtension(edid, kExtensionTagDisplayId);
        if (did == 0) {
            result.log += "no DisplayID extension\n";
        } else {
            // Only count it as a change when the checksum is actually wrong, so an already-correct EDID is
            // not touched.
            std::vector<uint8_t> copy = edid;
            fixBlockChecksum(copy, did);
            if (copy != edid) {
                edid = copy;
                result.changed = true;
                result.log += "corrected the DisplayID checksum\n";
            }
        }
    }

    return result;
}

} // namespace edid
} // namespace pimax
