# Mapa polí nástroja Schodisko (Stair) – Get / Create / Modify

Stav: build 1.7.4 (2026-12-05), **neoverené naživo zápisom** (merania hĺbky stupňa overené čítaním živých schodísk) (test čaká na reštart ArchiCADu: `private-tests/test_stairs_recreate.py`).
Zdroj: `archicad-addon/Build/DevKits/AC29/Support/Inc/APIdefs_Elements.h` (AC29), kód `archicad-addon/Sources/ExtendedElementCommands.cpp` (`StairFieldMapper`, `GetStairDetails`, `CreateStairs`, `ModifyStairs`). Starší kontext: `ADR-002-nativne-schodiska.md` kap. 12.

## 1. Príčina chyby z 2026-12-05 (ModifyStairs so zmenou nosnej čiary / výšky)

Hlásenie: *„Recreating the stair failed: stair.rules.stairPitchMinValue / stairPitchMaxValue: must be a number in -10..10; stair.structure.run/landing.under.monolith.surfaceMaterial: no attribute of this type with index 0.“*

Cesta recreate (commit 898a67e): `ModifyStairs` → `BuildStairCreateRequest` (r. 11499: `req.Add ("stair", ReadStairType (settings, false))` – nastavenia prečítané zo schodiska do JSON) → `CreateStairsCommand ().Execute` (r. 11894) → `ApplyStairElementParameters` → `WriteStairTypeRequest` (r. 6609) – zápis toho istého JSON na predvolené hodnoty nástroja cez `StairFieldMapper`. Zápis validoval prísnejšie, než čítanie dovoľovalo:

| Pole | Riadok (898a67e) | Príčina | Oprava |
|---|---|---|---|
| `rules.stairPitchMinValue/MaxValue` | 6152–6153 (rozsah), 5937 (hlásenie) | rozsah −10..10 predpokladal radiány; ArchiCAD drží **stupne** (Eden 2026-10-22 čítal `stairPitchMin = 20`) | rozsah 0..90 °; navyše každá hodnota **rovná aktuálnej** prejde bez kontroly rozsahu |
| `…monolith.surfaceMaterial` (a každý `Attr`) | 6011 | index 0 = „žiadny / zdedený“; `ACAPI_Attribute_Get` s indexom 0 zlyhá → odmietnuté | index 0 a index rovný aktuálnemu sa zapíšu bez kontroly existencie |
| ďalšie rovnakého druhu | 6162, 6179, 6296 (`nosingSlant`, `riser.angle`, `breakLineAngle` −10..10), pero 0..255, `…NthRiserPosition` 0..1000, `winderSteps…` 0..50 | rovnaké riziko (jednotka uhlov nie je zdokumentovaná) | uhly ±360, pero −1..255, celé čísla −1..100000, zabiehanie 0..400; „rovné aktuálnej“ vždy prejde |
| read-only kľúče (`owner`, `libId`, `guid`, `role`, `side`, `basePlane`, `treadNum`…) | 6064–6081 | `GetStairDetails.stair` ich obsahuje, zápis ich odmietal | preskočia sa, vrátia sa v `ignoredReadOnly` |
| enum mimo tabuľky | 5788 | čítanie píše `Unknown(N)`, zápis to nevedel | `Unknown(N)` sa zapíše ako N |
| `treadDepth` | – | `API_StairType::treadDepth` sa číta vždy 1,0 (všetkých 46 schodísk, `treadDepthLocked = true`); 1.7.3 pri recreate dosadil `baseline / (stepNum − 1)` = 6,52 / 19 = 0,343 → ArchiCAD s uzamknutou hĺbkou prerozdelil stupne (rameno 2,61 → 2,5423 m) | **1.7.4**: hĺbka sa meria z 3D stupníc (`GoingFromTreads`: vzdialenosť stredov dvoch stupníc o jeden stupeň vyššie; overené na živých dátach: SCH-D4-H 0,29, PS-ST 0,28, SCH013 0,30, SCH045 0,2941, SCH048 0,25 = odstup nábehových hrán v 3D); Get vracia túto hodnotu (`treadDepthSource: treads3D`, surová `treadDepthApi`), createRequest a recreate ju prenesú so zámkom |

