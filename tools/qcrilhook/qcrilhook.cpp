/*
 * vg-qcrilhook - QCRIL OEM hook probe tool for Xiaomi vangogh (SM7250).
 *
 * Talks to the vendor HIDL service
 *   vendor.qti.hardware.radio.qcrilhook@1.0::IQtiOemHook
 * (instance names "oemhook0".."oemhookN"; oemhookN is qcrild instance N,
 * which serves SIM slot N) and sends QCRIL OEM hook events.
 *
 * Verified event ids (from libril-qc-hal-qmi.so qcril_qmi_oem_events_init,
 * see QCRILHOOK-TOOL.md):
 *   0x8029e  QCRIL_EVT_HOOK_SA_NSA_SWITCH_STATE_REQ        (setter only)
 *   0x802ab  QCRIL_EVT_HOOK_GET_NR5G_FULL_VOICE_SUPPORT_REQ
 *   0x802ac  QCRIL_EVT_HOOK_SET_NR5G_FULL_VOICE_SUPPORT_REQ
 *
 * Read-only by default: set-* subcommands only print the frame unless
 * --i-know is given, because they write modem persistent configuration
 * (NAS SET_SYSTEM_SELECTION_PREFERENCE / SET_NR5G_FULL_VOICE).
 *
 * WARNING: IQtiOemHook::setCallback replaces the single response callback
 * stored by qcrild; after this tool exits, other OEM hook clients in the
 * system may stop receiving responses until qcrild is restarted.
 */

#define LOG_TAG "vg-qcrilhook"

#include <android/hidl/base/1.0/IBase.h>
#include <android/hidl/manager/1.0/IServiceManager.h>
#include <hidl/HidlBinderSupport.h>
#include <hidl/HidlSupport.h>
#include <hidl/HidlTransportSupport.h>
#include <hidl/ServiceManagement.h>
#include <hidl/Status.h>
#include <log/log.h>

#include <vendor/qti/hardware/radio/qcrilhook/1.0/IQtiOemHook.h>
#include <vendor/qti/hardware/radio/qcrilhook/1.0/IQtiOemHookIndication.h>
#include <vendor/qti/hardware/radio/qcrilhook/1.0/IQtiOemHookResponse.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using ::android::sp;
using ::android::hardware::Void;
using ::android::hardware::hidl_vec;
using ::android::hardware::Return;
using ::android::hidl::base::V1_0::IBase;
using ::vendor::qti::hardware::radio::qcrilhook::V1_0::IQtiOemHook;
using ::vendor::qti::hardware::radio::qcrilhook::V1_0::IQtiOemHookIndication;
using ::vendor::qti::hardware::radio::qcrilhook::V1_0::IQtiOemHookResponse;

