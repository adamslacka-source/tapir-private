# Mapa polí nástroja Zábradlie (Railing) – Get / Create / Modify, zábradlie v sklone

Stav: build 1.7.4 (2026-12-05); výškový model overený čítaním živých zábradlí, zápis **neoverený naživo** (test: `private-tests/test_railings_sloped.py`, len prázdny projekt).
Zdroj: `APIdefs_Elements.h` AC29 r. 15960–17240 (štruktúry), r. 18123–18228 (memo), `ACAPinc.h` r. 3138 / 3371; príklady DevKitu `Element_Basics.cpp:4604 Do_CreateRailing`, `Element_Modify_ModelElements.cpp:1075 Do_Railing_Elevate_Node`. Kód: `archicad-addon/Sources/ElementCreationCommands.cpp`, geometria `StairRailingGeometry.hpp`.

## 1. Zábradlie v sklone – čo API dovoľuje

| Cesta | API | Stav |
|---|---|---|
| (a) zábradlie **asociované** k schodisku (ArchiCAD sleduje sklon sám) | V `API_RailingType` (r. 17135), v `API_RailingSegmentType` (r. 17018), `API_RailingNodeType` (r. 16541) ani v meme (`railingNodes…polyZCoords`) **nie je žiadny člen hostiteľa / referencie** (schodisko, doska, hrana strechy). `ACAPI_Element_Create` pre `API_RailingID` berie len polyline (`coords`, `parcs`, `polyZCoords`, ACAPinc.h r. 3371). `ACAPI_Grouping_GetConnectedElements` väzbu schodisko→zábradlie nedokumentuje. | **Nedá sa.** Najbližšie riešenie: `followStair` (nižšie) – čiara a výšky uzlov sa vypočítajú zo schodiska; pri zmene schodiska treba `ModifyRailings` s `followStair` zopakovať. ModifyStairs vracia zoznam zábradlí pri schodisku. |
| (b) **voľné zábradlie s výškou po uzloch** | `memo.polyZCoords` (r. 18228, „Z coordinates of a coordinate array“; Do_CreateRailing ho plní nulami) + `API_RailingNodeType::elevation` („Vertical offset“, mení sa `ACAPI_Element_Change` na uzle – Do_Railing_Elevate_Node) | **Implementované**: `nodeZCoordinates` (absolútne z každého bodu). Segment medzi uzlami s rôznou výškou je šikmý (stĺpiky zvislé, madlo / výplň v sklone). |
| `followStair` | plán: hranica schodiska `memo.stairBoundary[0/1]` (r. 14251); výšky: **3D model stupníc** (`memo.stairTreads` → telesá) | **Implementované (1.7.4)**: profil stupníc 12 cm vedľa čiary každý 1 cm, uzly cez nosy, na podeste vodorovne až po bod jeden stupeň pred ďalším ramenom, rovné úseky zlúčené – port `lib50.sloped_nodes` modelára (`StairRailingGeometry::SlopedNodesAlong`), na živých dátach zhodný s lib50 na 1 mm. `vertexData.zValue` hranice je na všetkých 46 schodiskách 0 (1.7.3 preto followStair odmietal). |

Výškový model (**overené čítaním naživo 2026-12-05**, port 19724): `polyZCoords[i]` = **absolútna** výška bodu i (kus pri schodisku: polyZ 15,2167, spodok 3D 15,2167), `elevation` uzla = výška nad podlažím (0,1667), pri vodorovnom zábradlí = `bottomOffset`. Teda z uzla = `polyZCoords[i]`. 1.7.3 počítal podlažie + bottomOffset + polyZ + elevation (podlažie dvakrát → 30,6 m) a zapisoval polyZ relatívne → ploché zábradlie, `heightsKept: false`. 1.7.4: zápis polyZ absolútne, potom každý uzol `elevation = z − úroveň podlažia` (`ACAPI_Element_Change` na uzle ako Do_Railing_Elevate_Node), spätné čítanie z polyZ **a z 3D** (horná hrana nad stredom každého segmentu musí mať rovnakú výšku nad čiarou uzlov, rozptyl ≤ 3 cm); pri nezachovaní CreateRailings zábradlie zmaže a vráti chybu, ModifyRailings vráti `failed` a krok zruší. **NEOVERENÉ zápisom**: či ArchiCAD zachová polyZ pri Create, či zmena `elevation` uzla posunie aj polyZ (príklad DevKitu to naznačuje), či zmena `bottomOffset` zábradlie nesploští (preto ho 1.7.4 na mieste nemení).

Výška zábradlia = `defSegment.height` nad referenčnou čiarou (`height: 1.0` → horná hrana 1,0 m nad čiarou nosov). Plynulý prechod v uzle: `API_RailingRailConnectionType` (gooseneck / direct, r. 16434) – **neimplementované** (prichádza z favoritu / nástroja).

## 2. Pokrytie polí

Get = `GetRailingDetails` aj `GetDetailsOfElements.details`; C = `CreateRailings`; M = `ModifyRailings`; MRD = `ModifyRailingDetails`; SRD = `SetRailingSystemDefaults` (predvolené nástroja).

