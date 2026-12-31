#!/usr/bin/env python3
"""Generate the reviewed Virtual UVC 1.1 IOUSBHostFamily ABI fixture for iPadOS 27.3.1 (24C101).

Outputs UniXNU-sheng/scripts/usb-uvc-24C101.json for pure-kernel ShengVirtualUvcController /
ShengVirtualUvcPort against the stripped 24C101 kernelcache.
"""
import hashlib
import json
import struct
import sys
from pathlib import Path

SERIES = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(SERIES / "UniXNU/kits/XnuPrelink"))
from kc_image import Image

KC_PATH = SERIES / "UniXNU/out/ipsw/24C101/kernelcache.decompressed"
REF_PATH = Path(__file__).with_name("usb-uvc-26C5035r.json")
OUT_PATH = Path(__file__).with_name("usb-uvc-24C101.json")

# Verified against 24C101 kernelcache.decompressed (sha256: 9d1cf9164941f25280b7c5111397441c196e3a201b6096a2e8de7b4286de2831).
HC_VT = 0xFFFFFE000842B5F8
HC_BASE = 168
HC_COUNT = 281
HC_SIZE = 0x600

PORT_VT = 0xFFFFFE000842C900
PORT_BASE = 168
PORT_COUNT = 239
PORT_SIZE = 0x3F8

PURE_VIRTUAL = 0xFFFFFE000B64E234


def discriminator(name: str) -> int:
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask
    key = bytes([0xB5, 0xD4, 0xC9, 0xEB, 0x79, 0x10, 0x4A, 0x79,
                 0x6F, 0xEC, 0x8B, 0x1B, 0x42, 0x87, 0x81, 0xD4])
    k0, k1 = struct.unpack("<2Q", key)
    v = [0x736F6D6570736575 ^ k0, 0x646F72616E646F6D ^ k1,
         0x6C7967656E657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n: int) -> None:
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask
            v[1] = rotl(v[1], 13) ^ v[0]
            v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask
            v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask
            v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask
            v[1] = rotl(v[1], 17) ^ v[2]
            v[2] = rotl(v[2], 32)

    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from("<Q", data, i)[0]
        v[3] ^= m
        rounds(2)
        v[0] ^= m
    b = (len(data) << 56) & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b
    rounds(2)
    v[0] ^= b
    v[2] ^= 0xFF
    rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xFFFF + 1


def build_class(fix, ref_cls, vt: int, base_slots: int, count: int, inst_size: int, bindings: dict) -> dict:
    cls_name = ref_cls["class"]
    ref_base = ref_cls["base_slots"]
    ref_slots = ref_cls["slots"]
    assert len(ref_slots) - ref_base == count - base_slots

    slots = []
    pure_slots = []
    for i in range(count):
        target, kind, _, diversity = fix[vt + 8 * i][:4]
        assert kind == 1, f"{cls_name} slot {i} not auth"
        slots.append([hex(target), hex(diversity)])
        if target == PURE_VIRTUAL:
            pure_slots.append(i)
    assert not (fix.get(vt + 8 * count) and fix[vt + 8 * count][1] == 1), f"{cls_name} vtable longer than {count}"

    # Verify every class-specific slot diversity matches 26C5035r 1-to-1 and remap methods/macros.
    shift = ref_base - base_slots
    assert [i - shift for i in ref_cls["pure_slots"]] == pure_slots, f"{cls_name} pure_slots mismatch"

    methods = {}
    for i in range(base_slots, count):
        ref_i = i + shift
        assert slots[i][1] == ref_slots[ref_i][1], f"{cls_name} slot {i} diversity mismatch"
        methods[str(i)] = dict(ref_cls["methods"][str(ref_i)])

    macros = {}
    for ref_i_s, macro in ref_cls["macros"].items():
        new_i = int(ref_i_s) - shift
        assert base_slots <= new_i < count
        macros[str(new_i)] = macro

    # Remap IOService overrides by matching exact PAC diversity inside 0..base_slots.
    div_to_idx = {}
    for i in range(base_slots):
        div_to_idx.setdefault(int(slots[i][1], 16), []).append(i)

    ioservice_overrides = []
    for ref_idx, sym in ref_cls["ioservice_overrides"]:
        ref_div = int(ref_slots[ref_idx][1], 16)
        matches = div_to_idx.get(ref_div, [])
        assert len(matches) == 1, f"{cls_name} override {sym} ({ref_div:#x}) matches={matches}"
        ioservice_overrides.append([matches[0], sym])

    return {
        "class": cls_name,
        "vtable": hex(vt),
        "base_slots": base_slots,
        "instance_size": hex(inst_size),
        "pure_slots": pure_slots,
        "ioservice_overrides": ioservice_overrides,
        "slots": slots,
        "methods": methods,
        "macros": macros,
        "bindings": bindings,
    }


