# Návod: výmena doplnku Tapir za build 1.7.4 (2026-12-05, večer)

Nový build: `C:\ArchiCAD-addons\TapirAddOn_AC29_Win_private_NEW.apx` (verzia **1.7.4** – opravy po prvej živej skúške 1.7.3: hĺbka stupňa pri recreate, výškový model zábradlia, followStair z 3D). Bežiaci ArchiCAD má načítaný `TapirAddOn_AC29_Win_private.apx`; ten sa dá vymeniť len pri zavretom ArchiCADe. Doplnok sa načítava z tejto cesty (registry sa nemení).

## Postup

1. **Uložiť oba projekty** – v okne `Kamenne.pln` aj v okne `modely kamenne.pln`: Súbor → Uložiť (Ctrl+S).
2. **Zavrieť oba ArchiCADy** – Súbor → Koniec v oboch. Počkať, kým v Správcovi úloh nie je žiadny `Archicad.exe` (môže to trvať niekoľko sekúnd).
3. **Premenovať súbory** v `C:\ArchiCAD-addons` (Prieskumník alebo PowerShell):

   ```powershell
   cd C:\ArchiCAD-addons
   Rename-Item TapirAddOn_AC29_Win_private.apx TapirAddOn_AC29_Win_private_old_1.7.3.apx
   Rename-Item TapirAddOn_AC29_Win_private_NEW.apx TapirAddOn_AC29_Win_private.apx
   ```
   (Ak hlási „súbor sa používa“, niektorý ArchiCAD ešte beží – vrátiť sa ku kroku 2.)
4. **Spustiť ArchiCAD a otvoriť najprv `Kamenne.pln`** – táto inštancia dostane port **19723**.
5. **Spustiť druhý ArchiCAD a otvoriť `modely kamenne.pln`** – port **19724**. (Poradie drží porty tak, ako ich používajú skripty.)
6. **Overiť verziu** (v PowerShelli, pre každý port):

   ```powershell
   $b = '{"command":"API.ExecuteAddOnCommand","parameters":{"addOnCommandId":{"commandNamespace":"TapirCommand","commandName":"GetAddOnVersion"},"addOnCommandParameters":{}}}'
   (Invoke-RestMethod -Uri http://127.0.0.1:19723 -Method Post -Body $b -ContentType 'application/json').result.addOnCommandResponse
   (Invoke-RestMethod -Uri http://127.0.0.1:19724 -Method Post -Body $b -ContentType 'application/json').result.addOnCommandResponse
   ```
   Oba musia vrátiť `version : 1.7.4`.

## Ak niečo nejde

Zavrieť oba ArchiCADy a vrátiť pôvodný stav:

```powershell
cd C:\ArchiCAD-addons
Rename-Item TapirAddOn_AC29_Win_private.apx TapirAddOn_AC29_Win_private_NEW.apx
Rename-Item TapirAddOn_AC29_Win_private_old_1.7.3.apx TapirAddOn_AC29_Win_private.apx
```

## Testy (nie na rozpracovaných projektoch)

Testy vytvárajú a mažú prvky – **len v prázdnom projekte** (tretí ArchiCAD, nový projekt, port 19725) alebo v kópii s „test“ / „kopia“ v názve. Na `Kamenne` a `modely kamenne` ich skripty samy odmietnu.

```powershell
cd C:\tapir-private\private-tests
python stair_railing_live.py                                  # bez ArchiCADu (kontroly)
python test_offline_schemas.py                                # bez ArchiCADu (schémy)
python test_stairs_recreate.py --port 19725 --cleanup
python test_railings_sloped.py --port 19725 --cleanup [--favorite "<názov FS_Railing favoritu>"]
```

Výsledok: riadky PASS / FAIL / LIMIT a súhrn. LIMIT = obmedzenie ArchiCADu / API, ktoré test zaznamená (napr. ArchiCAD prispôsobí koniec baseline stupňom), nie chyba doplnku.

## Čo bolo nové v 1.7.3

* `ModifyStairs` – úprava existujúceho schodiska so zmenou nosnej čiary (`baseLinePoints`, `extendBaseLine`), výšky (`stair.totalHeight`) alebo polohy (`moveBy`, `zCoordinate`): hodnoty prečítané z ArchiCADu sa už vždy dajú zapísať späť; odpoveď `status` = modifiedInPlace / recreated / unchanged / failed. Pri recreate sa prenesie vrstva, ID, klasifikácie, vlastnosti.
* `CreateRailings` – `nodeZCoordinates` (výška každého uzla → šikmé segmenty) a `followStair` (čiara a výšky z boku schodiska); nové `ModifyRailings`, `GetRailingDetails`.
* Podrobnosti: `docs/private/stair-field-map.md`, `docs/private/railing-field-map.md`.

