"""
Sloped railings (build 1.7.4, 2026-12-05) - ONLY on an empty project (untitled, or a copy named
*test* / *kopia*); never on Kamenne / modely kamenne.

    python test_railings_sloped.py --port 19725 [--cleanup] [--favorite "FS_Railing ..."] [--height 1.0]
    python stair_railing_live.py          # the Archicad-free selftest of the checks

Two stairs far from the origin (x >= 3100 m): straight with an intermediate landing, and U-shaped.
On each, railings on the right side, 1.0 m high, two ways:
  a. followStair {stairId, side Right, inset 0.05} - line and node heights from the stair boundary,
  b. coordinates + nodeZCoordinates built here from the nosings (the tops of the riser bodies of
     Get3DGeometryOfElements), horizontal on the landing up to one going before the next flight.
Checks per railing: created, node heights read back = asked (heightsKept), and the 3D envelope of
Get3DGeometryOfElements: the top of the railing above every nosing 0.95..1.05 m and no jumps along
it (a railing built step by step fails here). Then ModifyRailings: nodeZCoordinates + 0.025 in place,
followStair again after the stair got 25 mm higher (recreate), GetRailingDetails / GetDetailsOfElements
read the heights back. The check that the stair keeps its railings is in test_stairs_recreate.py
(railings report); here a recreated stair is followed with ModifyRailings followStair.
The test never calls GetRailingSystemDefaults (with probeSubElements it crashes Archicad).
Prints PASS / FAIL / LIMIT per check; exit code 1 on any FAIL.
"""

import argparse
import sys

from stair_railing_live import Connect, Results, NosingsFromRisers, SideLineFromNosings, CheckEnvelope, RailingVertices

parser = argparse.ArgumentParser ()
parser.add_argument ('--port', type=int, default=None)
parser.add_argument ('--cleanup', action='store_true')
parser.add_argument ('--favorite', default=None, help='optional Railing favorite (e.g. the FS_Railing one); default: tool defaults')
parser.add_argument ('--height', type=float, default=1.0)
args = parser.parse_args ()

c = Connect (args.port)
R = Results ()
created = []
X0, Y0 = 3100.0, 1000.0
H = 3.10
LOW, HIGH = args.height - 0.05, args.height + 0.05

STAIRS = {
    'landing': {'baseLinePoints': [{'x': 0, 'y': 0}, {'x': 0, 'y': 2.4}, {'x': 0, 'y': 3.6}, {'x': 0, 'y': 6.0}],
                'segments': [{'edgeIndex': 1, 'type': 'Landing'}]},
    'U': {'baseLinePoints': [{'x': 0, 'y': 0}, {'x': 0, 'y': 2.6}, {'x': -2.5, 'y': 2.6}, {'x': -2.5, 'y': 0}],
          'turns': [{'pointIndex': 1, 'type': 'Landing'}, {'pointIndex': 2, 'type': 'Landing'}],
          'segments': [{'edgeIndex': 1, 'type': 'Landing'}]},
}


def Geometry (elementId):
    return c.Tapir ('Get3DGeometryOfElements', {'elements': [{'elementId': elementId}]})['geometries3D'][0]


def RailingDetails (elementId):
    return c.Tapir ('GetRailingDetails', {'elements': [{'elementId': elementId}]})['railings'][0]


def Envelope (label, railingId, nosings):
    details = RailingDetails (railingId)
    line = [(p['x'], p['y']) for p in details.get ('coordinates', [])]
    geometry = Geometry (railingId)
    points = RailingVertices (geometry)
    if not points:
        R.Limit (label + ': 3D envelope', 'the railing has no 3D bodies (3D window / filter?)')
        return
    above, jumps, missing = CheckEnvelope (nosings, line, points, LOW, HIGH)
    bad = [a for a in above if not LOW <= a[2] <= HIGH]
    worst = max ((abs (a[2] - args.height) for a in above), default=0.0)
    R.Check (above and not bad, label + ': top of the railing {:.2f}..{:.2f} m above every nosing'.format (LOW, HIGH),
             '{} nosings, worst {:.3f}, outside: {}'.format (len (above), worst, [(round (a[0], 3), round (a[2], 3)) for a in bad[:6]]))
    if missing:
        R.Limit (label + ': nosings without railing above', '{} of {} (start / end of the stair outside the railing?)'.format (missing, len (nosings)))
    R.Check (not jumps, label + ': no jumps along the railing (not stepped)', str (jumps[:8]))


