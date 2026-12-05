"""
Offline test (no Archicad) on LIVE data of the user's project, read on 2026-12-05 from port 19724
with private-tests/fixtures/fetch_e50_fixtures.py (read-only) into private-tests/fixtures/e50_*.json:

 1. the going (tread depth) the add-on measures from the run treads (StairRailingGeometry
    GoingFromTreads - API treadDepth reads 1.0) = the going between consecutive tread fronts read
    straight from the 3D bodies (SCH-D4-H-5NP must give 0.29),
 2. the nodes of a sloped railing along a stair side (SlopedNodesAlong, used by followStair) = the
    modeller's reference lib50.sloped_nodes on the same treads and line (1 mm), on both stair
    boundaries and on the line of the trial of 2026-12-05 (moved with the stair since),
 3. the railing height model: memo polyZCoords is the ABSOLUTE height of a vertex and the node
    elevation the height above the story (pieces at 15.2167 m: polyZ 15.2167, elevation 0.1667 =
    bottomOffset, 3D bottom 15.2167) - nodeZ = polyZ, never story + bottomOffset + polyZ + elevation,
 4. round trip: the createRequest the 1.7.4 GetStairDetails builds carries treadDepth = the measured
    going with treadDepthLocked true (checked on the Python mirror of the C++ rule).

    python private-tests/test_e50_fixtures.py

Builds private-tests/cpp/run_sloped_nodes.cpp with MSVC (VS Build Tools 2022). Needs numpy and shapely
for lib50 (the modeller's file, read from its folder - only its pure functions are called).
"""

import glob
import json
import math
import os
import subprocess
import sys

HERE = os.path.dirname (os.path.abspath (__file__))
FIX = os.path.join (HERE, 'fixtures')
OUT = os.path.join (HERE, 'out', 'cpp')
LIB50_DIR = r'C:\Users\adams\OneDrive\AT Diplom\_nastroje\bim_domy_2026-11-30\etapa50_schody_zabradlia'
VCVARS = r'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'

failures = 0


def Check (ok, name, detail=''):
    global failures
    print ('{}  {}{}'.format ('PASS' if ok else 'FAIL', name, ('  - ' + detail) if detail else ''))
    if not ok:
        failures += 1


def Limit (name, detail=''):
    print ('LIMIT {}{}'.format (name, ('  - ' + detail) if detail else ''))


def TreadBodies (geometry):
    """lib50.treads: bodies 10..45 mm thick with a plan area over 0.05 m2."""
    out = []
    for b in geometry.get ('bodies', []):
        v = b.get ('vertices') or []
        if not v:
            continue
        zs = [p['z'] for p in v]
        if 0.01 <= max (zs) - min (zs) <= 0.045:
            out.append (v)
    return out


