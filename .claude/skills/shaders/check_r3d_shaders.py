#!/usr/bin/env python3
"""Validate R3D's own shaders (submodules/mr3d/shaders) with glslangValidator.

Usage: python3 -I .claude/skills/shaders/check_r3d_shaders.py [--es] [--wide-taps 0|16|32] [shader path relative to shaders/ ...]
       python3 -I .claude/skills/shaders/check_r3d_shaders.py [--es] --screen <file.glsl | file.c:ARRAY>
       --screen: a screen shader's user code (R3D_LoadScreenShader*), compiled inside post/screen.frag
       where R3D puts it (its "#define R3D_NO_USER_FRAGMENT" line); from a .glsl file, or from a C string array
       (`static const char ARRAY[] = "..." "...";`, as src/vision.c embeds night vision's)
       --wide-taps: R3D_SUN_WIDE_TAPS, the define R3D puts into every shader from the hint
       R3D_HINT_SHADOW_DIR_WIDE_TAPS (R3D patch 44; 0 = the 8-tap filter); not given: undefined,
       which light.glsl reads as 32. Check all three after a change to the sun's shadow lookup.
       (no path: every .vert / .frag; exit 1 if any fails)
       --es: as a web build compiles them, GLSL ES 3.00 (R3D patch 38): the "#version 330 core"
       line replaced by shaders/generic/es_prelude.glsl, with and without the optional WebGL extensions,
       and as OpenGL ES 3.2 on a phone (GLSL ES 3.20).
       It also counts each fragment shader's samplers (those it uses, as a driver counts them): more
       than WebGL 2 guarantees (MAX_SAMPLERS) fails, since Macs and many phones have no more (R3D
       patch 66) and desktop GPUs here take 32, so nothing else on this machine would tell

R3D embeds its shaders at build time (CMake embed_shaders + scripts/glsl_processor.py, which
resolves #include <...> from shaders/include) and adds `#define` lines after `#version` when it
compiles them (src/modules/r3d_shader.c). This does the same: includes resolved with R3D's own
script, then each shader compiled once per define set R3D uses for it (VARIANTS below; anything
not listed gets the runtime limits only). The scene templates (scene/*) are compiled without
user code, as R3D does for a material without a surface shader. Surface shaders in a map
package: check_surface_shader.py. If r3d_shader.c gains a define or a variant, update VARIANTS.
"""
import os, re, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.abspath(__file__))
R3D = os.path.normpath(os.path.join(ROOT, '../../../submodules/mr3d'))
SHADERS = os.path.join(R3D, 'shaders')


def runtime_limits():
    """The UBO capacities R3D formats into MAX_* defines, from CMakeLists.txt. The probe limits go
    into every variant (only array sizes); MAX_LIGHTS_FORWARD only where R3D sets it (the forward
    programs, VARIANTS' 'LIGHTS'), because ubo/light.glsl switches to the forward light array on it."""
    caps = dict(re.findall(r'(R3D_SHADER_\w+_UBO_CAP)\s+(\d+)', open(os.path.join(R3D, 'CMakeLists.txt')).read()))
    return (['MAX_ILLUMINATION_PROBES ' + caps['R3D_SHADER_PROBE_ILLUMINATION_UBO_CAP'],
             'MAX_REFLECTION_PROBES ' + caps['R3D_SHADER_PROBE_REFLECTION_UBO_CAP']],
            'MAX_LIGHTS_FORWARD ' + caps['R3D_SHADER_LIGHT_FORWARD_UBO_CAP'])