## Čo opravuje 1.7.4

* **Hĺbka stupňa**: `GetStairDetails.stair.treadDepth` je skutočná hĺbka nameraná z 3D stupníc (API vracia vždy 1,0); recreate ju prenesie so zámkom. Po každom recreate, ktorý tvar zámerne nemení, sa porovnajú stupnice a podesty (dĺžky ramien a podest, výšky, 1 mm) – pri odchýlke sa nové schodisko zmaže, pôvodné ostane a odpoveď je `failed` s `shapeCheck`. `extendBaseLine` pri uzamknutej hĺbke preto spravidla skončí `failed` s odporúčaním `moveBy`; `adjustTreadDepth: true` len pre jedno priame rameno. `treadDepthLocked: false` na priamom schodisku s medzipodestou sa odmietne vopred.
* **Zábradlie**: `polyZCoordinates` sú absolútne výšky (z uzla = polyZ); šikmé zábradlie sa robí výškou uzlov (`elevation` = z − úroveň podlažia), výsledok sa číta späť z polyZ aj z 3D – zábradlie, ktoré nesleduje zadané výšky, sa zmaže / zmena sa zruší (`failed`).
* **followStair**: výšky z 3D stupníc (nosy, na podeste vodorovne, stúpanie jeden stupeň pred ďalším ramenom) – ten istý výpočet ako `lib50.sloped_nodes`.

## Živá skúška 1.7.4 (modelár, jedno schodisko, napr. SCH-D4-H-5NP; pred skúškou uložiť a zálohovať projekt)

Príkazy cez Tapir (`API.ExecuteAddOnCommand`), `G` = guid schodiska:

1. `GetStairDetails {"elements":[{"elementId":{"guid":G}}]}` → **má vyjsť** `stair.treadDepth = 0.29`, `treadDepthSource = "treads3D"`, `treadDepthApi = 1`, `createRequest.stair.treadDepth = 0.29`, `treadDepthLocked = true`.
2. `ModifyStairs {"stairs":[{"elementId":{"guid":G},"forceRecreate":true}]}` → `status: recreated`, `shapeCheck: "kept"`; nosná čiara po recreate (GetStairBaseLineData `baseLineGlobalCoords`) má úseky **2,61 / 1,30 / 2,61** ako pred skúškou; ID, vrstva, podlažie rovnaké.
3. `ModifyStairs {"stairs":[{"elementId":{"guid":G2},"extendBaseLine":{"end":0.0927}}]}` → buď `recreated` so `shapeCheck: "kept"`, alebo (očakávané pri uzamknutej hĺbke) `failed`, `shapeCheck: "changed: …"`, `originalUnchanged: true` a schodisko je nezmenené (úseky 2,61 / 1,30 / 2,61). Nikdy nie `recreated` s inými dĺžkami ramien.
4. `ModifyStairs {"stairs":[{"elementId":{"guid":G2},"moveBy":{"x":0,"y":0,"z":0.0}}]}` (alebo skutočný posun) → `modifiedInPlace`, GUID ostáva.
5. `CreateRailings {"railingsData":[{"followStair":{"stairId":{"guid":G2},"side":"Right","inset":0.0},"height":1.0,"favoriteName":"<FS_Railing favorit>","layerIndex":<vrstva>,"id":"ZB-TEST"}]}` → položka má `elementId`, `heights.heightsKept: true`, `heights.check3D` bez „not verified“, `followStair.going = 0.29`, `followStair.riser ≈ 0.1667`, `heights.nodeZCoordinates` od ≈ 15,22 (prvý nos) po ≈ 18,38 m; pri uzle na podeste rovnaká výška 2 uzlov. Kontrola modelárovým `railing_check` (lib50): horná hrana 0,95–1,10 m nad každým nosom, žiadne skoky.
6. `GetRailingDetails` toho zábradlia → `heights.nodeZCoordinates` = to isté (nie 30 m), `zModel` „nodeZ = polyZCoordinates …“.
7. `ModifyRailings {"railings":[{"elementId":R,"nodeZCoordinates":[…každá +0.025]}]}` → `modifiedInPlace`, výšky +25 mm, `check3D` v poriadku; inak `failed` s `originalUnchanged`.
8. Upratať: zmazať skúšobné zábradlie, prípadne vrátiť schodisko zo zálohy.

Ak bod 5 skončí chybou „did not get the asked node heights“, odpoveď nesie `heights` (čo ArchiCAD prečítal) – poslať ju späť na analýzu (zápis výšok uzlov je jediná časť, ktorú nebolo možné overiť bez reštartu).
