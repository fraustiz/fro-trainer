// KLBF radio companion (ABI 1): tells KLBF's radio (KLBF_RADIO_DIR) which station the player listens to and
// whether they are in a vehicle, so it follows that station's stream. Nothing else: no menu, no keys, no
// drawing. It replaces the trainer's SHVI_RADIO_LOG, so the radio works with or without the trainer.
//
// Checked every 50 ms. On a change: one line in shvi.log, and Local\KlbfRadioState (same process) is
// updated: magic "RDIO", change count, station, in vehicle.
#include <shvi/natives_full.hpp>
#include <shvi/shvi.hpp>

#include <cstdint>
#include <cstdio>

#include <windows.h>

namespace {

namespace A = shvi::nativedb::all;

bool Valid(const shvi_entity_ref& r) { return r.lo != 0 || r.hi != 0; }

volatile std::int32_t* State() {
    static volatile std::int32_t* state = []() -> volatile std::int32_t* {
        HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 64, L"Local\\KlbfRadioState");
        if (!h) return nullptr;
        return static_cast<volatile std::int32_t*>(MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 64));
    }();
    return state;
}

void ScriptMain(void*) {
    const shvi_api* a = shvi::api();
    const bool ok = shvi::native_exists("GET_PLAYER_RADIO_STATION_INDEX") && shvi::native_exists("PLAYER_PED_ID") &&
                    shvi::native_exists("GET_VEHICLE_PED_IS_USING");
    a->log(ok ? "klbf_radio: running, tells KLBF the station" : "klbf_radio: a native is missing, nothing to do");
    if (!ok) return;
    int lastStation = -1000, lastInVeh = -1;
    for (;;) {
        int inVeh = 0;
        shvi_entity_ref ped = A::PLAYER_PED_ID();
        if (Valid(ped)) inVeh = Valid(A::GET_VEHICLE_PED_IS_USING(ped, false)) ? 1 : 0;
        int station = A::GET_PLAYER_RADIO_STATION_INDEX();
        if (station != lastStation || inVeh != lastInVeh) {
            lastStation = station;
            lastInVeh = inVeh;
            char b[96];
            std::snprintf(b, sizeof(b), "radio: station %d, in vehicle %d", station, inVeh);
            a->log(b);
            if (volatile std::int32_t* s = State()) {
                s[2] = station;
                s[3] = inVeh;
                s[0] = 0x4F494452;  // "RDIO"
                InterlockedIncrement(reinterpret_cast<volatile LONG*>(&s[1]));
            }
        }
        a->script_wait(50);
    }
}

}  // namespace

extern "C" SHVI_PLUGIN_EXPORT int shvi_plugin_load(const shvi_api* a) {
    if (!shvi_api_compatible(a)) return SHVI_E_ABI_MISMATCH;
    shvi::api() = a;
    return a->script_register(SHVI_THIS_MODULE, ScriptMain, nullptr);
}