QUALITY = [['QUALITY_PRESET %d' % q] for q in range(4)]
# Define sets per shader, as in r3d_shader.c's load_* functions (scene programs: VS / FS defines)
VARIANTS = {
    'prepare/pyramid.frag': [['PYRAMID'], ['DOWNSAMPLE']],
    'post/fxaa.frag': QUALITY,
    'post/smaa.vert': QUALITY, 'post/smaa.frag': QUALITY,
    'prepare/smaa_edge_detection.vert': QUALITY, 'prepare/smaa_edge_detection.frag': QUALITY,
    'prepare/smaa_blending_weigths.vert': QUALITY, 'prepare/smaa_blending_weigths.frag': QUALITY,
    'scene/scene.vert': [['STAGE_VERT', v] for v in ('GEOMETRY', 'UNLIT', 'DEPTH', 'DEPTH_CUBE', 'DECAL')]
                        + [['STAGE_VERT', 'FORWARD', 'LIGHTS'], ['STAGE_VERT', 'PROBE', 'PROBE_FORWARD', 'LIGHTS'],
                           ['STAGE_VERT', 'PROBE', 'PROBE_UNLIT']],
    'scene/geometry.frag': [['STAGE_FRAG', 'GEOMETRY'], ['STAGE_FRAG', 'GEOMETRY', 'GEOMETRY_PREPASS', 'R3D_NO_ALPHA_TEST'],
                            ['STAGE_FRAG', 'GEOMETRY', 'GEOMETRY_FADE']],
    'scene/forward.frag': [['STAGE_FRAG', 'FORWARD', 'LIGHTS'], ['STAGE_FRAG', 'FORWARD', 'LIGHTS', 'R3D_NO_BRDF_LUT'], ['STAGE_FRAG', 'PROBE', 'PROBE_FORWARD', 'LIGHTS'],
                           ['STAGE_FRAG', 'FORWARD', 'LIGHTS', 'FOG_BANKS']],   # FOG_BANKS: local patch 62
    'scene/lit.frag': [['STAGE_FRAG', 'FORWARD', a] + v for a in ('R3D_NO_ALPHA_TEST', 'LIT_ALPHA') for v in (
                           [], ['LIT_SUN'], ['LIT_LAMPS'], ['LIT_SUN', 'LIT_LAMPS', 'LIT_SKY_VIS'],
                           ['LIT_SUN', 'LIT_LAMPS', 'LIT_SKY_VIS', 'LIT_SHADOW_SPOT'],
                           ['LIT_SUN', 'LIT_LAMPS', 'LIT_SKY_VIS', 'LIT_SKY_EDGES'],
                           ['LIT_SUN', 'LIT_LAMPS', 'LIT_LAMP_MORE', 'LIT_SKY_VIS'], ['LIT_SUN', 'LIT_LAMPS', 'LIT_LAMP_MORE', 'LIT_LAMP_FADES', 'LIT_SKY_VIS'],
                           ['LIT_SUN', 'LIT_LAMPS', 'LIT_LAMP_MORE', 'LIT_LAMP_FADES', 'LIT_SKY_VIS', 'LIT_SKY_EDGES', 'LIT_SHADOW_SPOT', 'LIT_SHADOW_OMNI', 'LIT_OMNI_0', 'LIT_OMNI_1', 'LIT_OMNI_2', 'LIT_OMNI_3'],
                           ['LIT_SUN', 'LIT_LAMPS', 'LIT_SKY_VIS', 'LIT_SKY_EDGES', 'LIT_SHADOW_SPOT', 'LIT_SHADOW_OMNI', 'LIT_OMNI_0', 'LIT_OMNI_1', 'LIT_OMNI_2', 'LIT_OMNI_3'],
                           ['LIT_SUN', 'LIT_LAMPS', 'LIT_SKY_VIS', 'LIT_SHADOW_SPOT', 'LIT_SHADOW_OMNI', 'LIT_OMNI_0', 'LIT_OMNI_1', 'LIT_OMNI_2', 'LIT_OMNI_3'],
                           ['LIT_SUN', 'LIT_LAMPS', 'LIT_SKY_VIS', 'FOG_BANKS', 'LIT_SHADOW_SPOT', 'LIT_SHADOW_OMNI', 'LIT_OMNI_0', 'LIT_OMNI_1'])],
    'scene/skybox.frag': [[], ['SKY_FOG']],
    'scene/unlit.frag': [['STAGE_FRAG', 'UNLIT'], ['STAGE_FRAG', 'UNLIT', 'FOG_BANKS'], ['STAGE_FRAG', 'PROBE', 'PROBE_UNLIT']],
    'scene/depth.frag': [['STAGE_FRAG', 'DEPTH']],
    'scene/depth_cube.frag': [['STAGE_FRAG', 'DEPTH_CUBE']],
    'scene/decal.frag': [['STAGE_FRAG', 'DECAL']],
    'prepare/ssr.frag': [[], ['PROBE_BOXES']],   # local patch 64: without box probes + with
    'deferred/ambient.frag': [b + p for b in ([], ['NO_PROBE_BOXES']) for p in ([], ['AMBIENT_PLAIN'], ['NO_AO_VOLUME'], ['AMBIENT_PLAIN', 'NO_AO_VOLUME'])],   # local patches 64 (box probes) and 68
    'deferred/lighting.frag': [[], ['LIGHT_DISCARD']],   # local patch 31: plain + discard variant
}

# Samplers in one fragment shader: what WebGL 2 guarantees, all a Mac has (R3D patch 66)
MAX_SAMPLERS = 16
MATERIAL_SAMPLERS = 4   # a surface or screen shader's own (R3D_MAX_SHADER_SAMPLERS), not in the templates
SAMPLER_TYPES = {       # the GL types in glslang's reflection that are samplers in GLSL ES 3.00
    0x8B5E, 0x8B5F, 0x8B60, 0x8B62, 0x8DC1, 0x8DC4, 0x8DC5, 0x8DCA, 0x8DCB, 0x8DCC, 0x8DCF, 0x8DD2, 0x8DD3, 0x8DD4, 0x8DD7}


