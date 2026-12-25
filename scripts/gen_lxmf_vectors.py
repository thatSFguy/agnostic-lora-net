#!/usr/bin/env python3
"""Writes test/test_lxmf/vectors.h from the test vectors of thatSFguy/reticulum-specifications,
which stock Reticulum and LXMF produced.

    python3 scripts/gen_lxmf_vectors.py ../../reticulum-specifications/test-vectors
"""
import json, pathlib, sys

src = pathlib.Path(sys.argv[1])
load = lambda n: json.loads((src / n).read_text())["vectors"]
out = ["// Made by scripts/gen_lxmf_vectors.py from thatSFguy/reticulum-specifications. Do not edit.", "#pragma once", ""]


def table(kind, fields, rows):
    out.append(f"struct {kind} {{ const char {', '.join('*' + f for f in fields)}; }};")
    out.append(f"static const {kind} {kind.upper()}S[] = {{")
    out.extend("  {" + ", ".join('"' + r.replace('"', '\\"') + '"' for r in row) + "}," for row in rows)
    out.append("};\n")


table("Id", ["label", "prv", "pub", "hash", "dest"],
      [[v["label"], v["inputs"]["private_key_hex"], v["expected"]["public_key_hex"], v["expected"]["identity_hash_hex"],
        v["expected"]["destination_hash_hex"]] for v in load("identities.json")])
table("Msg", ["title", "text", "eph", "iv", "packed", "token"],
      [[v["inputs"]["title_utf8"], v["inputs"]["content_utf8"], v["inputs"]["ephemeral_x25519_priv_hex"], v["inputs"]["token_iv_hex"],
        v["expected"]["lxmf_packed_hex"], v["expected"]["token_ciphertext_hex"]] for v in load("lxmf.json")])
table("Ann", ["label", "wire", "stamp"],
      [[v["label"], v["expected"]["wire_bytes_hex"], v["inputs"]["destination_stamp_hex"]] for v in load("announces.json")])
pathlib.Path(__file__).resolve().parent.parent.joinpath("test/test_lxmf/vectors.h").write_text("\n".join(out))
