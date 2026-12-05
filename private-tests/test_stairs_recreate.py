"""
ModifyStairs with a new baseline / height / position (build 1.7.4, 2026-12-05) - ONLY on an empty
project (untitled, or a copy named *test* / *kopia*); never on Kamenne / modely kamenne.

    python test_stairs_recreate.py --port 19725 [--cleanup] [--extend 0.05]
    python stair_railing_live.py          # the Archicad-free selftest of the checks

For each of four stairs - straight, straight with an intermediate landing, U-shaped (two flights,
one landing across) and three flights (two landings) - far from the origin (x >= 3000 m):
  a. GetStairDetails -> ModifyStairs with the whole 'stair' tree it gave (read-only keys included)
     and forceRecreate: the round trip that failed on 2026-12-05 (pitch 20, surfaceMaterial 0),
  b. extendBaseLine.end +X (25..100 mm): recreated, new GUID, old one gone, first point and z
     unchanged, the same number of risers and riser height, turns / segments kept, the baseline
     X longer (LIMIT when Archicad fits the end to the steps), layer / ID carried over,
  c. stair.totalHeight +25 mm: riser height = total / risers, position unchanged,
  d. moveBy z +25 mm: in place (same GUID unless guidChanged), z +25 mm, first point unchanged,
  e. a refused change (end edge shortened below 5 cm): status failed, item-level error,
     originalUnchanged true, the stair still there.
Prints PASS / FAIL / LIMIT per check and a summary; exit code 1 on any FAIL.
"""

import argparse
import copy
import sys

from stair_railing_live import Connect, Results, Dist2

parser = argparse.ArgumentParser ()
parser.add_argument ('--port', type=int, default=None)
parser.add_argument ('--cleanup', action='store_true')
parser.add_argument ('--extend', type=float, default=0.05, help='end flight extension in m (0.025..0.1)')
args = parser.parse_args ()
if not 0.025 <= args.extend <= 0.1:
    sys.exit ('--extend must be 0.025..0.1 m')

c = Connect (args.port)
R = Results ()
created = []
X0, Y0 = 3000.0, 1000.0
H = 3.10

STAIRS = {
    'straight': {'baseLinePoints': [{'x': 0, 'y': 0}, {'x': 0, 'y': 4.93}], 'stepNum': 18},
    'landing': {'baseLinePoints': [{'x': 0, 'y': 0}, {'x': 0, 'y': 2.4}, {'x': 0, 'y': 3.6}, {'x': 0, 'y': 6.0}], 'stepNum': 18,
                'segments': [{'edgeIndex': 1, 'type': 'Landing'}]},
    'U': {'baseLinePoints': [{'x': 0, 'y': 0}, {'x': 0, 'y': 2.6}, {'x': -2.5, 'y': 2.6}, {'x': -2.5, 'y': 0}], 'stepNum': 18,
          'turns': [{'pointIndex': 1, 'type': 'Landing'}, {'pointIndex': 2, 'type': 'Landing'}],
          'segments': [{'edgeIndex': 1, 'type': 'Landing'}]},
    'three': {'baseLinePoints': [{'x': 0, 'y': 0}, {'x': 0, 'y': 2.05}, {'x': -2.65, 'y': 2.05}, {'x': -2.65, 'y': 0}], 'stepNum': 18,
              'turns': [{'pointIndex': 1, 'type': 'Landing'}, {'pointIndex': 2, 'type': 'Landing'}]},
}


def Details (elementId):
    return c.Tapir ('GetStairDetails', {'elements': [{'elementId': elementId}]})['stairs'][0]


def Exists (elementId):
    r = c.Tapir ('GetDetailsOfElements', {'elements': [{'elementId': elementId}], 'fields': ['type']})['detailsOfElements'][0]
    return 'error' not in r


def Modify (item):
    return c.Tapir ('ModifyStairs', {'stairs': [item]})['stairs'][0]


def Snapshot (d):
    req = d['createRequest']
    return {
        'points': [(p['x'], p['y']) for p in req['baseLinePoints']],
        'z': d['zCoordinate'],
        'risers': len (d['subelements']['risers']),
        'riserHeight': d['stair']['riserHeight'],
        'totalHeight': d['stair']['totalHeight'],
        'stepNum': d['stair']['stepNum'],
        'length': d['baseLineLength'],
        'turns': [(t['pointIndex'], t['type']) for t in req.get ('turns', [])],
        'segments': [(s['edgeIndex'], s['type']) for s in req.get ('segments', [])],
    }


