"""Reads and merges the renderer's pipeline lists (cache/mcla_gpu_pipelines_<api>.bin, src/gpu/pipelines.cpp).

  python pipeline_list.py info FILE...
  python pipeline_list.py merge -o assets/mcla_pipelines.bin FILE...
  python pipeline_list.py add --base assets/mcla_pipelines.bin [-o OUT] [--skip-level-copies] [--max-colour-targets N] FILE...
  python pipeline_list.py check --pack mcla_shaders.v9.pack [--variant-pack mcla_shaders_variants.v5.pack] FILE...
  python pipeline_list.py vertex-inputs --pack mcla_shaders.v9.pack [--variant-pack mcla_shaders_variants.v5.pack] [--details] FILE...
  python pipeline_list.py reorder -o assets/mcla_pipelines.bin --base assets/mcla_pipelines.bin FILE...
  python pipeline_list.py lacks --base assets/mcla_pipelines.bin FILE...
  python pipeline_list.py selftest

A list holds no game data: each record is a pipeline key (the pack's shader hashes, spec variants,
target formats, blend/depth/stencil/raster state) and the input layout it was made with, by content.

merge writes the starter list the game precaches at start (assets/mcla_pipelines.bin, read by
Pipelines::LoadRecords as a D3D12 list): the records of every FILE, in order, without duplicates.
Keys keep their static depth bias: a device without a dynamic depth bias (D3D12 without options16)
needs it, and one with it zeroes it at load, as it does for another API's list. Give the files in the order their pipelines are usually first needed: the
precache makes them in that order. Prefer D3D12 lists from a device with 24-bit depth (NVIDIA, AMD):
a Vulkan list from a device without it holds D32 keys that a D24 device never asks for.
Rebuild the starter when the shader pack or PipelineKey changes: a record whose shader is not in the
pack is dropped at load, and a list of another version is ignored.
The stencil reference is not part of a key any more (it is set on the command list per draw, src/gpu/stencil_ref.h):
every command reads a list with the references cleared and the records that differed only by one folded into the
first, as the game does at load, so `merge -o NEW OLD` rewrites an older list as the game wants it.

add puts the lists of runs (a run's cache/mcla_gpu_pipelines_<api>.bin) onto the starter. A run on a device
with the dynamic depth bias (every D3D12 and Vulkan device of today) zeroes the starter's static biases at
load and writes them zeroed, so its file holds the starter with the biases gone, then the records the starter
lacked. merge takes that copy for new records (a zeroed twin of every record that has a bias); add keeps BASE
as it is (order, biases) and appends, in each FILE's order, only the records that neither BASE nor an earlier
FILE has when the depth bias is not compared. A record from such a run has bias 0: a device with the static
bias asks for the biased key for a draw that has a bias (a dynamic device cannot record that) and makes it
itself. Without -o nothing is written, the counts only. For each FILE it prints its records, how many BASE
already had, how many are new, those by sample count, and how many of the new are a copy at another sample
count of a record the list holds with more than one sample (what the setup precache and a level change make
by themselves, Pipelines::MakeLevelCopies). --skip-level-copies leaves those out of the output: for a run at
an MSAA level other than the default 2, or under an upscaler (1 sample), whose records are the same
pipelines at 4, 8 or 1 samples. --max-colour-targets N leaves out the records with more colour targets: 1 takes the main view's own pipelines and not the G-buffer's 4-target twins of them, whose
draws have a fallback key and are made in the background (src/gpu/variant_wait.h), so the starter needs only those whose draws may not wait (VK-FIRST-FRAME: a D3D12 race of the integrated tree
made 62 to 80 such pipelines on the render thread that the starter lacked).

check --pack: records whose vertex or pixel shader the pack does not have (the game drops them at load:
"N dropped: a shader the pack does not have"), a spec variant on a shader with no spec mask, and with
--variant-pack the variants of the variant pack (ps_variant and vs_variant 2 and up: words of features, shaderpack/variant_chain.h: the HDR
scene's tone map, the bloom's Gaussians, the shadow collector's soft lookup, the glow sprites' soft visibility, a composed shader ...) whose shader has no entry for that word in it. The
exit status is 1 when a record has no shader or a variant has no entry.

vertex-inputs checks every stored guest pipeline key against the exact vertex shader word on both APIs.
It reads DXIL input semantics and SPIR-V entry-point locations, including names when DXC retained them.
Use a pack with both formats. Check a saved pipeline list after boot to audit the layouts used by the renderer.

lacks --base LIST FILE...: what the runs' pipeline files hold that LIST does not, grouped by the variant words, the colour targets, the sample count and whether the
pipeline writes the stencil (the pipelines a play made on the render thread, or in the background, because the list had no record of them: a run that started with an empty cache folder
writes its own file, which is the list plus the pipelines it had to make). The stencil column is the one that matters for the first night and the G-buffer's first frames: the game's rule for
leaving a draw out while a pipeline is built (Scene::MaySkipForPipeline) refuses a draw that writes the stencil, so such a pipeline is made on the render thread unless the draw has a fallback
(src/gpu/variant_wait.h: the headlight's word and the G-buffer's planes have). The records come in the order the run first needed them.

reorder keeps the records of --base and moves to the front those that also stand in the FILEs (the
depth bias is not compared), in the FILEs' order, the rest after them in their old order. Use it
with the list of a cold run that started with no starter: a list is written in the order the render
thread first needed each pipeline, so that run's list is the title's pipelines first (the first
frame of the title asks for about 360 at once), then the first drive's. The precache works through
the starter in order, and a first start on a weak CPU has to have the title's before the first frame.
"""
import argparse
import contextlib
import io
import os
import struct
import sys
import tempfile