namespace {

// ---- verified QCRIL event ids ------------------------------------------

constexpr int32_t kEvtSaNsaSwitchState = 0x8029e;
constexpr int32_t kEvtGetNr5gFullVoice = 0x802ab;
constexpr int32_t kEvtSetNr5gFullVoice = 0x802ac;

// QCRIL instance -> servicemanager instance name is "oemhook" + N.
constexpr int kMaxSlot = 2;

// -----------------------------------------------------------------------

std::mutex g_mu;
std::condition_variable g_cv;
bool g_done = false;
int32_t g_error = -1;
int32_t g_serial = -1;
std::vector<uint8_t> g_payload;

void printHex(const char* prefix, const std::vector<uint8_t>& v) {
    fprintf(stderr, "%s(%zu):", prefix, v.size());
    for (uint8_t b : v) fprintf(stderr, " %02x", b);
    fputc('\n', stderr);
}

void appendI32(std::vector<uint8_t>& v, int32_t x) {
    uint8_t b[4];
    memcpy(b, &x, sizeof(b));
    v.insert(v.end(), b, b + sizeof(b));
}

std::vector<uint8_t> buildFrame(int32_t eventId, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> f;
    static const char kMagic[] = "QOEMHOOK";
    f.insert(f.end(), kMagic, kMagic + 8);
    appendI32(f, eventId);
    appendI32(f, static_cast<int32_t>(payload.size()));
    f.insert(f.end(), payload.begin(), payload.end());
    return f;
}

std::vector<uint8_t> i32Payload(int32_t x) {
    std::vector<uint8_t> v;
    appendI32(v, x);
    return v;
}

// Names from hardware/interfaces/radio/1.0/types.hal (RadioError).
const char* radioErrorName(int32_t e) {
    switch (e) {
        case 0: return "NONE";
        case 1: return "RADIO_NOT_AVAILABLE";
        case 2: return "GENERIC_FAILURE";
        case 6: return "REQUEST_NOT_SUPPORTED";
        case 38: return "INTERNAL_ERR";
        case 40: return "MODEM_ERR";
        default: return "UNKNOWN";
    }
}

struct ResponseImpl : public IQtiOemHookResponse {
    Return<void> oemHookRawResponse(int32_t serial, int32_t errorCode,
                                    const hidl_vec<uint8_t>& data) override {
        std::lock_guard<std::mutex> lk(g_mu);
        g_serial = serial;
        g_error = errorCode;
        g_payload.assign(data.begin(), data.end());
        g_done = true;
        g_cv.notify_one();
        return Void();
    }
};

struct IndicationImpl : public IQtiOemHookIndication {
    Return<void> oemHookRawIndication(const hidl_vec<uint8_t>& data) override {
        std::vector<uint8_t> v(data.begin(), data.end());
        printHex("indication", v);
        return Void();
    }
};

sp<IQtiOemHook> openHook(int slot) {
    std::string name = "oemhook" + std::to_string(slot);
    sp<::android::hidl::manager::V1_0::IServiceManager> sm =
            ::android::hardware::defaultServiceManager();
    if (sm == nullptr) {
        fprintf(stderr, "error: cannot reach hwservicemanager\n");
        return nullptr;
    }
    Return<sp<IBase>> r = sm->get(IQtiOemHook::descriptor, name);
    if (!r.isOk()) {
        fprintf(stderr, "error: servicemanager get(%s) failed: %s\n", name.c_str(),
                r.description().c_str());
        return nullptr;
    }
    sp<IBase> base = r;
    if (base == nullptr) {
        fprintf(stderr, "error: service '%s' not registered\n", name.c_str());
        return nullptr;
    }
    // castFrom() only checks the interface descriptor (interfaceChain), not
    // the interface hash, so it works with our locally regenerated package.
    sp<IQtiOemHook> hook = IQtiOemHook::castFrom(base);
    if (hook == nullptr) {
        fprintf(stderr, "error: '%s' is not IQtiOemHook\n", name.c_str());
        return nullptr;
    }
    return hook;
}

// Sends a frame and waits for the matching response.
// Returns false on transport/setup failure; *errorOut/*payloadOut hold the
// QCRIL-level result when true.
bool transact(const sp<IQtiOemHook>& hook, int32_t eventId,
              const std::vector<uint8_t>& payload, int timeoutSec,
              int32_t* errorOut, std::vector<uint8_t>* payloadOut) {
    const std::vector<uint8_t> frame = buildFrame(eventId, payload);
    // OEM tokens must stay below 0x40000000: qcrild converts them to RIL
    // tokens with ^ 0xC0000000 and back.
    static int32_t counter = 1;
    const int32_t serial = counter++;

    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_done = false;
        g_error = -1;
        g_serial = -1;
        g_payload.clear();
    }

    Return<void> sr = hook->setCallback(new ResponseImpl(), new IndicationImpl());
    if (!sr.isOk()) {
        fprintf(stderr, "error: setCallback failed: %s\n", sr.description().c_str());
        return false;
    }

    Return<void> rr = hook->oemHookRawRequest(serial, hidl_vec<uint8_t>(frame));
    if (!rr.isOk()) {
        fprintf(stderr, "error: oemHookRawRequest failed: %s\n", rr.description().c_str());
        return false;
    }

    std::unique_lock<std::mutex> lk(g_mu);
    if (!g_cv.wait_for(lk, std::chrono::seconds(timeoutSec), [] { return g_done; })) {
        fprintf(stderr, "error: no response for serial %d after %d s\n", serial, timeoutSec);
        return false;
    }
    if (g_serial != serial) {
        fprintf(stderr, "warning: response serial %d != request serial %d\n", g_serial,
                serial);
    }
    *errorOut = g_error;
    *payloadOut = g_payload;
    return true;
}

void printResult(int32_t error, const std::vector<uint8_t>& payload) {
    printf("qcril_error=%d (%s)\n", error, radioErrorName(error));
    printf("payload_len=%zu\n", payload.size());
    if (!payload.empty()) {
        printf("payload:");
        for (uint8_t b : payload) printf(" %02x", b);
        printf("\n");
    }
}

void usage() {
    fprintf(stderr,
            "usage:\n"
            "  vg-qcrilhook [--slot N] get-vonr\n"
            "      read NR5G full voice (VoNR) state  (event 0x802ab)\n"
            "  vg-qcrilhook [--slot N] get-sa\n"
            "      explain why SA/NSA state cannot be read with this HAL\n"
            "  vg-qcrilhook [--slot N] set-vonr <0|1> --i-know\n"
            "      WRITE VoNR state (event 0x802ac); without --i-know only dumps bytes\n"
            "  vg-qcrilhook [--slot N] set-sa <sa|nsa|reset> --i-know\n"
            "      WRITE SA/NSA mode (event 0x8029e); without --i-know only dumps bytes\n"
            "\n"
            "  --slot N   qcrild instance / service 'oemhookN' (default 0)\n"
            "  --i-know   required to actually send a write request\n");
}

}  // namespace