def Label (name):
    return 'stair {}'.format (name)


for index, (name, spec) in enumerate (STAIRS.items ()):
    ox = X0 + index * 10.0
    item = copy.deepcopy (spec)
    item['baseLinePoints'] = [{'x': p['x'] + ox, 'y': p['y'] + Y0} for p in item['baseLinePoints']]
    item.update ({'zCoordinate': 0.0, 'totalHeight': H, 'flightWidth': 1.2, 'baseLinePosition': 'Center', 'applyRules': False,
                  'id': 'TEST-{}'.format (name)})
    r = c.Tapir ('CreateStairs', {'stairsData': [item]})['elements'][0]
    if 'elementId' not in r:
        R.Check (False, Label (name) + ': CreateStairs', str (r.get ('error')))
        continue
    guid = r['elementId']
    created.append (guid)
    first = Details (guid)
    before = Snapshot (first)
    R.Check (first.get ('treadDepthSource') == 'treads3D' and abs (first['stair']['treadDepth'] - 1.0) > 1e-6, Label (name) + ': GetStairDetails gives the measured going',
             '{} ({}, API {})'.format (first['stair']['treadDepth'], first.get ('treadDepthSource'), first.get ('treadDepthApi')))
    R.Check (abs (first['createRequest']['stair']['treadDepth'] - first['stair']['treadDepth']) < 1e-6 and first['createRequest']['stair']['treadDepthLocked'] == first['stair']['treadDepthLocked'],
             Label (name) + ': createRequest carries the going and its lock')
    R.Check (before['risers'] > 0, Label (name) + ': created', '{} risers, riser {:.4f}'.format (before['risers'], before['riserHeight']))

    # a. the whole Get tree back (the 2026-12-05 failure)
    d = Details (guid)
    res = Modify ({'elementId': guid, 'stair': d['stair'], 'forceRecreate': True})
    ok = res.get ('status') == 'recreated' and 'error' not in res
    R.Check (ok, Label (name) + ': a. Get -> Modify round trip (forceRecreate)', str (res.get ('error') or res.get ('notKept', ''))[:300])
    R.Check (res.get ('shapeCheck') == 'kept', Label (name) + ': a. flights and landings unchanged (shapeCheck)', str (res.get ('shapeCheck')))
    if not ok:
        continue
    R.Check (bool (res.get ('ignoredReadOnly')), Label (name) + ': a. read-only keys skipped, not refused', '{} keys'.format (len (res.get ('ignoredReadOnly', []))))
    created.append (res['elementId'])
    rt = Snapshot (Details (res['elementId']))
    R.Check (rt['risers'] == before['risers'] and abs (rt['z'] - before['z']) < 5e-4 and Dist2 (rt['points'][0], before['points'][0]) < 5e-4,
             Label (name) + ': a. same risers and position after the round trip')
    idNow = c.Tapir ('GetDetailsOfElements', {'elements': [{'elementId': res['elementId']}], 'fields': ['id']})['detailsOfElements'][0].get ('id')
    R.Check (idNow == 'TEST-' + name, Label (name) + ': a. element ID carried over', repr (idNow))
    current = res['elementId']

    # b. end flight longer
    res = Modify ({'elementId': current, 'extendBaseLine': {'end': args.extend}})
    # 1.7.4: with the locked going the recreate is shape checked - either the flights and landings
    # keep their lengths (recreated, shapeCheck kept) or the item fails with the original kept.
    ok = res.get ('status') == 'recreated' and 'error' not in res and res.get ('shapeCheck') in ('kept', None)
    refused = res.get ('status') == 'failed' and str (res.get ('shapeCheck', '')).startswith ('changed') and res.get ('originalUnchanged') is True and Exists (current)
    if refused:
        R.Limit (Label (name) + ': b. extendBaseLine.end +{:.3f}'.format (args.extend), 'refused, original kept: ' + str (res.get ('shapeCheck'))[:200])
    else:
        R.Check (ok, Label (name) + ': b. extendBaseLine.end +{:.3f} recreated with the shape kept'.format (args.extend), str (res.get ('error', res.get ('shapeCheck', '')))[:300])
    if ok:
        newId = res['elementId']
        created.append (newId)
        R.Check (newId != current and not Exists (current), Label (name) + ': b. new GUID, old stair deleted')
        after = Snapshot (Details (newId))
        R.Check (Dist2 (after['points'][0], before['points'][0]) < 5e-4 and abs (after['z'] - before['z']) < 5e-4, Label (name) + ': b. first point and z unchanged')
        R.Check (after['risers'] == before['risers'] and abs (after['riserHeight'] - before['riserHeight']) < 1e-4, Label (name) + ': b. same risers / riser height',
                 '{} / {:.4f}'.format (after['risers'], after['riserHeight']))
        R.Check (after['turns'] == before['turns'] and after['segments'] == before['segments'], Label (name) + ': b. turns and segments kept',
                 '{} {}'.format (after['turns'], after['segments']))
        grown = after['length'] - before['length']
        if abs (grown - args.extend) < 5e-4:
            R.Check (True, Label (name) + ': b. baseline longer by the extension', '{:.4f}'.format (grown))
        else:
            R.Limit (Label (name) + ': b. baseline longer by the extension', 'grew {:.4f} m (Archicad fits the end of the baseline to the steps, ADR-002 kap. 13)'.format (grown))
        if res.get ('identityWarnings'):
            R.Limit (Label (name) + ': b. identity', '; '.join (res['identityWarnings'])[:300])
        current = newId

    # c. height +25 mm
    d = Details (current)
    res = Modify ({'elementId': current, 'stair': {'totalHeight': d['stair']['totalHeight'] + 0.025}})
    ok = res.get ('status') in ('modifiedInPlace', 'recreated') and 'error' not in res
    R.Check (ok, Label (name) + ': c. totalHeight +25 mm ({})'.format (res.get ('method')), str (res.get ('error', ''))[:300])
    if ok:
        current = res['elementId']
        created.append (current)
        after = Snapshot (Details (current))
        R.Check (abs (after['totalHeight'] - (H + 0.025)) < 1e-4, Label (name) + ': c. total height', '{:.4f}'.format (after['totalHeight']))
        R.Check (after['risers'] == before['risers'] and abs (after['riserHeight'] - after['totalHeight'] / after['stepNum']) < 1e-4,
                 Label (name) + ': c. riser height = total / risers', '{} x {:.4f}'.format (after['stepNum'], after['riserHeight']))
        R.Check (Dist2 (after['points'][0], before['points'][0]) < 5e-4 and abs (after['z'] - before['z']) < 5e-4, Label (name) + ': c. position unchanged')

    # d. move by dz
    d0 = Snapshot (Details (current))
    res = Modify ({'elementId': current, 'moveBy': {'x': 0.0, 'y': 0.0, 'z': 0.025}})
    ok = res.get ('status') == 'modifiedInPlace' and 'error' not in res
    R.Check (ok, Label (name) + ': d. moveBy z +25 mm in place ({})'.format (res.get ('method')), str (res.get ('error', ''))[:300])
    if ok:
        if res['elementId'] == current:
            R.Check (True, Label (name) + ': d. GUID kept')
        else:
            R.Limit (Label (name) + ': d. GUID kept', 'APIEdit_Drag gave a new GUID (guidChanged)')
        current = res['elementId']
        created.append (current)
        after = Snapshot (Details (current))
        R.Check (abs (after['z'] - (d0['z'] + 0.025)) < 5e-4 and Dist2 (after['points'][0], d0['points'][0]) < 5e-4, Label (name) + ': d. z +25 mm, plan unchanged',
                 '{:.4f}'.format (after['z']))

    # e. a refused change
    now = Snapshot (Details (current))
    n = len (now['points'])
    lastEdge = Dist2 (now['points'][n - 1], now['points'][n - 2])
    res = Modify ({'elementId': current, 'extendBaseLine': {'end': -(lastEdge - 0.01)}})
    R.Check (res.get ('status') == 'failed' and 'error' in res and res.get ('originalUnchanged') is True and Exists (current),
             Label (name) + ': e. refused change -> failed, item error, original unchanged', str (res.get ('error', ''))[:200])

if args.cleanup:
    alive = [e for e in created if Exists (e)]
    if alive:
        c.Tapir ('DeleteElements', {'elements': [{'elementId': e} for e in alive]})
    print ('cleanup: deleted {} stair(s)'.format (len (alive)))

sys.exit (1 if R.Summary () else 0)