MAGIC = b"MCLAPSO\0"
VERSION = 1
KEY_SIZE = 104
BACKENDS = {0: "d3d12", 1: "vulkan"}
# PipelineKey (src/gpu/pipelines.h, 104 bytes, no padding): vs u64, ps u64, then u32: vs_variant, ps_variant,
# input_layout, topology, sample_count, color_count, color_format[4], depth_format, blend[4], depth, stencil,
# stencil_masks, raster, depth_bias, slope_scaled_depth_bias (a float), reserved.
VS_AT, PS_AT = 0, 8
VS_VARIANT_AT, PS_VARIANT_AT = 16, 20
SAMPLES_AT = 32
DEPTH_FORMAT_AT = 56
DEPTH_BIAS_AT = 92  # PipelineKey::depth_bias, then slope_scaled_depth_bias (float)
COLOR_COUNT_AT = 36
STENCIL_AT, STENCIL_MASKS_AT = 80, 84  # key.stencil (bit 0 enable; front compare, fail, pass, depth fail at bits 1, 5, 9, 13; back compare, fail, pass at 17, 21, 25), key.stencil_masks (read, write, reference; the back depth fail at 24)
STENCIL_REF_MASK = 0x00FF0000  # key.stencil_masks bits 16-23: the draw's reference in a list an older build wrote; 0 since the reference is on the command list (src/gpu/stencil_ref.h)
STENCIL_KEEP = 1  # plume RenderStencilOp: UNKNOWN 0, KEEP 1, ZERO 2, REPLACE 3 ...
FIRST_PACKED_VARIANT = 2  # ShaderStore::kFirstPackedVariant: 0 and 1 are the main pack's spec variants
# The variant word (ps_variant, vs_variant): bit 0 the main pack's spec variant, bits 1..31 the set of features (shaderpack/variant_chain.h):
# the names of the features by index (shaderpack/pack_format.h kFeature*, the rows of variant_chain.h kFeatures).
FEATURE_NAMES = ["HDR scene", "bloom Gaussians", "environment map", "shadow filter", "glow visibility", "car self-reflection",
                 "luminance scale", "car chrome", "UI sharpening", "headlights", "G-buffer", "lamp shadow", "G-buffer vertex"]


def word_name(word):
    """\"shadow filter\", \"UI sharpening (alpha test)\", \"headlights + G-buffer ...\": the features of a variant word."""
    names = [FEATURE_NAMES[f] if f < len(FEATURE_NAMES) else f"feature {f}" for f in range(31) if (word >> 1) & (1 << f)]
    return " + ".join(names) + (" (spec variant 1)" if word & 1 else "")

# The shader pack (src/shaderpack/pack_format.h): "MSPK", version, count, formats, 16 reserved; entries of 88
# bytes (key u64, stage u8, spec_mask u8, ...). The variant pack: "MSHV", version, count, ...; entries of 88
# bytes (version 4), the shader's key first (a pixel shader's, or a vertex shader's when the flags at byte 44
# have bit 0), the variant word (u32) at byte 40.
PACK_MAGIC, PACK_VERSION, PACK_HEADER, PACK_ENTRY = b"MSPK", 9, 32, 88
VARIANT_PACK_MAGIC, VARIANT_PACK_VERSION, VARIANT_PACK_HEADER, VARIANT_PACK_ENTRY = b"MSHV", 5, 32, 88
VARIANT_AT = 40
VARIANT_FLAGS_AT = 44


class Bad(Exception):
    pass


def without_stencil_ref(key):
    """The key with the stencil reference cleared: what a build that sets the reference on the command list asks for (the same as Pipelines::LoadFile)."""
    masks = u32(key, STENCIL_MASKS_AT)
    if not masks & STENCIL_REF_MASK:
        return key
    return key[:STENCIL_MASKS_AT] + struct.pack("<I", masks & ~STENCIL_REF_MASK) + key[STENCIL_MASKS_AT + 4:]


def read_list(path, raw=False):
    """(backend, layouts, records). The records' stencil references are cleared unless raw: a list of an older build holds one record
    per reference of a state, which are one pipeline now: the first of them stays and the repeats are left out, as the game does when it
    reads the list."""
    data = open(path, "rb").read()
    if len(data) < 32 or data[:8] != MAGIC:
        raise Bad(f"{path}: not a pipeline list")
    version, key_size, backend, layout_count, record_count, _ = struct.unpack_from("<6I", data, 8)
    if version != VERSION or key_size != KEY_SIZE:
        raise Bad(f"{path}: version {version}, key size {key_size} (this tool reads {VERSION}, {KEY_SIZE})")
    at = 32
    layouts = []  # (hash, the bytes after the hash)
    for _ in range(layout_count):
        start = at
        (h,) = struct.unpack_from("<Q", data, at)
        at += 8
        elements, slots = struct.unpack_from("<2I", data, at)
        at += 8
        for _ in range(elements):
            (n,) = struct.unpack_from("<I", data, at)
            at += 4 + n + 20
        at += 12 * slots
        if at > len(data):
            raise Bad(f"{path}: a layout is cut short")
        layouts.append((h, data[start + 8:at]))
    records = []
    seen = set()
    for _ in range(record_count):
        if at + KEY_SIZE + 4 > len(data):
            raise Bad(f"{path}: a record is cut short")
        key = data[at:at + KEY_SIZE]
        if not raw:
            key = without_stencil_ref(key)
        (layout,) = struct.unpack_from("<I", data, at + KEY_SIZE)
        at += KEY_SIZE + 4
        if layout >= len(layouts):
            raise Bad(f"{path}: a record names no layout")
        if not raw:
            if key in seen:
                continue
            seen.add(key)
        records.append((key, layout))
    return BACKENDS.get(backend, str(backend)), layouts, records


def u32(key, at):
    return struct.unpack_from("<I", key, at)[0]


def samples_of(key):
    return u32(key, SAMPLES_AT)


def without_bias(key):
    return key[:DEPTH_BIAS_AT] + key[DEPTH_BIAS_AT + 8:]


def canonical(key):
    """The key without its depth bias and sample count: one pipeline across the MSAA levels."""
    return without_bias(key[:SAMPLES_AT] + b"\0\0\0\0" + key[SAMPLES_AT + 4:])


def by_samples(keys):
    counts = {}
    for key in keys:
        counts[samples_of(key)] = counts.get(samples_of(key), 0) + 1
    return counts


def fmt_counts(counts):
    return " ".join(f"{n}:{counts[n]}" for n in sorted(counts)) or "none"