## 2. Úplné pokrytie – `API_StairType` (r. 15644)

Čítanie = `GetStairDetails.stair` (a `createRequest.stair`); Create = `CreateStairs.stair{…}`; Modify = `ModifyStairs.stair{…}` (ChangeParameters → Change → recreate). Jedna mapovacia funkcia (`MapStairType`) slúži na čítanie aj zápis, takže **každý zapisovateľný kľúč, ktorý Get vráti, Create aj Modify prijme** (od 1.7.3 aj s hodnotou, ktorú ArchiCAD sám uložil).

| Člen | Get | Create | Modify | Poznámka |
|---|---|---|---|---|
| totalHeight, topOffset, relativeTopStory, linkToSettings{…} | áno | áno | áno | |
| flightWidth, stepNum, riserHeight | áno | áno | áno | |
| treadDepth | áno (**nameraná z 3D**, 1.7.4) | áno | áno | surová hodnota API (1,0) v `treadDepthApi` |
| treadDepthLocked, totalHeightLocked | áno | áno | áno | |
| nFPDMarkers, nRCPDMarkers, treadNum | áno | ignorované | ignorované | read-only |
| walkingLineOffset/Position, baselineOffset/Position | áno | áno | áno | |
| extraTopTread, extraBottomTread, finishVisible | áno | áno | áno | |
| rules (15 hodnôt + 15 `…Applied`) | áno | áno | áno | **sklon v stupňoch** (0..90) |
| tread{run,landing} (isCustom, visible, nosingType/Value/Slant, offset, thickness, zOffset) | áno | áno | áno | owner/libId/sequenceNumber/subElemId/role ignorované; predvolené sa doplnia z umiestnených podprvkov |
| riser{run,landing} (riserPosition, crossSect, angle, offset, thickness, visible) | áno | áno | áno | dtto |
| structure{run,landing}{left,right,under} (visible, structType, bottomType, horizontalThickness, thickness, sideStair{…} alebo monolith{19 polí vrátane surfaceMaterial, drainingLeft/Right}) | áno | áno | áno | union podľa structType; **atribút 0 = „žiadny“ prejde** |
| stairDisplayType, numberingType, inputDirection, walkLineSymbPos | áno | áno | áno | |
| fpdLayout, rcpdLayout (30 polí) | áno | áno | áno | aj `SetStairFloorPlanDisplay` |
| basePlane | áno | ignorované | ignorované | poloha cez baseLinePoints / zCoordinate / moveBy |
| uniformFinish, uniformMonolithAttributes, uniformLeftRightSideSupports, uniformDrainings, structureVisibility | áno | áno | áno | |
| structSymbData, monolithStructureSymbolData, structureVisibilityOnStories | áno | áno | áno | |
| stairHeadroomData | áno | áno | áno | |

## 3. Hlavička, identita, memo

| Údaj | Get | Create | Modify (na mieste) | Modify (recreate) |
|---|---|---|---|---|
| poloha (baseline globálne, zCoordinate, floorIndex) | áno | áno | `moveBy` / zCoordinate / posunutá baseline = APIEdit_Drag | baseLinePoints / extendBaseLine / floorIndex |
| turns, segments (vertexData / edgeData baseline) | áno (`createRequest`) | áno | – | áno; **pri rovnakom počte bodov sa prevezmú zo starého** |
| vrstva (header.layer) | `GetDetailsOfElements.layerIndex` | `layerIndex` / `layerId` (nové) | – | prevezme sa (už pri vytvorení + kontrola) |
| renovationStatus, drwIndex | GetDetailsOfElements | `renovationStatus` (nové) | – | prevezme sa |
| ID (memo elemInfoString) | `GetDetailsOfElements.id` | `id` (nové, ChangeMemo) | – | prevezme sa |
| klasifikácie | (Tapir GetClassificationsOfElements) | – | – | prevezmú sa |
| vlastné vlastnosti (user-defined, nie predvolené) | (Tapir GetPropertyValuesOfElements) | – | – | prevezmú sa |
| kategórie Structural Function / Position | – | – | – | prevezmú sa |
| stairWalkingLine, stairCenterWalkLine | áno | – | – | odvodí ArchiCAD |
| stairCustomWalkLine, stairBoundary[2] (vrátane vertexData.zValue) | áno | **nie** | **nie** | zápis nezdokumentovaný (rozloženie dát, súradnice) – neimplementované |
| stairTreads / Risers / Structures (umiestnené podprvky) | áno | – | experimentálne `subelements` (len bez recreate) | podprvky sa vytvoria nanovo z `tread/riser/structure` |
| GDL parametre podprvkov | libId | nie | nie | podprvky sú GDL objekty |
| väzba zábradlí na schodisko | – | – | – | **API ju nemá** – odpoveď `railings[]` (kept / deleted, association unknown) |

