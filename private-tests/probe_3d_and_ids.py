"""Probe (empty project only): which 3D style call crashes Archicad, the section ID at creation
through the defaults, dimension standard selection, MVO names. Run one step per call:
    python probe_3d_and_ids.py <port> ids|dims|mvo|style-change|style-current"""
import json
import sys

from stair_railing_live import Connect

c = Connect (int (sys.argv[1]))
step = sys.argv[2]


def T (command, parameters=None):
    print ('  -> ' + command, flush=True)
    try:
        return c.Tapir (command, parameters or {})
    except Exception as e:
        return {'EXCEPTION': str (e)}


def P (label, value):
    print ('== ' + label + ': ' + json.dumps (value, ensure_ascii=False)[:1200], flush=True)


if step == 'ids':
    d = T ('GetCutPlaneDefaults', {'type': 'Section'})['settings']['segment']
    P ('defaults name/id', [d['name'], d['referenceId']])
    P ('set defaults', T ('SetCutPlaneDefaults', {'type': 'Section', 'settings': {'segment': {'referenceId': 'R-7', 'name': 'Rez z predvolieb'}}}))
    r = T ('CreateSections', {'sectionsData': [{'startCoordinate': {'x': 6100, 'y': 0}, 'endCoordinate': {'x': 6110, 'y': 0}, 'depth': 5}]})
    sid = r['elements'][0]['elementId']
    seg = T ('GetCutPlaneDetails', {'elements': [{'elementId': sid}]})['cutPlanes'][0]['settings']['segment']
    P ('created from defaults name/id', [seg['name'], seg['referenceId']])
    T ('SetCutPlaneDefaults', {'type': 'Section', 'settings': {'segment': {'referenceId': d['referenceId'], 'name': d['name']}}})
elif step == 'dims':
    p = T ('GetDimensionPreferences')
    P ('standards', [(s['index'], s['name'], s['settings']['linear']) for s in p['standards']])
    P ('current', p['current']['linear'])
    r = T ('SetDimensionPreferences', {'standardName': 'DIN'})
    P ('after DIN', [r.get ('current', {}).get ('standardIndex'), r.get ('current', {}).get ('linear'), r.get ('notApplied')])
    T ('SetDimensionPreferences', {'standardIndex': p['current']['standardIndex']})
elif step == 'mvo':
    v = T ('GetViewOptions')
    P ('current', [v['modelViewOptionsIndex'], v['modelViewOptionsName']])
    d = T ('GetModelViewOptionsDetails')['modelViewOptions']
    P ('list', [(m['index'], m['name']) for m in d])
    r = T ('SetViewOptions', {'modelViewOptionsName': '01 Site'})
    P ('switch 01 Site', [r.get ('modelViewOptionsIndex'), r.get ('modelViewOptionsName'), r.get ('notApplied'), r.get ('EXCEPTION')])
    T ('SetViewOptions', {'modelViewOptionsIndex': v['modelViewOptionsIndex']})
elif step == 'style-change':
    st = T ('Get3DStyles')
    P ('styles', [st['current'], [s['name'] for s in st['styles']]])
    other = [s['name'] for s in st['styles'] if s['name'] != st['current']][0]
    P ('change non-current ' + other, T ('Set3DStyle', {'name': other, 'settings': {'contours': 'Best'}}))
    P ('change current', T ('Set3DStyle', {'settings': {'contours': 'Best'}}))
    P ('alive', T ('GetAddOnVersion'))
elif step == 'style-current':
    st = T ('Get3DStyles')
    other = [s['name'] for s in st['styles'] if s['name'] != st['current']][0]
    P ('make current ' + other, T ('Set3DStyle', {'name': other, 'makeCurrent': True}))
    P ('alive', T ('GetAddOnVersion'))