def sampler_limit(rel, defines, user_code):
    """How many samplers a variant may use: MAX_SAMPLERS, less the room a template keeps for a material's own.
    forward.frag has none to spare: r3d_shader.c counts on these numbers (forward_brdf_define,
    forward_banks_fit) to leave out the BRDF table or the fog banks. A sampler more there changes both."""
    if rel == 'scene/forward.frag':
        return 15 if 'FOG_BANKS' in defines else 12 if 'R3D_NO_BRDF_LUT' in defines else 13
    if rel == 'scene/lit.frag':     # (lit_features_fit in r3d_shader.c leaves out shadows for a material's own)
        return MAX_SAMPLERS
    if rel.startswith('scene/') or (rel == 'post/screen.frag' and not user_code):
        return MAX_SAMPLERS - MATERIAL_SAMPLERS
    return MAX_SAMPLERS


def used_samplers(path):
    """The samplers a fragment shader that compiles really uses, from glslang's reflection. None: it gave none"""
    out = subprocess.run(['glslangValidator', '-l', '-q', path], capture_output=True, text=True).stdout
    if 'Uniform reflection:' not in out:
        return None
    names = []
    for line in out.split('Uniform reflection:')[1].split('Uniform block reflection:')[0].splitlines():
        m = re.match(r'(\S+): offset -?\d+, type ([0-9a-f]+), size (\d+)', line)
        if m and int(m.group(2), 16) in SAMPLER_TYPES:
            names += [m.group(1)] * int(m.group(3))
    return names


def processed(rel):
    """A shader as R3D embeds it: includes resolved, comments gone. Returns (text, error)."""
    pre = subprocess.run([sys.executable, '-I', os.path.join(R3D, 'scripts/glsl_processor.py'),
                          '-I', os.path.join(SHADERS, 'include'), os.path.join(SHADERS, rel)],
                         capture_output=True, text=True)
    bad = pre.returncode != 0 or 'Include not found' in pre.stdout + pre.stderr
    return pre.stdout, (pre.stdout + pre.stderr).strip()[:300] if bad else None


# A function-like macro without parameters
NO_PARAMETERS = re.compile(r'^[ \t]*#[ \t]*define[ \t]+\w+\([ \t]*\)', re.M)


def adreno_errors(code):
    """Valid GLSL that Qualcomm's compiler refuses (Adreno 620, a Pixel 5 with Android 11) and glslang takes"""
    found = ['%s: Qualcomm refuses a macro without parameters: use a function, or no "()"' % m.group(0).strip()
             for m in NO_PARAMETERS.finditer(code)]
    if re.search(r'=\s*uLights?(\[\w+\])?;', code) or re.search(r'[(,]\s*uLights?(\[\w+\])?\s*[,)]', code):
        found.append('a whole light out of its uniform block: Qualcomm reads its members from the wrong places, or fails '
                     'to link; use LIGHT_PARAM / LIGHT_ARG (ubo/light.glsl), or copy its members')
    struct = re.search(r'struct Light\s*\{(.*?)\};', code, re.S)
    if struct and 'uLights[i].' in code:
        missing = [m for m in re.findall(r'(\w+)(?:\[\d+\])?;', struct.group(1))
                   if not re.search(r'light\.%s(\[\d\])?=uLights\[i\]\.%s\b' % (m, m), code)]
        if missing:
            found.append('the copy of uLights[i] leaves out: ' + ' '.join(missing))
    if not code.endswith('\n'):
        found.append('the text has no line end: Qualcomm refuses an #endif there')
    if 'blend_func_extended' in code:
        found.append('GL_EXT_blend_func_extended: compile_shader() turns it on, only for the shader that needs it '
                     '(Qualcomm then refuses outputs above location 0)')
    return found


def screen_user_code(spec):
    """A screen shader's source: a .glsl file, or `file.c:ARRAY` (the concatenated string literals of
    `ARRAY[] = ... ;` in a C file, escapes \\n \\" \\\\ resolved)"""
    path, _, name = spec.partition(':')
    text = open(path).read()
    if not name:
        return text
    m = re.search(r'\b' + re.escape(name) + r'\s*\[\s*\]\s*=((?:\s+|"(?:[^"\\]|\\.)*"|//[^\n]*)*);', text)
    if not m:
        sys.exit('check_r3d_shaders: no array %s[] in %s' % (name, path))
    body = re.sub(r'//[^\n]*', '', m.group(1))
    lits = re.findall(r'"((?:[^"\\]|\\.)*)"', body)
    return ''.join(l.encode().decode('unicode_escape') for l in lits)