def info(paths):
    for p in paths:
        backend, layouts, records = read_list(p, raw=True)
        keys = [k for k, _ in records]
        with_ref = sum(1 for k in keys if u32(k, STENCIL_MASKS_AT) & STENCIL_REF_MASK)
        folded = len({without_stencil_ref(k) for k in keys})
        biased = sum(1 for k in keys if k[DEPTH_BIAS_AT:DEPTH_BIAS_AT + 8] != b"\0" * 8)
        depth_only = sum(1 for k in keys if k[PS_AT:PS_AT + 8] == b"\0" * 8)
        packed = {}
        for k in keys:
            if u32(k, PS_VARIANT_AT) >= FIRST_PACKED_VARIANT:
                packed[u32(k, PS_VARIANT_AT)] = packed.get(u32(k, PS_VARIANT_AT), 0) + 1
        variants = ", ".join(f"{word_name(v)} {n}" for v, n in sorted(packed.items())) or "none"
        print(f"{p}: {backend}, {len(records)} records, {len(layouts)} layouts, "
              f"{depth_only} depth only, {biased} with a static depth bias")
        print(f"    {with_ref} with a stencil reference in the key (an older build's: it is on the command list now); "
              f"{folded} distinct without it ({len(records) - folded} fold into another)")
        print(f"    {len({without_bias(without_stencil_ref(k)) for k in keys})} distinct without the bias (what a device with the "
              f"dynamic bias keeps; {len({without_bias(k) for k in keys})} while the reference was in the key); by sample count {fmt_counts(by_samples(keys))}; shader variants: {variants}")


class Collector:
    """Records and the layouts they name, the layouts shared by their hash (as the game stores them)."""

    def __init__(self):
        self.layouts, self.layout_index, self.records = [], {}, []

    def push(self, key, layout_hash, body):
        if layout_hash not in self.layout_index:
            self.layout_index[layout_hash] = len(self.layouts)
            self.layouts.append((layout_hash, body))
        self.records.append((key, self.layout_index[layout_hash]))


def merge(paths, out):
    c, seen = Collector(), set()
    for p in paths:
        _, file_layouts, file_records = read_list(p)
        added = 0
        for key, layout in file_records:
            if key in seen:
                continue
            seen.add(key)
            c.push(key, *file_layouts[layout])
            added += 1
        print(f"{p}: {len(file_records)} records, {added} new")
    write_list(out, c.layouts, c.records)


def add(base, files, out, skip_level_copies=False, max_colour_targets=0):
    """BASE as it is, then the records of each FILE that BASE and the earlier FILEs lack (the depth bias
    is not compared). Writes OUT when it is given. Returns the Collector.
    max_colour_targets (0: no limit): records with more colour targets are left out. The G-buffer's planes make
    4-target twins of the main view's pipelines; their draws have a fallback key (src/gpu/variant_wait.h) and are
    made in the background, so the starter needs only the pipelines whose draws may not wait (VK-FIRST-FRAME)."""
    _, base_layouts, base_records = read_list(base)
    c = Collector()
    seen = set()  # keys without the bias
    held = {}  # canonical key -> the sample counts the list holds for it
    for key, layout in base_records:
        c.push(key, *base_layouts[layout])
        seen.add(without_bias(key))
        held.setdefault(canonical(key), set()).add(samples_of(key))
    print(f"{base}: {len(base_records)} records, kept as they are")
    for p in files:
        _, file_layouts, file_records = read_list(p)
        present = skipped = copies = many_targets = 0
        new = []
        for key, layout in file_records:
            if without_bias(key) in seen:
                present += 1
                continue
            if max_colour_targets and u32(key, COLOR_COUNT_AT) > max_colour_targets:
                many_targets += 1
                continue
            s = samples_of(key)
            copy = any(t > 1 and t != s for t in held.get(canonical(key), ()))
            new.append(key)
            copies += copy
            if copy and skip_level_copies:
                skipped += 1
                continue
            c.push(key, *file_layouts[layout])
            seen.add(without_bias(key))
            held.setdefault(canonical(key), set()).add(s)
        print(f"{p}: {len(file_records)} records, {present} already in the list, {len(new)} new "
              f"(by sample count {fmt_counts(by_samples(new))}); {copies} of the new are a copy of a record at "
              f"another sample count" + (f", {skipped} left out" if skip_level_copies else "") +
              (f"; {many_targets} more with over {max_colour_targets} colour target(s) left out" if max_colour_targets else ""))
    if out:
        write_list(out, c.layouts, c.records)
    else:
        print(f"no -o: nothing written; the list would have {len(c.records)} records "
              f"({len(c.records) - len(base_records)} more than {base})")
    return c


def write_list(out, layouts, records):
    blob = bytearray(MAGIC + struct.pack("<6I", VERSION, KEY_SIZE, 0, len(layouts), len(records), 0))
    for h, body in layouts:
        blob += struct.pack("<Q", h) + body
    for key, layout in records:
        blob += key + struct.pack("<I", layout)
    with open(out, "wb") as f:
        f.write(blob)
    print(f"{out}: {len(records)} records, {len(layouts)} layouts, {len(blob)} bytes")


def reorder(base, firsts, out):
    _, layouts, records = read_list(base)
    where = {}
    for i, (key, _) in enumerate(records):
        where.setdefault(without_bias(key), []).append(i)
    front, taken = [], set()
    for p in firsts:
        _, _, file_records = read_list(p)
        found = 0
        for key, _ in file_records:
            for i in where.get(without_bias(key), ()):
                if i not in taken:
                    taken.add(i)
                    front.append(i)
                    found += 1
        print(f"{p}: {len(file_records)} records, {found} of them in {base}")
    order = front + [i for i in range(len(records)) if i not in taken]
    write_list(out, layouts, [records[i] for i in order])


def pack_data(path, magic, version, header, entry, strict=False):
    with open(path, "rb") as source:
        data = source.read()
    if len(data) < header or data[:4] != magic:
        raise Bad(f"{path}: not a shader pack ({magic.decode()})")
    got, count = struct.unpack_from("<2I", data, 4)
    if got != version:
        if strict or magic == VARIANT_PACK_MAGIC:
            raise Bad(f"{path}: pack version {got}, this tool reads version {version}")
        print(f"{path}: pack version {got}, this tool knows {version}", file=sys.stderr)
    if header + count * entry > len(data):
        raise Bad(f"{path}: the entries are cut short")
    return data, count


