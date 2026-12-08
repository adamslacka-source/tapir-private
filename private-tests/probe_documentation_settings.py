"""Probe (empty project only) for the open points of the 1.7.5 live test: section reference ID,
dimension preference values, MVO section marker / combination switch. Prints raw answers."""
import json
import sys

from stair_railing_live import Connect

c = Connect (int (sys.argv[1]))


def T (command, parameters=None):
    try:
        return c.Tapir (command, parameters or {})
    except Exception as e:
        return {'EXCEPTION': str (e)}


def P (label, value):
    print ('== ' + label)
    print (json.dumps (value, ensure_ascii=False)[:1500])


# --- section ID / name
r = T ('CreateSections', {'sectionsData': [{'startCoordinate': {'x': 5100, 'y': 0}, 'endCoordinate': {'x': 5110, 'y': 0}, 'depth': 5, 'name': 'ProbeSec'}]})
sid = r['elements'][0]['elementId']
seg = T ('GetCutPlaneDetails', {'elements': [{'elementId': sid}]})['cutPlanes'][0]['settings']['segment']
P ('after create: name / referenceId / databaseUnId', [seg['name'], seg['referenceId'], seg['databaseUnId']])


def walk (n, depth=0, out=None):
    out = [] if out is None else out
    out.append ((depth, n.get ('type'), n.get ('name'), n.get ('uiId'), n.get ('navigatorItemId', {}).get ('guid')))
    for ch in n.get ('children', []) or []:
        walk (ch, depth + 1, out)
    return out


tree = T ('GetNavigatorItemTree', {'navigatorMapId': 'ProjectMap'})
P ('ProjectMap keys', list (tree.get ('navigatorItemTree', {}).keys ()))
rows = walk (tree['navigatorItemTree'])
for row in rows:
    if row[1] and ('Section' in str (row[1]) or 'Probe' in str (row[2])):
        print ('   ', row)

r = T ('ModifyCutPlanes', {'cutPlanes': [{'elementId': sid, 'settings': {'segment': {'referenceId': 'PX-1'}}}]})
P ('ModifyCutPlanes referenceId only', r)
sid = r['results'][0].get ('elementId', sid)
seg = T ('GetCutPlaneDetails', {'elements': [{'elementId': sid}]})['cutPlanes'][0]['settings']['segment']
P ('after modify: name / referenceId', [seg['name'], seg['referenceId']])
secRows = [row for row in walk (T ('GetNavigatorItemTree', {'navigatorMapId': 'ProjectMap'})['navigatorItemTree']) if 'Section' in str (row[1])]
P ('section rows after modify', secRows)
for row in secRows:
    if row[4]:
        P ('RenameNavigatorItem newId on ' + str (row[2]), T ('RenameNavigatorItem', {'navigatorItemId': {'guid': row[4]}, 'newId': 'PX-2'}))
        P ('RenameNavigatorItem newName', T ('RenameNavigatorItem', {'navigatorItemId': {'guid': row[4]}, 'newName': 'ProbeSec renamed'}))
P ('section rows after rename', [row for row in walk (T ('GetNavigatorItemTree', {'navigatorMapId': 'ProjectMap'})['navigatorItemTree']) if 'Section' in str (row[1])])
all_ = T ('GetElementsByType', {'elementType': 'CutPlane'})
P ('cutplanes', all_)
for e in all_.get ('elements', []):
    s2 = T ('GetCutPlaneDetails', {'elements': [e]})['cutPlanes'][0]
    P ('cutplane ' + e['elementId']['guid'], [s2.get ('settings', {}).get ('segment', {}).get (k) for k in ('name', 'referenceId')])

# --- dimension preferences
p = T ('GetDimensionPreferences')
P ('current', p['current'])
P ('standards', [(s['index'], s['name'], s['settings']['linear']['decimals']) for s in p['standards']])
cur = p['current']
for idx in (cur['standardIndex'], 0, -1):
    r = T ('SetDimensionPreferences', {'standardIndex': idx, 'linear': {'decimals': 1}}) if idx > 0 else T ('SetDimensionPreferences', {'linear': {'decimals': 1}})
    P ('SetDimensionPreferences decimals 1 with standardIndex {}'.format (idx), r)

# --- MVO
v = T ('GetViewOptions')
P ('view options index/name/sectionMarker', [v['modelViewOptionsIndex'], v['modelViewOptionsName'], v['modelViewOptions']['sectionMarker']])
for val in ('Normal', 'KeyPlan', 'AsInSettings'):
    r = T ('SetViewOptions', {'modelViewOptions': {'sectionMarker': val}})
    P ('sectionMarker -> ' + val, [r.get ('modelViewOptions', {}).get ('sectionMarker'), r.get ('notApplied'), r.get ('EXCEPTION')])
d = T ('GetModelViewOptionsDetails')
P ('MVO list', [(m['index'], m['name'], m['modelViewOptions']['sectionMarker']) for m in d['modelViewOptions']])
for m in d['modelViewOptions'][:3]:
    r = T ('SetViewOptions', {'modelViewOptionsIndex': m['index']})
    P ('switch to index {}'.format (m['index']), [r.get ('modelViewOptionsIndex'), r.get ('modelViewOptionsName'), r.get ('notApplied'), r.get ('EXCEPTION')])
