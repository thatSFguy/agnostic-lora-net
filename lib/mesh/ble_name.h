#pragma once
#include <stddef.h>
#include <stdio.h>

namespace mesh {

static const size_t BLE_NAME_FRIENDLY_MAX = 20;
static const size_t BLE_NAME_BUF = BLE_NAME_FRIENDLY_MAX + 7;   // "RNode " + 20 + NUL

// The Bluetooth name. Clients filter on the prefix: Reticulum apps look for "RNode ", the web
// page and the desktop app also for "RLM-". After it the friendly name, else the start of the id. It
// must stay within 29 characters to fit the 31-byte scan response.
inline void ble_adv_name(char* out, size_t cap, bool rnode, const char* name, const char* id_hex) {
    if (rnode) {
        if (name[0]) snprintf(out, cap, "RNode %s", name);
        else         snprintf(out, cap, "RNode %.4s", id_hex);
    } else {
        if (name[0]) snprintf(out, cap, "RLM-%s", name);
        else         snprintf(out, cap, "RLM-%.8s", id_hex);
    }
}

}  // namespace mesh
