#!/usr/bin/env python3
"""Generate and check independent DL/T 645-2007, DL/T 698.45 and IEC 60870-5-104 golden frames.

Every frame is built from spec structure in pure Python (no EdgeC binaries or
libraries are called). The committed manifest records each frame's hex,
length, SHA-256 and expected decoded fields. --check regenerates the manifest
in memory and rejects any drift or checksum mismatch; --selftest proves the
positive and tampered-fixture negative paths without mutating the repository.
"""

import argparse
import hashlib
import json
import os
import struct
import tempfile

HEAD_698 = 0x68
END_698 = 0x16
HEAD_645 = 0x68
END_645 = 0x16


def fcs16(data):
    """PPP FCS-16 (reflected poly 0x8408), independent of EdgeC lookup tables."""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0x8408
            else:
                crc >>= 1
    return crc ^ 0xFFFF


def _u16be(value):
    return struct.pack(">H", value & 0xFFFF)


def _u32be(value):
    return struct.pack(">I", value & 0xFFFFFFFF)


def _u16le(value):
    return struct.pack("<H", value & 0xFFFF)


def oad_int(hex_text):
    return int(hex_text, 16)


def build_698_frame(ctrl, sa_bytes, apdu, sa_type=0, ca=0x10):
    sa_cfg = ((sa_type & 0x03) << 6) | ((len(sa_bytes) - 1) & 0x0F)
    l_field = 9 + len(sa_bytes) + len(apdu)
    header = _u16le(l_field) + bytes([ctrl, sa_cfg]) + sa_bytes + bytes([ca])
    hcs = fcs16(header)
    prefix = bytes([HEAD_698]) + header + _u16le(hcs) + apdu
    fcs = fcs16(prefix[1:])
    frame = prefix + _u16le(fcs) + bytes([END_698])
    assert int.from_bytes(frame[1:3], "little") == len(frame) - 2
    return frame


def _repair_fcs(frame):
    """Recompute the trailing FCS over bytes 1..before-FCS, keeping END."""
    prefix = frame[:-3]
    return prefix + _u16le(fcs16(prefix[1:])) + frame[-1:]


def _u_apdu(code):
    return bytes([HEAD_698, 0x04, code, 0x00, 0x00, 0x00])


def _s_apdu(nr):
    ctrl2 = (nr & 0x7FFF) << 1
    return bytes([HEAD_698, 0x04, 0x01, 0x00]) + _u16le(ctrl2)


def _i_apdu(ns, nr, asdu):
    ctrl1 = (ns & 0x7FFF) << 1
    ctrl2 = (nr & 0x7FFF) << 1
    return (
        bytes([HEAD_698, 4 + len(asdu)])
        + _u16le(ctrl1)
        + _u16le(ctrl2)
        + asdu
    )


def _asdu_header(type_id, sq, count, cot, casdu):
    vsq = (0x80 if sq else 0) | (count & 0x7F)
    return bytes([type_id, vsq]) + _u16le(cot) + _u16le(casdu)


def _ioa3(ioa):
    return bytes([ioa & 0xFF, (ioa >> 8) & 0xFF, (ioa >> 16) & 0xFF])


def _entry(vid, protocol, direction, expect_valid, spec_ref, assumption, raw,
           expected):
    return {
        "id": vid,
        "protocol": protocol,
        "direction": direction,
        "expect_valid": expect_valid,
        "spec_ref": spec_ref,
        "assumption": assumption,
        "hex": raw.hex(),
        "length": len(raw),
        "sha256": hashlib.sha256(raw).hexdigest(),
        "expected": expected,
    }




def build_645_frame(addr_bcd, ctrl, data=b"", wakeup=0, corrupt_cs=False):
    """Build a DL/T 645-2007 frame from spec structure (offset +0x33 data)."""
    if len(addr_bcd) != 6:
        raise ValueError("645 address must be 6 bytes")
    body = bytes([HEAD_645]) + addr_bcd + bytes([HEAD_645, ctrl, len(data)]) + data
    cs = sum(body) & 0xFF
    if corrupt_cs:
        cs ^= 0x01
    return (bytes([0xFE]) * wakeup) + body + bytes([cs, END_645])


def _dlt645_di_wire(di):
    return bytes((((di >> (8 * i)) & 0xFF) + 0x33) & 0xFF for i in range(4))