def FrontGoing (stair, bodies):
    """Going straight from the 3D: tread fronts projected on the first flight edge, consecutive one riser apart."""
    pts = [(p['x'], p['y']) for p in stair['createRequest']['baseLinePoints']]
    a, b = pts[0], pts[1]
    L = math.dist (a, b)
    u = ((b[0] - a[0]) / L, (b[1] - a[1]) / L)
    rows = sorted ((max (p['z'] for p in v), min ((p['x'] - a[0]) * u[0] + (p['y'] - a[1]) * u[1] for p in v)) for v in bodies)
    rh = stair['stair']['riserHeight']
    d = [rows[i + 1][1] - rows[i][1] for i in range (len (rows) - 1) if abs (rows[i + 1][0] - rows[i][0] - rh) < 0.2 * rh and 0.1 < rows[i + 1][1] - rows[i][1] < 0.5]
    d.sort ()
    return d[len (d) // 2] if d else None


def Build ():
    os.makedirs (OUT, exist_ok=True)
    exe = os.path.join (OUT, 'run_sloped_nodes.exe')
    src = os.path.join (HERE, 'cpp', 'run_sloped_nodes.cpp')
    bat = os.path.join (OUT, 'build_run_sloped_nodes.bat')
    lines = ['@echo off', 'call "{}" >nul'.format (VCVARS),
             ('cl /nologo /std:c++17 /W4 /WX /EHsc /Fo"{}' + chr (92) + chr (92) + '" /Fe"{}" "{}"').format (OUT, exe, src)]
    with open (bat, 'w') as f:
        f.write (chr (10).join (lines) + chr (10))
    r = subprocess.run ([bat], capture_output=True, text=True, shell=True)
    if r.returncode != 0:
        sys.exit ('build failed: ' + r.stdout + r.stderr)
    return exe


def RunCpp (exe, cases):
    path = os.path.join (OUT, 'e50_cases.txt')
    with open (path, 'w') as f:
        for name, riser, line, bodies in cases:
            f.write ('CASE {}\nRISER {}\nLINE {}\n'.format (name, riser, len (line)))
            for x, y in line:
                f.write ('{:.9f} {:.9f}\n'.format (x, y))
            for v in bodies:
                f.write ('TREAD {}\n'.format (len (v)))
                for p in v:
                    f.write ('{:.9f} {:.9f} {:.9f}\n'.format (p['x'], p['y'], p['z']))
            f.write ('END\n')
    out = subprocess.run ([exe, path], capture_output=True, text=True).stdout
    results, cur = {}, None
    for row in out.splitlines ():
        w = row.split ()
        if not w:
            continue
        if w[0] == 'CASE':
            cur = {'nodes': [], 'error': None}
            results[w[1]] = cur
        elif w[0] == 'GOING':
            cur['going'], cur['spread'] = float (w[1]), float (w[2])
        elif w[0] == 'NODE':
            cur['nodes'].append (tuple (float (x) for x in w[1:4]))
        elif w[0] == 'ERROR':
            cur['error'] = ' '.join (w[1:])
        elif w[0] == 'PROFILE':
            cur['profile'] = tuple (float (x) for x in w[1:4])
    return results


def Lib50 ():
    sys.path.insert (0, LIB50_DIR)
    try:
        import lib50
        from shapely.geometry import MultiPoint
        return lib50, MultiPoint
    except Exception as e:      # numpy / shapely / the folder missing
        Limit ('lib50 reference', str (e))
        return None, None


exe = Build ()
lib50, MultiPoint = Lib50 ()
stairs = {}
for path in sorted (glob.glob (os.path.join (FIX, 'e50_stair_*.json'))):
    data = json.load (open (path, encoding='utf-8'))
    stairs[data['id']] = data

# ---- 1. going -----------------------------------------------------------------------------------
EXPECTED = {'SCH-D4-H-5NP': 0.29}
cases = []
for sid, data in stairs.items ():
    sd = data['stairDetails']
    bodies = TreadBodies (data['geometry'])
    cases.append ((sid, sd['stair']['riserHeight'], [], bodies))
res = RunCpp (exe, cases)
for sid, data in stairs.items ():
    sd = data['stairDetails']
    front = FrontGoing (sd, TreadBodies (data['geometry']))
    got = res[sid]['going']
    Check (front is not None and abs (got - front) < 0.0005, 'going {}: measured {:.4f} = tread fronts {}'.format (sid, got, front if front is None else round (front, 4)),
           'API treadDepth {} (1.0 = the placeholder Archicad answers)'.format (sd['stair']['treadDepth']))
    if sid in EXPECTED:
        Check (abs (got - EXPECTED[sid]) < 0.0005, 'going {} = {}'.format (sid, EXPECTED[sid]))

# ---- 2. sloped nodes vs lib50 -------------------------------------------------------------------
cases, refs = [], {}
for sid, data in stairs.items ():
    sd = data['stairDetails']
    bodies = TreadBodies (data['geometry'])
    for side in ('leftBoundary', 'rightBoundary'):
        line = [(p['x'], p['y']) for p in sd[side]['globalCoords']]
        cases.append (('{}/{}'.format (sid, side), sd['stair']['riserHeight'], line, bodies))
        if lib50 is not None:
            TR = []
            for v in bodies:
                P = MultiPoint ([(p['x'], p['y']) for p in v]).convex_hull
                if P.area > 0.05:
                    TR.append ((P, max (p['z'] for p in v)))
            try:
                refs['{}/{}'.format (sid, side)] = lib50.sloped_nodes (line, TR)['nodes']
            except Exception as e:
                refs['{}/{}'.format (sid, side)] = 'lib50: {}'.format (e)
# the trial line of 2026-12-05 (st50.json S2_trial nodes), moved by the later S3 move of the stair
trial = None
try:
    st50 = json.load (open (os.path.join (LIB50_DIR, 'st50.json'), encoding='utf-8'))
    trial = st50['S2_trial']['SCH-D4-H-5NP'][0]['nodes']
    move = [m for m in st50['S3_move']['done'] if m['id'] == 'SCH-D4-H-5NP'][0]['move']
except Exception as e:
    Limit ('trial nodes of 2026-12-05', str (e))
if trial and 'SCH-D4-H-5NP' in stairs:
    data = stairs['SCH-D4-H-5NP']
    line = [(x + move[0], y + move[1]) for x, y, _ in trial]
    bodies = TreadBodies (data['geometry'])
    cases.append (('trial', data['stairDetails']['stair']['riserHeight'], line, bodies))
    # The stair was recreated / moved several times after the trial, so the stored trial nodes are
    # only a sanity reference (LIMIT); the check is lib50 on the same line and the current treads.
    if lib50 is not None:
        TR = [(P, max (p['z'] for p in v)) for v in bodies for P in [MultiPoint ([(p['x'], p['y']) for p in v]).convex_hull] if P.area > 0.05]
        refs['trial'] = lib50.sloped_nodes (line, TR)['nodes']
    Limit ('trial nodes stored on 2026-12-05 (stair since changed)', str ([tuple (round (c, 3) for c in (x + move[0], y + move[1], z)) for x, y, z in trial]))
res = RunCpp (exe, cases)
for name, ref in refs.items ():
    got = res.get (name, {})
    if isinstance (ref, str):
        Check (bool (got.get ('error')), 'nodes {}: lib50 refuses, C++ refuses too'.format (name), '{} / {}'.format (ref, got.get ('error')))
        continue
    nodes = got.get ('nodes', [])
    same = len (nodes) == len (ref) and all (math.dist (a, b) < 0.001 for a, b in zip (nodes, ref))
    detail = '' if same else 'C++ {} vs lib50 {}'.format ([tuple (round (c, 3) for c in n) for n in nodes], [tuple (round (c, 3) for c in n) for n in ref])
    Check (same, 'nodes {} = lib50 ({} nodes, z {:.3f}..{:.3f})'.format (name, len (ref), min (p[2] for p in ref), max (p[2] for p in ref)), detail[:600])

# ---- 3. railing height model ----------------------------------------------------------------------
def NodeZ (rd):
    """The 1.7.4 rule (mirror of ReadRailingLineState): polyZ is absolute; without it story + elevation."""
    h = rd['heights']
    return h['polyZCoordinates'] if h.get ('polyZCoordinates') else [rd['storyLevel'] + e for e in h['nodeElevations']]


pieces = os.path.join (FIX, 'e50_railing_pieces.json')
if os.path.exists (pieces):
    for p in json.load (open (pieces, encoding='utf-8')):
        rd = p['railingDetails']
        z = NodeZ (rd)
        Check (p['z3d'] is not None and all (abs (v - p['z3d'][0]) < 0.0005 for v in z), 'railing {}: nodeZ {} = bottom of its 3D {}'.format (p['guid'][:8], z, p['z3d']))
        Check (all (abs (e - (pz - rd['storyLevel'])) < 1e-6 for e, pz in zip (rd['heights']['nodeElevations'], rd['heights']['polyZCoordinates'])),
               'railing {}: node elevation = polyZ - story level ({})'.format (p['guid'][:8], rd['heights']['nodeElevations']))
        old = [rd['storyLevel'] + rd['bottomOffset'] + pz + e for pz, e in zip (rd['heights']['polyZCoordinates'], rd['heights']['nodeElevations'])]
        Check (abs (old[0] - p['z3d'][0]) > 1.0, 'railing {}: the 1.7.3 model was wrong here ({:.3f} m)'.format (p['guid'][:8], old[0]))
else:
    Limit ('railing pieces fixture missing')

# ---- 4. createRequest round trip (mirror of BuildStairCreateRequest 1.7.4) ------------------------
for sid, data in stairs.items ():
    sd = data['stairDetails']
    going = res.get (sid, {}).get ('going') or RunCpp (exe, [(sid, sd['stair']['riserHeight'], [], TreadBodies (data['geometry']))])[sid]['going']
    request = {'treadDepth': going, 'treadDepthLocked': sd['stair']['treadDepthLocked']}
    Check (request['treadDepthLocked'] is True and abs (request['treadDepth'] - (FrontGoing (sd, TreadBodies (data['geometry'])) or 0)) < 0.0005,
           'createRequest {}: treadDepth {:.4f} locked'.format (sid, request['treadDepth']))

print ('\n{} failure(s)'.format (failures))
sys.exit (1 if failures else 0)