def read_pack(path, magic, version, header, entry):
    """The shader keys of a pack: key -> the spec mask (main pack), or (vertex shader?, variant word, key) triples (variant pack)."""
    data, count = pack_data(path, magic, version, header, entry)
    keys = {}
    for i in range(count):
        at = header + i * entry
        (key,) = struct.unpack_from("<Q", data, at)
        if magic == PACK_MAGIC:
            keys[key] = data[at + 9]
        else:
            word, flags = struct.unpack_from("<2I", data, at + VARIANT_AT)
            keys[(bool(flags & 1), word, key)] = None
    return keys


def check(pack, variant_pack, paths):
    shaders = read_pack(pack, PACK_MAGIC, PACK_VERSION, PACK_HEADER, PACK_ENTRY)
    packed = (read_pack(variant_pack, VARIANT_PACK_MAGIC, VARIANT_PACK_VERSION, VARIANT_PACK_HEADER,
                        VARIANT_PACK_ENTRY) if variant_pack else None)
    print(f"{pack}: {len(shaders)} shaders" + (f"; {variant_pack}: {len(packed)} variants" if packed is not None else ""))
    bad = False
    for p in paths:
        _, _, records = read_list(p)
        no_vs = no_ps = no_spec = variant_total = variant_missing = 0
        for key, _ in records:
            vs, ps = struct.unpack_from("<2Q", key, 0)
            if vs not in shaders:
                no_vs += 1
            elif u32(key, VS_VARIANT_AT) == 1 and shaders[vs] == 0:
                no_spec += 1
            if ps != 0 and ps not in shaders:
                no_ps += 1
            elif ps != 0 and u32(key, PS_VARIANT_AT) == 1 and shaders[ps] == 0:
                no_spec += 1
            if u32(key, PS_VARIANT_AT) >= FIRST_PACKED_VARIANT:
                variant_total += 1
                if packed is not None and (False, u32(key, PS_VARIANT_AT), ps) not in packed:
                    variant_missing += 1
            if u32(key, VS_VARIANT_AT) >= FIRST_PACKED_VARIANT:  # a vertex stage's word (a pixel word that needs it)
                variant_total += 1
                if packed is not None and (True, u32(key, VS_VARIANT_AT), vs) not in packed:
                    variant_missing += 1
        tail = (f", {variant_missing} without an entry in the variant pack" if packed is not None
                else (" (give --variant-pack to check them)" if variant_total else ""))
        print(f"{p}: {len(records)} records; no vertex shader {no_vs}, no pixel shader {no_ps}, "
              f"a spec variant without a spec mask {no_spec}; {variant_total} shader variants{tail}")
        bad |= bool(no_vs or no_ps or variant_missing)
    return 1 if bad else 0


def dxil_inputs(blob):
    # DXC puts the signature in an ISG1 part of the DXBC container. Offsets
    # inside that part are relative to its payload, including the name table.
    if blob[:4] != b"DXBC":
        raise Bad("missing DXIL container")
    for i in range(u32(blob, 28)):
        offset = u32(blob, 32 + i * 4)
        kind, size = struct.unpack_from("<4sI", blob, offset)
        if kind != b"ISG1":
            continue
        signature = blob[offset + 8:offset + 8 + size]
        count, first = struct.unpack_from("<2I", signature)
        inputs = set()
        for index in range(count):
            at = first + index * 32
            name, semantic_index, system_value = struct.unpack_from("<3I", signature, at + 4)
            if not system_value:
                end = signature.index(b"\0", name)
                inputs.add((signature[name:end].decode("ascii").upper(), semantic_index))
        return inputs
    raise Bad("missing DXIL input signature (ISG1)")


def spirv_inputs(blob):
    words = struct.unpack(f"<{len(blob) // 4}I", blob)
    if len(words) < 5 or words[0] != 0x07230203:
        raise Bad("missing SPIR-V header")
    entry = None
    variables = set()
    locations = {}
    names = {}
    at = 5
    while at < len(words):
        length, opcode = words[at] >> 16, words[at] & 0xffff
        if not length or at + length > len(words):
            raise Bad("truncated SPIR-V instruction")
        operands = words[at + 1:at + length]
        if opcode == 15 and operands[0] == 0:  # OpEntryPoint Vertex
            # The literal "main" ends with a separate zero word.
            if operands[2:4] == (int.from_bytes(b"main", "little"), 0):
                entry = operands[4:]
        elif opcode == 5:  # OpName
            name = struct.pack(f"<{length - 2}I", *operands[1:]).split(b"\0", 1)[0]
            if name.startswith(b"in.var.") and len(name) > 7:
                semantic = name[7:].decode("ascii").upper()
                names[operands[0]] = semantic if semantic[-1].isdigit() else semantic + "0"
        elif opcode == 71 and operands[1] == 30:  # OpDecorate Location
            locations[operands[0]] = operands[2]
        elif opcode == 59 and operands[2] == 1:  # OpVariable Input
            variables.add(operands[1])
        at += length
    if entry is None:
        raise Bad("missing SPIR-V vertex entry point main")
    return [(locations[i], names.get(i)) for i in entry if i in variables and i in locations]


