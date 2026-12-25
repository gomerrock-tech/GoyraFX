#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Packs the filter library of ShaderGlass (mausimus, GPL-3.0) into one file.

ShaderGlass keeps every RetroArch shader as a generated C++ header with the
compiled Direct3D bytecode. This script only reads those headers as text:

    pack-shaderglass.py <ShaderGlass source folder or .zip> <output file>

The layout is read by src/gfx/FilterLibrary.cpp.
"""
import base64
import hashlib
import pathlib
import re
import struct
import sys
import zipfile
import zlib

ARRAY = re.compile(r"const\s+(?:BYTE|uint8_t|unsigned char)\s+(\w+)\[\]\s*=\s*\{([^}]*)\}")
STRING = r'"((?:[^"\\]|\\.)*)"'
NUMBER = r"(-?[0-9.]+(?:e[-+]?[0-9]+)?)f?"
PARAM = re.compile(r"\bAddParam\(" + STRING + r",\s*(-?\d+),\s*(\d+),\s*(\d+),\s*" + r",\s*".join([NUMBER] * 4) + r",\s*" + STRING + r"\)")
SAMPLER = re.compile(r"\bAddSampler\(" + STRING + r",\s*(\d+)\)")
OVERRIDE = re.compile(r"\bOverrideParam\(" + STRING + r",\s*(?:\(float\))?\s*" + NUMBER + r"\)")
PUSH = re.compile(r"(ShaderDefs|TextureDefs)\.push_back\((\w+)\(\)((?:\s*\.Param\(" + STRING + r",\s*" + STRING + r"\))*)\)\s*;")
KEY = re.compile(r"\.Param\(" + STRING + r",\s*" + STRING + r"\)")
CLASS = re.compile(r"class (\w+)\s*:\s*public (Shader|Texture|Preset)Def")


# Direct3D 12 rejects a pixel shader that declares an input the vertex shader does
# not write; Direct3D 11, which ShaderGlass uses, accepts it. The 14 shaders concerned
# never read that input. Their vertex shader is replaced by the same code, compiled
# with FXC, that also writes zeros there:
#   o.a = coord [* 1.0001]; o.b = 0; o.position = mul(position, mvp);
# Key: missing input (semantic index, register, mask) and the factor.
MATCHING_VERTEX = {
    (1, 0, 4, True): (
        "eNqVUs8vA0EY/Wa3pUHoRSIu9iBSF7HSiEND9RcSbNMtWYkEQbVCV2jEgYTElRN3B3HpxdnRyVn8F26NOAne151lKhx8m5d5++bN+3ZmNuUkko"
        "/O4V35+eHs/ih+1bdwWRFE9KQTBTFGgREIp8ALMAI9l0pn3qCzb1mOMYCC7x90grXEHtNkrQswgAjQC7SRV4v0ewmJuYRV9zA/AOKK50qOrGnA"
        "rXz/QKnj9v4OFbbclUr0IErValUjnQJ4/qprYKa0uuvuuYWKEcn1G5PT9rRhF1fW1neNpLu9U9oCMQcHTJqyJ2ZTsn+Iz0jJ0eXY0eHpQtGZ6y"
        "D5tJO0rFyKv8tCVlHOc1b2lyy9zdPFDz3QSrSgnJ3fA62/e9jzS1l3r1QpuWXuZ0+mnZjgPEEWfJshEsgIZM4NLxNYQlQtHK6/Mx8C59x15oan"
        "M09IvoFlNSP8dX/Yjya8c2nx/RmZoeHiJvTjMYa/z2H8PX6WkJeNtaEaedp8p8yQ38g5Q8j255vCjfN13u5pqu+mu9Gn/fTJPbz2NPp0xTeK9n"
        "Z+PH8B3qzcSVBC/Zf/U//1/1Wf0NRi9w=="),
    (1, 0, 12, True): (
        "eNqVUk0vA1EUvTOjNNJoNxKxMQsLNqJNIxbiq9OvBG06JZVISiitqClthB2JhRUWVmwsxKYbO2t+gx9g5Qc0YiU4t/OG12LR25zcM+ednjvvvT"
        "Ey06G+l/hNsPxwf3ZwvnNymbxSiOhZI3KhB4FRCMfAK2BATxnhyDt09i2LPgaQ6+OTjoieiD1+P2s9gA4MAP2Ah+xaor9LEZifTtQ9zPeBSclz"
        "LTprKnAnnj9Rci/ulWh9y1qpBPeDVK1WVdKoDb//6gaYLazuWmVrvaIPpAb12Iw5o5v5lbXcrh6yiqXCFoh/eMhPcTM6Z4j5bj4jKUcT3eu1dU"
        "XSmWsg6XAmlEikDH6vBLLyYp2zkn9kaR5bV5p0D8iidHbODIz+mWEuZJNWuVApWNs8z4yFMzGF8xRKwbfpJgUZbZFTvZ7DJ5RFVM3nqz8zD4Bz"
        "bo65buvMHwXfwN9quu/7/rAfVbHPpdPxR0SGiouLaocTDGefI9i6k6VO/r4b5LhrZK8vdIs88b6cGcAcZ73d17he5122Jvtuext9arNP7Oetr9"
        "GnSb5xjDfTU+kL8A7pflwC8nfdSrXq/6++AJCGY5Q="),
    (1, 0, 12, False): (
        "eNqtUk0vA1EUvTPT0lRDNxKxYCIWbKSViZAgpR9ISptOSSUShFZLa5pqpFuJtRV7C7Hpxm+wsLK09RNsGrFCndt55bVYSNzJyT1z3nn3vrlvQq"
        "n54MZd153x+FQYmBl6mzq4cCtEdK8ROZENYBLCKfAM+KAnQuHIK3T2bYk8DZDzvU4nRA/EHr+ftT5AB0aAYcBDdmzQz6EIrM7HGh7mFSAgeS5F"
        "Zk0FbsR7HSHnwnGRMnlru2xUDKpWqypp5MDzW1wBy7mdknVkZcr6SGJUX4yaUd3Mbu+mS3rQKhRzeRC/b8xPS+bCSkj0d/GMpDqayD09tq5IOn"
        "MNJBlOBWOxRIjPFUOtrFjnWvEfamkeW1fadA/IujS7Zg+0/uphrm3GraNcOWcdcj9zMZwyFK6n0DJ8+y5SUMMROdMbdXhCmyhV83ob78zHwblu"
        "mrlu68xvBd/Dtpru/bw/fI/KeQJ/RdMfETWguZr71MD3e8DMXDWy19d6xV5xNt4/TuRurnd4W9cbvNvWZN91f6tPbfeJs78Mtvo0yTeL9mZyLn"
        "kO3indhVPMTP6H/xIq/U98AEvJX+w="),
    (8, 1, 7, False): (
        "eNqtUk0vA1EUvZ3px0Qa7YJEbMzCojZimqYsREo/EKVNp6QSSTWoVlpDNViSWFv5ARbYdOMvsPED2FpaiUS6sBJ1Xt9rvBYLiTs5uWfOnHffyX"
        "sTyUyF7+4vjfOXp9GbxccDY+45aCOiV5XIgR4AxiCcAG6FKA09FYnG3qEz36ro4wA5Php0TPRAzGMYTOsDdMAHDAJu4rVCP5dNYHEq0fQwfgiE"
        "JM+56ExDJLoW7w2U3Mv7O5QvWblq4DBAtVpNIZXseH6rC2C+uFax9qx8VfelhvSZuBnXzUJufaOih63yTrEEYowMGzRrTi9ExP4aOyNpjiq6x8"
        "N1m6QzroKko5lwIpGKsFwJzDqCbhezCoCzY5bq5rqrQ3erXNc69nBB2JXOVBVZEelrb3Mpm7T2itWitc1ymDPRTAjmJFYk4dvSyLaMWLFTvTmH"
        "5ctiVN3rbb4z7gdn8zcY17nO+K3EKzr3bGJEHVwRmZBbYT2IP6cu/LEe7oWmtdYpoe93hXPV6sTXLPWKtSInW+Mn6mp9d3rbvzd5N9dk31V/u0"
        "/p9InsbwPtPlXyTWB7Mz2ZPhN31bp7pzg/+T//Syn0P/UJe/Rj1Q=="),
}


def signature(code, tag):
    count = struct.unpack_from("<I", code, 28)[0]
    for i in range(count):
        at = struct.unpack_from("<I", code, 32 + 4 * i)[0]
        if code[at:at + 4] != tag:
            continue
        base = at + 8
        items = []
        for k in range(struct.unpack_from("<I", code, base)[0]):
            name, index, system, _, register, mask = struct.unpack_from("<IIIIIB", code, base + 8 + 24 * k)
            items.append((index, register, mask & 15) if not system else None)
        return [item for item in items if item]
    return []


def matching_vertex(path, vertex, pixel):
    written = signature(vertex, b"OSGN")
    missing = [i for i in signature(pixel, b"ISGN") if not any(o[:2] == i[:2] and o[2] & i[2] == i[2] for o in written)]
    if not missing:
        return vertex
    key = missing[0] + (struct.pack("<f", 1.0001) in vertex,)
    if len(missing) > 1 or key not in MATCHING_VERTEX:
        sys.exit(f"{path}: the vertex and pixel shaders do not match {missing}")
    return zlib.decompress(base64.b64decode(MATCHING_VERTEX[key]))


def unescape(text):
    return text.replace('\\"', '"').replace("\\\\", "\\")


def field(text, name):
    found = re.search(r"\b" + name + r"\s*=\s*" + STRING, text)
    return unescape(found.group(1)) if found else ""


class Writer:
    def __init__(self):
        self.data = bytearray()

    def add(self, fmt, *values):
        self.data += struct.pack("<" + fmt, *values)

    def text(self, value):
        raw = value.encode("utf-8")
        self.add("H", len(raw))
        self.data += raw

    def pairs(self, pairs):
        self.add("B", len(pairs))
        for key, value in pairs:
            self.text(key)
            self.text(value)


def headers(source):
    """Name below Shaders/RetroArch and text of every header, in a fixed order."""
    found = {}
    if source.is_file():
        with zipfile.ZipFile(source) as archive:
            for name in archive.namelist():
                parts = name.split("/ShaderGlass/Shaders/RetroArch/", 1)
                if len(parts) == 2 and name.endswith(".h"):
                    found[parts[1]] = archive.read(name)
    else:
        root = source / "ShaderGlass" / "Shaders" / "RetroArch"
        for path in root.rglob("*.h"):
            found[path.relative_to(root).as_posix()] = path.read_bytes()
    if not found:
        sys.exit(f"{source}: no filters found")
    for name in sorted(found):
        yield name, found[name].decode("utf-8", "replace").replace("\r\n", "\n")


def main():
    source, output = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    blobs, blob_index = [], {}

    def blob(value):
        key = hashlib.sha256(value).digest()
        if key not in blob_index:
            blob_index[key] = len(blobs)
            blobs.append(value)
        return blob_index[key]

    shaders, textures, presets = {}, {}, []
    for path, text in headers(source):
        declared = CLASS.search(text)
        if not declared:
            sys.exit(f"{path}: no definition")
        name, kind = declared.groups()
        if kind == "Preset":
            presets.append((path, text))
            continue
        arrays = {key: bytes(int(part, 0) for part in value.split(",") if part.strip()) for key, value in ARRAY.findall(text)}
        if kind == "Texture":
            if len(arrays) != 1:
                sys.exit(f"{path}: expected one array")
            textures[name] = blob(next(iter(arrays.values())))
            continue
        body = text[declared.start():]
        params = PARAM.findall(body)
        if len(params) != body.count("AddParam(") or len(SAMPLER.findall(body)) != body.count("AddSampler("):
            sys.exit(f"{path}: parameter not understood")
        pixel = arrays["sFragmentByteCode"]
        vertex = matching_vertex(path, arrays["sVertexByteCode"], pixel)
        shaders[name] = (field(body, "Name"), blob(vertex), blob(pixel), field(body, "Format"), params, SAMPLER.findall(body))

    shader_ids = {name: i for i, name in enumerate(shaders)}
    texture_ids = {name: i for i, name in enumerate(textures)}
    index = Writer()
    index.add("I", len(shaders))
    for name, vertex, pixel, fmt, params, samplers in shaders.values():
        index.text(name)
        index.add("II", vertex, pixel)
        index.text(fmt)
        index.add("H", len(params))
        for p in params:
            index.text(p[0])
            index.add("bHH4f", int(p[1]), int(p[2]), int(p[3]), *(float(v) for v in p[4:8]))
            index.text(unescape(p[8]))
        index.add("B", len(samplers))
        for sampler, binding in samplers:
            index.text(sampler)
            index.add("B", int(binding))
    index.add("I", len(textures))
    for value in textures.values():
        index.add("I", value)
    index.add("I", len(presets))
    for path, text in presets:
        passes, images = [], []
        found = PUSH.findall(text)
        if len(found) != text.count(".push_back("):
            sys.exit(f"{path}: preset not understood")
        for item in found:
            pairs = [(unescape(k), unescape(v)) for k, v in KEY.findall(item[2])]
            if item[0] == "ShaderDefs":
                passes.append((shader_ids[item[1]], pairs))
            else:
                images.append((texture_ids[item[1]], pairs))
        overrides = OVERRIDE.findall(text)
        if not passes or len(overrides) != text.count("OverrideParam("):
            sys.exit(f"{path}: preset is empty or has an unknown value")
        index.text(field(text, "Name"))
        index.text(field(text, "Category"))
        for group in (passes, images):
            index.add("H", len(group))
            for target, pairs in group:
                index.add("I", target)
                index.pairs(pairs)
        index.add("H", len(overrides))
        for name, value in overrides:
            index.text(name)
            index.add("f", float(value))

    head = Writer()
    head.data += b"GOYSHD01"
    head.add("II", len(index.data), len(blobs))
    offset = 0
    for value in blobs:
        head.add("QI", offset, len(value))
        offset += len(value)
    output.parent.mkdir(parents=True, exist_ok=True)
    with open(output, "wb") as file:
        file.write(head.data)
        file.write(index.data)
        for value in blobs:
            file.write(value)
    print(f"{output}: {len(presets)} filters, {len(shaders)} shaders, {len(textures)} images, {output.stat().st_size >> 20} MiB")


if __name__ == "__main__":
    main()