### API_RailingType (r. 17135)

| Člen | Get | C | M | Poznámka |
|---|---|---|---|---|
| head.floorInd, bottomOffset | áno (+ storyLevel, zCoordinate) | floorIndex / zCoordinate | áno | s výškami uzlov: bottomOffset = najnižší uzol nad podlažím pri Create; na mieste sa nemení |
| head.layer | layerIndex | `layerIndex` (nové) | `layerIndex` | |
| ID (memo elemInfoString) | id | `id` (nové) | `id` | |
| linkToSettings, visibility, isAutoOnStoryVisibility | áno | nie | nie | z favoritu / nástroja |
| referenceLinePen, contourPen | áno | nie | nie | z favoritu / nástroja |
| nVertices, nNodes, nSegments | áno | (z čiary) | (z čiary) | odvodené |
| defNode (posts, rail ends / connections, elevation, postOffset, tiltedPost, offsets) | áno (skalárne polia) | nie (favorit) | nie | `elevation` sa používa len na uzloch |
| defSegment.height | áno | `height` | `height` (MRD) | |
| defSegment.refLineLocation, yOffset, zOffset, slantAngle, skewAngle, relativeSkewingAngle, visible | áno | nie | nie | z favoritu / nástroja |
| defSegment.defPattern.distribution | áno (typ, dĺžka, počet) | postSpacing / postDistribution | áno (MRD) | |
| defSegment.defPattern.defPanel.visible | áno | nie | `panel.visible` (MRD) | |
| defSegment.defPattern.defBalusterSet.distribution | – | nie | `balusterSpacing` (MRD) | |
| defDefaultHandrail / defHandrails (visible, height, horizontalOffset, doubleHandrail) | visible, height | nie | `handrail{…}` (MRD) | |
| defToprail.visible | áno | nie | `toprail.visible` (MRD) | |
| defDefaultRail / defRails (visible, height, horizontalOffset, relative) | – | nie | `rail{…}` (MRD) | |
| symbID (GDL objekt) každého podprvku, GDL parametre (profil, rozmer, povrch) | – | favorit | nie | len SRD (predvolené) + favorit |

### Memo / podprvky

| Údaj | Get | C | M | Poznámka |
|---|---|---|---|---|
| coords (referenčná čiara) | `coordinates` | `coordinates` / `followStair` | `coordinates` / `followStair` → **recreate** (nové GUID, identita prevzatá) | prepisuje favoritovu čiaru (#576) |
| polyZCoords | `heights.polyZCoordinates` | `nodeZCoordinates` | `nodeZCoordinates` na mieste (cez elevation uzlov) | |
| railingNodes[] (elevation, postOffset, visible, …) | `nodes[]` | – | elevation (cez nodeZCoordinates) | uzol i = bod i (NEOVERENÉ) |
| railingSegments[] (height, zOffset, slantAngle, …) | `segments[]` | – | height (MRD) | per-segment úpravy sa pri recreate stratia (hlásené) |
| railingPosts, InnerPosts, Rails, Handrails, Toprails, Panels, BalusterSets, Balusters, Patterns | počty v MRD `state` | – | MRD polia | |
| RailEnds / RailConnections (Handrail/Toprail) | – | – | – | nie |
| **zoznam vodorovných tyčí (rail list)** | – | – | – | **cez C API nedostupný** (žiadne pole v API_RailingType; SRD `experimental.writeRailList` NEOVERENÉ) |

### Vlastné zábradlia (GDL `FS_Railing` vo Favorites)

`CreateRailings.favoriteName` ostáva: favorit sa aplikuje cez predvolené nástroja (ako doteraz), z neho prichádzajú stĺpiky, madlá, výplň a ich GDL objekty; **nové polia (čiara, výšky uzlov, vrstva, ID) sa aplikujú až po vytvorení**. `useExtDefaults` (podprvky favoritu) ostáva experimentálne. `GetRailingSystemDefaults` so `probeSubElements` **nevolať** (zhadzuje ArchiCAD).

## 3. Príkazy

* `CreateRailings` – `coordinates` | `followStair{stairId, side Left|Right, inset}`, `nodeZCoordinates`, `layerIndex`, `id` + doterajšie polia. Odpoveď: `heights{nodeZCoordinates, askedNodeZCoordinates, heightsKept, largestHeightDifference, writtenAs, zModel, …}`, `followStair{…diagnostika hranice}`.
* `ModifyRailings` (nové) – `coordinates` / `followStair` / `nodeZCoordinates` / `zCoordinate` / `floorIndex` / `layerIndex` / `id` / `forceRecreate` + všetky polia ModifyRailingDetails. Odpoveď `status` modifiedInPlace / recreated / unchanged / failed (+ `error` na úrovni položky, `originalUnchanged`).
* `GetRailingDetails` (nové) a `GetDetailsOfElements` (typ Railing) – všetko vyššie + `createRequest`.