def CreateRailing (label, item):
    if args.favorite:
        item['favoriteName'] = args.favorite
    item['height'] = args.height
    r = c.Tapir ('CreateRailings', {'railingsData': [item]})['elements'][0]
    if 'elementId' not in r:
        R.Check (False, label + ': CreateRailings', str (r.get ('error')))
        return None
    created.append (r['elementId'])
    heights = r.get ('heights', {})
    R.Check (heights.get ('heightsKept') is True, label + ': node heights kept ({})'.format (heights.get ('writtenAs')),
             'largest difference {}; zModel {}'.format (heights.get ('largestHeightDifference'), heights.get ('zModel')))
    R.Check (str (heights.get ('check3D', '')).find ('not verified') < 0, label + ': 3D check of the add-on', str (heights.get ('check3D')))
    if r.get ('warnings'):
        R.Limit (label + ': warnings', '; '.join (r['warnings'])[:300])
    return r['elementId']


for index, (name, spec) in enumerate (STAIRS.items ()):
    ox = X0 + index * 10.0
    item = dict (spec)
    item['baseLinePoints'] = [{'x': p['x'] + ox, 'y': p['y'] + Y0} for p in spec['baseLinePoints']]
    item.update ({'zCoordinate': 0.0, 'totalHeight': H, 'stepNum': 18, 'flightWidth': 1.2, 'baseLinePosition': 'Center', 'applyRules': False})
    r = c.Tapir ('CreateStairs', {'stairsData': [item]})['elements'][0]
    if 'elementId' not in r:
        R.Check (False, 'stair {}: CreateStairs'.format (name), str (r.get ('error')))
        continue
    stairId = r['elementId']
    created.append (stairId)
    details = c.Tapir ('GetStairDetails', {'elements': [{'elementId': stairId}]})['stairs'][0]
    riser = details['stair']['riserHeight']
    nosings = NosingsFromRisers (Geometry (stairId).get ('bodies', []), riser)
    if len (nosings) < 4:
        R.Limit ('stair {}: nosings from the riser bodies'.format (name), 'found {} - the stair has no visible risers; the envelope checks are skipped'.format (len (nosings)))
    else:
        R.Check (True, 'stair {}: nosings from the riser bodies'.format (name), '{} risers, {:.4f}'.format (len (nosings), riser))

    # a. followStair
    label = 'stair {} / a. followStair'.format (name)
    railA = CreateRailing (label, {'followStair': {'stairId': stairId, 'side': 'Right', 'inset': 0.05}})
    if railA is not None and len (nosings) >= 4:
        Envelope (label, railA, nosings)

    # b. node heights built from the nosings, on the right boundary moved 5 cm inside.
    label = 'stair {} / b. nodeZCoordinates'.format (name)
    right = [(p['x'], p['y']) for p in details['rightBoundary']['globalCoords']]
    if len (nosings) >= 4 and len (right) >= 2:
        def ToSide (n):
            # nearest point of the right boundary, moved 0.05 towards the nosing (inside)
            best = None
            for i in range (len (right) - 1):
                a, b = right[i], right[i + 1]
                vx, vy = b[0] - a[0], b[1] - a[1]
                l2 = vx * vx + vy * vy
                if l2 <= 0:
                    continue
                t = max (0.0, min (1.0, ((n[0] - a[0]) * vx + (n[1] - a[1]) * vy) / l2))
                q = (a[0] + vx * t, a[1] + vy * t)
                d = ((n[0] - q[0]) ** 2 + (n[1] - q[1]) ** 2) ** 0.5
                if best is None or d < best[0]:
                    best = (d, q)
            d, q = best
            return (q[0] + (n[0] - q[0]) / d * 0.05, q[1] + (n[1] - q[1]) / d * 0.05) if d > 1e-9 else q
        nodes = SideLineFromNosings (nosings, ToSide)
        railB = CreateRailing (label, {'coordinates': [{'x': p[0], 'y': p[1]} for p in nodes], 'nodeZCoordinates': [p[2] for p in nodes]})
        if railB is not None:
            Envelope (label, railB, nosings)
            # ModifyRailings: every node 25 mm higher, in place
            d = RailingDetails (railB)
            zs = d['heights']['nodeZCoordinates']
            res = c.Tapir ('ModifyRailings', {'railings': [{'elementId': railB, 'nodeZCoordinates': [z + 0.025 for z in zs]}]})['railings'][0]
            ok = res.get ('status') == 'modifiedInPlace' and 'error' not in res
            R.Check (ok, label + ': ModifyRailings heights +25 mm in place ({})'.format (res.get ('heights', {}).get ('writtenAs')), str (res.get ('error', ''))[:300])
            if ok:
                got = res['heights']['nodeZCoordinates']
                R.Check (all (abs (g - z - 0.025) < 1e-3 for g, z in zip (got, zs)), label + ': heights read back +25 mm')
            via = c.Tapir ('GetDetailsOfElements', {'elements': [{'elementId': railB}]})['detailsOfElements'][0].get ('details', {})
            R.Check ('heights' in via and 'nodes' in via, label + ': GetDetailsOfElements gives the railing heights and nodes')
    else:
        R.Limit (label, 'no nosings / right boundary to build the nodes from')

    # c. the stair 25 mm higher (recreated or in place), the railing follows again
    if railA is not None:
        res = c.Tapir ('ModifyStairs', {'stairs': [{'elementId': stairId, 'stair': {'totalHeight': H + 0.025}}]})['stairs'][0]
        if res.get ('status') in ('modifiedInPlace', 'recreated'):
            stairId = res['elementId']
            created.append (stairId)
            if res.get ('railings') is not None:
                R.Check (any (x['elementId'] == railA for x in res['railings']), 'stair {}: ModifyStairs reports the railing next to it'.format (name),
                         str (res['railings'])[:200])
            res2 = c.Tapir ('ModifyRailings', {'railings': [{'elementId': railA, 'followStair': {'stairId': stairId, 'side': 'Right', 'inset': 0.05}}]})['railings'][0]
            ok = res2.get ('status') in ('modifiedInPlace', 'recreated') and 'error' not in res2
            R.Check (ok, 'stair {} / c. ModifyRailings followStair after the stair changed ({})'.format (name, res2.get ('status')), str (res2.get ('error', ''))[:300])
            if ok:
                created.append (res2['elementId'])
                d2 = c.Tapir ('GetStairDetails', {'elements': [{'elementId': stairId}]})['stairs'][0]
                Envelope ('stair {} / c. after the change'.format (name), res2['elementId'], NosingsFromRisers (Geometry (stairId).get ('bodies', []), d2['stair']['riserHeight']))
        else:
            R.Check (False, 'stair {}: ModifyStairs totalHeight +25 mm'.format (name), str (res.get ('error'))[:300])

if args.cleanup:
    alive = []
    for e in created:
        r = c.Tapir ('GetDetailsOfElements', {'elements': [{'elementId': e}], 'fields': ['type']})['detailsOfElements'][0]
        if 'error' not in r and e not in alive:
            alive.append (e)
    if alive:
        c.Tapir ('DeleteElements', {'elements': [{'elementId': e} for e in alive]})
    print ('cleanup: deleted {} element(s)'.format (len (alive)))

sys.exit (1 if R.Summary () else 0)