def main(args):
    es = '--es' in args
    args = [a for a in args if a != '--es']
    screen = None
    if '--screen' in args:
        k = args.index('--screen')
        screen = screen_user_code(args[k + 1])
        del args[k:k + 2]
        args = ['post/screen.frag']
    hint = []
    if '--wide-taps' in args:
        k = args.index('--wide-taps')
        hint = ['R3D_SUN_WIDE_TAPS ' + args[k + 1]]
        del args[k:k + 2]
    if args:
        rels = args
    else:
        rels = sorted(os.path.relpath(os.path.join(d, f), SHADERS)
                      for d, _, fs in os.walk(SHADERS) for f in fs
                      if f.endswith(('.vert', '.frag')) and '/include' not in d and '/external' not in d)
    limits, lights = runtime_limits()
    preludes = [None]
    if es:
        prelude = processed('generic/es_prelude.glsl')[0].rstrip('\n') + '\n'
        dual = prelude.replace('#version 300 es\n', '#version 300 es\n#extension GL_EXT_blend_func_extended : enable\n#define R3D_DUAL_SOURCE\n', 1)
        preludes = [dual, prelude + '#define R3D_NO_DEPTH_CLAMP\n', prelude + '#define R3D_FOUR_TARGETS\n',
                    # an Android phone with OpenGL ES 3.2 (R3D patch 68)
                    prelude.replace('#version 300 es', '#version 320 es', 1)
                    + 'precision highp samplerCubeArray;\nprecision highp samplerCubeArrayShadow;\n#define R3D_NO_SUN_MINMAX\n#define R3D_FOUR_TARGETS\n']
    status = 0
    with tempfile.TemporaryDirectory() as tmp:
        for rel in rels:
            code, error = processed(rel)
            if screen is not None and not error:
                if '#define R3D_NO_USER_FRAGMENT' not in code:
                    error = 'no "#define R3D_NO_USER_FRAGMENT" marker in post/screen.frag'
                else:
                    code = code.replace('#define R3D_NO_USER_FRAGMENT', screen, 1)
            if error:
                print('FAIL  %s\n      includes: %s' % (rel, error))
                status = 1
                continue
            ext = rel.rsplit('.', 1)[1]
            errors = adreno_errors(code)
            most = 0
            for defines, prelude in [(d, p) for d in VARIANTS.get(rel, [[]]) for p in preludes]:
                if es and prelude is preludes[0] and 'R3D_DUAL_SOURCE' not in code:
                    prelude = preludes[0].replace('#extension GL_EXT_blend_func_extended : enable\n#define R3D_DUAL_SOURCE\n', '')   # as compile_shader()
                body = re.sub(r'(#version[^\n]*\n)',
                              lambda m: (prelude or m.group(1)) + ''.join('#define %s\n' % (lights if d == 'LIGHTS' else d)
                                                             for d in limits + hint + defines), code, count=1)
                out = os.path.join(tmp, 'shader.' + ext)
                with open(out, 'w') as f:
                    f.write(body)
                r = subprocess.run(['glslangValidator', '-S', ext, out], capture_output=True, text=True)
                if r.returncode != 0:
                    found = [l.strip() for l in (r.stdout + r.stderr).splitlines()
                             if l.startswith('ERROR') and 'compilation' not in l]
                    errors += ['[%s] %s' % (' '.join(defines) or 'no defines', e)
                               for e in found or ['exit %d: %s' % (r.returncode, (r.stdout + r.stderr).strip())]]
                elif es and ext == 'frag':
                    names, limit = used_samplers(out), sampler_limit(rel, defines, screen is not None)
                    if names is None:
                        errors.append('[%s] glslangValidator -l -q gave no reflection: samplers not counted' % ' '.join(defines))
                    elif len(names) > limit:
                        errors.append('[%s] %d samplers, %d allowed (sampler_limit): %s'
                                      % (' '.join(defines) or 'no defines', len(names), limit, ' '.join(sorted(names))))
                    most = max(most, len(names or []))
            if errors:
                status = 1
                print('FAIL  ' + rel)
                for e in errors[:6]:
                    print('      ' + e)
            else:
                print('ok    %s (%d variant%s%s)' % (rel, len(VARIANTS.get(rel, [[]])), '' if len(VARIANTS.get(rel, [[]])) == 1 else 's',
                                                     ', %d sampler%s' % (most, '' if most == 1 else 's') if es and ext == 'frag' else ''))
    return status


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