def vertex_signatures(pack, variant_pack):
    """The exact DXIL and SPIR-V vertex signatures keyed by (shader, word)."""
    signatures = {}

    def save(data, key, word, dxil_at, spirv_at):
        try:
            dxil_off, dxil_size = struct.unpack_from("<2I", data, dxil_at)
            spv_off, spv_size = struct.unpack_from("<2I", data, spirv_at)
            if max(dxil_off + dxil_size, spv_off + spv_size) > len(data):
                raise Bad("truncated vertex shader blob")
            signatures[key, word] = (dxil_inputs(data[dxil_off:dxil_off + dxil_size]),
                                     spirv_inputs(data[spv_off:spv_off + spv_size]))
        except (Bad, IndexError, ValueError, struct.error) as err:
            raise Bad(f"VS {key:016X}/{word}: {err}") from err

    data, count = pack_data(pack, PACK_MAGIC, PACK_VERSION, PACK_HEADER, PACK_ENTRY, strict=True)
    for i in range(count):
        at = PACK_HEADER + i * PACK_ENTRY
        key, stage, spec = struct.unpack_from("<QBB", data, at)
        if stage == ord("v"):
            save(data, key, 0, at + 24, at + 56)
            if spec:
                save(data, key, 1, at + 40, at + 72)
    if variant_pack:
        data, count = pack_data(variant_pack, VARIANT_PACK_MAGIC, VARIANT_PACK_VERSION,
                                VARIANT_PACK_HEADER, VARIANT_PACK_ENTRY)
        for i in range(count):
            at = VARIANT_PACK_HEADER + i * VARIANT_PACK_ENTRY
            word, flags = struct.unpack_from("<2I", data, at + VARIANT_AT)
            if flags & 1:
                key, = struct.unpack_from("<Q", data, at)
                save(data, key, word, at + 56, at + 72)
    return signatures


def layout_inputs(layout):
    """Attribute names for D3D12 and name-by-location for Vulkan."""
    semantics = set()
    locations = {}
    at = 8
    for _ in range(u32(layout, 0)):
        length = u32(layout, at)
        at += 4
        semantic = layout[at:at + length].decode("ascii").upper()
        index, location = struct.unpack_from("<2I", layout, at + length)
        semantics.add((semantic, index))
        locations.setdefault(location, []).append(f"{semantic}{index}")
        at += length + 20
    return semantics, locations


def vertex_inputs(pack, variant_pack, paths, details=False):
    signatures = vertex_signatures(pack, variant_pack)
    failed = False
    for path in paths:
        backend, layouts, records = read_list(path, raw=True)
        attributes = [layout_inputs(blob) for _, blob in layouts]
        bad_dxil = bad_spirv = no_vs = 0
        for key, layout in records:
            vs, ps, vs_word, ps_word = struct.unpack_from("<QQII", key)
            signature = signatures.get((vs, vs_word))
            dxil_errors = []
            spirv_errors = []
            if signature is None:
                no_vs += 1
            else:
                dxil, spirv = signature
                semantics, locations = attributes[layout]
                dxil_errors = [f"{name}{index}" for name, index in sorted(dxil - semantics)]
                for location, name in sorted(spirv, key=lambda item: item[0]):
                    found = locations.get(location, [])
                    if len(found) != 1 or (name is not None and found[0] != name):
                        spirv_errors.append(f"{location}:{name or '?'} has {','.join(found) or '-'}")
                bad_dxil += bool(dxil_errors)
                bad_spirv += bool(spirv_errors)
            if details and (signature is None or dxil_errors or spirv_errors):
                print(f"  VS {vs:016X}/{vs_word} PS {ps:016X}/{ps_word}"
                      f" layout {layouts[layout][0]:016X} samples {samples_of(key)}"
                      f" colours {u32(key, COLOR_COUNT_AT)} state {key[24:].hex()}"
                      + (f" DXIL missing {','.join(dxil_errors)}" if dxil_errors else "")
                      + (f" SPIR-V {', '.join(spirv_errors)}" if spirv_errors else "")
                      + (" missing vertex shader word" if signature is None else ""))
        print(f"{path} ({backend} list): {len(records)} keys,"
              f" {bad_dxil} DXIL mismatches, {bad_spirv} SPIR-V mismatches,"
              f" {no_vs} missing vertex shader words")
        failed |= bool(bad_dxil or bad_spirv or no_vs)
    return int(failed)


# --- selftest: made-up lists and packs, no game data -----------------------------------------------------

def _key(vs, ps, samples=2, bias=0, ps_variant=0, vs_variant=0, colours=0):
    k = bytearray(KEY_SIZE)
    struct.pack_into("<2Q", k, VS_AT, vs, ps)
    struct.pack_into("<I", k, COLOR_COUNT_AT, colours)
    struct.pack_into("<I", k, VS_VARIANT_AT, vs_variant)
    struct.pack_into("<I", k, PS_VARIANT_AT, ps_variant)
    struct.pack_into("<I", k, SAMPLES_AT, samples)
    struct.pack_into("<i", k, DEPTH_BIAS_AT, bias)
    return bytes(k)


def _layout(h):
    return (h, struct.pack("<2I", 0, 0))  # no elements, no slots


def _pack(path, magic, version, entries, entry_size):
    """Main pack entries are (key, spec mask); variant pack entries are (key, variant id)."""
    blob = bytearray(magic + struct.pack("<3I", version, len(entries), 1) + bytes(16))
    for key, spec in entries:
        e = bytearray(entry_size)
        struct.pack_into("<Q", e, 0, key)
        if magic == PACK_MAGIC:
            e[8], e[9] = ord("p"), spec
        else:
            struct.pack_into("<I", e, VARIANT_AT, spec)  # (the word; a vertex entry's flag is not made here)
        blob += e
    with open(path, "wb") as f:
        f.write(blob)


def _quiet(fn, *a):
    with contextlib.redirect_stdout(io.StringIO()) as s:
        r = fn(*a)
    return r, s.getvalue()


def _vertex_blobs(semantic, location):
    signature = struct.pack("<2I", 2, 8)
    signature += struct.pack("<8I", 0, 72, 0, 0, 3, 0, 0xf, 0)
    signature += struct.pack("<8I", 0, 73 + len(semantic), 0, 6, 1, 1, 1, 0)
    signature += semantic.encode("ascii") + b"\0SV_VertexID\0"
    dxil = b"DXBC" + bytes(24) + struct.pack("<2I", 1, 36)
    dxil += b"ISG1" + struct.pack("<I", len(signature)) + signature

    def instruction(opcode, *args):
        return struct.pack(f"<{1 + len(args)}I", ((1 + len(args)) << 16) | opcode, *args)

    name = f"in.var.{semantic}0\0".encode("ascii")
    name += bytes(-len(name) % 4)
    spv = struct.pack("<5I", 0x07230203, 0x10000, 0, 8, 0)
    spv += instruction(15, 0, 1, int.from_bytes(b"main", "little"), 0, 2, 3, 4)
    spv += instruction(5, 2, *struct.unpack(f"<{len(name) // 4}I", name))
    spv += instruction(71, 2, 30, location)
    spv += instruction(71, 3, 30, 2)  # Output.
    spv += instruction(71, 5, 30, 3)  # Input of another entry point.
    for result_id, storage in ((2, 1), (3, 3), (4, 1), (5, 1)):  # 4 is a built-in.
        spv += instruction(59, 7, result_id, storage)
    return dxil, spv