int main(int argc, char** argv) {
    int slot = 0;
    bool iKnow = false;
    std::vector<std::string> args;

    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--slot") {
            if (i + 1 >= argc) {
                usage();
                return 1;
            }
            slot = atoi(argv[++i]);
            if (slot < 0 || slot > kMaxSlot) {
                fprintf(stderr, "error: --slot must be 0..%d\n", kMaxSlot);
                return 1;
            }
        } else if (a == "--i-know") {
            iKnow = true;
        } else if (a == "-h" || a == "--help") {
            usage();
            return 0;
        } else {
            args.push_back(a);
        }
    }

    if (args.empty()) {
        usage();
        return 1;
    }
    const std::string cmd = args[0];

    // Responses arrive as binder callbacks; the hwbinder pool must be running
    // (callerWillJoin=false: one pool thread, main thread keeps waiting).
    ::android::hardware::configureRpcThreadpool(1, false);

    if (cmd == "get-vonr") {
        sp<IQtiOemHook> hook = openHook(slot);
        if (hook == nullptr) return 2;
        int32_t error = -1;
        std::vector<uint8_t> payload;
        if (!transact(hook, kEvtGetNr5gFullVoice, {}, 35, &error, &payload)) return 3;
        printResult(error, payload);
        if (error == 0 && payload.size() >= 4) {
            int32_t v;
            memcpy(&v, payload.data(), 4);
            printf("nr5g_full_voice=%d (%s)\n", v,
                   v == 1 ? "enabled" : (v == 0 ? "disabled" : "unexpected"));
        }
        return error == 0 ? 0 : 4;
    }

    if (cmd == "get-sa") {
        // There is no QCRIL OEM hook that reads the SA/NSA switch state in
        // this vendor HAL: only QCRIL_EVT_HOOK_SA_NSA_SWITCH_STATE_REQ
        // (0x8029e) exists and it is a setter.
        fprintf(stderr,
                "error: no read hook for 5G SA/NSA state exists in this vendor HAL.\n"
                "       Only 0x8029e (SA/NSA switch setter) is registered; it maps to\n"
                "       NAS SET_SYSTEM_SELECTION_PREFERENCE (mask 0x%08x/0x%08x/0x%08x)\n"
                "       and returns an empty response. Read the mode with\n"
                "       'dumpsys telephony.registry' or QMI NAS GET_* instead.\n",
                0xCFFFFFFF, 0xDFFFFFFF, 0xEFFFFFFF);
        return 2;
    }

    if (cmd == "set-vonr") {
        if (args.size() < 2) {
            usage();
            return 1;
        }
        int32_t v = atoi(args[1].c_str());
        if (v != 0 && v != 1) {
            fprintf(stderr, "error: set-vonr takes 0 or 1\n");
            return 1;
        }
        const std::vector<uint8_t> frame = buildFrame(kEvtSetNr5gFullVoice, i32Payload(v));
        if (!iKnow) {
            printf("dry-run: not sending. frame that would be sent:\n");
            for (uint8_t b : frame) printf("%02x ", b);
            printf("\n(event=0x%x payload=int32 %d; add --i-know to send)\n",
                   kEvtSetNr5gFullVoice, v);
            return 0;
        }
        sp<IQtiOemHook> hook = openHook(slot);
        if (hook == nullptr) return 2;
        int32_t error = -1;
        std::vector<uint8_t> payload;
        if (!transact(hook, kEvtSetNr5gFullVoice, i32Payload(v), 35, &error, &payload)) {
            return 3;
        }
        printResult(error, payload);
        return error == 0 ? 0 : 4;
    }

    if (cmd == "set-sa") {
        if (args.size() < 2) {
            usage();
            return 1;
        }
        // qcril_qmi_nas_handle_oem_hook_NR5G_SA_NSA_switch:
        //   1 -> 0xCFFFFFFF, 2 -> 0xDFFFFFFF, anything else -> 0xEFFFFFFF
        int32_t v;
        const std::string mode = args[1];
        if (mode == "sa") {
            v = 1;
        } else if (mode == "nsa") {
            v = 2;
        } else if (mode == "reset") {
            v = 0;
        } else {
            v = atoi(mode.c_str());
        }
        const std::vector<uint8_t> frame = buildFrame(kEvtSaNsaSwitchState, i32Payload(v));
        if (!iKnow) {
            printf("dry-run: not sending. frame that would be sent:\n");
            for (uint8_t b : frame) printf("%02x ", b);
            printf("\n(event=0x%x payload=int32 %d -> mask 0x%08x; add --i-know to send)\n",
                   kEvtSaNsaSwitchState, v,
                   v == 1 ? 0xCFFFFFFF : (v == 2 ? 0xDFFFFFFF : 0xEFFFFFFF));
            return 0;
        }
        sp<IQtiOemHook> hook = openHook(slot);
        if (hook == nullptr) return 2;
        int32_t error = -1;
        std::vector<uint8_t> payload;
        if (!transact(hook, kEvtSaNsaSwitchState, i32Payload(v), 35, &error, &payload)) {
            return 3;
        }
        printResult(error, payload);
        return error == 0 ? 0 : 4;
    }

    usage();
    return 1;
}