def main() -> None:
    raw = KC_PATH.read_bytes()
    sha = hashlib.sha256(raw).hexdigest()
    fix = Image(raw).fixups()
    ref = json.loads(REF_PATH.read_text())

    hc = build_class(
        fix, ref["controller"], HC_VT, HC_BASE, HC_COUNT, HC_SIZE,
        {
            "__ZN22AppleUSBHostControllerC2EPK11OSMetaClass": "0xfffffe000a799648",
            "__ZN22AppleUSBHostControllerD2Ev": "0xfffffe000a799680",
            "__ZN22AppleUSBHostController10gMetaClassE": "0xfffffe000bc11a50",
            "__ZTV22AppleUSBHostController": hex(HC_VT - 16),
        },
    )
    port = build_class(
        fix, ref["port"], PORT_VT, PORT_BASE, PORT_COUNT, PORT_SIZE,
        {
            "__ZN16AppleUSBHostPortC2EPK11OSMetaClass": "0xfffffe000a7aed34",
            "__ZN16AppleUSBHostPortD2Ev": "0xfffffe000a7aed6c",
            "__ZN16AppleUSBHostPort10gMetaClassE": "0xfffffe000bc11b08",
            "__ZTV16AppleUSBHostPort": hex(PORT_VT - 16),
        },
    )

    # Sanity-check virtual helper targets directly against vtable fixups.
    assert port["slots"][21][0] == "0xfffffe000a7af494"
    assert port["slots"][169][0] == "0xfffffe000a7bc4cc"
    assert port["slots"][169][1] == hex(discriminator("_ZN16AppleUSBHostPort5resetEjNS_37AppleUSBHostPortTerminateDeviceReasonE"))

    helpers = {
        "__ZNK17AppleUSBIORequest7getPipeEv": "0xfffffe000a809088",
        "__ZNK17AppleUSBIORequest9getDeviceEv": "0xfffffe000a80907c",
        "__ZN17AppleUSBIORequest8completeEv": "0xfffffe000a8074d8",
        "__ZNK17AppleUSBIORequest9getBufferEv": "0xfffffe000a8090a0",
        "__ZNK17AppleUSBIORequest11getIOLengthEv": "0xfffffe000a8090b8",
        "__ZNK17AppleUSBIORequest10getRequestEv": "0xfffffe000a8090e8",
        "__ZN17AppleUSBIORequest9setStatusEi": "0xfffffe000a8090f4",
        "__ZN17AppleUSBIORequest19setBytesTransferredEj": "0xfffffe000a809100",
        "__ZN17AppleUSBIORequest12setTimeStampEy": "0xfffffe000a80910c",
        "__ZNK15IOUSBHostDevice10getAddressEv": "0xfffffe000a7ec780",
        "__ZN13IOUSBHostPipe24withDescriptorsAndOwnersEPKN11StandardUSB18EndpointDescriptorEPKNS0_23ConfigurationDescriptorEP22AppleUSBHostControllerP15IOUSBHostDeviceP18IOUSBHostInterfaceht": "0xfffffe000a7f9198",
        "__ZN13IOUSBHostPipe21getEndpointDescriptorENS_29tGetEndpointDescriptorOptionsE": "0xfffffe000a7fa784",
        "__ZN16AppleUSBHostPort4initEP12OSDictionary": "0xfffffe000a7af494",
        "__ZN16AppleUSBHostPort5resetEjNS_37AppleUSBHostPortTerminateDeviceReasonE": "0xfffffe000a7bc4cc",
    }
    assert set(helpers) == set(ref["helpers"])

    abi = {
        "kernelcache_sha256": sha,
        "collection_slide": "0x1f000000000",
        "controller": hc,
        "port": port,
        "helpers": helpers,
    }
    OUT_PATH.write_text(json.dumps(abi, indent=1) + "\n")
    print(f"wrote {OUT_PATH} (HC={len(hc['slots'])} slots, Port={len(port['slots'])} slots, helpers={len(helpers)})")


if __name__ == "__main__":
    main()