def _vertex_input_selftest(path, expect):
    def pack(name, magic, version, vertex_blobs, dxil_at, spv_at):
        header = magic + struct.pack("<3I", version, 1, 3) + bytes(16)
        entry = bytearray(88)
        struct.pack_into("<Q", entry, 0, 1)
        if magic == PACK_MAGIC:
            entry[8] = ord("v")
        else:
            struct.pack_into("<2I", entry, VARIANT_AT, 8192, 1)
        dxil, spv = vertex_blobs
        struct.pack_into("<2I", entry, dxil_at, 120, len(dxil))
        struct.pack_into("<2I", entry, spv_at, 120 + len(dxil), len(spv))
        with open(path(name), "wb") as out:
            out.write(header + entry + dxil + spv)

    pack("inputs.pack", PACK_MAGIC, PACK_VERSION, _vertex_blobs("TEXCOORD", 4), 24, 56)
    pack("inputs-variants.pack", VARIANT_PACK_MAGIC, VARIANT_PACK_VERSION,
         _vertex_blobs("COLOR", 8), 56, 72)

    def test_layout(element, location):
        name = element.encode("ascii")
        return struct.pack("<3I", 1, 1, len(name)) + name + struct.pack("<8I", 0, location, 1, 0, 0, 0, 16, 0)

    def run(texcoord, variant_colour, variant_location, variant_word=8192):
        layouts = [(1, test_layout("TEXCOORD", texcoord)), (2, test_layout(variant_colour, variant_location))]
        keys = [(_key(1, 0), 0), (_key(1, 0, vs_variant=variant_word), 1)]
        _quiet(write_list, path("inputs.bin"), layouts, keys)
        return _quiet(vertex_inputs, path("inputs.pack"), path("inputs-variants.pack"), [path("inputs.bin")], True)

    code, out = run(4, "COLOR", 8)
    expect(code == 0 and "2 keys, 0 DXIL mismatches, 0 SPIR-V mismatches" in out,
           "checks base and exact variant, ignoring shader built-ins and outputs")
    code, out = run(0, "COLOR", 1)
    expect(code == 1 and "0 DXIL mismatches, 2 SPIR-V mismatches" in out,
           "rejects the compact locations in a list paired with the fixed-location pack")
    code, out = run(4, "NORMAL", 8)
    expect(code == 1 and "1 DXIL mismatches, 1 SPIR-V mismatches" in out,
           "rejects an input slot that has the expected location and the wrong semantic")
    code, out = run(4, "COLOR", 8, 8193)
    expect(code == 1 and "1 missing vertex shader words" in out,
           "rejects a missing vertex word instead of substituting the base shader")


def stencil_writes(key):
    """The pipeline writes the stencil: it is on, the write mask is not 0 and an operation is not KEEP (the test of Scene's StencilWrites on the key's packing)."""
    stencil, masks = u32(key, STENCIL_AT), u32(key, STENCIL_MASKS_AT)
    if not stencil & 1 or not (masks >> 8) & 0xFF:
        return False
    ops = [(stencil >> shift) & 0xF for shift in (5, 9, 13, 21, 25)] + [(masks >> 24) & 0xF]
    return any(op not in (0, STENCIL_KEEP) for op in ops)


def lacks(base, files):
    """The records of FILEs that BASE lacks (the depth bias is not compared), grouped by the vertex word, the pixel word, the colour targets, the sample count and
    the stencil: one table a file, biggest groups first, then the totals; returns the number of new records."""
    _, _, base_records = read_list(base)
    seen = {without_bias(k) for k, _ in base_records}
    total = 0
    for p in files:
        _, _, records = read_list(p)
        new = []
        for key, _ in records:
            if without_bias(key) not in seen:
                new.append(key)
        groups = {}
        for key in new:
            group = (word_name(u32(key, VS_VARIANT_AT)) if u32(key, VS_VARIANT_AT) >= FIRST_PACKED_VARIANT else "the game's",
                     word_name(u32(key, PS_VARIANT_AT)) if u32(key, PS_VARIANT_AT) >= FIRST_PACKED_VARIANT else "the game's",
                     u32(key, COLOR_COUNT_AT), samples_of(key), stencil_writes(key))
            groups[group] = groups.get(group, 0) + 1
        writers = sum(1 for k in new if stencil_writes(k))
        print(f"{p}: {len(records)} records, {len(new)} that {base} lacks; {writers} of them write the stencil (the game's rule keeps those out of the background builds)")
        for (vs, ps, colours, samples, stencil), n in sorted(groups.items(), key=lambda kv: (-kv[1], str(kv[0]))):
            print(f"  {n:4d}  vertex: {vs}; pixel: {ps}; {colours} colour target(s), {samples} sample(s); {'writes the stencil' if stencil else 'no stencil write'}")
        total += len(new)
    return total