## 4. ModifyStairs – rozhodovanie a odpoveď

1. Len nastavenia → `ACAPI_Element_ChangeParameters` (GUID ostáva), spätné čítanie v tom istom undo kroku; nezachované → krok vráti `APIERR_CANCEL` (ArchiCAD ho zahodí – **NEOVERENÉ**), potom `ACAPI_Element_Change`, potom recreate.
2. Posun (moveBy, zCoordinate, baseline posunutá o rovnaký vektor) → `APIEdit_Drag` na mieste, kontrola 1. bodu a z (0,5 mm).
3. Zmena tvaru (iná baseline, extendBaseLine, floorIndex, turns, segments) alebo `forceRecreate` → recreate: identita a zábradlia v okolí sa zaznamenajú, nové schodisko sa vytvorí, skontroluje sa poloha (prípadne posun späť), zapíše sa identita, **až potom** sa zmaže pôvodné; ak čokoľvek zlyhá, nové sa zmaže.
4. Odpoveď: `status` = `modifiedInPlace` | `recreated` | `unchanged` | `failed`; pri `failed` je `error {code, message}` na úrovni položky, `originalExists`, `originalUnchanged` a `differencesFromBefore` z nového prečítania schodiska.

## 5. Oprava 1.7.4 – tvar pri recreate, extendBaseLine, odomknutie hĺbky

* **Kontrola tvaru (`checkShape`, predvolene zapnutá, ak požiadavka tvar zámerne nemení)**: pred recreate sa zapíšu stupnice / podesty z 3D (stred a rozmer boxu, výška), po vytvorení nového schodiska sa porovná výška každej, ich pôdorysný rozmer a vzdialenosť susedných (= dĺžka ramien a podest), tolerancia 1 mm; stupnica na predlžovanom konci sa môže zmeniť. Pri odchýlke sa nové schodisko zmaže, pôvodné ostane, položka `failed` s `shapeCheck: "changed: …"`.
* **`extendBaseLine` pri uzamknutej hĺbke**: ArchiCAD kladie do ramena celé stupne danej hĺbky, takže predĺženie ramena bez zmeny počtu stupňov tvar zmení → `failed` s odporúčaním `moveBy` (posun na mieste, GUID ostáva). Pre jedno priame rameno `adjustTreadDepth: true` = nová hĺbka `going + predĺženie / počet stupníc`; pri viacerých ramenách odmietnuté (jedna hĺbka platí pre všetky ramená). Pridanie nástupnej / výstupnej plošiny bez stupňov API nemá (segmenty baseline sú len Steps / Landing / DividedLanding medzi bodmi; podesta na konci baseline nie je zdokumentovaná).
* **`treadDepthLocked: false`** na schodisku s kolineárnymi vnútornými bodmi (priame s medzipodestou – všetky SCH-D4-H, SCH0xx, PS-ST): ArchiCAD pri odomknutí zlúči kolineárne body (nCoords 4 → 2) a podesty sa nedajú vrátiť („Baseline point 1 was not found…“). 1.7.4 to odmietne vopred s vysvetlením; hĺbku meniť cez `stair.treadDepth` so zámkom.