def _dlt645_bcd(value, nbytes):
    out = bytearray()
    for _ in range(nbytes):
        d = value % 100
        value //= 100
        out.append((((d // 10) << 4) | (d % 10)) + 0x33)
    return bytes(out)


def _decode_645(raw, req_addr=None, allow_wakeup=False):
    skip = 0
    if allow_wakeup:
        while skip < len(raw) and raw[skip] == 0xFE:
            skip += 1
    f = raw[skip:]
    if not f:
        raise ValueError("incomplete: empty 645 frame")
    if f[0] != HEAD_645:
        raise ValueError("bad start sentinel")
    if len(f) < 12:
        raise ValueError("incomplete: 645 frame too short")
    if f[7] != HEAD_645:
        raise ValueError("bad second sentinel")
    l_field = f[9]
    total = l_field + 12
    if len(f) < total:
        raise ValueError("incomplete: truncated 645 frame")
    if len(f) != total:
        raise ValueError("trailing bytes after 645 frame")
    if f[-1] != END_645:
        raise ValueError("bad end sentinel")
    if sum(f[:l_field + 10]) & 0xFF != f[l_field + 10]:
        raise ValueError("checksum mismatch")
    addr = f[1:7]
    if req_addr is not None and addr != bytes.fromhex(req_addr):
        raise ValueError("address mismatch")
    ctrl = f[8]
    if ctrl == 0xD1:
        if l_field != 1:
            raise ValueError("abnormal reply length mismatch")
        raise ValueError(f"abnormal reply error=0x{(f[10] - 0x33) & 0xFF:02x}")
    if ctrl != 0x91:
        raise ValueError(f"unsupported ctrl 0x{ctrl:02x}")
    if l_field < 4:
        raise ValueError("read reply missing DI")
    for b in f[10:14]:
        if b < 0x33:
            raise ValueError("invalid DI byte")
    di = 0
    for i in range(4):
        di |= (f[10 + i] - 0x33) << (8 * i)
    data = f[14:14 + (l_field - 4)]
    raw_val = 0
    mul = 1
    for b in data:
        if b < 0x33:
            raise ValueError("invalid BCD byte")
        v = b - 0x33
        hi, lo = v >> 4, v & 0x0F
        if hi > 9 or lo > 9:
            raise ValueError("invalid BCD nibble")
        raw_val += (hi * 10 + lo) * mul
        mul *= 100
    return {
        "skip": skip,
        "addr": addr.hex(),
        "ctrl": ctrl,
        "di": di,
        "data_len": len(data),
        "raw": raw_val,
    }


def _decode_645_stream(raw, req_addr=None):
    frames = []
    off = 0
    while off < len(raw):
        if raw[off] != HEAD_645:
            raise ValueError("bad start sentinel")
        if len(raw) - off < 12:
            raise ValueError("incomplete: 645 frame too short")
        total = raw[off + 9] + 12
        if len(raw) - off < total:
            raise ValueError("incomplete: truncated 645 frame")
        frames.append(_decode_645(raw[off:off + total], req_addr=req_addr))
        off += total
    return frames


def _dlt698_vectors():
    vectors = []
    sa = b"\x01"
    ca = 0x10

    def add(vid, direction, expect_valid, spec_ref, raw, expected,
            assumption=False):
        vectors.append(
            _entry(vid, "dlt698", direction, expect_valid, spec_ref,
                   assumption, raw, expected)
        )

    # --- Positive DL/T 698.45 frames ---
    get_req_apdu = bytes.fromhex("0501014001020000")
    add(
        "dlt698_get_request_normal",
        "client_to_server",
        True,
        "DL/T 698.45 6.3.8.1.1, 5.1.2-5.1.5, Appendix H.3.1",
        build_698_frame(0x43, sa, get_req_apdu),
        {
            "ctrl": 0x43,
            "sa_type": 0,
            "sa": "01",
            "ca": ca,
            "apdu_tag": 0x05,
            "choice": 0x01,
            "piid": 0x01,
            "oad": oad_int("40010200"),
            "time_tag": 0x00,
            "payload_hex": get_req_apdu[3:].hex(),
        },
    )

    get_list_apdu = bytes.fromhex("05020202200002002001020000")
    add(
        "dlt698_get_request_normal_list",
        "client_to_server",
        True,
        "DL/T 698.45 6.3.8.1.2 Table 66, Appendix H.3.2",
        build_698_frame(0x43, sa, get_list_apdu),
        {
            "ctrl": 0x43,
            "sa_type": 0,
            "sa": "01",
            "ca": ca,
            "apdu_tag": 0x05,
            "choice": 0x02,
            "piid": 0x02,
            "count": 2,
            "oads": [oad_int("20000200"), oad_int("20010200")],
            "time_tag": 0x00,
            "payload_hex": get_list_apdu[3:].hex(),
        },
    )

    set_req_apdu = bytes.fromhex("060102400002001c07e00114101b0b00")
    add(
        "dlt698_set_request_normal",
        "client_to_server",
        True,
        "DL/T 698.45 6.3.9.1.1, Appendix H.4.1",
        build_698_frame(0x43, sa, set_req_apdu),
        {
            "ctrl": 0x43,
            "sa_type": 0,
            "sa": "01",
            "ca": ca,
            "apdu_tag": 0x06,
            "choice": 0x01,
            "piid": 0x02,
            "oad": oad_int("40000200"),
            "data_hex": "1c07e00114101b0b",
            "time_tag": 0x00,
            "payload_hex": set_req_apdu[3:].hex(),
        },
    )

    action_req_apdu = bytes.fromhex("070105001001000f0000")
    add(
        "dlt698_action_request_normal",
        "client_to_server",
        True,
        "DL/T 698.45 6.3.10.1.1, 6.3.3.12, Appendix H.5.1",
        build_698_frame(0x43, sa, action_req_apdu),
        {
            "ctrl": 0x43,
            "sa_type": 0,
            "sa": "01",
            "ca": ca,
            "apdu_tag": 0x07,
            "choice": 0x01,
            "piid": 0x05,
            "oi": 0x0010,
            "method": 0x01,
            "mode": 0x00,
            "arg_hex": "0f00",
            "time_tag": 0x00,
            "payload_hex": action_req_apdu[3:].hex(),
        },
    )

    connect_apdu = (
        bytes([0x02, 0x00])
        + _u16be(0x0010)
        + b"\xff" * 8
        + b"\xff" * 16
        + _u16be(0x0400)
        + _u16be(0x0400)
        + bytes([0x01])
        + _u16be(0x0400)
        + _u32be(100)
        + bytes([0x00])
    )
    assert len(connect_apdu) == 40
    add(
        "dlt698_connect_request",
        "client_to_server",
        True,
        "DL/T 698.45 6.3.6.2 Table 59, 6.3.3.19 Table 42, Appendix H.2",
        build_698_frame(0x43, sa, connect_apdu),
        {
            "ctrl": 0x43,
            "sa_type": 0,
            "sa": "01",
            "ca": ca,
            "apdu_tag": 0x02,
            "choice": 0x00,
            "piid": 0x00,
            "version": 0x0010,
            "conf_hex": "ff" * 8,
            "func_hex": "ff" * 16,
            "send_max": 0x0400,
            "recv_max": 0x0400,
            "recv_window": 1,
            "apdu_max": 0x0400,
            "timeout": 100,
            "mechanism": 0x00,
            "payload_len": len(connect_apdu) - 2,
            "payload_hex": connect_apdu[2:].hex(),
        },
    )

    get_res_apdu = bytes.fromhex("850101400102000109061234567890120000")
    add(
        "dlt698_get_response_normal",
        "server_to_client",
        True,
        "DL/T 698.45 6.3.8.2.1, Appendix H.3.1",
        build_698_frame(0xC3, sa, get_res_apdu),
        {
            "ctrl": 0xC3,
            "sa_type": 0,
            "sa": "01",
            "ca": ca,
            "apdu_tag": 0x85,
            "choice": 0x01,
            "piid": 0x01,
            "oad": oad_int("40010200"),
            "data_present": 0x01,
            "data_hex": "0906123456789012",
            "follow_report": 0x00,
            "time_tag": 0x00,
            "payload_hex": get_res_apdu[3:].hex(),
        },
    )

    # --- Negative DL/T 698.45 frames ---
    base = build_698_frame(0x43, sa, get_req_apdu)

    # Corrupted HCS with a valid FCS: isolates the header checksum check.
    bad_hcs = bytearray(base)
    bad_hcs[7] ^= 0x01
    add(
        "dlt698_neg_corrupted_hcs",
        "client_to_server",
        False,
        "DL/T 698.45 5.1.5 (HCS covers length..CA)",
        _repair_fcs(bytes(bad_hcs)),
        {"fault": "corrupted_hcs"},
    )

    bad_fcs = bytearray(base)
    bad_fcs[-2] ^= 0x01
    add(
        "dlt698_neg_corrupted_fcs",
        "client_to_server",
        False,
        "DL/T 698.45 5.1.6 (FCS covers length..APDU)",
        bytes(bad_fcs),
        {"fault": "corrupted_fcs"},
    )

    add(
        "dlt698_neg_truncated_frame",
        "client_to_server",
        False,
        "DL/T 698.45 5.1.2-5.1.3 (L declares frame length)",
        base[:-3],
        {"fault": "truncated_frame"},
    )

    bad_len = bytearray(base)
    bad_len[1:3] = _u16le(int.from_bytes(base[1:3], "little") - 1)
    add(
        "dlt698_neg_length_mismatch",
        "client_to_server",
        False,
        "DL/T 698.45 5.1.2-5.1.3 (L = bytes between sentinels minus 1)",
        bytes(bad_len),
        {"fault": "length_mismatch"},
    )

    # Zero-byte SA encoding (sa_len=0): violates the 1..16 byte address rule.
    zero_sa_apdu = get_req_apdu
    zero_l = 9 + 0 + len(zero_sa_apdu)
    zero_header = _u16le(zero_l) + bytes([0x43, 0x00]) + bytes([ca])
    zero_prefix = (
        bytes([HEAD_698]) + zero_header + _u16le(fcs16(zero_header)) + zero_sa_apdu
    )
    zero_sa = zero_prefix + _u16le(fcs16(zero_prefix[1:])) + bytes([END_698])
    add(
        "dlt698_neg_sa_len_zero",
        "client_to_server",
        False,
        "DL/T 698.45 5.1.4.2.1 (SA length N encodes 1..16 bytes)",
        zero_sa,
        {"fault": "sa_len_zero"},
    )

    reserved_l = bytearray(base)
    l_value = int.from_bytes(reserved_l[1:3], "little") | 0xC000
    reserved_l[1:3] = _u16le(l_value)
    reserved_hcs = fcs16(bytes(reserved_l[1:7]))
    reserved_l[7:9] = _u16le(reserved_hcs)
    add(
        "dlt698_neg_reserved_l_bits",
        "client_to_server",
        False,
        "DL/T 698.45 5.1.2 (L bits 14-15 reserved, must be 0)",
        _repair_fcs(bytes(reserved_l)),
        {"fault": "reserved_l_bits"},
    )

    wrong_start = bytearray(base)
    wrong_start[0] = 0x67
    add(
        "dlt698_neg_wrong_start_sentinel",
        "client_to_server",
        False,
        "DL/T 698.45 5.1.1 (start character 68H)",
        bytes(wrong_start),
        {"fault": "wrong_start_sentinel"},
    )

    wrong_end = bytearray(base)
    wrong_end[-1] = 0x17
    add(
        "dlt698_neg_wrong_end_sentinel",
        "client_to_server",
        False,
        "DL/T 698.45 5.1.7 (end character 16H)",
        bytes(wrong_end),
        {"fault": "wrong_end_sentinel"},
    )
    return vectors


def _iec104_vectors():
    vectors = []

    def add(vid, protocol_direction, expect_valid, spec_ref, raw, expected,
            assumption=False):
        vectors.append(
            _entry(vid, "iec104", protocol_direction, expect_valid, spec_ref,
                   assumption, raw, expected)
        )

    u_specs = (
        ("startdt_act", "STARTDT_ACT", 0x07, "client_to_server"),
        ("startdt_con", "STARTDT_CON", 0x0B, "server_to_client"),
        ("stopdt_act", "STOPDT_ACT", 0x13, "client_to_server"),
        ("stopdt_con", "STOPDT_CON", 0x23, "server_to_client"),
        ("testfr_act", "TESTFR_ACT", 0x43, "client_to_server"),
        ("testfr_con", "TESTFR_CON", 0x83, "server_to_client"),
    )
    for slug, name, code, direction in u_specs:
        raw = _u_apdu(code)
        add(
            f"iec104_{slug}",
            direction,
            True,
            "IEC 60870-5-104 5.1, APCI U-format; DL/T 634.5104",
            raw,
            {"frame_type": "U", "u_type": name, "ns": 0, "nr": 0},
        )

    s_raw = _s_apdu(3)
    add(
        "iec104_s_frame",
        "server_to_client",
        True,
        "IEC 60870-5-104 5.1, APCI S-format; DL/T 634.5104",
        s_raw,
        {"frame_type": "S", "ns": 0, "nr": 3},
    )

    def add_i(vid, direction, ns, nr, type_id, sq, count, cot, casdu, asdu,
              expected, spec_ref):
        raw = _i_apdu(ns, nr, asdu)
        exp = {
            "frame_type": "I",
            "ns": ns,
            "nr": nr,
            "type_id": type_id,
            "sq": sq,
            "count": count,
            "cot": cot,
            "casdu": casdu,
        }
        exp.update(expected)
        add(vid, direction, True, spec_ref, raw, exp)

    ioa_sp = 0x000101
    sp_asdu = _asdu_header(1, False, 1, 20, 1) + _ioa3(ioa_sp) + bytes([0x01])
    add_i(
        "iec104_i_m_sp_na_1",
        "server_to_client",
        12,
        7,
        1,
        False,
        1,
        20,
        1,
        sp_asdu,
        {"ioa": ioa_sp, "value": True, "qds": 0},
        "IEC 60870-5-104 5.1 + IEC 60870-5-101 7.3.1.1 (M_SP_NA_1)",
    )

    ioa_me = 0x000102
    me_asdu = (
        _asdu_header(13, False, 1, 20, 1)
        + _ioa3(ioa_me)
        + struct.pack("<f", 230.5)
        + bytes([0x00])
    )
    add_i(
        "iec104_i_m_me_nc_1",
        "server_to_client",
        13,
        8,
        13,
        False,
        1,
        20,
        1,
        me_asdu,
        {"ioa": ioa_me, "value": 230.5, "qds": 0},
        "IEC 60870-5-104 5.1 + IEC 60870-5-101 7.3.1.12 (M_ME_NC_1)",
    )

    ioa_gi = 0x000000
    ic_asdu = _asdu_header(100, False, 1, 6, 1) + _ioa3(ioa_gi) + bytes([20])
    add_i(
        "iec104_i_c_ic_na_1",
        "client_to_server",
        5,
        9,
        100,
        False,
        1,
        6,
        1,
        ic_asdu,
        {"ioa": ioa_gi, "qoi": 20},
        "IEC 60870-5-104 5.1 + IEC 60870-5-101 7.3.4.1 (C_IC_NA_1)",
    )

    time_hex = "88130403020114"
    cs_asdu = (
        _asdu_header(103, False, 1, 6, 1) + _ioa3(ioa_gi) + bytes.fromhex(time_hex)
    )
    add_i(
        "iec104_i_c_cs_na_1",
        "client_to_server",
        6,
        10,
        103,
        False,
        1,
        6,
        1,
        cs_asdu,
        {"ioa": ioa_gi, "time_hex": time_hex},
        "IEC 60870-5-104 5.1 + IEC 60870-5-101 7.3.4.4 (C_CS_NA_1)",
    )

    ioa_sc = 0x000201
    sc_asdu = (
        _asdu_header(45, False, 1, 6, 1) + _ioa3(ioa_sc) + bytes([0x01])
    )
    add_i(
        "iec104_i_c_sc_na_1",
        "client_to_server",
        7,
        11,
        45,
        False,
        1,
        6,
        1,
        sc_asdu,
        {"ioa": ioa_sc, "scs": 0x01},
        "IEC 60870-5-104 5.1 + IEC 60870-5-101 7.3.4.2 (C_SC_NA_1)",
    )

    ioa_se = 0x000202
    se_asdu = (
        _asdu_header(50, False, 1, 6, 1)
        + _ioa3(ioa_se)
        + struct.pack("<f", 12.5)
        + bytes([0x00])
    )
    add_i(
        "iec104_i_c_se_nc_1",
        "client_to_server",
        8,
        12,
        50,
        False,
        1,
        6,
        1,
        se_asdu,
        {"ioa": ioa_se, "value": 12.5, "qos": 0x00},
        "IEC 60870-5-104 5.1 + IEC 60870-5-101 7.3.4.9 (C_SE_NC_1)",
    )

    # --- Negative IEC 60870-5-104 frames ---
    bad_start = bytearray(_u_apdu(0x07))
    bad_start[0] = 0x69
    add(
        "iec104_neg_bad_start",
        "client_to_server",
        False,
        "IEC 60870-5-104 5.1 (start byte 68H)",
        bytes(bad_start),
        {"reject_stage": "apci", "fault": "bad_start"},
    )

    add(
        "iec104_neg_apdu_length_mismatch",
        "client_to_server",
        False,
        "IEC 60870-5-104 5.1 (APDU length = 4 control + ASDU)",
        bytes.fromhex("680507000000"),
        {"reject_stage": "apci", "fault": "apdu_length_mismatch"},
    )

    good_sp = _i_apdu(12, 7, sp_asdu)
    add(
        "iec104_neg_truncated_i_frame",
        "server_to_client",
        False,
        "IEC 60870-5-104 5.1 (declared APDU length must be present)",
        good_sp[:-2],
        {"reject_stage": "apci", "fault": "truncated_i_frame"},
    )

    odd_format = bytearray(good_sp)
    odd_format[2] |= 0x01
    add(
        "iec104_neg_odd_bit0_i_format",
        "server_to_client",
        False,
        "IEC 60870-5-104 5.1 (I-format octet 1 bit 0 = 0)",
        bytes(odd_format),
        {"reject_stage": "apci", "fault": "odd_bit0_i_format"},
    )

    odd_nr = bytearray(good_sp)
    odd_nr[4] |= 0x01
    add(
        "iec104_neg_odd_bit0_nr",
        "server_to_client",
        False,
        "IEC 60870-5-104 5.1 (N(R) occupies bits 1..15, bit 0 = 0)",
        bytes(odd_nr),
        {"reject_stage": "apci", "fault": "odd_bit0_nr"},
    )

    bad_asdu = _asdu_header(1, False, 2, 20, 1)  # count=2 but no objects
    add(
        "iec104_neg_asdu_count_length",
        "server_to_client",
        False,
        "IEC 60870-5-104 5.1 + IEC 60870-5-101 7.3.1.1 (VSQ count vs object bytes)",
        _i_apdu(4, 3, bad_asdu),
        {"reject_stage": "asdu", "fault": "asdu_count_length"},
    )

    short_asdu = (
        _asdu_header(1, False, 2, 20, 1) + _ioa3(0x000101) + bytes([0x01])
    )  # count=2 but only one M_SP_NA_1 object
    add(
        "iec104_neg_asdu_count_short",
        "server_to_client",
        False,
        "IEC 60870-5-104 5.1 + IEC 60870-5-101 7.3.1.1 (VSQ count=2 with 1 object)",
        _i_apdu(14, 5, short_asdu),
        {"reject_stage": "asdu", "fault": "asdu_count_short"},
    )
    return vectors


def _dlt645_vectors():
    addr = bytes.fromhex("010000000000")
    other = bytes.fromhex("aa0000000000")
    di_voltage = 0x02010100
    di_energy = 0x00010000
    data2 = _dlt645_di_wire(di_voltage) + _dlt645_bcd(2317, 2)
    data4 = _dlt645_di_wire(di_energy) + _dlt645_bcd(12345678, 4)
    f2 = build_645_frame(addr, 0x91, data2)
    f4 = build_645_frame(addr, 0x91, data4)

    def entry(vid, direction, valid, spec_ref, raw, expected):
        return _entry(vid, "dlt645", direction, valid, spec_ref, False, raw, expected)

    def positive(vid, raw, leading_skip, frames):
        return entry(
            vid,
            "server_to_master",
            True,
            "DL/T 645-2007 6.2/6.3 (frame 68H addr 68H C L data CS 16H, +33H offset)",
            raw,
            {
                "req_addr": addr.hex(),
                "leading_skip": leading_skip,
                "frames": frames,
            },
        )

    out = [
        positive(
            "dlt645_read_reply_2b",
            f2,
            0,
            [{"ctrl": 0x91, "di": di_voltage, "data_len": 2, "raw": 2317}],
        ),
        positive(
            "dlt645_read_reply_4b",
            f4,
            0,
            [{"ctrl": 0x91, "di": di_energy, "data_len": 4, "raw": 12345678}],
        ),
        positive(
            "dlt645_read_reply_2b_wakeup",
            bytes([0xFE]) * 4 + f2,
            4,
            [{"ctrl": 0x91, "di": di_voltage, "data_len": 2, "raw": 2317}],
        ),
        positive(
            "dlt645_sticky_two_frames",
            f2 + f4,
            0,
            [
                {"ctrl": 0x91, "di": di_voltage, "data_len": 2, "raw": 2317},
                {"ctrl": 0x91, "di": di_energy, "data_len": 4, "raw": 12345678},
            ],
        ),
        entry(
            "dlt645_neg_bad_checksum",
            "server_to_master",
            False,
            "DL/T 645-2007 6.2 CS = sum(68H..data) mod 256",
            build_645_frame(addr, 0x91, data2, corrupt_cs=True),
            {"reject": "checksum", "req_addr": addr.hex()},
        ),
        entry(
            "dlt645_neg_wrong_address",
            "server_to_master",
            False,
            "DL/T 645-2007 6.2 address field must match requested meter",
            build_645_frame(other, 0x91, data2),
            {"reject": "address", "req_addr": addr.hex()},
        ),
        entry(
            "dlt645_neg_abnormal_0xd1",
            "server_to_master",
            False,
            "DL/T 645-2007 6.4 abnormal response ctrl=0xD1 L=1 error code",
            build_645_frame(addr, 0xD1, bytes([0x01 + 0x33])),
            {"reject": "abnormal", "req_addr": addr.hex()},
        ),
        entry(
            "dlt645_neg_truncated",
            "server_to_master",
            False,
            "DL/T 645-2007 6.2 total frame length = L + 12",
            f2[:-1],
            {"reject": "incomplete", "req_addr": addr.hex()},
        ),
        entry(
            "dlt645_neg_half_frame",
            "server_to_master",
            False,
            "DL/T 645-2007 6.2 split frame must wait for remaining bytes",
            f2[:9],
            {"reject": "incomplete", "req_addr": addr.hex()},
        ),
    ]
    return out


def build_manifest():
    return {
        "schema": 1,
        "generator": "tools/fixtures/gen_protocol_golden.py",
        "protocols": {
            "dlt645": "DL/T 645-2007",
            "dlt698": "DL/T 698.45",
            "iec104": "IEC 60870-5-104 / DL/T 634.5104",
        },
        "vectors": _dlt645_vectors() + _dlt698_vectors() + _iec104_vectors(),
    }


def canonical_json(data):
    return json.dumps(data, indent=2, sort_keys=True, ensure_ascii=False) + "\n"


# ---------------------------------------------------------------------------
# Independent frame/ASDU decoders used only to validate generated fixtures.
# ---------------------------------------------------------------------------


def _decode_698(frame):
    if len(frame) < 12:
        raise ValueError("698 frame too short")
    if frame[0] != HEAD_698:
        raise ValueError("wrong start sentinel")
    l_field = int.from_bytes(frame[1:3], "little")
    if l_field & 0xC000:
        raise ValueError("reserved L bits set")
    if len(frame) != l_field + 2:
        raise ValueError("length field mismatch")
    if frame[-1] != END_698:
        raise ValueError("wrong end sentinel")
    sa_cfg = frame[4]
    sa_len = (sa_cfg & 0x0F) + 1
    hcs_at = 6 + sa_len
    if len(frame) < hcs_at + 2 + 2 + 1:
        raise ValueError("truncated header")
    if fcs16(frame[1:hcs_at]) != int.from_bytes(frame[hcs_at:hcs_at + 2], "little"):
        raise ValueError("HCS mismatch")
    fcs_at = len(frame) - 3
    if fcs16(frame[1:fcs_at]) != int.from_bytes(frame[fcs_at:fcs_at + 2], "little"):
        raise ValueError("FCS mismatch")
    ca = frame[5 + sa_len]
    return {
        "ctrl": frame[3],
        "sa_type": sa_cfg >> 6,
        "sa": frame[5:5 + sa_len].hex(),
        "ca": ca,
        "apdu": frame[hcs_at + 2:fcs_at],
    }


def _decode_104(frame):
    if len(frame) < 6:
        raise ValueError("APDU too short")
    if frame[0] != 0x68:
        raise ValueError("wrong start byte")
    apci_len = frame[1]
    if apci_len < 4 or apci_len > 253:
        raise ValueError("length field out of range")
    if len(frame) != apci_len + 2:
        raise ValueError("length field mismatch")
    ctrl1 = int.from_bytes(frame[2:4], "little")
    ctrl2 = int.from_bytes(frame[4:6], "little")
    if (ctrl1 & 0x0001) == 0:
        if ctrl2 & 0x0001:
            raise ValueError("odd N(R) control value")
        if apci_len <= 4:
            raise ValueError("I-frame without ASDU")
        return {
            "frame_type": "I",
            "ns": ctrl1 >> 1,
            "nr": ctrl2 >> 1,
            "asdu": frame[6:],
        }
    if ctrl1 == 0x0001:
        if ctrl2 & 0x0001 or apci_len != 4:
            raise ValueError("invalid S-frame")
        return {"frame_type": "S", "ns": 0, "nr": ctrl2 >> 1, "asdu": b""}
    u_types = {
        0x0007: "STARTDT_ACT",
        0x000B: "STARTDT_CON",
        0x0013: "STOPDT_ACT",
        0x0023: "STOPDT_CON",
        0x0043: "TESTFR_ACT",
        0x0083: "TESTFR_CON",
    }
    if not (ctrl1 & 0x0003) == 0x0003 or ctrl2 != 0 or apci_len != 4:
        raise ValueError("invalid U-frame")
    if ctrl1 not in u_types:
        raise ValueError("unknown U-frame function")
    return {"frame_type": "U", "u_type": u_types[ctrl1], "ns": 0, "nr": 0,
            "asdu": b""}


def _decode_104_asdu(asdu):
    if len(asdu) < 6:
        raise ValueError("ASDU header truncated")
    type_id = asdu[0]
    vsq = asdu[1]
    sq = bool(vsq & 0x80)
    count = vsq & 0x7F
    cot = int.from_bytes(asdu[2:4], "little")
    casdu = int.from_bytes(asdu[4:6], "little")
    out = {
        "type_id": type_id,
        "sq": sq,
        "count": count,
        "cot": cot,
        "casdu": casdu,
    }
    body = asdu[6:]
    if type_id == 1:
        if len(body) < 4:
            raise ValueError("M_SP_NA_1 object truncated")
        out["ioa"] = int.from_bytes(body[:3], "little")
        out["value"] = bool(body[3] & 0x01)
        out["qds"] = body[3] >> 4
        used = 4
    elif type_id == 13:
        if len(body) < 8:
            raise ValueError("M_ME_NC_1 object truncated")
        out["ioa"] = int.from_bytes(body[:3], "little")
        out["value"] = struct.unpack("<f", body[3:7])[0]
        out["qds"] = body[7]
        used = 8
    elif type_id == 100:
        if len(body) < 4:
            raise ValueError("C_IC_NA_1 object truncated")
        out["ioa"] = int.from_bytes(body[:3], "little")
        out["qoi"] = body[3]
        used = 4
    elif type_id == 103:
        if len(body) < 10:
            raise ValueError("C_CS_NA_1 object truncated")
        out["ioa"] = int.from_bytes(body[:3], "little")
        out["time_hex"] = body[3:10].hex()
        used = 10
    elif type_id == 45:
        if len(body) < 4:
            raise ValueError("C_SC_NA_1 object truncated")
        out["ioa"] = int.from_bytes(body[:3], "little")
        out["scs"] = body[3]
        used = 4
    elif type_id == 50:
        if len(body) < 8:
            raise ValueError("C_SE_NC_1 object truncated")
        out["ioa"] = int.from_bytes(body[:3], "little")
        out["value"] = struct.unpack("<f", body[3:7])[0]
        out["qos"] = body[7]
        used = 8
    else:
        raise ValueError(f"unsupported type_id {type_id}")
    if len(body) != used * max(count, 1) and count != 1:
        raise ValueError("VSQ count does not match object bytes")
    if count != 1 or len(body) != used:
        if not (sq and count > 0):
            raise ValueError("ASDU object length mismatch")
    return out


def _field_equal(got, want):
    if isinstance(want, float):
        return isinstance(got, (int, float)) and abs(float(got) - want) < 1e-6
    return got == want


def _validate_vector(vec, errors):
    required = (
        "id",
        "protocol",
        "direction",
        "expect_valid",
        "spec_ref",
        "assumption",
        "hex",
        "length",
        "sha256",
        "expected",
    )
    for key in required:
        if key not in vec:
            errors.append(f"{vec.get('id', '<unknown>')}: missing field {key}")
            return
    vid = vec["id"]
    if not isinstance(vec["assumption"], bool):
        errors.append(f"{vid}: assumption is not bool")
    if not isinstance(vec["expect_valid"], bool):
        errors.append(f"{vid}: expect_valid is not bool")
    try:
        raw = bytes.fromhex(vec["hex"])
    except (TypeError, ValueError):
        errors.append(f"{vid}: invalid hex")
        return
    if len(raw) != vec["length"]:
        errors.append(f"{vid}: length field {vec['length']} != {len(raw)}")
    if hashlib.sha256(raw).hexdigest() != vec["sha256"]:
        errors.append(f"{vid}: sha256 mismatch")
    exp = vec["expected"]
    try:
        if vec["protocol"] == "dlt698":
            if vec["expect_valid"]:
                got = _decode_698(raw)
                apdu = got["apdu"]
                want = {
                    "ctrl": exp["ctrl"],
                    "sa_type": exp["sa_type"],
                    "sa": exp["sa"],
                    "ca": exp["ca"],
                }
                for key, value in want.items():
                    if got[key] != value:
                        errors.append(f"{vid}: {key} {got[key]} != {value}")
                svc = apdu[0]
                with_choice = svc not in (0x02, 0x03)
                choice = apdu[1] if with_choice else 0
                piid = apdu[2] if with_choice else apdu[1]
                payload = apdu[3:] if with_choice else apdu[2:]
                for key, value in (
                    ("apdu_tag", svc),
                    ("choice", choice),
                    ("piid", piid),
                    ("payload_hex", payload.hex()),
                ):
                    if key in exp and exp[key] != value:
                        errors.append(f"{vid}: {key} mismatch")
                if "payload_len" in exp and exp["payload_len"] != len(payload):
                    errors.append(f"{vid}: payload_len mismatch")
            else:
                try:
                    _decode_698(raw)
                    errors.append(f"{vid}: negative frame was accepted")
                except ValueError:
                    pass
        elif vec["protocol"] == "iec104":
            if vec["expect_valid"]:
                got = _decode_104(raw)
                for key in ("frame_type", "u_type", "ns", "nr"):
                    if key in exp and got.get(key) != exp[key]:
                        errors.append(f"{vid}: {key} {got.get(key)} != {exp[key]}")
                if got["frame_type"] == "I":
                    asdu_fields = _decode_104_asdu(got["asdu"])
                    for key, value in asdu_fields.items():
                        check = exp.get(key, value)
                        if not _field_equal(value, check):
                            errors.append(f"{vid}: {key} {value} != {check}")
                    for key in ("ioa", "value", "qds", "qoi", "scs", "qos",
                                "time_hex"):
                        if key in exp and not _field_equal(asdu_fields.get(key),
                                                           exp[key]):
                            errors.append(f"{vid}: decoded {key} mismatch")
            else:
                stage = exp.get("reject_stage", "apci")
                if stage == "apci":
                    try:
                        _decode_104(raw)
                        errors.append(f"{vid}: negative APCI frame accepted")
                    except ValueError:
                        pass
                elif stage == "asdu":
                    try:
                        got = _decode_104(raw)
                        _decode_104_asdu(got["asdu"])
                        errors.append(f"{vid}: negative ASDU accepted")
                    except ValueError:
                        pass
                else:
                    errors.append(f"{vid}: unknown reject_stage {stage!r}")
        elif vec["protocol"] == "dlt645":
            req_addr = exp.get("req_addr")
            if vec["expect_valid"]:
                frames_exp = exp.get("frames")
                if not isinstance(frames_exp, list) or not frames_exp:
                    raise ValueError("expected.frames missing or empty")
                if len(frames_exp) > 1:
                    got_frames = _decode_645_stream(raw, req_addr=req_addr)
                else:
                    got = _decode_645(
                        raw,
                        req_addr=req_addr,
                        allow_wakeup=bool(exp.get("leading_skip", 0)),
                    )
                    if got.pop("skip") != exp.get("leading_skip", 0):
                        errors.append(f"{vid}: leading_skip mismatch")
                    got_frames = [got]
                if len(got_frames) != len(frames_exp):
                    errors.append(
                        f"{vid}: frame count {len(got_frames)} != {len(frames_exp)}"
                    )
                for idx, (got, want) in enumerate(zip(got_frames, frames_exp)):
                    for key in ("addr", "ctrl", "di", "data_len", "raw"):
                        if key in want and got.get(key) != want[key]:
                            errors.append(f"{vid}[{idx}]: {key} {got.get(key)} != {want[key]}")
            else:
                try:
                    _decode_645(raw, req_addr=req_addr, allow_wakeup=False)
                    errors.append(f"{vid}: negative 645 frame accepted")
                except ValueError as exc:
                    want_reject = exp.get("reject")
                    if not want_reject:
                        errors.append(f"{vid}: expected.reject missing")
                    elif want_reject not in str(exc):
                        errors.append(
                            f"{vid}: reject {want_reject} mismatch ({exc})"
                        )
        else:
            errors.append(f"{vid}: unknown protocol {vec['protocol']!r}")
    except (KeyError, IndexError, struct.error, ValueError) as exc:
        errors.append(f"{vid}: validation error: {exc}")


def validate_manifest(data):
    errors = []
    if not isinstance(data, dict):
        return ["manifest is not a JSON object"]
    vectors = data.get("vectors")
    if not isinstance(vectors, list):
        return ["manifest vectors is not a list"]
    seen = set()
    for vector in vectors:
        if not isinstance(vector, dict):
            errors.append("vector entry is not an object")
            continue
        vid = vector.get("id")
        if vid in seen:
            errors.append(f"{vid}: duplicate id")
        seen.add(vid)
        _validate_vector(vector, errors)
    required_ids = {
        "dlt645_read_reply_2b",
        "dlt645_read_reply_4b",
        "dlt645_read_reply_2b_wakeup",
        "dlt645_sticky_two_frames",
        "dlt645_neg_bad_checksum",
        "dlt645_neg_wrong_address",
        "dlt645_neg_abnormal_0xd1",
        "dlt645_neg_truncated",
        "dlt645_neg_half_frame",
        "dlt698_get_request_normal",
        "dlt698_get_request_normal_list",
        "dlt698_set_request_normal",
        "dlt698_action_request_normal",
        "dlt698_connect_request",
        "dlt698_get_response_normal",
        "dlt698_neg_corrupted_hcs",
        "dlt698_neg_corrupted_fcs",
        "dlt698_neg_truncated_frame",
        "dlt698_neg_length_mismatch",
        "dlt698_neg_sa_len_zero",
        "dlt698_neg_reserved_l_bits",
        "dlt698_neg_wrong_start_sentinel",
        "dlt698_neg_wrong_end_sentinel",
        "iec104_startdt_act",
        "iec104_startdt_con",
        "iec104_stopdt_act",
        "iec104_stopdt_con",
        "iec104_testfr_act",
        "iec104_testfr_con",
        "iec104_s_frame",
        "iec104_i_m_sp_na_1",
        "iec104_i_m_me_nc_1",
        "iec104_i_c_ic_na_1",
        "iec104_i_c_cs_na_1",
        "iec104_i_c_sc_na_1",
        "iec104_i_c_se_nc_1",
        "iec104_neg_bad_start",
        "iec104_neg_apdu_length_mismatch",
        "iec104_neg_truncated_i_frame",
        "iec104_neg_odd_bit0_i_format",
        "iec104_neg_odd_bit0_nr",
        "iec104_neg_asdu_count_length",
        "iec104_neg_asdu_count_short",
    }
    missing = sorted(required_ids - seen)
    if missing:
        errors.append("missing required vectors: " + ", ".join(missing))
    return errors


def manifest_path_for(root):
    return os.path.join(root, "tests", "fixtures", "protocol_golden",
                        "manifest.json")


def check_root(root):
    errors = []
    expected = build_manifest()
    errors.extend(validate_manifest(expected))
    path = manifest_path_for(root)
    if not os.path.isfile(path):
        return errors + [f"missing manifest: {path}"]
    try:
        with open(path, encoding="utf-8") as handle:
            committed = json.load(handle)
    except (OSError, ValueError) as exc:
        return errors + [f"manifest unreadable: {exc}"]
    errors.extend(validate_manifest(committed))
    if canonical_json(committed) != canonical_json(expected):
        errors.append("manifest drift: committed content differs from generator")
    return errors


def run_check(root):
    errors = check_root(root)
    if errors:
        for err in errors:
            print(f"PROTOCOL_GOLDEN_CHECK_FAIL: {err}")
        return 1
    print(
        "PROTOCOL_GOLDEN_CHECK PASS: "
        f"{len(build_manifest()['vectors'])} vectors"
    )
    return 0


def run_selftest(root):
    failures = []

    def expect(condition, label):
        if condition:
            print(f"  PASS {label}")
        else:
            print(f"  FAIL {label}")
            failures.append(label)

    expect(fcs16(b"123456789") == 0x906E, "PPP FCS-16 check value 0x906E")
    expected = build_manifest()
    expect(not validate_manifest(expected), "generated manifest validates")
    by_id = {v["id"]: v for v in expected["vectors"]}

    expect(
        by_id["dlt698_get_request_normal"]["hex"]
        == "681200430001104a870501014001020000c60716",
        "698 GET-Request-Normal matches Appendix H.3.1 known answer",
    )
    expect(
        by_id["dlt698_get_response_normal"]["hex"]
        == "681c00c30001108693850101400102000109061234567890120000cb8916",
        "698 GET-Response-Normal matches Appendix H.3.1 known answer",
    )
    expect(
        by_id["dlt645_read_reply_2b"]["hex"] == "68010000000000689106333434354a56d816",
        "DLT645 6-byte read reply known answer",
    )
    expect(
        by_id["iec104_startdt_act"]["hex"] == "680407000000",
        "IEC104 STARTDT ACT bytes",
    )
    expect(
        by_id["iec104_s_frame"]["hex"] == "680401000600",
        "IEC104 S-frame bytes (N(R)=3)",
    )

    repo_manifest = manifest_path_for(root)
    repo_before = None
    if os.path.isfile(repo_manifest):
        with open(repo_manifest, encoding="utf-8") as handle:
            repo_before = handle.read()

    with tempfile.TemporaryDirectory(prefix="protocol-golden-selftest-") as tmp:
        os.makedirs(os.path.dirname(manifest_path_for(tmp)), exist_ok=True)
        path = manifest_path_for(tmp)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(canonical_json(expected))
        expect(not check_root(tmp), "clean synthetic manifest passes --check")

        tampered = json.loads(canonical_json(expected))
        raw = bytearray(bytes.fromhex(tampered["vectors"][0]["hex"]))
        raw[9] ^= 0x01
        tampered["vectors"][0]["hex"] = raw.hex()
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(canonical_json(tampered))
        errs = check_root(tmp)
        expect(any("sha256" in e or "checksum" in e or "HCS" in e for e in errs),
               "tampered hex without sha update rejected")

        tampered = json.loads(canonical_json(expected))
        raw = bytearray(bytes.fromhex(tampered["vectors"][0]["hex"]))
        raw[9] ^= 0x01
        tampered["vectors"][0]["hex"] = raw.hex()
        tampered["vectors"][0]["sha256"] = hashlib.sha256(raw).hexdigest()
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(canonical_json(tampered))
        errs = check_root(tmp)
        expect(any("drift" in e for e in errs),
               "tampered frame with updated sha rejected as drift")

        tampered = json.loads(canonical_json(expected))
        tampered["vectors"][0]["expected"]["piid"] = 0x7F
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(canonical_json(tampered))
        errs = check_root(tmp)
        expect(bool(errs), "tampered expected field rejected")

        neg = json.loads(canonical_json(expected))
        for vec in neg["vectors"]:
            if vec["id"] == "dlt698_neg_corrupted_fcs":
                raw = bytearray(bytes.fromhex(vec["hex"]))
                raw[-2] ^= 0x01  # restore the FCS: turns the negative into a valid frame
                vec["hex"] = raw.hex()
                vec["sha256"] = hashlib.sha256(raw).hexdigest()
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(canonical_json(neg))
        errs = check_root(tmp)
        expect(bool(errs), "tampered negative fixture rejected")

    repo_after = None
    if os.path.isfile(repo_manifest):
        with open(repo_manifest, encoding="utf-8") as handle:
            repo_after = handle.read()
    expect(repo_before == repo_after,
           "selftest did not mutate repository manifest")

    if failures:
        print(f"PROTOCOL_GOLDEN_SELFTEST FAIL: {len(failures)} failure(s)")
        return 1
    print("PROTOCOL_GOLDEN_SELFTEST PASS")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true",
                        help="verify committed manifest against generator")
    parser.add_argument("--selftest", action="store_true",
                        help="run generator positive and tamper-negative checks")
    parser.add_argument("--root", default=None,
                        help="repository root (defaults to script location)")
    args = parser.parse_args()
    root = args.root or os.path.abspath(
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
    )
    if args.selftest:
        return run_selftest(root)
    if args.check:
        return run_check(root)
    manifest = build_manifest()
    errors = validate_manifest(manifest)
    if errors:
        for err in errors:
            print(f"PROTOCOL_GOLDEN_GENERATE_FAIL: {err}")
        return 1
    path = manifest_path_for(root)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(canonical_json(manifest))
    print(
        f"PROTOCOL_GOLDEN_GENERATE PASS: {len(manifest['vectors'])} vectors "
        f"-> {path}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
