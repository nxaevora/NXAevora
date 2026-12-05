# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the NXAevora contributors
# Writes the host test of the spatial path's draw in gpu/vk/render.c (the reviewer's revision 4 fixture, ported): the
# stand-ins (render_stubs.c), then fs_variant, spatial_draw and the draw's block that settles the larger texture's pair,
# as they are in the tree, then a case file. Usage: render_gen.py <ScarletNX> <case.c> <out.c>
import re
import sys
from pathlib import Path

here = Path(__file__).resolve().parent
root = Path(sys.argv[1])
case = Path(sys.argv[2])
out = Path(sys.argv[3])


def function(text, name):
    """the whole definition of the function name in text, from its first line to its closing brace"""
    match = re.search(r'^(?:static )?[\w* ]+\b' + name + r'\([^;{]*\)\s*\{', text, re.M)
    if not match:
        sys.exit('render_gen.py: no definition of ' + name)
    i, depth = match.end(), 1
    while depth:
        depth += (text[i] == '{') - (text[i] == '}')
        i += 1
    return text[match.start():i] + '\n'


render = (root / 'src/nx/gpu/vk/render.c').read_text()
# the block of the draw that settles the pair: from its comment's first statement to the failed program's check
begin = render.index('        if (g_spatial.larger) {', render.index('/* the larger texture with its pair'))
pair = render[begin:render.index('\n        if (fs && fs->failed)', begin)]
struct = re.search(r'^static struct \{\n(?:    .*\n)+?\} g_spatial;\n', render, re.M)
if not struct:
    sys.exit('render_gen.py: no g_spatial')
# the stubs give no registers view: GpuChannel has the live r3d, as reg_view_of_channel reads it
stubs = (here / 'render_stubs.c').read_text()
stubs = stubs.replace(
    'typedef struct {u32*r3d;}GpuChannel;',
    'typedef struct {u32*r3d;}GpuChannel;\ntypedef struct {const u32*r3d;}RegView;\n'
    'static RegView reg_view_of_channel(const GpuChannel*ch){RegView v={ch->r3d};return v;}')
# vk_shader_get and the spatial draw read a RegView now: the stub takes one too
stubs = stubs.replace('static VkSh*vk_shader_get(GpuChannel*ch,', 'static VkSh*vk_shader_get(const RegView*v,')
stubs = stubs.replace('    (void)ch;\n    (void)a;', '    (void)v;\n    (void)a;')
fs = function(render, 'fs_variant').replace('static VkSh* fs_variant(', 'static VkSh* fs_variant_view(')
sp = function(render, 'spatial_draw').replace('static void spatial_draw(', 'static void spatial_draw_view(')
pair = pair.replace('fs_variant(&rv,', 'fs_variant_view(&rv,')
text = stubs + '\n' + struct.group(0)
text += fs + '\n' + sp + '\n'
# the case file calls the forms before the registers view: the wrappers take the live channel
text += ('static VkSh* fs_variant(GpuChannel* ch, u64 addr, VkSh* s0, FsKey* fk) {\n'
         '    RegView rv = reg_view_of_channel(ch);\n'
         '    return fs_variant_view(&rv, addr, s0, fk);\n}\n'
         'static void spatial_draw(GpuChannel* ch, VkSh* vs, const VkSh* fs0, int other_stages, const TexRes* res,\n'
         '                         int indexed, u32 topology, u32 first, u32 count, u32 base_instance, u32 instances,\n'
         '                         Surf* const* rt, u32 n, const Surf* zt, FsKey* fk) {\n'
         '    RegView rv = reg_view_of_channel(ch);\n'
         '    spatial_draw_view(ch, &rv, vs, fs0, other_stages, res, indexed, topology, first, count, base_instance,\n'
         '                      instances, rt, n, zt, fk);\n}\n')
text += ('static VkSh* final_pair(GpuChannel* ch, VkSh* initial, VkSh* fs, FsKey* key) {\n'
         '    struct { VkSh* fs0; } sh = {initial};\n    FsKey fk = *key;\n    int kept = 1;\n    u64 code = 0;\n'
         '    u32* r = ch->r3d;\n    RegView rv = reg_view_of_channel(ch);\n' + pair +
         '\n    (void)kept;\n    (void)code;\n    (void)r;\n    *key = fk;\n'
         '    return fs;\n}\n')
text += case.read_text()
out.write_text(text)
