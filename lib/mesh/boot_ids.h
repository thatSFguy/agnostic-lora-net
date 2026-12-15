#pragma once
#include <stdint.h>

namespace mesh {

// Where each packet-number space starts after a boot, from 6 random bytes. Peers remember the
// last 64 (sender, packet id) pairs with no ageing, so a node that restarted at 0 had its first
// packets dropped as duplicates. Every number space that goes on the air must be in here.
struct BootIds {
    uint16_t sar_xfer;   // fragmented transfers
    uint16_t data_seq;   // user data
    uint16_t loc_pktid;  // control plane: command acks, status and firmware replies, floods
};

inline BootIds boot_ids(const uint8_t r[6]) {
    return { (uint16_t)(r[0] | (r[1] << 8)), (uint16_t)(r[2] | (r[3] << 8)), (uint16_t)(r[4] | (r[5] << 8)) };
}

}  // namespace mesh