def selftest():
    failures = []

    def expect(ok, what):
        if not ok:
            failures.append(what)
            print("FAIL:", what)

    with tempfile.TemporaryDirectory() as d:
        def path(n):
            return os.path.join(d, n)

        def write(n, recs, layouts):
            _quiet(write_list, path(n), layouts, recs)

        _vertex_input_selftest(path, expect)

        # the starter: a record with a static bias (a), one without (b), a 4-sample one (c4)
        a, b, c4 = _key(1, 2, 2, bias=-7), _key(3, 4, 2), _key(5, 6, 4)
        write("base.bin", [(a, 0), (b, 0), (c4, 1)], [_layout(10), _layout(11)])
        # a run on a dynamic-bias device: the starter with the biases zeroed, then what it lacked
        a0 = _key(1, 2, 2, bias=0)
        new1, new2, copy1 = _key(7, 8, 2), _key(9, 10, 1), _key(5, 6, 2)  # copy1: c4 at 2 samples
        write("run1.bin", [(a0, 0), (b, 0), (c4, 1), (new1, 0), (copy1, 1), (new2, 2)],
              [_layout(10), _layout(11), _layout(12)])
        new3 = _key(11, 12, 2)
        write("run2.bin", [(a0, 0), (new1, 0), (new3, 0)], [_layout(10)])

        # merge compares whole keys: the zeroed twin counts as new
        _quiet(merge, [path("base.bin"), path("run1.bin")], path("merged.bin"))
        expect(len(read_list(path("merged.bin"))[2]) == 3 + 4, "merge adds the zeroed twin and the 3 new records")

        # add does not
        _, text = _quiet(add, path("base.bin"), [path("run1.bin"), path("run2.bin")], path("added.bin"))
        _, layouts, recs = read_list(path("added.bin"))
        keys = [k for k, _ in recs]
        expect(keys[:3] == [a, b, c4], "add keeps the base's records, order and bias")
        expect(keys[3:] == [new1, copy1, new2, new3], f"add appends the new records in file order ({len(keys) - 3} added)")
        expect(a0 not in keys, "add does not take the zeroed twin of a biased record")
        expect([h for h, _ in layouts] == [10, 11, 12] and all(i < len(layouts) for _, i in recs), "add shares layouts by hash")
        run1_line = [ln for ln in text.splitlines() if ln.startswith(path("run1.bin"))][0]
        expect("3 already in the list, 3 new" in run1_line and "1 of the new are a copy" in run1_line,
               f"add counts the new records and the level copy ({run1_line})")
        run2_line = [ln for ln in text.splitlines() if ln.startswith(path("run2.bin"))][0]
        expect("2 already in the list, 1 new" in run2_line, f"a later file only adds what the earlier ones did not ({run2_line})")

        _quiet(add, path("base.bin"), [path("run1.bin")], path("nocopy.bin"), True)
        keys = [k for k, _ in read_list(path("nocopy.bin"))[2]]
        expect(copy1 not in keys and len(keys) == 5, "--skip-level-copies leaves the level copy out")

        _, text = _quiet(add, path("base.bin"), [path("run1.bin")], "")
        expect("nothing written" in text and "6 records" in text, f"without -o only the counts come ({text.splitlines()[-1]})")

        # reorder
        _quiet(reorder, path("base.bin"), [path("run1.bin")], path("re.bin"))
        expect([k for k, _ in read_list(path("re.bin"))[2]] == [a, b, c4], "reorder keeps the records")

        # --max-colour-targets: the main view's own pipelines are added, the G-buffer's 4-target twins are left out
        one, four, zero = _key(21, 22, 2, colours=1), _key(21, 22, 2, ps_variant=2048, colours=4), _key(23, 24, 2, colours=0)
        write("gb.bin", [(one, 0), (four, 0), (zero, 0)], [_layout(10)])
        _quiet(add, path("base.bin"), [path("gb.bin")], path("onetarget.bin"), False, 1)
        keys = [k for k, _ in read_list(path("onetarget.bin"))[2]]
        expect(keys[3:] == [one, zero] and four not in keys, "--max-colour-targets 1 leaves the 4-target twin out")
        _, text = _quiet(add, path("base.bin"), [path("gb.bin")], "", False, 1)
        expect("1 more with over 1 colour target(s) left out" in text, f"the count of the left out is said ({text.splitlines()[-2]})")
        _quiet(add, path("base.bin"), [path("gb.bin")], path("alltargets.bin"))
        expect(four in [k for k, _ in read_list(path("alltargets.bin"))[2]], "without the limit the 4-target record is added")

        # info
        _, text = _quiet(info, [path("base.bin")])
        expect("3 records" in text and "2:2 4:1" in text, f"info says the sample counts ({text.strip()})")

        # check against a pack and a variant pack (a shader 2 has the HDR scene variant 2, a shader 5 the bloom's 3)
        _pack(path("pack"), PACK_MAGIC, PACK_VERSION, [(n, 0) for n in range(1, 9)], PACK_ENTRY)
        _pack(path("variants"), VARIANT_PACK_MAGIC, VARIANT_PACK_VERSION, [(2, 2), (5, 3)], VARIANT_PACK_ENTRY)
        _pack(path("old-variants"), VARIANT_PACK_MAGIC, 4, [(2, 2)], VARIANT_PACK_ENTRY)
        try:
            read_pack(path("old-variants"), VARIANT_PACK_MAGIC, VARIANT_PACK_VERSION, VARIANT_PACK_HEADER, VARIANT_PACK_ENTRY)
            expect(False, "old variant packs are refused")
        except Bad as error:
            expect("pack version 4" in str(error), "old variant packs report their version")
        write("chk.bin", [(_key(1, 2), 0), (_key(1, 99), 0), (_key(77, 2), 0), (_key(1, 2, ps_variant=1), 0),
                          (_key(3, 4, ps_variant=2), 0), (_key(3, 5, ps_variant=3), 0),
                          (_key(3, 2, ps_variant=3), 0)], [_layout(10)])
        status, text = _quiet(check, path("pack"), path("variants"), [path("chk.bin")])
        expect(status == 1, "check fails when a shader is missing")
        expect("no vertex shader 1, no pixel shader 1, a spec variant without a spec mask 1; 3 shader variants, "
               "2 without" in text, f"check counts ({text.splitlines()[-1]})")
        write("ok.bin", [(_key(1, 2), 0), (_key(3, 4), 0)], [_layout(10)])
        expect(_quiet(check, path("pack"), "", [path("ok.bin")])[0] == 0, "check passes a list whose shaders are all there")

        # lacks: the runs' records the base lacks, by word and stencil (a headlight key (word 1024) that writes the stencil, a G-buffer one (2048) with three more colour targets that does not)
        def with_stencil(key, front_pass, write_mask):
            b = bytearray(key)
            struct.pack_into("<I", b, STENCIL_AT, 1 | (8 << 1) | (STENCIL_KEEP << 5) | (front_pass << 9) | (STENCIL_KEEP << 13) | (8 << 17) | (STENCIL_KEEP << 21) | (front_pass << 25))
            struct.pack_into("<I", b, STENCIL_MASKS_AT, 0xFF | (write_mask << 8) | (STENCIL_KEEP << 24))
            return bytes(b)
        hl = with_stencil(_key(21, 22, 2, ps_variant=1024), 3, 0xFF)
        gb = with_stencil(_key(23, 24, 2, ps_variant=2048), STENCIL_KEEP, 0xFF)
        keep = with_stencil(_key(25, 26, 2), STENCIL_KEEP, 0x00)
        expect(stencil_writes(hl) and not stencil_writes(gb) and not stencil_writes(keep) and not stencil_writes(_key(27, 28, 2)),
               "stencil_writes: a REPLACE with a write mask is one, all KEEP or a zero write mask or no stencil is not")
        write("lacks.bin", [(a0, 0), (b, 0), (hl, 0), (gb, 0), (keep, 0)], [_layout(10)])
        got = io.StringIO()
        with contextlib.redirect_stdout(got):
            count = lacks(path("base.bin"), [path("lacks.bin")])
        text = got.getvalue()
        expect(count == 3 and "1 of them write the stencil" in text and "pixel: headlights;" in text and "pixel: G-buffer;" in text and "writes the stencil" in text,
               f"lacks counts the 3 new records, the stencil writer and names the words ({text.strip()})")
        expect(word_name(3072) == "headlights + G-buffer" and word_name(8192) == "G-buffer vertex" and word_name(2048) == "G-buffer", "word names cover the G-buffer features")

        # the stencil reference is on the command list since STENCIL-DYN: records that differ only by it are one pipeline
        def with_ref(key, ref):
            b = bytearray(key)
            struct.pack_into("<I", b, STENCIL_AT, 1 | (8 << 1) | (STENCIL_KEEP << 5) | (STENCIL_KEEP << 9) | (STENCIL_KEEP << 13) | (8 << 17) | (STENCIL_KEEP << 21) | (STENCIL_KEEP << 25))
            struct.pack_into("<I", b, STENCIL_MASKS_AT, 0xFF | (0xFF << 8) | (ref << 16) | (STENCIL_KEEP << 24))
            return bytes(b)
        r5, r9, r0 = with_ref(_key(31, 32, 2), 5), with_ref(_key(31, 32, 2), 9), with_ref(_key(31, 32, 2), 0)
        other = with_ref(_key(33, 34, 2), 7)
        write("refs.bin", [(r5, 0), (other, 0), (r9, 0), (r0, 0), (_key(35, 36, 2), 0)], [_layout(10)])
        keys = [k for k, _ in read_list(path("refs.bin"))[2]]
        expect(keys == [r0, with_ref(_key(33, 34, 2), 0), _key(35, 36, 2)] and all(not u32(k, STENCIL_MASKS_AT) & STENCIL_REF_MASK for k in keys),
               "read_list clears the stencil reference and keeps the first of the records that differed only by it (in the first one's place)")
        expect(len(read_list(path("refs.bin"), raw=True)[2]) == 5, "raw keeps every record as written")
        _quiet(merge, [path("refs.bin")], path("refs-merged.bin"))
        expect([k for k, _ in read_list(path("refs-merged.bin"), raw=True)[2]] == keys, "merge writes the list with the references cleared and the repeats gone")
        _quiet(add, path("refs.bin"), [path("refs.bin")], path("refs-added.bin"))
        expect(len(read_list(path("refs-added.bin"), raw=True)[2]) == 3, "add does not take a record that differs from the base's only by the reference")
        _, text = _quiet(info, [path("refs.bin")])
        expect("3 with a stencil reference in the key" in text and "3 distinct without it (2 fold into another)" in text, f"info counts the references ({text.strip()})")

        # junk is refused
        with open(path("junk.bin"), "wb") as f:
            f.write(b"nope")
        try:
            read_list(path("junk.bin"))
            expect(False, "a junk file is refused")
        except Bad:
            pass
    print("selftest:", "FAILED" if failures else "ok")
    return 1 if failures else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info").add_argument("files", nargs="+")
    m = sub.add_parser("merge")
    m.add_argument("-o", "--out", required=True)
    m.add_argument("files", nargs="+")
    ad = sub.add_parser("add")
    ad.add_argument("--base", required=True)
    ad.add_argument("-o", "--out", default="")
    ad.add_argument("--skip-level-copies", action="store_true")
    ad.add_argument("--max-colour-targets", type=int, default=0,
                    help="leave out records with more colour targets than this (1: the main view's own pipelines, not the G-buffer's 4-target twins)")
    ad.add_argument("files", nargs="+")
    lk = sub.add_parser("lacks")
    lk.add_argument("--base", required=True)
    lk.add_argument("files", nargs="+")
    ck = sub.add_parser("check")
    ck.add_argument("--pack", required=True)
    ck.add_argument("--variant-pack", "--hdr-pack", dest="variant_pack", default="")
    ck.add_argument("files", nargs="+")
    vi = sub.add_parser("vertex-inputs")
    vi.add_argument("--pack", required=True)
    vi.add_argument("--variant-pack", default="")
    vi.add_argument("--details", action="store_true")
    vi.add_argument("files", nargs="+")
    r = sub.add_parser("reorder")
    r.add_argument("-o", "--out", required=True)
    r.add_argument("--base", required=True)
    r.add_argument("files", nargs="+")
    sub.add_parser("selftest")
    a = ap.parse_args()
    try:
        if a.cmd == "info":
            info(a.files)
        elif a.cmd == "merge":
            merge(a.files, a.out)
        elif a.cmd == "add":
            add(a.base, a.files, a.out, a.skip_level_copies, a.max_colour_targets)
        elif a.cmd == "lacks":
            lacks(a.base, a.files)
        elif a.cmd == "check":
            sys.exit(check(a.pack, a.variant_pack, a.files))
        elif a.cmd == "vertex-inputs":
            sys.exit(vertex_inputs(a.pack, a.variant_pack, a.files, a.details))
        elif a.cmd == "selftest":
            sys.exit(selftest())
        else:
            reorder(a.base, a.files, a.out)
    except (Bad, OSError, struct.error) as e:
        sys.exit(str(e))


if __name__ == "__main__":
    main()
