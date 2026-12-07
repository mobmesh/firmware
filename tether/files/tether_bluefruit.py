# PlatformIO pre-script for nRF52 tethers: a copy of Bluefruit52Lib in tether_libs/ (lib_extra_dirs) that refuses BLE pairing, found before the framework's.
import os
import shutil

Import("env")  # noqa: F821

ANCHOR = "    case BLE_GAP_EVT_SEC_PARAMS_REQUEST:\n    {\n"
MARK = "// MobMesh tether: pairing refused"
REFUSE = ANCHOR + "      " + MARK + "; the link carries nothing that needs encryption\n" \
    "      sd_ble_gap_sec_params_reply(conn_hdl, BLE_GAP_SEC_STATUS_PAIRING_NOT_SUPP, NULL, NULL);\n" \
    "      break;\n"

fw = env.PioPlatform().get_package_dir("framework-arduinoadafruitnrf52")  # noqa: F821
src = os.path.join(fw, "libraries", "Bluefruit52Lib")
dst = os.path.join(env.subst("$PROJECT_DIR"), "tether_libs", "Bluefruit52Lib")  # noqa: F821
sec = os.path.join(dst, "src", "BLESecurity.cpp")

# The framework copy finds these through the framework; the project copy needs them named.
env.Append(CPPPATH=[os.path.join(fw, "libraries", "Adafruit_nRFCrypto", "src"),  # noqa: F821
                    os.path.join(fw, "libraries", "Adafruit_TinyUSB_Arduino", "src")])

if not os.path.exists(sec):
    shutil.copytree(src, dst)
with open(sec) as f:
    text = f.read()
if MARK not in text:
    if text.count(ANCHOR) != 1:
        raise SystemExit(f"tether_bluefruit: pairing handler not found in {sec}; framework changed, update the patch")
    with open(sec, "w") as f:
        f.write(text.replace(ANCHOR, REFUSE))
    print(f"tether_bluefruit: pairing refused in {sec}")
