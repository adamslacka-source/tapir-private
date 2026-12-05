# Návod: výmena doplnku Tapir za build 1.7.3 (2026-12-05)

Nový build: `C:\ArchiCAD-addons\TapirAddOn_AC29_Win_private_NEW.apx` (verzia **1.7.3** – oprava ModifyStairs, šikmé zábradlia). Bežiaci ArchiCAD má načítaný `TapirAddOn_AC29_Win_private.apx`; ten sa dá vymeniť len pri zavretom ArchiCADe. Doplnok sa načítava z tejto cesty (registry sa nemení).

## Postup

1. **Uložiť oba projekty** – v okne `Kamenne.pln` aj v okne `modely kamenne.pln`: Súbor → Uložiť (Ctrl+S).
2. **Zavrieť oba ArchiCADy** – Súbor → Koniec v oboch. Počkať, kým v Správcovi úloh nie je žiadny `Archicad.exe` (môže to trvať niekoľko sekúnd).
3. **Premenovať súbory** v `C:\ArchiCAD-addons` (Prieskumník alebo PowerShell):

   ```powershell
   cd C:\ArchiCAD-addons
   Rename-Item TapirAddOn_AC29_Win_private.apx TapirAddOn_AC29_Win_private_old_1.7.2.apx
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
   Oba musia vrátiť `version : 1.7.3`.

## Ak niečo nejde

Zavrieť oba ArchiCADy a vrátiť pôvodný stav:

```powershell
cd C:\ArchiCAD-addons
Rename-Item TapirAddOn_AC29_Win_private.apx TapirAddOn_AC29_Win_private_NEW.apx
Rename-Item TapirAddOn_AC29_Win_private_old_1.7.2.apx TapirAddOn_AC29_Win_private.apx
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

## Čo je v 1.7.3 nové

* `ModifyStairs` – úprava existujúceho schodiska so zmenou nosnej čiary (`baseLinePoints`, `extendBaseLine`), výšky (`stair.totalHeight`) alebo polohy (`moveBy`, `zCoordinate`): hodnoty prečítané z ArchiCADu sa už vždy dajú zapísať späť; odpoveď `status` = modifiedInPlace / recreated / unchanged / failed. Pri recreate sa prenesie vrstva, ID, klasifikácie, vlastnosti.
* `CreateRailings` – `nodeZCoordinates` (výška každého uzla → šikmé segmenty) a `followStair` (čiara a výšky z boku schodiska); nové `ModifyRailings`, `GetRailingDetails`.
* Podrobnosti: `docs/private/stair-field-map.md`, `docs/private/railing-field-map.md`.
